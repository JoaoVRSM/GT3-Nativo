#include "ps2x/iop/iop_subsystem.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace ps2x::iop;

    class TestHost final : public IopHost
    {
    public:
        explicit TestHost(size_t guestBytes = 4096u)
            : guest(guestBytes, 0u)
        {
        }

        bool readGuest(uint32_t address, void *destination, size_t size) const override
        {
            if ((!destination && size != 0u) || address > guest.size() || size > guest.size() - address)
                return false;
            if (size != 0u)
                std::memcpy(destination, guest.data() + address, size);
            return true;
        }

        bool writeGuest(uint32_t address, const void *source, size_t size) override
        {
            if ((!source && size != 0u) || address > guest.size() || size > guest.size() - address)
                return false;
            if (size != 0u)
                std::memcpy(guest.data() + address, source, size);
            return true;
        }

        bool zeroGuest(uint32_t address, size_t size) override
        {
            if (address > guest.size() || size > guest.size() - address)
                return false;
            if (size != 0u)
                std::memset(guest.data() + address, 0, size);
            return true;
        }

        bool normalizeGuestAddress(uint32_t address, uint32_t &normalized) const override
        {
            normalized = address;
            return address <= guest.size();
        }

        uint32_t allocateIopHandle(IopHandleKind) override { return 1u; }
        uint32_t allocateGuest(uint32_t, uint32_t) override { return 0u; }
        void freeGuest(uint32_t) override {}
        void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
        std::string hostPath(HostPathKind kind) const override
        {
            return kind == HostPathKind::CdRoot ? cdRoot : std::string{};
        }
        std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
        uint64_t openHostFile(std::string_view) override { return 0u; }
        bool hostFileSize(uint64_t, uint64_t &) const override { return false; }
        bool readHostFile(uint64_t, uint64_t, void *, size_t, size_t &) override { return false; }
        void closeHostFile(uint64_t) override {}
        int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
        bool hasGuestFunction(uint32_t) const override { return false; }
        bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
        void log(LogLevel, std::string_view message) override { logs.emplace_back(message); }

        std::vector<uint8_t> guest;
        std::vector<std::string> logs;
        std::string cdRoot;
    };

#pragma pack(push, 1)
    struct ElfHeader
    {
        uint8_t ident[16];
        uint16_t type;
        uint16_t machine;
        uint32_t version;
        uint32_t entry;
        uint32_t phoff;
        uint32_t shoff;
        uint32_t flags;
        uint16_t ehsize;
        uint16_t phentsize;
        uint16_t phnum;
        uint16_t shentsize;
        uint16_t shnum;
        uint16_t shstrndx;
    };

    struct ProgramHeader
    {
        uint32_t type;
        uint32_t offset;
        uint32_t vaddr;
        uint32_t paddr;
        uint32_t filesz;
        uint32_t memsz;
        uint32_t flags;
        uint32_t align;
    };

    struct SectionHeader
    {
        uint32_t name;
        uint32_t type;
        uint32_t flags;
        uint32_t address;
        uint32_t offset;
        uint32_t size;
        uint32_t link;
        uint32_t info;
        uint32_t alignment;
        uint32_t entrySize;
    };

    struct Relocation
    {
        uint32_t offset;
        uint32_t info;
    };
