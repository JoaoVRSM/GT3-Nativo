#include "Common.h"
#include "RPC.h"
#include "../../ps2_iop_transport.h"
#include "ps2_ilink_net.h"

#include <map>
#include <memory>
#include <tuple>

namespace ps2_syscalls
{
    namespace
    {
        constexpr uint32_t kIopRpcWaitType = 0x52504349u;
        struct PendingEeRpc
        {
            bool nowait = false;
            R5900Context context{};
            std::shared_ptr<ps2x::iop::RpcCompletion> completion;
            std::function<void(const ps2x::iop::RpcCompletion &, R5900Context &)> dispatch;
            PS2Runtime *runtime = nullptr;
            uint8_t *rdram = nullptr;
            uint32_t clientPtr = 0;
            uint32_t receiveBuffer = 0;
            uint32_t receiveSize = 0;
            uint32_t completionSemaphore = 0;
            uint32_t mode = 0;
            uint32_t sid = 0;
            uint32_t rpcNum = 0;
            int threadId = 0;
        };
        using RpcTicketKey = std::tuple<PS2Runtime *, uint64_t, uint64_t>;
        std::map<RpcTicketKey, PendingEeRpc> g_pending_ee_rpcs;

        bool traceGt3Rpc(const uint8_t *rdram)
        {
            static const bool traceRpc = (std::getenv("GT3_TRACE_RPC") != nullptr);
            static const bool traceRpcMovie = (std::getenv("GT3_TRACE_RPC_MOVIE") != nullptr);
            if (traceRpc)
            {
                return true;
            }
            if (!traceRpcMovie || !rdram)
            {
                return false;
            }
            uint32_t activeScene = 0u;
            uint32_t pendingScene = 0u;
            std::memcpy(&activeScene, rdram + 0x352490u, sizeof(activeScene));
            std::memcpy(&pendingScene, rdram + 0x352494u, sizeof(pendingScene));
            return activeScene == 0x01FFFD5Cu || pendingScene == 0x01FFFD5Cu;
        }

        RpcTicketKey ticketKey(PS2Runtime *runtime, ps2x::iop::RpcTicket ticket)
        {
            return {runtime, ticket.generation, ticket.sequence};
        }

        SifRpcDebugEvent makeRpcDebugEvent(const char *op, R5900Context *ctx, PS2Runtime *runtime)
        {
            SifRpcDebugEvent event{};
            event.op = op;
            event.pc = ctx ? ctx->pc : 0u;
            event.ra = ctx ? getRegU32(ctx, 31) : 0u;
            event.threadId = runtime ? static_cast<uint32_t>(runtime->eeScheduler().currentThreadId()) : 0u;
            return event;
        }

        void pushSifRpcDebugEventLocked(SifRpcDebugEvent event)
        {
            event.seq = ++g_sif_rpc_debug_next_seq;
            g_sif_rpc_debug_history[event.seq % kSifRpcDebugHistoryCount] = event;
        }

        void pushSifRpcDebugEvent(SifRpcDebugEvent event)
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            pushSifRpcDebugEventLocked(event);
        }

        void fillRpcDebugPreview(const uint8_t *rdram, uint32_t addr, uint32_t size, uint8_t *preview, uint32_t &previewSize)
        {
            previewSize = 0u;
            if (!rdram || !addr || !preview || size == 0u)
            {
                return;
            }

            const uint32_t count = std::min<uint32_t>(size, static_cast<uint32_t>(kSifRpcDebugPreviewBytes));
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint8_t *ptr = getConstMemPtr(rdram, addr + i);
                if (!ptr)
                {
                    break;
                }
                preview[i] = *ptr;
                ++previewSize;
            }
        }

        std::string formatRpcTraceBytes(const uint8_t *bytes, uint32_t count)
        {
            std::string out;
            if (!bytes || count == 0u)
            {
                return out;
            }

            char item[4] = {};
            for (uint32_t i = 0; i < count; ++i)
            {
                std::snprintf(item, sizeof(item), "%02X", bytes[i]);
                if (!out.empty())
                {
                    out.push_back(' ');
                }
                out += item;
            }
            return out;
        }

#ifndef PS2X_ENABLE_IOP_RPC_TRACE
#define PS2X_ENABLE_IOP_RPC_TRACE 1
#endif

#if PS2X_ENABLE_IOP_RPC_TRACE
        std::string loadedIopModuleTraceSummary()
        {
            std::lock_guard<std::mutex> lock(g_sif_module_mutex);
            std::string out;
            uint32_t count = 0u;
            for (const auto &entry : g_sif_modules_by_id)
            {
                const SifModuleRecord &module = entry.second;
                if (!module.loaded)
                {
                    continue;
                }

                if (!out.empty())
                {
                    out += "; ";
                }
                out += module.pathKey.empty() ? module.path : module.pathKey;
                ++count;
                if (count >= 6u)
                {
                    break;
                }
            }
            return out;
        }

        void logUnhandledRpcTrace(const SifRpcDebugEvent &event)
        {
            static std::unordered_set<uint64_t> loggedSignatures;
            if (std::strcmp(event.op ? event.op : "", "CallRpc") != 0)
            {
                return;
            }

            uint64_t signature = 1469598103934665603ull;
            auto mixSignature = [&](uint32_t value)
            {
                signature ^= static_cast<uint64_t>(value);
                signature *= 1099511628211ull;
            };
            mixSignature(event.sid);
            mixSignature(event.rpcNum);
            mixSignature(event.sendSize);
            mixSignature(event.recvSize);
            if (!loggedSignatures.insert(signature).second || loggedSignatures.size() > 128u)
            {
                return;
            }

            const std::string modules = loadedIopModuleTraceSummary();
            std::cerr << "[IOP/RPC trace:unhandled]"
                      << " sid=0x" << std::hex << event.sid
                      << " rpc=0x" << event.rpcNum
                      << " pc=0x" << event.pc
                      << " ra=0x" << event.ra
                      << " send=0x" << event.sendBuf << "/" << std::dec << event.sendSize
                      << " recv=0x" << std::hex << event.recvBuf << "/" << std::dec << event.recvSize
                      << " sendBytes=[" << formatRpcTraceBytes(event.sendPreview, event.sendPreviewSize) << "]"
                      << " loadedModules=[" << modules << "]"
                      << std::dec << std::endl;
        }
