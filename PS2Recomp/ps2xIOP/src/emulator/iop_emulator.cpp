#include "iop_emulator.h"
#include "imports/iop_cdvd.h"
#include "core/iop_cpu.h"
#include "imports/iop_heaplib.h"
#include "imports/iop_imports.h"
#include "imports/iop_intrman.h"
#include "imports/iop_ioman.h"
#include "core/iop_kernel.h"
#include "imports/iop_loadcore.h"
#include "core/iop_memory.h"
#include "services/iop_module_loader.h"
#include "services/iop_rpc.h"
#include "imports/iop_stdio.h"
#include "imports/iop_sysclib.h"
#include "imports/iop_sysmem.h"
#include "imports/iop_timrman.h"
#include "imports/iop_vblank.h"
#include "iop_emulator_const.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kRamSize = IopMemory::RamSize;
        constexpr uint32_t kKernelHeapBase = IopMemory::HeapBase;
        constexpr uint32_t kKernelHeapLimit = IopMemory::HeapLimit;
        constexpr uint32_t kCallStackBase = kKernelHeapLimit;
        constexpr uint32_t kCallStackLimit = 0x001FFF00u;
        constexpr uint32_t kCallStackSize = 0x2000u;
        constexpr uint32_t kCallStackCapacity = (kCallStackLimit - kCallStackBase) / kCallStackSize;
        constexpr uint32_t stackTopForSlot(uint32_t slot)
        {
            return kCallStackLimit - (kCallStackCapacity - 1u - slot) * kCallStackSize;
        }
        constexpr uint64_t kCdvdCompletionCycles = 128u;

        uint32_t physicalAddress(uint32_t address)
        {
            return IopMemory::physicalAddress(address);
        }

        int32_t sign16(uint32_t value)
        {
            return static_cast<int16_t>(value & 0xFFFFu);
        }
        inline bool traceRpcTimeoutEnabled()
        {
            static const bool enabled = (std::getenv("GT3_TRACE_RPC_TIMEOUT") != nullptr);
            return enabled;
        }
        inline bool rpcLongWaitEnabled()
        {
            static const bool enabled = (std::getenv("GT3_TEST_RPC_LONG_WAIT") != nullptr);
            return enabled;
        }

        bool iequals(std::string_view lhs, std::string_view rhs)
        {
            if (lhs.size() != rhs.size())
                return false;
            for (size_t i = 0; i < lhs.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
                    std::tolower(static_cast<unsigned char>(rhs[i])))
                    return false;
            }
            return true;
        }

    }

    class IopEmulator::Impl final : public IopGuestExecutor
    {
    public:
        using CpuState = IopCpuState;

        struct Module
        {
            int id = 0;
            std::string path;
            std::string name;
            uint32_t base = 0;
            uint32_t size = 0;
            uint32_t entry = 0;
            uint32_t gp = 0;
            bool resident = false;
        };

        struct GuestCallback
        {
            uint32_t function = 0;
            uint32_t gp = 0;
        };

        struct ScheduledGuestCallback
        {
            uint32_t function = 0u;
            uint32_t gp = 0u;
            uint32_t argument = 0u;
        };

        struct PendingRpc
        {
            RpcTicket ticket;
            RpcRequest request;
            IopRpcBridge::ServerSnapshot server;
            std::vector<uint8_t> send;
            std::optional<IopSynchronousCall> lease;
            uint32_t stackSlot = kCallStackCapacity;
            uint64_t firstCycle = 0;
            uint64_t instructionsUsed = 0;
            bool stallLogged = false;
        };

        explicit Impl(IopHost &hostRef)
            : host(hostRef),
              sysmem(host, memory),
              kernel(memory),
              cdvd(host, memory, kernel),
              vblank(kernel),
              rpc(host, memory, kernel),
              sysclib(memory),
              stdio(host, memory),
              heaplib(memory),
              intrman(memory),
              timrman(),
              ioman(memory),
              cpuCore(memory),
              imports(memory),
              loadcore(memory, imports)
        {
            reset();
        }

        void reset()
        {
            for (auto &[sequence, pending] : pendingRpcs)
            {
                if (pending.lease)
                    kernel.endSynchronousCall(*pending.lease);
                rpcCompletions.push_back(RpcCompletion{pending.ticket, {}, {}, -1});
            }
            pendingRpcs.clear();
            ++rpcGeneration;
            memory.reset();
            kernel.reset();
            modules.clear();
            imports.reset();
            jumpContexts.clear();
            rpc.reset();
            cdvd.reset();
            intrman.reset();
            timrman.reset();
            ioman.reset();
            pendingDmaInterrupts.clear();
            pendingGuestCallbacks.clear();
            nextModuleId = 1;
            moduleCursor = kModuleLoadBase;
            totalCycles = 0;
            totalInstructions = 0;
            eeCycleCarry = 0;
            activeCpu = nullptr;
            lastError.clear();
            servicingDmaInterrupts = false;
            servicingGuestCallbacks = false;
            callDepth = 0u;
            synchronousStackSlots.clear();
            secrMcCommandHandler = {};
            secrMcDevIdHandler = {};
            checkKelfPathCallback = {};
        }

        RpcBeginResult beginRpc(const RpcRequest &request, std::span<const uint8_t> sendSnapshot)
        {
            const auto server = rpc.serverSnapshot(request.sid);
            if (!server || request.send.size != sendSnapshot.size() ||
                (request.send.size != 0u &&
                 (server->buffer == 0u ||
                  IopMemory::physicalAddress(server->buffer) >= IopMemory::RamSize ||
                  request.send.size > IopMemory::RamSize - IopMemory::physicalAddress(server->buffer))) ||
                request.receive.size > IopMemory::RamSize)
                return {RpcBeginResult::Kind::Error, {}, {}, -1};

            PendingRpc pending;
            pending.ticket = {rpcGeneration, nextRpcSequence++};
            pending.request = request;
            pending.server = *server;
            pending.send.assign(sendSnapshot.begin(), sendSnapshot.end());
            const RpcTicket ticket = pending.ticket;
            pendingRpcs.emplace(ticket.sequence, std::move(pending));
            return {RpcBeginResult::Kind::Pending, ticket, {}, 0};
        }

        std::vector<RpcCompletion> takeRpcCompletions()
        {
            std::vector<RpcCompletion> result;
            result.reserve(rpcCompletions.size());
            while (!rpcCompletions.empty())
            {
                result.push_back(std::move(rpcCompletions.front()));
                rpcCompletions.pop_front();
            }
            return result;
        }

        void finishRpc(uint64_t sequence, int error, uint32_t returnPointer = 0u)
        {
            const auto it = pendingRpcs.find(sequence);
            if (it == pendingRpcs.end())
                return;
            PendingRpc &pending = it->second;
            RpcCompletion completion;
            completion.ticket = pending.ticket;
            completion.error = error;
            if (error == 0)
            {
                if (returnPointer == 0u)
                    returnPointer = pending.server.buffer;
                const uint32_t physical = IopMemory::physicalAddress(returnPointer);
                if (pending.request.receive.size != 0u &&
                    (returnPointer == 0u || physical >= IopMemory::RamSize ||
                     pending.request.receive.size > IopMemory::RamSize - physical))
                    completion.error = -1;
                else
                {
                    if (pending.request.receive.size != 0u)
                    {
                        const auto &ram = memory.ram();
                        completion.reply.assign(ram.data() + physical,
                                                ram.data() + physical + pending.request.receive.size);
                    }
                    completion.result.handled = true;
                    completion.result.resultAddress = pending.request.receive.address;
                    completion.result.serverDispatchPolicy = ServerDispatchPolicy::Suppress;
                    completion.result.signalNowaitCompletion = true;
                    completion.result.signalCompletion = true;
                }
            }
            if (pending.lease)
                kernel.endSynchronousCall(*pending.lease);
            rpcCompletions.push_back(std::move(completion));
            pendingRpcs.erase(it);
        }

        void startQueuedRpcs()
        {
            for (auto &[sequence, pending] : pendingRpcs)
            {
                if (pending.lease)
                    continue;
                const auto currentServer = rpc.serverSnapshot(pending.request.sid);
                if (!currentServer || currentServer->function != pending.server.function ||
                    currentServer->buffer != pending.server.buffer ||
                    currentServer->queue != pending.server.queue)
                {
                    finishRpc(sequence, -1);
                    return;
                }
                bool queueBusy = false;
                bool bufferBusy = false;
                for (const auto &[otherSequence, other] : pendingRpcs)
                {
                    if (otherSequence == sequence || !other.lease)
                        continue;
                    queueBusy |= other.server.queue == pending.server.queue;
                    bufferBusy |= other.server.buffer == pending.server.buffer;
                }
                if (queueBusy || bufferBusy)
                    continue;
                uint32_t slot = 0u;
                for (; slot < kCallStackCapacity; ++slot)
                {
                    bool used = false;
                    for (const auto &[otherSequence, other] : pendingRpcs)
                        used |= other.lease && other.stackSlot == slot;
                    used |= std::find(synchronousStackSlots.begin(), synchronousStackSlots.end(), slot) !=
                            synchronousStackSlots.end();
                    if (!used)
                        break;
                }
                if (slot == kCallStackCapacity)
                    break;
                if (!pending.send.empty() &&
                    !memory.writeRam(pending.server.buffer, pending.send.data(), pending.send.size()))
                {
                    finishRpc(sequence, -1);
                    return;
                }
                CpuState cpu{};
                cpu.pc = pending.server.function;
                cpu.gpr[4] = pending.request.function;
                cpu.gpr[5] = pending.server.buffer;
                cpu.gpr[6] = pending.request.send.size;
                cpu.gpr[28] = pending.server.gp;
                cpu.gpr[29] = stackTopForSlot(slot) - 32u;
                cpu.gpr[31] = kCallReturnSentinel;
                pending.lease = kernel.beginSynchronousCall(pending.server.ownerThread, cpu);
                pending.stackSlot = slot;
                pending.firstCycle = totalCycles;
            }
        }

        void settleRpcs()
        {
            for (auto it = pendingRpcs.begin(); it != pendingRpcs.end();)
            {
                const uint64_t sequence = it->first;
                PendingRpc &pending = it->second;
                ++it;
                if (!pending.lease)
                    continue;
                const auto currentServer = rpc.serverSnapshot(pending.request.sid);
                if (!currentServer || currentServer->function != pending.server.function ||
                    currentServer->buffer != pending.server.buffer ||
                    currentServer->queue != pending.server.queue)
                {
                    finishRpc(sequence, -1);
                    continue;
                }
                IopThread *thread = kernel.synchronousCallThread(*pending.lease);
                if (thread && thread->cpu.pc == kCallReturnSentinel)
                {
                    finishRpc(sequence, 0, thread->cpu.gpr[2]);
                    continue;
                }
                const uint64_t maxCycles = rpcLongWaitEnabled()
                    ? kIopClockHz * 10u : kIopClockHz;
                const bool missing = thread == nullptr;
                const bool stopped = thread && (thread->cpu.stopped ||
                    thread->state == IopThreadState::Dead ||
                    thread->state == IopThreadState::Dormant);
                // No hardware, sceSifCallRpc nao tem timeout: servidores de streaming
                // MPG1/MPG2 dormem legitimamente esperando dados do demuxer.
                const bool streamingServer = pending.request.sid == 0x4d504731u ||
                                             pending.request.sid == 0x4d504732u;
                if (streamingServer && thread && !pending.stallLogged &&
                    traceRpcTimeoutEnabled() &&
                    totalCycles - pending.firstCycle >= kIopClockHz * 5u)
                {
                    pending.stallLogged = true;
                    std::cerr << "[GT3-IOP-RPC-STALL] sid=0x" << std::hex
                              << pending.request.sid << " method=0x" << pending.request.function
                              << " ticket=" << std::dec << pending.ticket.sequence
                              << " thread=" << thread->id
                              << " state=" << static_cast<int>(thread->state)
                              << " pc=0x" << std::hex << thread->cpu.pc
                              << " ra=0x" << thread->cpu.gpr[31]
                              << " wait=" << std::dec << thread->waitId
                              << " elapsedCycles=" << totalCycles - pending.firstCycle
                              << " instructions=" << pending.instructionsUsed
                              << " rings=" << memory.read32(0x74e1cu) << '/'
                              << memory.read32(0x74e18u) << ','
                              << memory.read32(0x74f64u) << '/'
                              << memory.read32(0x74f60u) << ','
                              << memory.read32(0x74fecu) << '/'
                              << memory.read32(0x74fe8u)
                              << " threads=" << kernel.debugThreadStates() << '\n';
                }
                const bool cycleLimit = !(streamingServer && thread) &&
                                        totalCycles - pending.firstCycle >= maxCycles;
                const bool instructionLimit = pending.instructionsUsed >= kMaxCallInstructions;
                if (missing || stopped || cycleLimit || instructionLimit)
                {
                    if (traceRpcTimeoutEnabled())
                    {
                        std::cerr << "[GT3-IOP-RPC-TIMEOUT] sid=0x" << std::hex
                                  << pending.request.sid << " method=0x" << pending.request.function
                                  << " ticket=" << std::dec << pending.ticket.sequence
                                  << " reason=" << (missing ? "missing" : stopped ? "stopped" :
                                                      cycleLimit ? "cycles" : "instructions")
                                  << " thread=" << (thread ? thread->id : 0)
                                  << " state=" << (thread ? static_cast<int>(thread->state) : -1)
                                  << " pc=0x" << std::hex << (thread ? thread->cpu.pc : 0u)
                                  << " ra=0x" << (thread ? thread->cpu.gpr[31] : 0u)
                                  << " wait=" << std::dec << (thread ? thread->waitId : 0)
                                  << " elapsedCycles=" << totalCycles - pending.firstCycle
                                  << " instructions=" << pending.instructionsUsed;
                        if (pending.request.sid == 0x4d504731u ||
                            pending.request.sid == 0x4d504732u)
                            std::cerr << " rings=" << memory.read32(0x74e1cu) << '/'
                                      << memory.read32(0x74e18u) << ','
                                      << memory.read32(0x74f64u) << '/'
                                      << memory.read32(0x74f60u) << ','
                                      << memory.read32(0x74fecu) << '/'
                                      << memory.read32(0x74fe8u);
                        std::cerr << '\n';
                        static bool dumpedFirstTimeoutThreads = false;
                        if (!dumpedFirstTimeoutThreads &&
                            (pending.request.sid == 0x4d504731u ||
                             pending.request.sid == 0x4d504732u ||
                             pending.request.sid == 0x50444950u))
                        {
                            dumpedFirstTimeoutThreads = true;
                            std::cerr << "[GT3-IOP-RPC-TIMEOUT-THREADS] "
                                      << kernel.debugThreadStates() << '\n';
                            std::cerr << "[GT3-IOP-TIMEOUT-CBSTATE] cyc=" << std::dec << totalCycles
                                      << " intr=" << memory.interruptControl()
                                      << " srv=" << (servicingGuestCallbacks ? 1 : 0)
                                      << " q=" << pendingGuestCallbacks.size() << '\n';
                            for (const auto &kv : pendingGuestCallbacks)
                            {
                                std::cerr << "[GT3-IOP-TIMEOUT-PENDING-CB] due=" << std::dec << kv.first
                                          << " fn=0x" << std::hex << kv.second.function
                                          << " gp=0x" << kv.second.gp << '\n';
                            }
                        }
                    }
                    finishRpc(sequence, -1);
                }
            }
        }

        uint32_t acquireSynchronousStackSlot()
        {
            for (uint32_t index = kCallStackCapacity; index != 0u; --index)
            {
                const uint32_t slot = index - 1u;
                if (std::find(synchronousStackSlots.begin(), synchronousStackSlots.end(), slot) !=
                    synchronousStackSlots.end())
                    continue;
                bool leased = false;
                for (const auto &[sequence, pending] : pendingRpcs)
                    leased |= pending.lease && pending.stackSlot == slot;
                if (!leased)
                {
                    synchronousStackSlots.push_back(slot);
                    return slot;
                }
            }
            throw std::runtime_error("[IOP] no call stack slot available");
        }

        uint8_t read8(uint32_t address) const
        {
            return memory.read8(address);
        }

        uint16_t read16(uint32_t address) const
        {
            const uint32_t phys = physicalAddress(address);
            if (phys == 0x1F900340u || phys == 0x1F900342u ||
                phys == 0x1F900740u || phys == 0x1F900742u)
            {
                const bool secondCore = (phys & 0x400u) != 0u;
                const uint32_t endx = memory.spu2EndxMask(secondCore) | host.querySpu2EndxMask(secondCore);
                return (phys & 2u) ? static_cast<uint16_t>((endx >> 16u) & 0xFFu)
                                   : static_cast<uint16_t>(endx & 0xFFFFu);
            }
            return memory.read16(address);
        }

        uint32_t read32(uint32_t address) const
        {
            const uint32_t phys = physicalAddress(address);
            if (phys == 0x1F900340u || phys == 0x1F900740u)
            {
                const bool secondCore = (phys & 0x400u) != 0u;
                return memory.spu2EndxMask(secondCore) | host.querySpu2EndxMask(secondCore);
            }
            return memory.read32(address);
        }

        void write8(uint32_t address, uint8_t value)
        {
            memory.write8(address, value);
            schedulePendingDma();
        }

        void write16(uint32_t address, uint16_t value)
        {
            memory.write16(address, value);
            schedulePendingDma();
        }

        void write32(uint32_t address, uint32_t value)
        {
            memory.write32(address, value);
            schedulePendingDma();
        }

        void schedulePendingDma()
        {
            while (const auto regWrite = memory.takeSpu2RegWrite())
            {
                host.audioSpu2RegisterWrite(regWrite->offset, regWrite->value);
            }
            while (const auto ramWrite = memory.takeSpu2RamWrite())
            {
                host.audioSpu2RamWrite(ramWrite->spuAddress,
                                       ramWrite->data.data(),
                                       static_cast<uint32_t>(ramWrite->data.size()));
            }
            while (const auto dma = memory.takeDmaStart())
            {
                pendingDmaInterrupts[dma->irq] = totalCycles + dma->delayCycles;
                if (dma->toSpu && dma->sizeBytes > 0)
                {
                    const uint32_t phys = physicalAddress(dma->iopAddress);
                    if (phys < kRamSize)
                    {
                        const uint32_t validBytes = std::min<uint32_t>(dma->sizeBytes, kRamSize - phys);
                        if (dma->isAutoDma)
                        {
                            host.audioSpu2AutoDmaTransfer(memory.ram().data() + phys, validBytes, dma->secondCore);
                        }
                        else
                        {
                            const uint32_t spuSize = detail::IopMemory::Spu2RamSize;
                            const uint32_t spuStart = dma->spuAddress % spuSize;
                            const uint32_t firstChunk = std::min(validBytes, spuSize - spuStart);
                            host.audioSpu2RamWrite(spuStart, memory.spu2Ram().data() + spuStart, firstChunk);
                            if (firstChunk < validBytes)
                            {
                                host.audioSpu2RamWrite(0u, memory.spu2Ram().data(), validBytes - firstChunk);
                            }
                            host.audioDmaTransfer(memory.ram().data() + phys, validBytes, phys, dma->secondCore);
                        }
                    }
                }
            }
            while (const auto keyOn = memory.takeKeyOnEvent())
            {
                host.audioSpu2KeyOn(keyOn->voiceMask, keyOn->secondCore);
                host.audioKeyOn(keyOn->voiceMask, keyOn->secondCore);
                for (uint32_t v = 0; v < 24u; ++v)
                {
                    if (keyOn->voiceMask & (1u << v))
                    {
                        const auto params = memory.getSpuVoiceParams(v, keyOn->secondCore);
                        host.audioKeyOnVoice(v, params.pitchRatio, params.volume, keyOn->secondCore);
                    }
                }
            }
            while (const auto keyOff = memory.takeKeyOffEvent())
            {
                host.audioSpu2KeyOff(keyOff->voiceMask, keyOff->secondCore);
            }
        }

        bool readRam(uint32_t address, void *destination, size_t size) const
        {
            return memory.readRam(address, destination, size);
        }

        bool writeRam(uint32_t address, const void *source, size_t size)
        {
            return memory.writeRam(address, source, size);
        }

        bool zeroRam(uint32_t address, size_t size)
        {
            return memory.zeroRam(address, size);
        }

        bool isHardwareAddress(uint32_t phys) const
        {
            return memory.isHardwareAddress(phys);
        }

        uint32_t allocate(uint32_t size, uint32_t alignment = 16u, std::optional<uint32_t> fixed = std::nullopt)
        {
            return memory.allocate(size, alignment, fixed);
        }

        bool freeAllocation(uint32_t address)
        {
            return memory.freeAllocation(address);
        }

        void log(LogLevel level, std::string_view text)
        {
            host.log(level, text);
        }

        bool checkInterrupt(CpuState &cpu)
        {
            const uint32_t status = cpu.cop0[12];
            if ((status & 1u) == 0u)
                return false;
            if ((status & 0x2u) != 0u)
                return false;
            const bool pending = memory.interruptControl() != 0u && (memory.interruptStatus() & memory.interruptMask()) != 0u;
            if (!pending)
                return false;
            cpu.cop0[13] |= 0x400u;
            cpuCore.raiseException(cpu, 0u, cpu.pc, false);
            return true;
        }

        enum class ImportDisposition
        {
            Handled,
            JumpToGuest,
            ResumeGuest,
            Missing,
        };

        ImportDisposition dispatchImport(const IopImportCall &call, CpuState &cpu)
        {
            const uint32_t a0 = cpu.gpr[4];
            auto setV0 = [&](uint32_t value)
            {
                cpu.gpr[2] = value;
            };

            if (iequals(call.library, "sysmem") && sysmem.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "cdvdman") && cdvd.dispatchImport(call.ordinal, cpu))
            {
                const auto callback = cdvd.takeCompletionCallback();
                if (callback)
                {
                    pendingGuestCallbacks.emplace(
                        totalCycles + kCdvdCompletionCycles,
                        ScheduledGuestCallback{
                            callback->address,
                            callback->gp,
                            callback->reason,
                        });
                }
                return ImportDisposition::Handled;
            }

            if (iequals(call.library, "loadcore") && loadcore.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "thbase") || iequals(call.library, "threadman"))
            {
                return kernel.dispatchThreadImport(call.ordinal, cpu, totalCycles)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thsemap"))
            {
                return kernel.dispatchSemaphoreImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thevent"))
            {
                return kernel.dispatchEventImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "sifcmd"))
            {
                return rpc.dispatchSifCmdImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "intrman") && intrman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "secrman"))
            {
                switch (call.ordinal)
                {
                case 4: // SecrSetMcCommandHandler
                    secrMcCommandHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                case 5: // SecrSetMcDevIDHandler
                    secrMcDevIdHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                default:
                    break;
                }
            }
            if (iequals(call.library, "modload") && call.ordinal == 13u)
            {
                checkKelfPathCallback = {a0, cpu.gpr[28]};
                setV0(0);
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "ioman") && ioman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sifman"))
            {
                if (!rpc.dispatchSifManImport(call.ordinal, cpu))
                    return ImportDisposition::Missing;
                while (const auto callback = rpc.takeDmaCompletionCallback())
                {
                    pendingGuestCallbacks.emplace(
                        totalCycles + 1u,
                        ScheduledGuestCallback{callback->address, callback->gp, callback->argument});
                }
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "vblank") && vblank.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "timrman") && timrman.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "dmacman"))
            {
                setV0(0);
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "stdio") && stdio.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sysclib"))
            {
                if (call.ordinal == 4u) // setjmp: resume at the call site with zero.
                {
                    CpuState saved = cpu;
                    saved.pc = cpu.gpr[31];
                    saved.gpr[2] = 0u;
                    saved.branchPending = false;
                    saved.pendingLoad = false;
                    saved.yielded = false;
                    jumpContexts[physicalAddress(a0)] = saved;
                    setV0(0u);
                    return ImportDisposition::Handled;
                }
                if (call.ordinal == 5u) // longjmp: restore the saved continuation.
                {
                    const auto saved = jumpContexts.find(physicalAddress(a0));
                    if (saved == jumpContexts.end())
                    {
                        log(LogLevel::Error, "[IOP] sysclib longjmp without a matching setjmp");
                        setV0(1u);
                        return ImportDisposition::Missing;
                    }
                    const uint32_t result = cpu.gpr[5] == 0u ? 1u : cpu.gpr[5];
                    cpu = saved->second;
                    cpu.gpr[2] = result;
                    cpu.stopped = false;
                    cpu.yielded = false;
                    return ImportDisposition::ResumeGuest;
                }
                return sysclib.dispatchImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "heaplib") && heaplib.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            const uint32_t target = imports.resolve(call.library, call.ordinal, call.version);
            if (target != 0u)
            {
                cpu.pc = target;
                cpu.branchPending = false;
                return ImportDisposition::JumpToGuest;
            }

            std::ostringstream out;
            out << "[IOP] unhandled import " << call.library << ':' << call.ordinal
                << " version=0x" << std::hex << call.version << " pc=0x" << cpu.pc;
            log(LogLevel::Warning, out.str());
            setV0(0);
            return ImportDisposition::Missing;
        }

        bool step(CpuState &cpu)
        {
            if (cpu.stopped)
                return false;
            if (cpu.pc == kThreadReturnSentinel || cpu.pc == kCallReturnSentinel)
            {
                cpu.stopped = true;
                return false;
            }
            if (physicalAddress(cpu.pc) >= kRamSize)
            {
                std::ostringstream out;
                out << "[IOP] execution outside RAM pc=0x" << std::hex << cpu.pc;
                log(LogLevel::Error, out.str());
                cpu.stopped = true;
                return false;
            }
            if (checkInterrupt(cpu))
                return true;

            if (traceRpcTimeoutEnabled() &&
                ((cpu.pc >= 0x6b38cu && cpu.pc <= 0x6b39cu) ||
                 (cpu.pc == 0x6b3f4u &&
                  (cpu.gpr[4] == 0x74ca4u || cpu.gpr[4] == 0x74c8cu)) ||
                 (cpu.pc == 0x6b514u && cpu.gpr[4] >= 183u && cpu.gpr[4] <= 184u) ||
                 (cpu.pc == 0x6b540u && cpu.gpr[4] >= 183u && cpu.gpr[4] <= 184u) ||
                 (cpu.pc == 0x6c4acu && cpu.gpr[4] >= 183u && cpu.gpr[4] <= 184u)))
                std::cerr << "[GT3-IOP-WORKER-SIGNAL] pc=0x" << std::hex << cpu.pc
                          << " a0=0x" << cpu.gpr[4] << " v0=0x" << cpu.gpr[2]
                          << " v1=0x" << cpu.gpr[3]
                          << " s0=0x" << cpu.gpr[16]
                          << " task_thread=0x" << memory.read32(cpu.gpr[16])
                          << " task_sema=0x" << memory.read32(cpu.gpr[16] + 4u)
                          << " ra=0x" << cpu.gpr[31] << std::dec
                          << " branch=" << cpu.branchPending << '\n';

            if (const auto import = imports.decode(cpu.pc))
            {
                // The import thunk stands in for the jump and its delay slot.
                // A load in the caller's JAL delay slot retires before the
                // resolved function observes its arguments or writes v0.
                if (cpu.pendingLoad)
                {
                    if (cpu.pendingLoadReg != 0u)
                        cpu.gpr[cpu.pendingLoadReg] = cpu.pendingLoadValue;
                    cpu.pendingLoad = false;
                }
                const ImportDisposition disposition = dispatchImport(*import, cpu);
                ++totalInstructions;
                ++totalCycles;
                if (disposition == ImportDisposition::JumpToGuest ||
                    disposition == ImportDisposition::ResumeGuest)
                    return true;
                cpu.pc = cpu.gpr[31];
                cpu.branchPending = false;
                return !cpu.stopped;
            }

            const bool running = cpuCore.executeInstruction(cpu);
            schedulePendingDma();
            ++totalInstructions;
            ++totalCycles;
            return running;
        }

        uint32_t runCpu(CpuState &cpu, uint32_t instructionBudget)
        {
            CpuState *previous = activeCpu;
            activeCpu = &cpu;
            const uint64_t start = totalInstructions;
            static const bool tracePdistrWorker = (std::getenv("GT3_TEST_PDISTR") != nullptr);
            static uint32_t pdistrSourceLogs = 0;
            static uint32_t pdistrWordLogs = 0;
            static uint32_t pdistrDecodeLogs = 0;
            static uint32_t pdistrByteLogs = 0;
            while (!cpu.stopped && !cpu.yielded && totalInstructions - start < instructionBudget)
            {
                if (tracePdistrWorker && cpu.pc == 0x73350u && pdistrDecodeLogs++ < 12u)
                {
                    std::cerr << "[GT3-PDISTR] decode-entry a0=0x" << std::hex << cpu.gpr[4]
                              << " a1=0x" << cpu.gpr[5] << " a2=0x" << cpu.gpr[6]
                              << " ra=0x" << cpu.gpr[31] << std::dec << '\n';
                    for (uint32_t argument = 4u; argument <= 6u; ++argument)
                    {
                        const uint32_t ring = cpu.gpr[argument];
                        const uint32_t buffer = memory.read32(ring + 0xcu);
                        const uint32_t capacity = memory.read32(ring + 0x10u);
                        const uint32_t offset = memory.read32(ring + 0x1cu);
                        std::cerr << "[GT3-PDISTR] decode-ring arg=" << argument - 4u
                                  << " ring=0x" << std::hex << ring << " buffer=0x" << buffer
                                  << " capacity=0x" << capacity << " available=0x"
                                  << memory.read32(ring + 0x14u) << " readPos=0x" << offset
                                  << " bytes=";
                        if (buffer != 0u && capacity != 0u && capacity <= 0x100000u)
                            for (uint32_t index = 0; index < 40u; ++index)
                                std::cerr << " " << static_cast<uint32_t>(memory.read8(
                                    buffer + ((offset + index) % capacity)));
                        std::cerr << std::dec << '\n';
                    }
                }
                // LIBPDI +0x1138 appends a single byte to an output ring.
                if (tracePdistrWorker && cpu.pc == 0x6af38u && cpu.gpr[4] == 0x74f50u &&
                    pdistrByteLogs++ < 48u)
                    std::cerr << "[GT3-PDISTR] source-byte index=" << pdistrByteLogs - 1u
                              << " value=0x" << std::hex << (cpu.gpr[5] & 0xffu)
                              << " writePos=0x" << memory.read32(0x74f68u) << std::dec << '\n';
                // LIBPDI +0xe9c writes a span to the ring. Compare the
                // producer's source bytes with the worker's decoded words.
                if (tracePdistrWorker && cpu.pc == 0x6ac9cu && cpu.gpr[4] == 0x74f50u &&
                    pdistrSourceLogs++ < 8u)
                {
                    const uint32_t ring = cpu.gpr[4];
                    const uint32_t source = cpu.gpr[6];
                    const uint32_t count = cpu.gpr[5];
                    std::cerr << "[GT3-PDISTR] source-span ring=0x" << std::hex << ring
                              << " source=0x" << source << " count=0x" << count
                              << " writePos=0x" << memory.read32(ring + 0x18u) << " bytes=";
                    if (source != 0u)
                        for (uint32_t index = 0; index < count && index < 48u; ++index)
                            std::cerr << " " << static_cast<uint32_t>(memory.read8(source + index));
                    std::cerr << std::dec << '\n';
                }
                // LIBPDI +0x10a4 reads one little-endian word from the ring.
                if (tracePdistrWorker && cpu.pc == 0x6aea4u && cpu.gpr[4] == 0x74f50u &&
                    pdistrWordLogs++ < 12u)
                {
                    const uint32_t ring = cpu.gpr[4];
                    const uint32_t buffer = memory.read32(ring + 0xcu);
                    const uint32_t offset = memory.read32(ring + 0x1cu);
                    const uint32_t capacity = memory.read32(ring + 0x10u);
                    std::cerr << "[GT3-PDISTR] word-input ring=0x" << std::hex << ring
                              << " buffer=0x" << buffer << " readPos=0x" << offset
                              << " available=0x" << memory.read32(ring + 0x14u) << " bytes=";
                    if (buffer != 0u && capacity >= 4u)
                        for (uint32_t index = 0; index < 4u; ++index)
                            std::cerr << " " << static_cast<uint32_t>(memory.read8(
                                buffer + ((offset + index) % capacity)));
                    std::cerr << std::dec << '\n';
                }
                if (tracePdistrWorker && cpu.pc == 0x6be3cu)
                {
                    const uint32_t request = cpu.gpr[4];
                    const uint32_t ring = memory.read32(request);
                    std::cerr << "[GT3-PDISTR] ring-read ring=0x" << std::hex << ring
                              << " wanted=0x" << memory.read32(request + 8u)
                              << " available=0x" << memory.read32(ring + 0x14u)
                              << " capacity=0x" << memory.read32(ring + 0x10u)
                              << " flags=0x" << memory.read32(ring + 0x20u)
                              << " ra=0x" << cpu.gpr[31] << std::dec << '\n';
                }
                if (tracePdistrWorker && cpu.pc == 0x6a680u)
                {
                    const uint32_t ring = cpu.gpr[4];
                    if (ring >= 0x74000u && ring < 0x76000u)
                        std::cerr << "[GT3-PDISTR] ring-wait ring=0x" << std::hex << ring
                                  << " writeMin=0x" << cpu.gpr[5]
                                  << " readMin=0x" << cpu.gpr[6]
                                  << " available=0x" << memory.read32(ring + 0x14u)
                                  << " capacity=0x" << memory.read32(ring + 0x10u)
                                  << " flags=0x" << memory.read32(ring + 0x20u)
                                  << " ra=0x" << cpu.gpr[31] << std::dec << '\n';
                }
                if (tracePdistrWorker && cpu.pc == 0x71dbcu)
                {
                    std::cerr << "[GT3-PDISTR] worker-header source=0x" << std::hex
                              << memory.read32(cpu.gpr[29] + 0x30u)
                              << " words=";
                    for (uint32_t offset = 0x10u; offset <= 0x2cu; offset += 4u)
                        std::cerr << " 0x" << memory.read32(cpu.gpr[29] + offset);
                    std::cerr << " size=0x" << cpu.gpr[19] << std::dec << '\n';
                }
                if (tracePdistrWorker && (cpu.pc == 0x71d20u || cpu.pc == 0x71f30u ||
                                          cpu.pc == 0x71f78u || cpu.pc == 0x71f8cu))
                {
                    const uint32_t task = cpu.pc == 0x71f30u ? memory.read32(cpu.gpr[29] + 0x50u) :
                                          cpu.pc == 0x71f8cu ? cpu.gpr[16] : cpu.gpr[4];
                    std::cerr << "[GT3-PDISTR] worker pc=0x" << std::hex << cpu.pc
                              << " task=0x" << task
                              << " input=0x" << memory.read32(task + 0x9cu)
                              << " output=0x" << (task + 0x18u)
                              << " outputAvailable=0x" << memory.read32(task + 0x2cu)
                              << " outputFlags=0x" << memory.read32(task + 0x38u)
                              << " t0=0x" << cpu.gpr[8]
                              << " upstreamAvailable=0x" << memory.read32(0x74f64u)
                              << " upstreamFlags=0x" << memory.read32(0x74f70u)
                              << std::dec << '\n';
                }
                if (!step(cpu))
                    break;
                if (!servicingDmaInterrupts && !pendingDmaInterrupts.empty())
                    servicePendingDmaInterrupts();
                if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty())
                    servicePendingGuestCallbacks();
            }
            activeCpu = previous;
            return static_cast<uint32_t>(totalInstructions - start);
        }

        uint32_t callFunction(uint32_t address,
                              uint32_t a0,
                              uint32_t a1,
                              uint32_t a2,
                              uint32_t a3,
                              uint32_t gp,
                              uint32_t budget = kMaxCallInstructions)
        {
            struct CallDepthGuard
            {
                uint32_t &depth;
                ~CallDepthGuard() { --depth; }
            };

            const uint32_t depth = callDepth++;
            const CallDepthGuard depthGuard{callDepth};
            struct StackSlotGuard
            {
                std::vector<uint32_t> &slots;
                bool active = false;
                ~StackSlotGuard() { if (active) slots.pop_back(); }
            } stackGuard{synchronousStackSlots};
            CpuState cpu{};
            cpu.pc = address;
            cpu.gpr[4] = a0;
            cpu.gpr[5] = a1;
            cpu.gpr[6] = a2;
            cpu.gpr[7] = a3;
            cpu.gpr[28] = gp;
            if (depth < kCallStackCapacity)
            {
                const uint32_t slot = acquireSynchronousStackSlot();
                stackGuard.active = true;
                const uint32_t stackTop = stackTopForSlot(slot);
                cpu.gpr[29] = stackTop - 32u;
            }
            else if (activeCpu && activeCpu->gpr[29] > kCallStackBase + kStackGuardBytes)
            {
                // Extremely deep re-entrancy borrows unused space below the
                // suspended caller's live frame. Stack growth remains away
                // from the caller, so its saved registers stay intact.
                cpu.gpr[29] = (activeCpu->gpr[29] - kStackGuardBytes) & ~15u;
            }
            else
            {
                cpu.gpr[29] = kCallStackBase - 32u;
            }
            cpu.gpr[31] = kCallReturnSentinel;
            struct InterruptControlGuard
            {
                IopMemory &memory;
                uint32_t saved;
                bool active = true;
                ~InterruptControlGuard()
                {
                    if (active)
                        memory.setInterruptControl(saved);
                }
            } intrGuard{memory, memory.interruptControl()};
            runCpu(cpu, budget);
            if (cpu.pc == kCallReturnSentinel)
                intrGuard.active = false;
            static const bool testSeconds = (std::getenv("GT3_TEST_SECONDS") != nullptr);
            if (testSeconds && cpu.pc != kCallReturnSentinel)
            {
                std::ostringstream diagnostic;
                diagnostic << "[IOP-call-incomplete] entry=0x" << std::hex << address
                           << " pc=0x" << cpu.pc << " ra=0x" << cpu.gpr[31]
                           << " v0=0x" << cpu.gpr[2] << " v1=0x" << cpu.gpr[3]
                           << " a0=0x" << cpu.gpr[4] << " a1=0x" << cpu.gpr[5]
                           << " s0=0x" << cpu.gpr[16] << " s1=0x" << cpu.gpr[17];
                log(LogLevel::Warning, diagnostic.str());
            }
            return cpu.gpr[2];
        }

        uint32_t executeGuestFunction(uint32_t address,
                                      uint32_t a0,
                                      uint32_t a1,
                                      uint32_t a2,
                                      uint32_t a3,
                                      uint32_t gp) override
        {
            return callFunction(address, a0, a1, a2, a3, gp);
        }

        uint32_t executeGuestFunctionWithBudget(uint32_t address,
                                                uint32_t a0,
                                                uint32_t a1,
                                                uint32_t a2,
                                                uint32_t a3,
                                                uint32_t gp,
                                                uint32_t instructionBudget) override
        {
            return callFunction(address, a0, a1, a2, a3, gp, instructionBudget);
        }

        uint32_t executeRpcFunction(uint32_t address,
                                    uint32_t a0,
                                    uint32_t a1,
                                    uint32_t a2,
                                    uint32_t a3,
                                    uint32_t gp,
                                    int ownerThread) override
        {
            // RPC handlers are ordinary IOP thread functions. Keeping their CPU
            // in a leased kernel thread lets SleepThread, semaphores and worker
            // wakeups suspend and resume the same invocation instead of losing
            // it at the first yield (or treating a timeslice's v0 as a reply).
            struct CallDepthGuard
            {
                uint32_t &depth;
                ~CallDepthGuard() { --depth; }
            };
            const uint32_t depth = callDepth++;
            const CallDepthGuard depthGuard{callDepth};
            if (depth >= kCallStackCapacity)
                throw std::runtime_error("[IOP RPC] nested call stack exhausted");
            struct StackSlotGuard
            {
                std::vector<uint32_t> &slots;
                ~StackSlotGuard() { slots.pop_back(); }
            } stackGuard{synchronousStackSlots};
            const uint32_t stackSlot = acquireSynchronousStackSlot();

            CpuState cpu{};
            cpu.pc = address;
            cpu.gpr[4] = a0;
            cpu.gpr[5] = a1;
            cpu.gpr[6] = a2;
            cpu.gpr[7] = a3;
            cpu.gpr[28] = gp;
            cpu.gpr[29] = stackTopForSlot(stackSlot) - 32u;
            cpu.gpr[31] = kCallReturnSentinel;
            static const bool tracePdistrEnabled = (std::getenv("GT3_TEST_PDISTR") != nullptr);
            const bool tracePdistr = tracePdistrEnabled && address == 0x72e7cu;
            if (tracePdistr)
                std::cerr << "[GT3-PDISTR] begin method=" << a0 << " data=0x" << std::hex << a1
                          << " a2=0x" << a2 << " a3=0x" << a3
                          << " data0=0x" << memory.read32(a1)
                          << " data4=0x" << memory.read32(a1 + 4u)
                          << " data8=0x" << memory.read32(a1 + 8u)
                          << " ringAvailable=" << std::dec << memory.read32(0x74fecu)
                          << " ringFlags=0x" << std::hex << memory.read32(0x74ff8u) << std::dec << '\n';
            const IopSynchronousCall call = kernel.beginSynchronousCall(ownerThread, cpu);
            struct ThreadLeaseGuard
            {
                IopKernel &kernel;
                const IopSynchronousCall &call;
                ~ThreadLeaseGuard() { kernel.endSynchronousCall(call); }
            } threadLeaseGuard{kernel, call};

            const uint64_t firstInstruction = totalInstructions;
            const uint64_t firstCycle = totalCycles;
            const uint64_t maxCycles = rpcLongWaitEnabled()
                ? kIopClockHz * 10u : kIopClockHz;
            for (;;)
            {
                IopThread *callee = kernel.synchronousCallThread(call);
                if (callee && callee->cpu.pc == kCallReturnSentinel)
                {
                    if (tracePdistr)
                        std::cerr << "[GT3-PDISTR] end method=" << a0 << " result=0x" << std::hex
                                  << callee->cpu.gpr[2] << " ringAvailable=" << memory.read32(0x74fecu)
                                  << " ringFlags=0x" << memory.read32(0x74ff8u) << std::dec << '\n';
                    return callee->cpu.gpr[2];
                }
                if (!callee || callee->cpu.stopped || callee->state == IopThreadState::Dead ||
                    callee->state == IopThreadState::Dormant ||
                    totalInstructions - firstInstruction >= kMaxCallInstructions ||
                    totalCycles - firstCycle >= maxCycles)
                {
                    std::ostringstream error;
                    error << "[IOP RPC] handler did not return: entry=0x" << std::hex << address
                          << " pc=0x" << (callee ? callee->cpu.pc : 0u)
                          << " ra=0x" << (callee ? callee->cpu.gpr[31] : 0u)
                          << " sp=0x" << (callee ? callee->cpu.gpr[29] : 0u)
                          << " caller=0x" << (callee ? memory.read32(callee->cpu.gpr[29] + 0x14u) : 0u)
                          << " outerCaller=0x" << (callee ? memory.read32(callee->cpu.gpr[29] + 0x44u) : 0u)
                          << " ringCaller=0x" << (callee ? memory.read32(callee->cpu.gpr[29] + 0x5cu) : 0u)
                          << " ring=0x" << (callee ? callee->cpu.gpr[17] : 0u)
                          << " ringAvailable=0x" << (callee ? memory.read32(callee->cpu.gpr[17] + 0x14u) : 0u)
                          << " ringCapacity=0x" << (callee ? memory.read32(callee->cpu.gpr[17] + 0x10u) : 0u)
                          << " ringConsumer=0x" << (callee ? memory.read32(callee->cpu.gpr[17] + 0x8u) : 0u)
                          << " ringFlags=0x" << (callee ? memory.read32(callee->cpu.gpr[17] + 0x20u) : 0u)
                          << " upstreamAvailable=0x" << memory.read32(0x74f64u)
                          << " upstreamFlags=0x" << memory.read32(0x74f70u)
                          << " upstreamConsumer=0x" << memory.read32(0x74f58u)
                          << " thread=" << std::dec << call.threadId
                          << " instructions=" << totalInstructions - firstInstruction
                          << " cycles=" << totalCycles - firstCycle
                          << " threads=" << kernel.debugThreadStates();
                    throw std::runtime_error(error.str());
                }

                serviceHardwareInterrupts();
                IopThread *next = kernel.beginNextReady(totalCycles);
                if (next)
                {
                    const uint64_t before = totalCycles;
                    const uint64_t remaining = kMaxCallInstructions -
                                               std::min<uint64_t>(kMaxCallInstructions, totalInstructions - firstInstruction);
                    const uint32_t slice = static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, remaining));
                    const uint32_t critCap = static_cast<uint32_t>(std::min<uint64_t>(
                        kCriticalSectionGuardInstructions,
                        remaining > slice ? remaining - slice : 0u));
                    runThreadTimeslice(*next, slice, critCap);
                    kernel.endTimeslice(*next, next->id == call.threadId ? kCallReturnSentinel : kThreadReturnSentinel);
                    if (totalCycles == before)
                        ++totalCycles;
                }
                else
                {
                    const uint64_t deadline = firstCycle + maxCycles;
                    const uint64_t nextWake = nextIdleWakeCycle(deadline);
                    totalCycles = std::max(totalCycles + 1u, std::min(deadline, nextWake));
                }
            }
        }

        void serviceHardwareInterrupts()
        {
            servicePendingDmaInterrupts();
            servicePendingGuestCallbacks();
            if (memory.advanceSpu2Voices(totalCycles))
                pendingDmaInterrupts[9] = totalCycles;
            servicePendingDmaInterrupts();
            if (memory.interruptControl() != 0u)
                timrman.serviceDue(totalCycles, *this);
        }

        void runThreadTimeslice(IopThread &thread, uint32_t sliceBudget, uint32_t criticalExtensionCap)
        {
            runCpu(thread.cpu, sliceBudget);
            // Keep short CpuSuspendIntr critical sections atomic across slice or cycle-target boundaries.
            uint32_t criticalExtension = 0u;
            while (!thread.cpu.stopped && !thread.cpu.yielded &&
                   thread.state == IopThreadState::Running &&
                   memory.interruptControl() == 0u &&
                   criticalExtension < criticalExtensionCap)
            {
                const uint32_t chunk = std::min<uint32_t>(64u, criticalExtensionCap - criticalExtension);
                const uint32_t ran = runCpu(thread.cpu, chunk);
                criticalExtension += ran;
                if (ran == 0u)
                    break;
            }
        }

        // Not that good to use exception handling for control flow but will do for now
        void servicePendingDmaInterrupts()
        {
            if (servicingDmaInterrupts || pendingDmaInterrupts.empty() || memory.interruptControl() == 0u)
                return;

            servicingDmaInterrupts = true;

            std::vector<int> completed;
            for (auto it = pendingDmaInterrupts.begin(); it != pendingDmaInterrupts.end();)
            {
                if (it->second > totalCycles)
                {
                    ++it;
                    continue;
                }
                completed.push_back(it->first);
                it = pendingDmaInterrupts.erase(it);
            }
            try
            {
                for (const int irq : completed)
                    (void)intrman.dispatchInterrupt(irq, *this);
            }
            catch (...)
            {
                servicingDmaInterrupts = false;
                throw;
            }
            servicingDmaInterrupts = false;
        }

        [[nodiscard]] uint64_t nextIdleWakeCycle(uint64_t deadline)
        {
            uint64_t nextWake = kernel.nextWakeCycle(deadline);
            const bool interruptsEnabled = memory.interruptControl() != 0u;
            if (!servicingDmaInterrupts && interruptsEnabled)
            {
                for (const auto &[irq, completionCycle] : pendingDmaInterrupts)
                    nextWake = std::min(nextWake, completionCycle);
            }
            // Pending guest callbacks cannot be dispatched while servicing callbacks
            // or while INTRMAN disables interrupts; do not trap idle fast-forward at +1 cycle.
            if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty() && interruptsEnabled)
                nextWake = std::min(nextWake, pendingGuestCallbacks.begin()->first);
            if (interruptsEnabled)
                nextWake = memory.nextSpu2EventCycle(totalCycles, nextWake);
            return interruptsEnabled ? timrman.nextEventCycle(nextWake) : nextWake;
        }

        void servicePendingGuestCallbacks()
        {
            // DMA/CD completion handlers are interrupts. Keep them pending
            // while a guest critical section holds CpuSuspendIntr.
            if (servicingGuestCallbacks || pendingGuestCallbacks.empty() || memory.interruptControl() == 0u)
                return;

            std::vector<ScheduledGuestCallback> callbacks;
            for (auto it = pendingGuestCallbacks.begin(); it != pendingGuestCallbacks.end();)
            {
                if (it->first > totalCycles)
                    break;
                callbacks.push_back(it->second);
                it = pendingGuestCallbacks.erase(it);
            }
            if (callbacks.empty())
                return;

            servicingGuestCallbacks = true;
            try
            {
                for (const ScheduledGuestCallback &callback : callbacks)
                {
                    if (callback.function != 0u)
                    {
                        (void)callFunction(callback.function,
                                           callback.argument,
                                           0u,
                                           0u,
                                           0u,
                                           callback.gp,
                                           100000u);
                    }
                }
            }
            catch (...)
            {
                servicingGuestCallbacks = false;
                throw;
            }
            servicingGuestCallbacks = false;
        }

        void runCycles(uint64_t cycles) noexcept
        {
            try
            {
                const uint64_t target = totalCycles + cycles;
                while (totalCycles < target)
                {
                    settleRpcs();
                    startQueuedRpcs();
                    serviceHardwareInterrupts();
                    IopThread *next = kernel.beginNextReady(totalCycles);
                    if (!next)
                    {
                        const uint64_t nextWake = nextIdleWakeCycle(target);
                        totalCycles = std::max(totalCycles + 1u, std::min(target, nextWake));
                        continue;
                    }
                    const uint64_t before = totalCycles;
                    const uint64_t instructionsBefore = totalInstructions;
                    runThreadTimeslice(*next,
                                       static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, target - totalCycles)),
                                       kCriticalSectionGuardInstructions);
                    for (auto &[sequence, pending] : pendingRpcs)
                        if (pending.lease && pending.lease->threadId == next->id)
                            pending.instructionsUsed += totalInstructions - instructionsBefore;
                    kernel.endTimeslice(*next, next->callLease ? kCallReturnSentinel : kThreadReturnSentinel);
                    settleRpcs();
                    if (totalCycles == before)
                        ++totalCycles;
                }
            }
            catch (...)
            {
                // Never strand an EE caller after an IOP execution failure.
                for (auto it = pendingRpcs.begin(); it != pendingRpcs.end();)
                {
                    const uint64_t sequence = it->first;
                    ++it;
                    try { finishRpc(sequence, -1); } catch (...) { pendingRpcs.erase(sequence); }
                }
                log(LogLevel::Error, "[IOP RPC] cooperative execution failed");
            }
        }

        ModuleLoadResult loadImage(std::string path, std::span<const uint8_t> image, const void *arguments, uint32_t argumentSize)
        {
            ModuleLoadResult result{true, -1, -1};
            const IopImageLoadResult loaded = IopModuleLoader::load(image, memory, moduleCursor);
            moduleCursor = loaded.nextModuleCursor;
            if (!loaded)
            {
                if (loaded.error == IopImageLoadError::InvalidElf)
                    log(LogLevel::Error, "[IOP] rejected invalid/non-MIPS IRX ELF");
                else if (loaded.error == IopImageLoadError::ArenaExhausted)
                    log(LogLevel::Error, "[IOP] module arena exhausted");
                return result;
            }
            if (!loaded.relocationsComplete)
                log(LogLevel::Warning, "[IOP] one or more IRX relocations were unsupported");

            Module module;
            module.id = nextModuleId++;
            module.path = std::move(path);
            const size_t slash = module.path.find_last_of("/\\:");
            module.name = slash == std::string::npos ? module.path : module.path.substr(slash + 1u);
            module.base = loaded.base;
            module.size = loaded.size;
            module.entry = loaded.entry;
            module.gp = loaded.gp;

            uint32_t args = 0u;
            if (arguments && argumentSize)
            {
                args = allocate(argumentSize + 1u, 16u);
                if (args)
                {
                    writeRam(args, arguments, argumentSize);
                    write8(args + argumentSize, 0u);
                }
            }
            const uint32_t startResult = callFunction(module.entry, argumentSize, args, 0u, 0u, module.gp);
            if (args)
                freeAllocation(args);
            module.resident = startResult == 0u || startResult == 2u;
            result.moduleId = module.id;
            result.startResult = static_cast<int32_t>(startResult);
            modules[module.id] = std::move(module);

            std::ostringstream out;
            out << "[IOP] loaded IRX id=" << result.moduleId
                << " entry=0x" << std::hex << modules[result.moduleId].entry
                << " base=0x" << modules[result.moduleId].base
                << " start=" << std::dec << result.startResult;
            log(LogLevel::Info, out.str());
            return result;
        }

        ModuleLoadResult loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            if (!IopModuleLoader::readWholeHostFile(host, path, image))
            {
                log(LogLevel::Warning, std::string("[IOP] failed to open IRX '") + std::string(path) + "'");
                return {true, -1, -1};
            }
            return loadImage(std::string(path), image, arguments, argumentSize);
        }

        ModuleLoadResult loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            if (!IopModuleLoader::readElfFromGuest(host, guestAddress, image))
                return {true, -1, -1};
            std::ostringstream tag;
            tag << "buffer@0x" << std::hex << guestAddress;
            return loadImage(tag.str(), image, arguments, argumentSize);
        }

        bool stopModule(int32_t moduleId, int32_t *result)
        {
            auto it = modules.find(moduleId);
            if (it == modules.end())
                return false;
            for (auto pending = pendingRpcs.begin(); pending != pendingRpcs.end();)
            {
                const uint32_t pc = IopMemory::physicalAddress(pending->second.server.function);
                const uint64_t sequence = pending->first;
                ++pending;
                if (pc >= it->second.base && pc - it->second.base < it->second.size)
                    finishRpc(sequence, -1);
            }
            // A removable IRX normally exposes a stop entry through module metadata. We do not guess it; terminate owned execution and release the image cleanly.
            kernel.terminateThreadsInRange(it->second.base, it->second.size);
            rpc.removeServersInRange(it->second.base, it->second.size);
            imports.eraseRange(it->second.base, it->second.size);
            modules.erase(it);
            kernel.cleanupDeadThreads();
            if (result)
                *result = 0;
            return true;
        }

        IopHost &host;
        IopMemory memory;
        IopSysmem sysmem;
        IopKernel kernel;
        IopCdvd cdvd;
        IopVblank vblank;
        IopRpcBridge rpc;
        IopSysclib sysclib;
        IopStdio stdio;
        IopHeaplib heaplib;
        IopIntrman intrman;
        IopTimrman timrman;
        IopIoman ioman;
        IopCpuCore cpuCore;
        IopImportRegistry imports;
        IopLoadcore loadcore;
        std::map<int, Module> modules;
        std::map<uint32_t, CpuState> jumpContexts;
        std::map<int, uint64_t> pendingDmaInterrupts;
        std::multimap<uint64_t, ScheduledGuestCallback> pendingGuestCallbacks;
        uint32_t nextModuleId = 1;
        uint32_t moduleCursor = kModuleLoadBase;
        uint64_t totalCycles = 0;
        uint64_t totalInstructions = 0;
        uint64_t eeCycleCarry = 0;
        CpuState *activeCpu = nullptr;
        std::string lastError;
        bool servicingDmaInterrupts = false;
        bool servicingGuestCallbacks = false;
        uint32_t callDepth = 0u;
        std::vector<uint32_t> synchronousStackSlots;
        uint64_t rpcGeneration = 0u;
        uint64_t nextRpcSequence = 1u;
        std::map<uint64_t, PendingRpc> pendingRpcs;
        std::deque<RpcCompletion> rpcCompletions;
        GuestCallback secrMcCommandHandler;
        GuestCallback secrMcDevIdHandler;
        GuestCallback checkKelfPathCallback;
    };

    IopEmulator::IopEmulator(IopHost &host)
        : m_impl(std::make_unique<Impl>(host))
    {
    }

    IopEmulator::~IopEmulator() = default;

    void IopEmulator::reset()
    {
        m_impl->reset();
    }

    ModuleLoadResult IopEmulator::loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
    {
        return m_impl->loadModule(path, arguments, argumentSize);
    }

    ModuleLoadResult IopEmulator::loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
    {
        return m_impl->loadModuleBuffer(guestAddress, arguments, argumentSize);
    }

    bool IopEmulator::stopModule(int32_t moduleId, int32_t *result)
    {
        return m_impl->stopModule(moduleId, result);
    }

    void IopEmulator::runEeCycles(uint64_t eeCycles) noexcept
    {
        const uint64_t total = m_impl->eeCycleCarry + eeCycles;
        const uint64_t iopCycles = total / 8u;
        m_impl->eeCycleCarry = total % 8u;
        if (iopCycles)
            m_impl->runCycles(iopCycles);
    }

    RpcResult IopEmulator::handleRpc(const RpcRequest &request)
    {
        return m_impl->rpc.handleRpc(request, *m_impl);
    }

    RpcBeginResult IopEmulator::beginRpc(const RpcRequest &request, std::span<const uint8_t> sendSnapshot)
    {
        return m_impl->beginRpc(request, sendSnapshot);
    }

    std::vector<RpcCompletion> IopEmulator::takeRpcCompletions()
    {
        return m_impl->takeRpcCompletions();
    }

    bool IopEmulator::hasPendingRpc() const noexcept
    {
        return !m_impl->pendingRpcs.empty();
    }

    void IopEmulator::cancelRpc(RpcTicket ticket)
    {
        const auto it = m_impl->pendingRpcs.find(ticket.sequence);
        if (it != m_impl->pendingRpcs.end() && it->second.ticket == ticket)
            m_impl->finishRpc(ticket.sequence, -1);
    }

    bool IopEmulator::hasRpcServer(uint32_t sid) const noexcept
    {
        return m_impl->rpc.hasServer(sid);
    }

    void IopEmulator::onSifTransfer(const SifTransfer &transfer)
    {
        m_impl->rpc.onSifTransfer(transfer);
    }

    uint32_t IopEmulator::allocateMemory(uint32_t size, uint32_t alignment)
    {
        return m_impl->memory.allocate(size, alignment);
    }

    bool IopEmulator::freeMemory(uint32_t address)
    {
        return m_impl->memory.freeAllocation(address);
    }

    bool IopEmulator::readMemory(uint32_t address, void *destination, size_t size) const
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.readRam(address, destination, size);
    }

    bool IopEmulator::writeMemory(uint32_t address, const void *source, size_t size)
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.writeRam(address, source, size);
    }

    bool IopEmulator::zeroMemory(uint32_t address, size_t size)
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.zeroRam(address, size);
    }

    bool IopEmulator::isMemoryRange(uint32_t address, size_t size) const
    {
        const bool physicalSegment = address < IopMemory::RamSize;
        const bool cachedSegment = address >= 0x80000000u && address < 0x80200000u;
        const bool uncachedSegment = address >= 0xA0000000u && address < 0xA0200000u;
        if (!physicalSegment && !cachedSegment && !uncachedSegment)
            return false;
        const uint32_t physical = IopMemory::physicalAddress(address);
        return physical <= IopMemory::RamSize && size <= IopMemory::RamSize - physical;
    }

    uint64_t IopEmulator::cycles() const noexcept
    {
        return m_impl->totalCycles;
    }

    uint64_t IopEmulator::instructions() const noexcept
    {
        return m_impl->totalInstructions;
    }

    uint32_t IopEmulator::loadedModuleCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->modules.size());
    }

    uint32_t IopEmulator::threadCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->kernel.threadCount());
    }

    uint32_t IopEmulator::rpcServerCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->rpc.serverCount());
    }

}