#pragma pack(pop)

    static_assert(sizeof(ElfHeader) == 52u);
    static_assert(sizeof(ProgramHeader) == 32u);
    static_assert(sizeof(SectionHeader) == 40u);
    static_assert(sizeof(Relocation) == 8u);

    constexpr uint32_t kSid = 0xF00DCAC1u;
    constexpr uint32_t kBase = 0x10000u;
    constexpr uint32_t kState = kBase + 0x480u;
    constexpr uint32_t kBuffer = kBase + 0x440u;

    uint32_t jal(uint32_t target) { return 0x0C000000u | (target >> 2u); }
    uint32_t jump(uint32_t target) { return 0x08000000u | (target >> 2u); }

    // A real MIPS handler starts a worker and waits for its result. A direct
    // interpreter call cannot finish unless runnable IOP threads are serviced.
    void writeCooperativeRpcIrx(TestHost &host, uint32_t address, bool neverReturns = false,
                                bool sleepingHandler = false, bool owningServerThread = false)
    {
        constexpr uint32_t codeOffset = 0x100u;
        constexpr uint32_t sifRegister = kBase + 0x300u + 20u;
        constexpr uint32_t createThread = kBase + 0x340u + 20u;
        constexpr uint32_t startThread = createThread + 8u;
        constexpr uint32_t deleteThread = startThread + 8u;
        constexpr uint32_t getThreadId = deleteThread + 8u;
        constexpr uint32_t sleepThread = getThreadId + 8u;
        constexpr uint32_t wakeupThread = sleepThread + 8u;
        constexpr uint32_t setRpcQueue = sifRegister + 8u;
        constexpr uint32_t rpcLoop = setRpcQueue + 8u;
        constexpr uint32_t worker = kBase + 0x240u;
        constexpr uint32_t handler = kBase + 0x100u;

        ElfHeader header{};
        header.ident[0] = 0x7Fu; header.ident[1] = 'E'; header.ident[2] = 'L'; header.ident[3] = 'F';
        header.ident[4] = 1u; header.ident[5] = 1u; header.ident[6] = 1u;
        header.type = 2u; header.machine = 8u; header.version = 1u;
        header.entry = kBase; header.phoff = sizeof(ElfHeader);
        header.ehsize = sizeof(ElfHeader); header.phentsize = sizeof(ProgramHeader); header.phnum = 1u;

        ProgramHeader program{};
        program.type = 1u; program.offset = codeOffset; program.vaddr = kBase; program.paddr = kBase;
        program.filesz = 0x900u; program.memsz = 0x900u; program.flags = 7u; program.align = 4u;

        const uint32_t entry[] = {
            0x27BDFFE0u, 0xAFBF001Cu, // stack and RA
            0x3C040001u, 0x348404C0u, // server data
            0x3C05F00Du, 0x34A5CAC1u, // SID
            0x3C060001u, 0x34C60100u, // handler
            0x3C070001u, 0x34E70440u, // server buffer
            0xAFA00010u, 0xAFA00014u, 0xAFA00018u,
            jal(sifRegister), 0u,
            0x8FBF001Cu, 0x00001021u, 0x27BD0020u, 0x03E00008u, 0u,
        };
        std::vector<uint32_t> handlerCode = {
            0x27BDFFE0u, 0xAFBF001Cu, 0xAFB00018u, 0xAFB10014u,
            0x3C100001u, 0x36100480u, // s0 = state
            0x8E080000u, 0u, 0x25080001u, 0xAE080000u, // handler invocation count++; load delay
            0xAE000004u, // clear completion marker
            0x3C040001u, 0x34840400u, jal(createThread), 0u,
            0x00408821u, // s1 = worker ID
        };
        std::vector<uint32_t> workerCode = {
            0x3C080001u, 0x35080480u, // t0 = state
            0x8D090008u, 0u, 0x25290001u, 0xAD090008u, // worker invocation count++
            0x8D09FFC0u, 0u, 0x39295A5Au, 0xAD09FFC4u, // response = input XOR 0x5a5a
            0x24090001u, 0xAD090004u, // signal completion
        };
        handlerCode.reserve(80u);
        workerCode.reserve(40u);
        if (sleepingHandler)
        {
            // Pass the real callback thread ID to the worker. The scheduler may
            // execute the worker before SleepThread, so wakeupCount must survive.
            const uint32_t blockingStart[] = {
                jal(getThreadId), 0u, 0xAE020010u, // record callback's real thread ID
                0x00402821u, 0x02202021u,
                jal(startThread), 0u, jal(sleepThread), 0u,
            };
            handlerCode.insert(handlerCode.end(), std::begin(blockingStart), std::end(blockingStart));
            const uint32_t wakeAndReturn[] = {
                0x27BDFFF0u, 0xAFBF000Cu,
                jal(wakeupThread), 0u,
                0x8FBF000Cu, 0x27BD0010u, 0x03E00008u, 0u,
            };
            workerCode.insert(workerCode.end(), std::begin(wakeAndReturn), std::end(wakeAndReturn));
        }
        else
        {
            const uint32_t pollingStart[] = {
                0x02202021u, 0x00002821u, jal(startThread), 0u,
                0x8E080004u, 0u, // lw marker; load delay
                0x1100FFFDu, 0u, // beq t0, zero, poll; branch delay
            };
            handlerCode.insert(handlerCode.end(), std::begin(pollingStart), std::end(pollingStart));
            workerCode.push_back(0x03E00008u); workerCode.push_back(0u);
        }
        const uint32_t handlerReturn[] = {
            0x02202021u, jal(deleteThread), 0u,
            0x3C020001u, 0x34420440u,
            0x8FB10014u, 0x8FB00018u, 0x8FBF001Cu, 0x27BD0020u,
            0x03E00008u, 0u,
        };
        handlerCode.insert(handlerCode.end(), std::begin(handlerReturn), std::end(handlerReturn));
        const uint32_t loopingCode[] = {
            0x3C080001u, 0x35080480u,
            0x8D090000u, 0u, 0x25290001u, 0xAD090000u, // one entry, no return
            0x3C020001u, 0x34420440u, // plausible stale V0 must not count as success
            jump(handler + 8u * 4u), 0u,
        };
        const uint32_t sifImports[] = {
            0x41E00000u, 0u, 0x00000101u, 0x63666973u, 0x0000646Du,
            0x03E00008u, 0x24000011u, // RegisterRpc
            0x03E00008u, 0x24000013u, // SetRpcQueue
            0x03E00008u, 0x24000016u, // RpcLoop
            0u, 0u,
        };
        const uint32_t thbaseImports[] = {
            0x41E00000u, 0u, 0x00000101u, 0x61626874u, 0x00006573u,
            0x03E00008u, 0x24000004u, // CreateThread
            0x03E00008u, 0x24000006u, // StartThread
            0x03E00008u, 0x24000005u, // DeleteThread
            0x03E00008u, 0x24000014u, // GetThreadId
            0x03E00008u, 0x24000018u, // SleepThread
            0x03E00008u, 0x24000019u, // WakeupThread
            0u, 0u,
        };
        const uint32_t descriptor[] = {0u, 0u, worker, 0x400u, 10u};
        const uint32_t owningEntry[] = {
            0x27BDFFE0u, 0xAFBF001Cu,
            0x3C040001u, 0x348406A0u, jal(createThread), 0u,
            0x00402021u, 0x00002821u, jal(startThread), 0u,
            0x8FBF001Cu, 0x00001021u, 0x27BD0020u, 0x03E00008u, 0u,
        };
        const uint32_t ownerDescriptor[] = {0u, 0u, kBase + 0x700u, 0x800u, 20u};
        const uint32_t ownerCode[] = {
            0x27BDFFE0u, 0xAFBF001Cu,
            jal(getThreadId), 0u,
            0x3C080001u, 0x3508048Cu, 0xAD020000u, // save registered owner's ID
            0x00402821u, 0x3C040001u, 0x34840680u, jal(setRpcQueue), 0u,
            0x3C040001u, 0x348404C0u,
            0x3C05F00Du, 0x34A5CAC1u,
            0x3C060001u, 0x34C60100u,
            0x3C070001u, 0x34E70440u,
            0xAFA00010u, 0xAFA00014u,
            0x3C080001u, 0x35080680u, 0xAFA80018u,
            jal(sifRegister), 0u,
            0x3C040001u, 0x34840680u, jal(rpcLoop), 0u,
            // This code must remain suspended after each borrowed callback.
            0x3C080001u, 0x350806D0u, 0x8D090000u, 0u,
            0x25290001u, 0xAD090000u,
            jump(kBase + 0x700u + 27u * 4u), 0u,
        };
        std::vector<uint8_t> segment(program.filesz, 0u);
        const auto put = [&](size_t offset, const void *data, size_t size)
        { std::memcpy(segment.data() + offset, data, size); };
        if (owningServerThread) put(0u, owningEntry, sizeof(owningEntry));
        else put(0u, entry, sizeof(entry));
        if (neverReturns) put(0x100u, loopingCode, sizeof(loopingCode));
        else put(0x100u, handlerCode.data(), handlerCode.size() * sizeof(uint32_t));
        put(0x240u, workerCode.data(), workerCode.size() * sizeof(uint32_t));
        put(0x300u, sifImports, sizeof(sifImports));
        put(0x340u, thbaseImports, sizeof(thbaseImports));
        put(0x400u, descriptor, sizeof(descriptor));
        if (owningServerThread)
        {
            put(0x6A0u, ownerDescriptor, sizeof(ownerDescriptor));
            put(0x700u, ownerCode, sizeof(ownerCode));
        }
        std::memset(host.guest.data() + address, 0, codeOffset + program.filesz);
        std::memcpy(host.guest.data() + address, &header, sizeof(header));
        std::memcpy(host.guest.data() + address + sizeof(header), &program, sizeof(program));
        std::memcpy(host.guest.data() + address + codeOffset, segment.data(), segment.size());
    }

    bool expect(bool value, const char *message)
    {
        if (!value) std::cerr << "FAIL: " << message << '\n';
        return value;
    }

    uint32_t eeWord(const TestHost &host, uint32_t address)
    {
        uint32_t value = 0u;
        std::memcpy(&value, host.guest.data() + address, sizeof(value));
        return value;
    }
}