#endif

        bool signalRpcCompletionSema(PS2Runtime *runtime, uint32_t semaId)
        {
            if (!runtime || semaId == 0u || semaId > 0xFFFFu)
            {
                return false;
            }
            return runtime->eeScheduler().signalSemaphore(static_cast<int>(semaId), true) >= 0;
        }

    } // namespace

    void drainPendingIopRpc(PS2Runtime *runtime)
    {
        if (!runtime || g_pending_ee_rpcs.empty())
        {
            return;
        }
        auto completed = runtime->takeIopRpcCompletions();
        for (auto &result : completed)
        {
            const auto found = g_pending_ee_rpcs.find(ticketKey(runtime, result.ticket));
            if (found == g_pending_ee_rpcs.end())
            {
                continue;
            }
            PendingEeRpc pending = std::move(found->second);
            g_pending_ee_rpcs.erase(found);
            if (pending.runtime != runtime)
            {
                continue;
            }
            if (traceGt3Rpc(pending.rdram))
            {
                const uint32_t previewN = static_cast<uint32_t>(std::min<size_t>(result.reply.size(), 16u));
                std::cerr << "[GT3-RPC] complete sid=0x" << std::hex << pending.sid
                          << " function=0x" << pending.rpcNum << std::dec
                          << " thread=" << pending.threadId
                          << " ticket=" << result.ticket.sequence
                          << " error=" << result.error
                          << " reply=" << result.reply.size()
                          << (previewN ? " data=[" + formatRpcTraceBytes(result.reply.data(), previewN) + "]" : "")
                          << '\n';
            }
            if (result.error == 0 && pending.receiveBuffer != 0u && pending.receiveSize != 0u)
            {
                const uint32_t physical = pending.receiveBuffer & 0x1FFFFFFFu;
                if (physical >= PS2_RAM_SIZE || pending.receiveSize > PS2_RAM_SIZE - physical ||
                    result.reply.size() > pending.receiveSize)
                {
                    result.error = -1;
                }
                else if (!result.reply.empty())
                {
                    std::memcpy(pending.rdram + physical, result.reply.data(), result.reply.size());
                    ps2TraceGuestRangeWrite(pending.rdram, pending.receiveBuffer,
                                            static_cast<uint32_t>(result.reply.size()),
                                            "RPC completion", nullptr);
                }
                // The IOP result pointer is an IOP address.  The EE result
                // was snapshotted above, so never reinterpret that pointer
                // as an EE RAM address in the legacy completion path.
                if (result.error == 0)
                {
                    result.result.handled = true;
                    result.result.resultAddress = pending.receiveBuffer;
                }
            }
            if (result.error == 0 &&
                (result.result.signalCompletion ||
                 (result.result.signalNowaitCompletion && (pending.mode & kSifRpcModeNowait) != 0u)))
            {
                (void)signalRpcCompletionSema(runtime, pending.completionSemaphore);
            }
            *pending.completion = std::move(result);
            auto finish = [pending](R5900Context &context)
            {
                if (pending.completion->error != 0)
                {
                    std::lock_guard<std::mutex> lock(g_rpc_mutex);
                    auto client = g_rpc_clients.find(pending.clientPtr);
                    if (client != g_rpc_clients.end())
                    {
                        client->second.busy = false;
                    }
                    setReturnS32(&context, pending.completion->error);
                    return;
                }
                pending.dispatch(*pending.completion, context);
            };
            if (pending.nowait)
            {
                GuestInvocation invocation{};
                invocation.kind = GuestInvocationKind::RpcCallback;
                invocation.detached = true;
                invocation.context = pending.context;
                invocation.context.pc = 0u;
                invocation.onComplete = [finish](const R5900Context &, R5900Context &parent)
                {
                    finish(parent);
                };
                runtime->eeScheduler().queueInvocation(std::move(invocation));
            }
            else
            {
                runtime->eeScheduler().completeExternalWait(kIopRpcWaitType,
                                                            pending.completion->ticket.sequence,
                                                            pending.completion->error);
            }
        }
    }

    size_t completePendingMovieRpcs(PS2Runtime *runtime)
    {
        if (!runtime)
        {
            return 0u;
        }

        size_t completedCount = 0u;
        for (auto it = g_pending_ee_rpcs.begin(); it != g_pending_ee_rpcs.end();)
        {
            PendingEeRpc &candidate = it->second;
            if (candidate.runtime != runtime || candidate.nowait ||
                candidate.sid != 0x4d504731u ||
                (candidate.rpcNum != 1u && candidate.rpcNum != 2u))
            {
                ++it;
                continue;
            }

            const ps2x::iop::RpcTicket ticket{
                std::get<1>(it->first),
                std::get<2>(it->first),
            };
            PendingEeRpc pending = std::move(candidate);
            it = g_pending_ee_rpcs.erase(it);

            // The movie has already been converted into an explicit sequence
            // end. Its pending setup/read can otherwise sleep forever waiting
            // for work which the skipped decoder will never consume.
            PS2IopTransport::cancelRpc(runtime, ticket);
            pending.completion->ticket = ticket;
            pending.completion->error = 0;
            pending.completion->result.handled = true;
            pending.completion->result.resultAddress = pending.receiveBuffer;
            pending.completion->result.serverDispatchPolicy = ps2x::iop::ServerDispatchPolicy::Suppress;
            pending.completion->result.signalCompletion = true;
            runtime->eeScheduler().completeExternalWait(kIopRpcWaitType,
                                                        ticket.sequence,
                                                        0);
            ++completedCount;
            std::cerr << "[GT3-RPC] completed skipped movie RPC sid=0x4d504731"
                      << " function=0x" << std::hex << pending.rpcNum << std::dec
                      << " thread=" << pending.threadId
                      << " ticket=" << ticket.sequence << '\n';
        }
        return completedCount;
    }

    void discardPendingIopRpc(PS2Runtime *runtime)
    {
        for (auto it = g_pending_ee_rpcs.begin(); it != g_pending_ee_rpcs.end();)
        {
            if (std::get<0>(it->first) == runtime)
            {
                it = g_pending_ee_rpcs.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void logPendingIopRpc(PS2Runtime *runtime)
    {
        if (!runtime)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(g_rpc_mutex);
        size_t count = 0u;
        for (const auto &[key, pending] : g_pending_ee_rpcs)
        {
            if (std::get<0>(key) != runtime)
            {
                continue;
            }
            ++count;
            std::cerr << "[GT3-RPC-PENDING] generation=" << std::get<1>(key)
                      << " ticket=" << std::get<2>(key)
                      << " sid=0x" << std::hex << pending.sid
                      << " function=0x" << pending.rpcNum
                      << " client=0x" << pending.clientPtr
                      << " recv=0x" << pending.receiveBuffer << '/' << std::dec << pending.receiveSize
                      << " thread=" << pending.threadId
                      << " mode=0x" << std::hex << pending.mode << std::dec
                      << " nowait=" << pending.nowait << '\n';
        }
        std::cerr << "[GT3-RPC-PENDING] count=" << count << '\n';
    }

    void SifStopModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t moduleId = static_cast<int32_t>(getRegU32(ctx, 4)); // $a0
        const uint32_t resultAddr = getRegU32(ctx, 7);                    // $a3 (int* result, optional)

        int32_t moduleResult = -1;
        const bool stoppedByEmulator = runtime->stopIopModule(moduleId, &moduleResult);
        uint32_t refsLeft = 0;
        const bool knownModule = trackSifModuleStop(moduleId, &refsLeft);
        const int32_t ret = (stoppedByEmulator || knownModule) ? 0 : -1;

        if (resultAddr != 0)
        {
            int32_t *hostResult = reinterpret_cast<int32_t *>(getMemPtr(rdram, resultAddr));
            if (hostResult)
            {
                *hostResult = stoppedByEmulator ? moduleResult : (knownModule ? 0 : -1);
            }
        }

        if (stoppedByEmulator || knownModule)
        {
            std::string modulePath;
            {
                std::lock_guard<std::mutex> lock(g_sif_module_mutex);
                auto it = g_sif_modules_by_id.find(moduleId);
                if (it != g_sif_modules_by_id.end())
                {
                    modulePath = it->second.path;
                }
            }
            logSifModuleAction(stoppedByEmulator ? "stop-emulated" : "stop", moduleId, modulePath, refsLeft);
        }

        setReturnS32(ctx, ret);
    }

    void SifLoadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t pathAddr = getRegU32(ctx, 4);     // $a0
        const uint32_t argumentSize = getRegU32(ctx, 5); // $a1
        const uint32_t argumentAddr = getRegU32(ctx, 6); // $a2
        const std::string modulePath = readGuestCStringBounded(rdram, pathAddr, kMaxSifModulePathBytes);
        if (modulePath.empty())
        {
            setReturnS32(ctx, -1);
            return;
        }

        std::vector<uint8_t> arguments;
        constexpr uint32_t kMaxIopModuleArguments = 64u * 1024u;
        if (!copyGuestBytesBounded(rdram, argumentAddr, argumentSize, kMaxIopModuleArguments, arguments))
        {
            setReturnS32(ctx, -1);
            return;
        }

        if (!runtime)
        {
            setReturnS32(ctx, -1);
            return;
        }

        const auto loaded = runtime->loadIopModule(modulePath, arguments.empty() ? nullptr : arguments.data(), static_cast<uint32_t>(arguments.size()));
        if (!loaded.handled || loaded.moduleId <= 0)
        {
            setReturnS32(ctx, -1);
            return;
        }

        trackSifModuleLoadExternal(modulePath, loaded.moduleId);
        logSifModuleAction("load-emulated", loaded.moduleId, modulePath, 1u);
        setReturnS32(ctx, loaded.moduleId);
    }

    void SifInitRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::lock_guard<std::mutex> lock(g_rpc_mutex);
        if (!g_rpc_initialized)
        {
            g_rpc_servers.clear();
            g_rpc_clients.clear();
            g_rpc_next_id = 1;
            g_rpc_packet_index = 0;
            g_rpc_server_index = 0;
            g_rpc_active_queue = 0;
            g_sif_rpc_debug_next_seq = 0;
            for (size_t i = 0; i < kSifRpcDebugHistoryCount; ++i)
            {
                g_sif_rpc_debug_history[i] = SifRpcDebugEvent{};
            }
            g_rpc_initialized = true;
            RUNTIME_LOG("[SifInitRpc] Initialized");
        }

        SifRpcDebugEvent event = makeRpcDebugEvent("InitRpc", ctx, runtime);
        event.result = 0;
        pushSifRpcDebugEventLocked(event);
        setReturnS32(ctx, 0);
    }

    void SifBindRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t clientPtr = getRegU32(ctx, 4);
        uint32_t rpcId = getRegU32(ctx, 5);
        uint32_t mode = getRegU32(ctx, 6);

        t_SifRpcClientData *client = reinterpret_cast<t_SifRpcClientData *>(getMemPtr(rdram, clientPtr));

        if (!client)
        {
            SifRpcDebugEvent event = makeRpcDebugEvent("BindRpc", ctx, runtime);
            event.clientPtr = clientPtr;
            event.sid = rpcId;
            event.mode = mode;
            event.flags = kSifRpcDebugFlagMissingClient;
            event.result = -1;
            pushSifRpcDebugEvent(event);
            setReturnS32(ctx, -1);
            return;
        }

        client->command = 0;
        client->buf = 0;
        client->cbuf = 0;
        client->end_function = 0;
        client->end_param = 0;
        client->server = 0;
        client->hdr.pkt_addr = 0;
        client->hdr.sema_id = -1;
        client->hdr.mode = mode;

        uint32_t serverPtr = 0;
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            client->hdr.rpc_id = g_rpc_next_id++;
            auto it = g_rpc_servers.find(rpcId);
            if (it != g_rpc_servers.end())
            {
                serverPtr = it->second.sd_ptr;
            }
            g_rpc_clients[clientPtr] = {};
            g_rpc_clients[clientPtr].sid = rpcId;
        }

        const bool isIlinkNetSid =
            (rpcId == ps2_ilink_net::kSidPfim || rpcId == ps2_ilink_net::kSidPfis) &&
            ps2_ilink_net::isEnabled();
        if (!serverPtr && (isIlinkNetSid || PS2IopTransport::canBindRpc(runtime, rpcId)))
        {
            // EE-side servers and HLE routes need a descriptor in guest RAM.
            // With an emulated IOP, only publish it after the IRX has actually
            // registered the SID; cd->server == nullptr is the SDK's retry
            // signal while the IOP server thread is still starting.
            serverPtr = rpcAllocServerAddr(rdram);
            if (serverPtr)
            {
                t_SifRpcServerData *dummy = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, serverPtr));
                if (dummy)
                {
                    std::memset(dummy, 0, sizeof(*dummy));
                    dummy->sid = static_cast<int>(rpcId);
                }
                std::lock_guard<std::mutex> lock(g_rpc_mutex);
                g_rpc_servers[rpcId] = {rpcId, serverPtr};
            }
        }

        static const bool testSeconds = (std::getenv("GT3_TEST_SECONDS") != nullptr);
        if (testSeconds)
        {
            static uint32_t lastDiagnosticSid = 0xffffffffu;
            static uint32_t lastDiagnosticServer = 0xffffffffu;
            if (lastDiagnosticSid != rpcId || lastDiagnosticServer != serverPtr)
            {
                std::cerr << "[GT3-bind] sid=0x" << std::hex << rpcId
                          << " server=0x" << serverPtr << std::dec << std::endl;
                lastDiagnosticSid = rpcId;
                lastDiagnosticServer = serverPtr;
            }
        }

        if (serverPtr)
        {
            t_SifRpcServerData *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, serverPtr));
            client->server = serverPtr;
            client->buf = sd ? sd->buf : 0;
            client->cbuf = sd ? sd->cbuf : 0;
        }
        else
        {
            client->server = 0;
            client->buf = 0;
            client->cbuf = 0;
        }

        SifRpcDebugEvent event = makeRpcDebugEvent("BindRpc", ctx, runtime);
        event.clientPtr = clientPtr;
        event.serverPtr = serverPtr;
        event.sid = rpcId;
        event.mode = mode;
        event.result = 0;
        pushSifRpcDebugEvent(event);
        setReturnS32(ctx, 0);
    }

    void SifCallRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        std::unique_lock<std::recursive_mutex> rpcCallLock(g_sif_call_rpc_mutex);
        const uint32_t clientPtr = getRegU32(ctx, 4);
        const uint32_t rpcNum = getRegU32(ctx, 5);
        const uint32_t mode = getRegU32(ctx, 6);
        const uint32_t sendBuf = getRegU32(ctx, 7);
        const uint32_t stackPointer = getRegU32(ctx, 29);

        const uint32_t sendSizeRegisters = getRegU32(ctx, 8);
        const uint32_t receiveBufferRegisters = getRegU32(ctx, 9);
        const uint32_t receiveSizeRegisters = getRegU32(ctx, 10);
        const uint32_t endFunctionRegisters = getRegU32(ctx, 11);
        uint32_t endParameterRegisters = 0u;
        (void)readStackU32(rdram, stackPointer, 0x0u, endParameterRegisters);

        uint32_t sendSizeStack = 0u;
        uint32_t receiveBufferStack = 0u;
        uint32_t receiveSizeStack = 0u;
        uint32_t endFunctionStack = 0u;
        uint32_t endParameterStack = 0u;
        (void)readStackU32(rdram, stackPointer, 0x10u, sendSizeStack);
        (void)readStackU32(rdram, stackPointer, 0x14u, receiveBufferStack);
        (void)readStackU32(rdram, stackPointer, 0x18u, receiveSizeStack);
        (void)readStackU32(rdram, stackPointer, 0x1Cu, endFunctionStack);
        (void)readStackU32(rdram, stackPointer, 0x20u, endParameterStack);

        const auto looksLikeGuestPointer = [](uint32_t value)
        {
            if (value == 0u)
            {
                return true;
            }
            const uint32_t normalized = value & 0x1FFFFFFFu;
            return normalized >= 0x10000u && normalized < PS2_RAM_SIZE;
        };
        const auto looksLikeSize = [](uint32_t value)
        {
            return value <= 0x02000000u;
        };
        const auto plausiblePack = [&](uint32_t sendSize,
                                       uint32_t receiveBuffer,
                                       uint32_t receiveSize,
                                       uint32_t endFunction)
        {
            return looksLikeSize(sendSize) &&
                   looksLikeGuestPointer(receiveBuffer) &&
                   looksLikeSize(receiveSize) &&
                   (endFunction == 0u || looksLikeGuestPointer(endFunction));
        };

        const bool registerPackPlausible =
            plausiblePack(sendSizeRegisters,
                          receiveBufferRegisters,
                          receiveSizeRegisters,
                          endFunctionRegisters);
        const bool stackPackPlausible =
            plausiblePack(sendSizeStack,
                          receiveBufferStack,
                          receiveSizeStack,
                          endFunctionStack);

        uint32_t sidHint = 0u;
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            const auto clientIt = g_rpc_clients.find(clientPtr);
            if (clientIt != g_rpc_clients.end())
            {
                sidHint = clientIt->second.sid;
            }
        }

        ps2x::iop::RpcAbi selectedAbi = ps2x::iop::RpcAbi::RuntimeDefault;
        {
            ps2x::iop::RpcAbiRequest request{};
            request.boundSid = sidHint;
            request.function = rpcNum;
            request.registers = {
                sendSizeRegisters,
                receiveBufferRegisters,
                receiveSizeRegisters,
                endFunctionRegisters,
                endParameterRegisters,
                registerPackPlausible,
            };
            request.stack = {
                sendSizeStack,
                receiveBufferStack,
                receiveSizeStack,
                endFunctionStack,
                endParameterStack,
                stackPackPlausible,
            };
            selectedAbi = PS2IopTransport::selectRpcAbi(runtime, request);
        }

        bool useRegisterConvention = selectedAbi != ps2x::iop::RpcAbi::Stack;
        if (selectedAbi == ps2x::iop::RpcAbi::RuntimeDefault && !registerPackPlausible && stackPackPlausible)
        {
            const bool registersHaveCallback = endFunctionRegisters != 0u && looksLikeGuestPointer(endFunctionRegisters);
            const bool stackHasCallback = endFunctionStack != 0u && looksLikeGuestPointer(endFunctionStack);
            if (!(registersHaveCallback && !stackHasCallback))
            {
                useRegisterConvention = false;
            }
        }
        else if (selectedAbi == ps2x::iop::RpcAbi::Registers)
        {
            useRegisterConvention = true;
        }

        const uint32_t sendSize = useRegisterConvention ? sendSizeRegisters : sendSizeStack;
        const uint32_t receiveBuffer = useRegisterConvention ? receiveBufferRegisters : receiveBufferStack;
        const uint32_t receiveSize = useRegisterConvention ? receiveSizeRegisters : receiveSizeStack;
        const uint32_t endFunction = useRegisterConvention ? endFunctionRegisters : endFunctionStack;
        const uint32_t endParameter = useRegisterConvention ? endParameterRegisters : endParameterStack;

        auto *client = reinterpret_cast<t_SifRpcClientData *>(getMemPtr(rdram, clientPtr));
        if (!client)
        {
            SifRpcDebugEvent event = makeRpcDebugEvent("CallRpc", ctx, runtime);
            event.clientPtr = clientPtr;
            event.sid = sidHint;
            event.rpcNum = rpcNum;
            event.mode = mode;
            event.sendBuf = sendBuf;
            event.sendSize = sendSize;
            event.recvBuf = receiveBuffer;
            event.recvSize = receiveSize;
            event.endFunc = endFunction;
            event.endParam = endParameter;
            event.flags = kSifRpcDebugFlagMissingClient | ((mode & kSifRpcModeNowait) ? kSifRpcDebugFlagNowait : 0u);
            event.result = -1;
            pushSifRpcDebugEvent(event);
            setReturnS32(ctx, -1);
            return;
        }

        const bool traceRpc = traceGt3Rpc(rdram);
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            const auto state = g_rpc_clients.find(clientPtr);
            if (state != g_rpc_clients.end() && state->second.busy)
            {
                if (traceRpc)
                    std::cerr << "[GT3-RPC] client BUSY! clientPtr=0x" << std::hex << clientPtr
                              << " sid=0x" << state->second.sid << " last_rpc=0x" << state->second.last_rpc
                              << " requested_rpc=0x" << rpcNum << std::dec << std::endl;
                setReturnS32(ctx, -1);
                return;
            }
        }

        client->command = rpcNum;
        client->end_function = endFunction;
        client->end_param = endParameter;
        client->hdr.mode = mode;

        uint32_t sid = 0u;
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            auto &state = g_rpc_clients[clientPtr];
            state.busy = true;
            state.last_rpc = rpcNum;
            sid = state.sid;
            if (sid != 0u)
            {
                const auto serverIt = g_rpc_servers.find(sid);
                if (serverIt != g_rpc_servers.end() &&
                    serverIt->second.sd_ptr != 0u)
                {
                    client->server = serverIt->second.sd_ptr;
                }
            }
        }

        const uint32_t serverPtr = client->server;
        auto *server = serverPtr
                           ? reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, serverPtr))
                           : nullptr;
        if (server)
        {
            server->client = clientPtr;
            server->pkt_addr = client->hdr.pkt_addr;
            server->rpc_number = rpcNum;
            server->size = static_cast<int>(sendSize);
            server->recvbuf = receiveBuffer;
            server->rsize = static_cast<int>(receiveSize);
            server->rmode = ((mode & kSifRpcModeNowait) && endFunction == 0u) ? 0 : 1;
            server->rid = 0;

            if (server->buf != 0u && sendBuf != 0u && sendSize != 0u)
            {
                rpcCopyToRdram(rdram, server->buf, sendBuf, sendSize);
            }
        }

        ps2x::iop::RpcResult iopResult{};
        ps2x::iop::RpcTicket pendingTicket{};
        bool pendingIop = false;
        uint32_t completionSemaphore = static_cast<uint32_t>(client->hdr.sema_id);
        if (completionSemaphore == 0xFFFFFFFFu || completionSemaphore == 0u)
        {
            completionSemaphore = endParameter;
        }

        {
            ps2x::iop::RpcRequest request{};
            request.clientAddress = clientPtr;
            request.serverAddress = serverPtr;
            request.serverFunction = server ? server->func : 0u;
            request.serverBuffer = server ? server->buf : 0u;
            request.sid = sid;
            request.function = rpcNum;
            request.mode = mode;
            request.send = {sendBuf, sendSize};
            request.receive = {receiveBuffer, receiveSize};
            request.endFunction = endFunction;
            request.endParameter = endParameter;

            uint8_t sendPreview[16]{};
            uint32_t sendPreviewN = 0u;
            const bool traceRpcForCall = traceGt3Rpc(rdram);
            if (traceRpcForCall)
            {
                fillRpcDebugPreview(rdram, sendBuf, sendSize, sendPreview, sendPreviewN);
                uint32_t curScene = 0u;
                if (rdram)
                {
                    std::memcpy(&curScene, rdram + 0x352490u, sizeof(curScene));
                }
                std::cerr << "[GT3-RPC] begin sid=0x" << std::hex << sid
                          << " function=0x" << rpcNum << " scene=0x" << curScene << " ee_pc=0x" << ctx->pc
                          << " ee_ra=0x" << getRegU32(ctx, 31)
                          << " ee_thread=" << std::dec << runtime->eeScheduler().currentThreadId()
                          << " mode=0x" << std::hex << mode << " send=0x" << sendBuf
                          << " recv=0x" << receiveBuffer << std::dec
                          << " send_size=" << sendSize << " recv_size=" << receiveSize
                          << (sendPreviewN ? " data=[" + formatRpcTraceBytes(sendPreview, sendPreviewN) + "]" : "")
                          << std::endl;
            }
            static const bool traceRpcThreads = (std::getenv("GT3_TRACE_RPC_THREADS") != nullptr);
            if (traceRpcThreads && sid == 0x4d504731u && rpcNum == 2u)
            {
                static unsigned sampleCount = 0;
                if (++sampleCount == 12u)
                {
                    const auto ee = runtime->eeScheduler().snapshot();
                    std::cerr << "[GT3-RPC-EE] cycle=" << ee.eeCycle
                              << " running=" << ee.runningThreadId << " threads=" << ee.threads.size() << '\n';
                    for (const auto &thread : ee.threads)
                    {
                        std::cerr << "[GT3-RPC-EE] id=" << thread.id
                                  << " status=" << static_cast<int>(thread.status)
                                  << " wait=" << static_cast<int>(thread.waitReason)
                                  << " pc=0x" << std::hex << thread.pc
                                  << " entry=0x" << thread.entry << std::dec
                                  << " priority=" << thread.currentPriority << '\n';
                    }
                }
            }
            uint32_t movieStopFlag = 0u;
            uint32_t activeScene = 0u;
            static const bool skipOpeningMovie = (std::getenv("GT3_SKIP_OPENING_MOVIE") != nullptr);
            if (skipOpeningMovie)
            {
                std::memcpy(&movieStopFlag, rdram + 0x354ABCu, sizeof(movieStopFlag));
                std::memcpy(&activeScene, rdram + 0x352490u, sizeof(activeScene));
            }
            const bool isMpg = (sid == 0x4d504731u || sid == 0x4d504732u);
            const bool isSkippableMovieFunction =
                rpcNum == 1u || rpcNum == 2u || rpcNum == 4u;
            // The title and Arcade menu can start a fresh background MPG1 stream
            // after the opening stream has already published EOF.  That clears the
            // stop flag and used to leave the main EE thread asleep forever on a
            // second synchronous function-1 RPC.  In the explicit movie-skip mode,
            // keep those two title canvases movie-free as well; do not suppress
            // gameplay RPCs or the separate MP32 audio stream.
            const bool skipTitleBackgroundMovie =
                skipOpeningMovie &&
                sid == 0x4d504731u && isSkippableMovieFunction &&
                (activeScene == 0x1fff31cu || activeScene == 0x49d540u ||
                 activeScene == 0x1fc63acu);
            // When the MPG1 stream of those canvases is suppressed, PDISTR never
            // opens a real stream, so the MGP2 progress call (function 3, issued
            // by sub_25E0E0 from the 0x114178 movie object) can never complete
            // on the IOP side and leaves the main EE thread waiting forever.
            const bool skipTitleMovieProgress =
                skipOpeningMovie &&
                sid == 0x4d504732u && rpcNum == 3u &&
                (activeScene == 0x1fff31cu || activeScene == 0x49d540u ||
                 activeScene == 0x1fc63acu);
            const bool completeSkippedOpeningRead =
                (movieStopFlag != 0u && isMpg && isSkippableMovieFunction) ||
                skipTitleBackgroundMovie || skipTitleMovieProgress;
            const bool isIlinkNetCall =
                (sid == ps2_ilink_net::kSidPfim || sid == ps2_ilink_net::kSidPfis) &&
                ps2_ilink_net::isEnabled();

            if (isIlinkNetCall)
            {
                const uint8_t *sendPtr = (sendBuf != 0u && sendSize != 0u) ? getConstMemPtr(rdram, sendBuf) : nullptr;
                uint8_t *recvPtr = (receiveBuffer != 0u && receiveSize != 0u) ? getMemPtr(rdram, receiveBuffer) : nullptr;
                auto &bridge = ps2_ilink_net::globalBridge();
                if (sid == ps2_ilink_net::kSidPfim)
                {
                    (void)bridge.handlePfimCall(rpcNum, sendPtr, sendSize, recvPtr, receiveSize);
                }
                else
                {
                    (void)bridge.handlePfisCall(rpcNum, sendPtr, sendSize, recvPtr, receiveSize);
                }
                iopResult.handled = true;
                iopResult.resultAddress = receiveBuffer;
                iopResult.serverDispatchPolicy = ps2x::iop::ServerDispatchPolicy::Suppress;
                iopResult.signalCompletion = true;
            }
            else if (completeSkippedOpeningRead)
            {
                iopResult.handled = true;
                iopResult.serverDispatchPolicy = ps2x::iop::ServerDispatchPolicy::Suppress;
                iopResult.signalCompletion = true;
                uint8_t *recvPtr = (receiveBuffer && receiveSize) ? (rdram + (receiveBuffer & PS2_RAM_MASK)) : nullptr;
                if (recvPtr && receiveSize)
                {
                    std::memset(recvPtr, 0, receiveSize);
                }
                static uint32_t skippedOpeningReads = 0u;
                if (skippedOpeningReads < 16u)
                {
                    std::cerr << "[GT3-RPC] immediate skipped opening call sid=0x"
                              << std::hex << sid << " function=0x" << rpcNum << std::dec
                              << " n=" << ++skippedOpeningReads << '\n';
                }
            }
            else if (runtime->eeScheduler().isExecutingGuest())
            {
                std::span<const uint8_t> snapshot;
                const uint32_t physical = sendBuf & 0x1FFFFFFFu;
                if (sendSize != 0u)
                {
                    if (sendBuf == 0u || physical >= PS2_RAM_SIZE || sendSize > PS2_RAM_SIZE - physical)
                    {
                        std::lock_guard<std::mutex> lock(g_rpc_mutex);
                        g_rpc_clients[clientPtr].busy = false;
                        setReturnS32(ctx, -1);
                        return;
                    }
                    snapshot = {rdram + physical, sendSize};
                }
                const auto begun = PS2IopTransport::beginRpc(runtime, rdram, ctx, request, snapshot);
                if (begun.kind == ps2x::iop::RpcBeginResult::Kind::Pending)
                {
                    pendingIop = true;
                    pendingTicket = begun.ticket;
                }
                else if (begun.kind == ps2x::iop::RpcBeginResult::Kind::Immediate)
                {
                    iopResult = begun.immediate;
                }
                else
                {
                    std::lock_guard<std::mutex> lock(g_rpc_mutex);
                    g_rpc_clients[clientPtr].busy = false;
                    setReturnS32(ctx, begun.error != 0 ? begun.error : -1);
                    return;
                }
            }
            else
            {
                iopResult = PS2IopTransport::handleRpc(runtime, rdram, ctx, request);
            }
            if (traceRpcForCall)
                std::cerr << "[GT3-RPC] " << (pendingIop ? "queued" : "end")
                          << " sid=0x" << std::hex << sid
                          << " function=0x" << rpcNum << std::dec
                          << (pendingIop ? " ticket=" + std::to_string(pendingTicket.sequence)
                                         : " handled=" + std::to_string(iopResult.handled) +
                                               " completed=" + std::to_string(iopResult.signalCompletion))
                          << std::endl;

            // A service may request both forms of completion. They describe
            // the same RPC result, so the client's semaphore gets one credit.
            if (!pendingIop && (iopResult.signalCompletion ||
                (iopResult.signalNowaitCompletion && (mode & kSifRpcModeNowait) != 0u)))
            {
                (void)signalRpcCompletionSema(runtime, completionSemaphore);
            }
        }

        auto dispatchResult = [=](const ps2x::iop::RpcResult &iopResult, R5900Context &rpcContext)
        {
        uint32_t guestFunction = iopResult.guestFunction;
        uint32_t guestA0 = iopResult.guestArguments[0];
        uint32_t guestA1 = iopResult.guestArguments[1];
        uint32_t guestA2 = iopResult.guestArguments[2];
        uint32_t guestA3 = iopResult.guestArguments[3];
        uint32_t guestDefaultResult = iopResult.guestDefaultResultAddress;
        if (guestFunction == 0u && server && server->func != 0u &&
            iopResult.serverDispatchPolicy != ps2x::iop::ServerDispatchPolicy::Suppress)
        {
            guestFunction = server->func;
            guestA0 = rpcNum;
            guestA1 = server->buf;
            guestA2 = sendSize;
            guestDefaultResult = server->buf != 0u ? server->buf : receiveBuffer;
        }
        const bool serverDispatched = guestFunction != 0u && runtime->hasFunction(guestFunction);

        auto finishCall = [=](const R5900Context *guestResult, R5900Context &parent)
        {
            bool handled = iopResult.handled;
            uint32_t resultPointer = iopResult.resultAddress;
            bool copiedFallback = false;
            bool zeroedFallback = false;
            if (guestResult)
            {
                handled = true;
                resultPointer = getRegU32(guestResult, 2);
                if (resultPointer == 0u)
                {
                    resultPointer = guestDefaultResult;
                }
            }

            if (receiveBuffer != 0u && receiveSize != 0u)
            {
                if (handled && resultPointer != 0u && resultPointer != receiveBuffer)
                {
                    rpcCopyToRdram(rdram, receiveBuffer, resultPointer, receiveSize);
                }
                else if (!handled && sendBuf != 0u && sendSize != 0u && sendBuf != receiveBuffer)
                {
                    rpcCopyToRdram(rdram, receiveBuffer, sendBuf, std::min(sendSize, receiveSize));
                    copiedFallback = true;
                }
                else if (!handled || resultPointer == 0u)
                {
                    rpcZeroRdram(rdram, receiveBuffer, receiveSize);
                    zeroedFallback = true;
                }
            }

            auto completeClient = [=](R5900Context &base, bool callbackCompleted)
            {
                {
                    std::lock_guard<std::mutex> lock(g_rpc_mutex);
                    g_rpc_clients[clientPtr].busy = false;
                }
                SifRpcDebugEvent event = makeRpcDebugEvent("CallRpc", &base, runtime);
                event.clientPtr = clientPtr;
                event.serverPtr = serverPtr;
                event.sid = sid;
                event.rpcNum = rpcNum;
                event.mode = mode;
                event.sendBuf = sendBuf;
                event.sendSize = sendSize;
                event.recvBuf = receiveBuffer;
                event.recvSize = receiveSize;
                event.resultPtr = resultPointer;
                event.endFunc = endFunction;
                event.endParam = endParameter;
                event.semaId = completionSemaphore;
                event.flags =
                    ((mode & kSifRpcModeNowait) ? kSifRpcDebugFlagNowait : 0u) |
                    (iopResult.handled ? kSifRpcDebugFlagHandledByHle : 0u) |
                    (callbackCompleted ? kSifRpcDebugFlagCallback : 0u) |
                    (serverDispatched ? kSifRpcDebugFlagServerDispatch : 0u) |
                    (!handled ? kSifRpcDebugFlagUnhandled : 0u) |
                    (copiedFallback ? kSifRpcDebugFlagFallbackCopy : 0u) |
                    (zeroedFallback ? kSifRpcDebugFlagFallbackZero : 0u);
                fillRpcDebugPreview(rdram, sendBuf, sendSize, event.sendPreview, event.sendPreviewSize);
                fillRpcDebugPreview(rdram, receiveBuffer, receiveSize, event.recvPreview, event.recvPreviewSize);
                event.result = 0;
#if PS2X_ENABLE_IOP_RPC_TRACE
                if ((event.flags & kSifRpcDebugFlagUnhandled) != 0u)
                {
                    logUnhandledRpcTrace(event);
                }
#endif
                pushSifRpcDebugEvent(event);
            };

            setReturnS32(&parent, 0);
            {
                std::lock_guard<std::mutex> lock(g_rpc_mutex);
                g_rpc_clients[clientPtr].busy = false;
            }
            if (endFunction == 0u || iopResult.callbackPolicy == ps2x::iop::CallbackPolicy::Suppress)
            {
                completeClient(parent, endFunction != 0u);
                return;
            }

            uint32_t callbackFunction = endFunction;
            if (!runtime->hasFunction(callbackFunction) && callbackFunction >= 0x10000u &&
                runtime->hasFunction(callbackFunction - 0x10000u))
            {
                callbackFunction -= 0x10000u;
            }
            if (!runtime->hasFunction(callbackFunction))
            {
                (void)signalRpcCompletionSema(runtime, completionSemaphore);
                completeClient(parent, false);
                return;
            }

            GuestInvocation callback{};
            callback.kind = GuestInvocationKind::RpcCallback;
            callback.context = parent;
            callback.context.pc = callbackFunction;
            SET_GPR_U32(&callback.context, 4, endParameter);
            SET_GPR_U32(&callback.context, 29, runtime->eeScheduler().invocationStackTop());
            SET_GPR_U32(&callback.context, 31, 0u);
            callback.onComplete = [completeClient](const R5900Context &, R5900Context &base)
            {
                completeClient(base, true);
            };
            runtime->eeScheduler().invokeCurrent(std::move(callback));
        };

        if (serverDispatched)
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::RpcCallback;
            invocation.context = rpcContext;
            invocation.context.pc = guestFunction;
            SET_GPR_U32(&invocation.context, 4, guestA0);
            SET_GPR_U32(&invocation.context, 5, guestA1);
            SET_GPR_U32(&invocation.context, 6, guestA2);
            SET_GPR_U32(&invocation.context, 7, guestA3);
            SET_GPR_U32(&invocation.context, 29, runtime->eeScheduler().invocationStackTop());
            SET_GPR_U32(&invocation.context, 31, 0u);
            invocation.onComplete = [finishCall](const R5900Context &completed, R5900Context &parent)
            {
                finishCall(&completed, parent);
            };
            runtime->eeScheduler().invokeCurrent(std::move(invocation));
        }
        finishCall(nullptr, rpcContext);
        };

        if (!pendingIop)
        {
            dispatchResult(iopResult, *ctx);
            return;
        }

        PendingEeRpc pending{};
        pending.nowait = (mode & kSifRpcModeNowait) != 0u;
        pending.context = *ctx;
        pending.completion = std::make_shared<ps2x::iop::RpcCompletion>();
        pending.dispatch = [dispatchResult](const ps2x::iop::RpcCompletion &result, R5900Context &context)
        {
            dispatchResult(result.result, context);
        };
        pending.runtime = runtime;
        pending.rdram = rdram;
        pending.clientPtr = clientPtr;
        pending.receiveBuffer = receiveBuffer;
        pending.receiveSize = receiveSize;
        pending.completionSemaphore = completionSemaphore;
        pending.mode = mode;
        pending.sid = sid;
        pending.rpcNum = rpcNum;
        pending.threadId = runtime->eeScheduler().currentThreadId();
        auto completion = pending.completion;
        auto dispatch = pending.dispatch;
        g_pending_ee_rpcs.emplace(ticketKey(runtime, pendingTicket), std::move(pending));
        rpcCallLock.unlock();
        if ((mode & kSifRpcModeNowait) != 0u)
        {
            setReturnS32(ctx, 0);
            return;
        }
        runtime->eeScheduler().waitExternal(EeWaitReason::External,
                                            kIopRpcWaitType,
                                            pendingTicket.sequence,
                                            [completion, dispatch, clientPtr](R5900Context &context)
                                            {
                                                if (completion->error != 0)
                                                {
                                                    std::lock_guard<std::mutex> lock(g_rpc_mutex);
                                                    auto client = g_rpc_clients.find(clientPtr);
                                                    if (client != g_rpc_clients.end())
                                                    {
                                                        client->second.busy = false;
                                                    }
                                                    setReturnS32(&context, completion->error);
                                                    return;
                                                }
                                                dispatch(*completion, context);
                                            });
    }

    void SifRegisterRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t sdPtr = getRegU32(ctx, 4);
        uint32_t sid = getRegU32(ctx, 5);
        uint32_t func = getRegU32(ctx, 6);
        uint32_t buf = getRegU32(ctx, 7);
        // stack args: cfunc, cbuf, qd...
        uint32_t sp = getRegU32(ctx, 29);
        uint32_t cfunc = 0;
        uint32_t cbuf = 0;
        uint32_t qd = 0;
        const auto isValidRamPtr = [](uint32_t addr)
        {
            const uint32_t phys = addr & 0x1FFFFFFFu;
            return phys >= 0x10000u && phys < PS2_RAM_SIZE;
        };
        const uint32_t regQd = getRegU32(ctx, 10);
        if (isValidRamPtr(regQd))
        {
            cfunc = getRegU32(ctx, 8);
            cbuf = getRegU32(ctx, 9);
            qd = regQd;
        }
        else
        {
            readStackU32(rdram, sp, 0x10, cfunc);
            readStackU32(rdram, sp, 0x14, cbuf);
            readStackU32(rdram, sp, 0x18, qd);
        }

        t_SifRpcServerData *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, sdPtr));
        if (!sd)
        {
            SifRpcDebugEvent event = makeRpcDebugEvent("RegisterRpc", ctx, runtime);
            event.serverPtr = sdPtr;
            event.sid = sid;
            event.sendBuf = buf;
            event.recvBuf = cbuf;
            event.resultPtr = qd;
            event.endFunc = cfunc;
            event.flags = kSifRpcDebugFlagMissingClient;
            event.result = -1;
            pushSifRpcDebugEvent(event);
            setReturnS32(ctx, -1);
            return;
        }

        sd->sid = static_cast<int>(sid);
        sd->func = func;
        sd->buf = buf;
        sd->size = 0;
        sd->cfunc = cfunc;
        sd->cbuf = cbuf;
        sd->size2 = 0;
        sd->client = 0;
        sd->pkt_addr = 0;
        sd->rpc_number = 0;
        sd->recvbuf = 0;
        sd->rsize = 0;
        sd->rmode = 0;
        sd->rid = 0;
        sd->base = qd;
        sd->link = 0;
        sd->next = 0;

        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);

            if (qd)
            {
                t_SifRpcDataQueue *queue = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qd));
                if (queue)
                {
                    if (!queue->link)
                    {
                        queue->link = sdPtr;
                    }
                    else
                    {
                        uint32_t curPtr = queue->link;
                        for (int guard = 0; guard < 1024 && curPtr; ++guard)
                        {
                            t_SifRpcServerData *cur = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, curPtr));
                            if (!cur)
                                break;
                            if (!cur->link)
                            {
                                cur->link = sdPtr;
                                break;
                            }
                            if (cur->link == sdPtr)
                                break;
                            curPtr = cur->link;
                        }
                    }
                }
            }

            g_rpc_servers[sid] = {sid, sdPtr};
            for (auto &entry : g_rpc_clients)
            {
                if (entry.second.sid == sid)
                {
                    t_SifRpcClientData *cd = reinterpret_cast<t_SifRpcClientData *>(getMemPtr(rdram, entry.first));
                    if (cd)
                    {
                        cd->server = sdPtr;
                        cd->buf = sd->buf;
                        cd->cbuf = sd->cbuf;
                    }
                }
            }
        }

        RUNTIME_LOG("[SifRegisterRpc] sid=0x" << std::hex << sid << " sd=0x" << sdPtr << std::dec);
        SifRpcDebugEvent event = makeRpcDebugEvent("RegisterRpc", ctx, runtime);
        event.serverPtr = sdPtr;
        event.sid = sid;
        event.sendBuf = buf;
        event.recvBuf = cbuf;
        event.resultPtr = qd;
        event.endFunc = cfunc;
        event.result = 0;
        pushSifRpcDebugEvent(event);
        setReturnS32(ctx, 0);
    }

    bool resolveRegisteredRpcServer(uint8_t *rdram, uint32_t qdPtr, uint32_t sid, uint32_t &outFunc, uint32_t &outBuf)
    {
        outFunc = 0u;
        outBuf = 0u;
        if (!rdram)
        {
            return false;
        }

        uint32_t serverPtr = 0u;
        if (qdPtr != 0u)
        {
            if (auto *queue = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qdPtr)))
            {
                uint32_t curPtr = queue->link;
                for (int guard = 0; guard < 128 && curPtr != 0u; ++guard)
                {
                    auto *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, curPtr));
                    if (!sd)
                        break;
                    if (static_cast<uint32_t>(sd->sid) == sid)
                    {
                        serverPtr = curPtr;
                        break;
                    }
                    curPtr = sd->link;
                }
            }
        }
        if (serverPtr == 0u)
        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            const auto it = g_rpc_servers.find(sid);
            if (it != g_rpc_servers.end())
            {
                const uint32_t candidatePtr = it->second.sd_ptr;
                auto *candidate = candidatePtr != 0u
                                      ? reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, candidatePtr))
                                      : nullptr;
                if (candidate && (qdPtr == 0u || candidate->base == 0u || candidate->base == qdPtr))
                {
                    serverPtr = candidatePtr;
                }
            }
        }
        if (serverPtr == 0u)
        {
            return false;
        }
        auto *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, serverPtr));
        if (!sd)
        {
            return false;
        }
        outFunc = sd->func;
        outBuf = sd->buf;
        return outFunc != 0u;
    }

    void SifCheckStatRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t clientPtr = getRegU32(ctx, 4);
        std::lock_guard<std::mutex> lock(g_rpc_mutex);
        auto it = g_rpc_clients.find(clientPtr);
        if (it == g_rpc_clients.end())
        {
            setReturnS32(ctx, 0);
            return;
        }
        setReturnS32(ctx, it->second.busy ? 1 : 0);
    }

    void SifSetRpcQueue(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t qdPtr = getRegU32(ctx, 4);
        int threadId = static_cast<int>(getRegU32(ctx, 5));

        t_SifRpcDataQueue *qd = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qdPtr));
        if (!qd)
        {
            setReturnS32(ctx, -1);
            return;
        }

        qd->thread_id = threadId;
        qd->active = 0;
        qd->link = 0;
        qd->start = 0;
        qd->end = 0;
        qd->next = 0;

        {
            std::lock_guard<std::mutex> lock(g_rpc_mutex);
            if (!g_rpc_active_queue)
            {
                g_rpc_active_queue = qdPtr;
            }
            else
            {
                uint32_t curPtr = g_rpc_active_queue;
                for (int guard = 0; guard < 1024 && curPtr; ++guard)
                {
                    if (curPtr == qdPtr)
                        break;
                    t_SifRpcDataQueue *cur = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, curPtr));
                    if (!cur)
                        break;
                    if (!cur->next)
                    {
                        cur->next = qdPtr;
                        break;
                    }
                    curPtr = cur->next;
                }
            }
        }

        setReturnS32(ctx, 0);
    }

    void SifRemoveRpcQueue(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t qdPtr = getRegU32(ctx, 4);
        if (!qdPtr)
        {
            setReturnU32(ctx, 0);
            return;
        }

        std::lock_guard<std::mutex> lock(g_rpc_mutex);
        if (!g_rpc_active_queue)
        {
            setReturnU32(ctx, 0);
            return;
        }

        if (g_rpc_active_queue == qdPtr)
        {
            t_SifRpcDataQueue *qd = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qdPtr));
            g_rpc_active_queue = qd ? qd->next : 0;
            setReturnU32(ctx, qdPtr);
            return;
        }

        uint32_t curPtr = g_rpc_active_queue;
        for (int guard = 0; guard < 1024 && curPtr; ++guard)
        {
            t_SifRpcDataQueue *cur = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, curPtr));
            if (!cur)
                break;
            if (cur->next == qdPtr)
            {
                t_SifRpcDataQueue *rem = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qdPtr));
                cur->next = rem ? rem->next : 0;
                setReturnU32(ctx, qdPtr);
                return;
            }
            curPtr = cur->next;
        }

        setReturnU32(ctx, 0);
    }

    void SifRemoveRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t sdPtr = getRegU32(ctx, 4);
        uint32_t qdPtr = getRegU32(ctx, 5);

        t_SifRpcDataQueue *qd = reinterpret_cast<t_SifRpcDataQueue *>(getMemPtr(rdram, qdPtr));
        if (!qd || !sdPtr)
        {
            setReturnU32(ctx, 0);
            return;
        }

        std::lock_guard<std::mutex> lock(g_rpc_mutex);

        if (qd->link == sdPtr)
        {
            t_SifRpcServerData *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, sdPtr));
            qd->link = sd ? sd->link : 0;
            if (sd)
                sd->link = 0;
            setReturnU32(ctx, sdPtr);
            return;
        }

        uint32_t curPtr = qd->link;
        for (int guard = 0; guard < 1024 && curPtr; ++guard)
        {
            t_SifRpcServerData *cur = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, curPtr));
            if (!cur)
                break;
            if (cur->link == sdPtr)
            {
                t_SifRpcServerData *sd = reinterpret_cast<t_SifRpcServerData *>(getMemPtr(rdram, sdPtr));
                cur->link = sd ? sd->link : 0;
                if (sd)
                    sd->link = 0;
                setReturnU32(ctx, sdPtr);
                return;
            }
            curPtr = cur->link;
        }

        setReturnU32(ctx, 0);
    }

    void sceSifCallRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        SifCallRpc(rdram, ctx, runtime);
    }

    void sceSifSendCmd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t cid = getRegU32(ctx, 4);
        uint32_t packetAddr = getRegU32(ctx, 5);
        uint32_t packetSize = getRegU32(ctx, 6);
        uint32_t srcExtra = getRegU32(ctx, 7);

        uint32_t sp = getRegU32(ctx, 29);
        uint32_t destExtra = 0;
        uint32_t sizeExtra = 0;
        readStackU32(rdram, sp, 0x10, destExtra);
        readStackU32(rdram, sp, 0x14, sizeExtra);

        if (sizeExtra > 0 && srcExtra && destExtra)
        {
            rpcCopyToRdram(rdram, destExtra, srcExtra, sizeExtra);
        }

        static int logCount = 0;
        if (logCount < 5)
        {
            RUNTIME_LOG("[sceSifSendCmd] cid=0x" << std::hex << cid
                                                 << " packet=0x" << packetAddr
                                                 << " psize=0x" << packetSize
                                                 << " extra=0x" << destExtra << std::dec << std::endl);
            ++logCount;
        }

        // Return non-zero on success.
        setReturnS32(ctx, 1);
    }

    void sceRpcGetPacket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t queuePtr = getRegU32(ctx, 4);
        setReturnS32(ctx, static_cast<int32_t>(queuePtr));
    }
}