int main(int argc, char **argv)
{
    using namespace ps2x::iop;
    const bool budgetOnly = argc > 1 && std::string_view(argv[1]) == "--budget-only";
    TestHost host(0x20000u);
    IopSubsystem iop(host);
    bool ok = true;

    if (!budgetOnly) for (unsigned scenario = 0u; scenario < 3u; ++scenario)
    {
        const bool sleepingHandler = scenario != 0u;
        const bool owningServerThread = scenario == 2u;
        iop.reset();
        writeCooperativeRpcIrx(host, 0x100u, false, sleepingHandler, owningServerThread);
        const auto module = iop.loadModuleBuffer(0x100u);
        iop.runEeCycles(10000u);
        if (!expect(module.handled && module.startResult == 0 && iop.canBindRpc(kSid),
                    "Cooperative RPC module did not register")) return 1;
        const uint32_t threadsBefore = iop.debugSnapshot().emulatorThreads;
        const uint32_t probeBefore = iop.allocateMemory(0x10000u);
        if (!expect(probeBefore != 0u && iop.freeMemory(probeBefore), "Initial allocation probe failed")) return 1;
        bool scenarioOk = true;
        for (uint32_t n = 1; n <= 12; ++n)
        {
            const uint32_t input = 0x12340000u + n;
            std::memcpy(host.guest.data() + 0xA00u, &input, sizeof(input));
            std::memset(host.guest.data() + 0xA10u, 0xA5, 8u);
            RpcRequest request{};
            request.callToken = n; request.sid = kSid; request.function = 1u;
            request.send = {0xA00u, 4u}; request.receive = {0xA10u, 8u};
            const RpcResult result = iop.handleRpc(request);
            scenarioOk &= expect(result.handled && result.signalCompletion, "Finished cooperative handler not completed");
            scenarioOk &= expect(eeWord(host, 0xA10u) == input && eeWord(host, 0xA14u) == (input ^ 0x5A5Au),
                         "RPC returned before the worker produced its result");
            uint32_t state[3]{};
            scenarioOk &= expect(iop.readMemory(kState, state, sizeof(state)), "State read failed");
            scenarioOk &= expect(state[0] == n && state[1] == 1u && state[2] == n,
                         "Handler restarted or worker executed an incorrect number of times");
            scenarioOk &= expect(iop.debugSnapshot().emulatorThreads == threadsBefore, "RPC leaked a transient thread context");
            if (owningServerThread)
            {
                uint32_t ownerAndCallback[2]{};
                scenarioOk &= expect(iop.readMemory(kState + 12u, ownerAndCallback, sizeof(ownerAndCallback)) &&
                                     ownerAndCallback[0] != 0u && ownerAndCallback[0] == ownerAndCallback[1],
                                     "RPC callback ran under a different thread ID than its registered queue owner");
                // Account cycles after replying: restoring only PC, rather than
                // the original sleeping state, spuriously re-enters RpcLoop.
                iop.runEeCycles(10000u);
                uint32_t resumed = 0u;
                scenarioOk &= expect(iop.readMemory(kBase + 0x6D0u, &resumed, sizeof(resumed)) && resumed == 0u,
                                     "Borrowed RPC owner resumed its suspended loop after reply");
            }
            const uint32_t probeAfter = iop.allocateMemory(0x10000u);
            scenarioOk &= expect(probeAfter == probeBefore, "RPC leaked its worker stack or temporary allocation");
            if (probeAfter != 0u) scenarioOk &= expect(iop.freeMemory(probeAfter), "Allocation probe cleanup failed");
            if (!scenarioOk) break;
        }
        if (scenarioOk) std::cout << "PASS: " << (owningServerThread ? "registered queue owner Sleep/Wakeup" : sleepingHandler ? "Sleep/Wakeup" : "busy polling")
                                 << " worker callback completed 12 requests without leaks\n";
        ok &= scenarioOk;
    }

    // An exhausted instruction budget must be explicit failure, never successful
    // completion carrying stale V0/buffer bytes. The receive buffer stays intact.
    for (bool owningServerThread : {false, true})
    {
        iop.reset();
        writeCooperativeRpcIrx(host, 0x100u, true, false, owningServerThread);
        const auto looping = iop.loadModuleBuffer(0x100u);
        iop.runEeCycles(10000u);
        if (!expect(looping.handled && looping.startResult == 0 && iop.canBindRpc(kSid),
                    "Looping RPC fixture failed to register")) return 1;
        const uint32_t threadsBefore = iop.debugSnapshot().emulatorThreads;
        ok &= expect(threadsBefore == (owningServerThread ? 1u : 0u), "Unexpected failed-RPC baseline thread count");
        std::memset(host.guest.data() + 0xA10u, 0xA5, 8u);
        RpcRequest request{};
        request.sid = kSid; request.receive = {0xA10u, 8u};
        bool threw = false;
        try
        {
            const auto result = iop.handleRpc(request);
            ok &= expect(!result.signalCompletion && !result.signalNowaitCompletion,
                         "Budget-exhausted RPC falsely signalled successful completion");
        }
        catch (const std::runtime_error &) { threw = true; }
        ok &= expect(threw, "Budget exhaustion must report an explicit execution failure");
        ok &= expect(eeWord(host, 0xA10u) == 0xA5A5A5A5u && eeWord(host, 0xA14u) == 0xA5A5A5A5u,
                     "Incomplete handler copied a stale response to the EE");
        ok &= expect(iop.debugSnapshot().emulatorThreads == threadsBefore,
                     "Failed callback leaked or removed its leased thread");
        iop.runEeCycles(10000u);
        uint32_t resumed = 0u, entries = 0u;
        ok &= expect(iop.readMemory(kState, &entries, sizeof(entries)) && entries == 1u,
                     "Failed RPC handler restarted after exception cleanup");
        ok &= expect(iop.readMemory(kBase + 0x6D0u, &resumed, sizeof(resumed)) && resumed == 0u,
                     "Failed borrowed RPC owner resumed its suspended loop");
        if (threw) std::cout << "PASS: " << (owningServerThread ? "registered owner" : "transient thread")
                             << " budget failure preserves response and restores thread lease\n";
    }
    if (ok) std::cout << "PASS: RPC cooperative execution, single entry, cleanup and explicit budget failure\n";
    return ok ? 0 : 1;
}
