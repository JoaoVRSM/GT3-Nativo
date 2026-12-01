#include "ps2x/iop/iop_subsystem.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace ps2x::iop;

    class Host final : public IopHost
    {
    public:
        std::vector<uint8_t> guest = std::vector<uint8_t>(0x20000u);

        bool readGuest(uint32_t address, void *dst, size_t size) const override
        {
            if (address > guest.size() || size > guest.size() - address) return false;
            if (size) std::memcpy(dst, guest.data() + address, size);
            return true;
        }
        bool writeGuest(uint32_t address, const void *src, size_t size) override
        {
            if (address > guest.size() || size > guest.size() - address) return false;
            if (size) std::memcpy(guest.data() + address, src, size);
            return true;
        }
        bool zeroGuest(uint32_t address, size_t size) override
        {
            if (address > guest.size() || size > guest.size() - address) return false;
            if (size) std::memset(guest.data() + address, 0, size);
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
        std::string hostPath(HostPathKind) const override { return {}; }
        std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
        uint64_t openHostFile(std::string_view) override { return 0u; }
        bool hostFileSize(uint64_t, uint64_t &) const override { return false; }
        bool readHostFile(uint64_t, uint64_t, void *, size_t, size_t &) override { return false; }
        void closeHostFile(uint64_t) override {}
        int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
        bool hasGuestFunction(uint32_t) const override { return false; }
        bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
        void log(LogLevel, std::string_view) override {}
    };

#pragma pack(push, 1)
    struct ElfHeader
    {
        uint8_t ident[16];
        uint16_t type, machine;
        uint32_t version, entry, phoff, shoff, flags;
        uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
    };
    struct ProgramHeader
    {
        uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
    };
#pragma pack(pop)

    constexpr uint32_t kSidA = 0xF00D1234u;
    constexpr uint32_t kSidB = 0xF00D1235u;
    constexpr uint32_t kResponseA = 0xA1B2C3D4u;
    constexpr uint32_t kResponseB = 0xB1C2D3E4u;

    void writeServerIrx(Host &host)
    {
        constexpr uint32_t kFileAddress = 0x100u;
        constexpr uint32_t kCodeOffset = 0x100u;
        constexpr uint32_t kLoadAddress = 0x10000u;
        constexpr uint32_t kImportOffset = 0xa0u;
        constexpr uint32_t kImportStub = kLoadAddress + kImportOffset + 20u;
        constexpr uint32_t kThreadImportOffset = 0x180u;

        ElfHeader elf{};
        elf.ident[0] = 0x7fu;
        elf.ident[1] = 'E'; elf.ident[2] = 'L'; elf.ident[3] = 'F';
        elf.ident[4] = 1u; elf.ident[5] = 1u; elf.ident[6] = 1u;
        elf.type = 2u; elf.machine = 8u; elf.version = 1u;
        elf.entry = kLoadAddress; elf.phoff = sizeof(ElfHeader);
        elf.ehsize = sizeof(ElfHeader); elf.phentsize = sizeof(ProgramHeader); elf.phnum = 1u;
        const uint32_t registration[] = {
            0x27bdffe0u, 0xafbf001cu,             // stack and return address
            0x3c040001u, 0x34840200u,             // a0 = server descriptor
            0x3c05f00du, 0x34a51234u,             // a1 = SID
            0x3c060001u, 0x34c60300u,             // a2 = handler
            0x3c070001u, 0x34e70400u,             // a3 = server buffer A
            0xafa00010u, 0xafa00014u,
            0x3c080001u, 0x35080500u, 0xafa80018u, // queue A
            0x0c000000u | ((kImportStub >> 2u) & 0x03ffffffu), 0u,
            0x3c040001u, 0x34840240u,             // a0 = server descriptor B
            0x3c05f00du, 0x34a51235u,             // a1 = SID B
            0x3c060001u, 0x34c60340u,             // a2 = handler B
            0x3c070001u, 0x34e70420u,             // a3 = server buffer B
            0x3c080001u, 0x35080520u, 0xafa80018u, // queue B
            0x0c000000u | ((kImportStub >> 2u) & 0x03ffffffu), 0u,
            0x8fbf001cu, 0x00001021u, 0x27bd0020u, 0x03e00008u, 0u,
        };
        const uint32_t import[] = {
            0x41e00000u, 0u, 0x00000101u, 0x63666973u, 0x0000646du,
            0x03e00008u, 0x24000011u, 0u, 0u,
        };
        const uint32_t threadImport[] = {
            0x41e00000u, 0u, 0x00000101u, 0x61626874u, 0x00006573u,
            0x03e00008u, 0x24000021u, 0u, 0u, // thbase DelayThread (33)
        };
        ProgramHeader program{};
        program.type = 1u; program.offset = kCodeOffset;
        program.vaddr = kLoadAddress; program.paddr = kLoadAddress;
        program.filesz = 0x1a4u; program.memsz = 0x600u;
        program.flags = 7u; program.align = 4u;
        std::memcpy(host.guest.data() + kFileAddress, &elf, sizeof(elf));
        std::memcpy(host.guest.data() + kFileAddress + sizeof(elf), &program, sizeof(program));
        std::memcpy(host.guest.data() + kFileAddress + kCodeOffset, registration, sizeof(registration));
        std::memcpy(host.guest.data() + kFileAddress + kCodeOffset + kImportOffset, import, sizeof(import));
        std::memcpy(host.guest.data() + kFileAddress + kCodeOffset + kThreadImportOffset,
                    threadImport, sizeof(threadImport));
    }

    bool check(bool ok, const char *message)
    {
        if (!ok) std::cerr << message << '\n';
        return ok;
    }

    constexpr uint32_t mipsLui(uint32_t rt, uint16_t imm) { return 0x3c000000u | (rt << 16) | imm; }
    constexpr uint32_t mipsOri(uint32_t rt, uint32_t rs, uint16_t imm) { return 0x34000000u | (rs << 21) | (rt << 16) | imm; }
    constexpr uint32_t mipsAddiu(uint32_t rt, uint32_t rs, int16_t imm) { return 0x24000000u | (rs << 21) | (rt << 16) | static_cast<uint16_t>(imm); }
    constexpr uint32_t mipsLw(uint32_t rt, int16_t off, uint32_t rs) { return 0x8c000000u | (rs << 21) | (rt << 16) | static_cast<uint16_t>(off); }
    constexpr uint32_t mipsSw(uint32_t rt, int16_t off, uint32_t rs) { return 0xac000000u | (rs << 21) | (rt << 16) | static_cast<uint16_t>(off); }
    constexpr uint32_t mipsBne(uint32_t rs, uint32_t rt, int16_t off) { return 0x14000000u | (rs << 21) | (rt << 16) | static_cast<uint16_t>(off); }
    constexpr uint32_t mipsJal(uint32_t addr) { return 0x0c000000u | ((addr >> 2u) & 0x03ffffffu); }
    constexpr uint32_t mipsJr(uint32_t rs) { return (rs << 21) | 0x00000008u; }
    constexpr uint32_t mipsMove(uint32_t rd, uint32_t rs) { return (rs << 21) | (rd << 11) | 0x00000021u; }

    constexpr uint32_t kSidIntrCancel = 0xF00D1236u;
    constexpr uint32_t kSidIntrSeek = 0xF00D1237u;
    constexpr uint32_t kSidIntrDelay = 0xF00D1238u;

    void writeInterruptLifecycleIrx(Host &host)
    {
        constexpr uint32_t kFileAddress = 0x100u;
        constexpr uint32_t kCodeOffset = 0x100u;
        constexpr uint32_t kLoadAddress = 0x10000u;

        // Import tables placed cleanly at 0x10200..0x10300.
        constexpr uint32_t kSifImport = 0x200u;
        constexpr uint32_t kThbaseImport = 0x230u;
        constexpr uint32_t kIntrmanImport = 0x260u;
        constexpr uint32_t kCdvdImport = 0x290u;

        constexpr uint32_t kStubSifReg = kLoadAddress + kSifImport + 20u;
        constexpr uint32_t kStubDelay = kLoadAddress + kThbaseImport + 20u;
        constexpr uint32_t kStubSuspendIntr = kLoadAddress + kIntrmanImport + 20u;
        constexpr uint32_t kStubResumeIntr = kLoadAddress + kIntrmanImport + 28u;
        constexpr uint32_t kStubCdSeek = kLoadAddress + kCdvdImport + 20u;
        constexpr uint32_t kStubCdCallback = kLoadAddress + kCdvdImport + 28u;

        constexpr uint32_t kHandlerCancel = 0x10400u;
        constexpr uint32_t kHandlerSeek = 0x10480u;
        constexpr uint32_t kHandlerDelay = 0x10540u;
        constexpr uint32_t kCdCallback = 0x10600u;

        std::vector<uint32_t> reg;
        auto emitReg = [&](uint32_t desc, uint32_t sid, uint32_t handler, uint32_t buf, uint32_t q)
        {
            reg.push_back(mipsLui(4, 1)); reg.push_back(mipsOri(4, 4, static_cast<uint16_t>(desc & 0xffffu)));
            reg.push_back(mipsLui(5, static_cast<uint16_t>(sid >> 16u))); reg.push_back(mipsOri(5, 5, static_cast<uint16_t>(sid & 0xffffu)));
            reg.push_back(mipsLui(6, 1)); reg.push_back(mipsOri(6, 6, static_cast<uint16_t>(handler & 0xffffu)));
            reg.push_back(mipsLui(7, 1)); reg.push_back(mipsOri(7, 7, static_cast<uint16_t>(buf & 0xffffu)));
            reg.push_back(mipsSw(0, 16, 29)); reg.push_back(mipsSw(0, 20, 29));
            reg.push_back(mipsLui(8, 1)); reg.push_back(mipsOri(8, 8, static_cast<uint16_t>(q & 0xffffu)));
            reg.push_back(mipsSw(8, 24, 29));
            reg.push_back(mipsJal(kStubSifReg)); reg.push_back(0u);
        };
        reg.push_back(mipsAddiu(29, 29, -32));
        reg.push_back(mipsSw(31, 28, 29));
        emitReg(0x0700u, kSidIntrCancel, kHandlerCancel, 0x0800u, 0x0880u);
        emitReg(0x0740u, kSidIntrSeek, kHandlerSeek, 0x0900u, 0x0980u);
        emitReg(0x0780u, kSidIntrDelay, kHandlerDelay, 0x0a00u, 0x0a80u);
        // Install CDVD completion callback at kCdCallback.
        reg.push_back(mipsLui(4, 1)); reg.push_back(mipsOri(4, 4, static_cast<uint16_t>(kCdCallback & 0xffffu)));
        reg.push_back(mipsJal(kStubCdCallback)); reg.push_back(0u);
        reg.push_back(mipsLw(31, 28, 29));
        reg.push_back(mipsMove(2, 0));
        reg.push_back(mipsAddiu(29, 29, 32));
        reg.push_back(mipsJr(31));
        reg.push_back(0u);

        const uint32_t sifImport[] = {0x41e00000u, 0u, 0x00000101u, 0x63666973u, 0x0000646du, 0x03e00008u, 0x24000011u, 0u, 0u};
        const uint32_t thImport[] = {0x41e00000u, 0u, 0x00000101u, 0x61626874u, 0x00006573u, 0x03e00008u, 0x24000021u, 0u, 0u};
        const uint32_t intrImport[] = {
            0x41e00000u, 0u, 0x00000101u, 0x72746e69u, 0x006e616du,
            0x03e00008u, 0x24000011u, // 17: CpuSuspendIntr
            0x03e00008u, 0x24000012u, // 18: CpuResumeIntr
            0u, 0u,
        };
        const uint32_t cdImport[] = {
            0x41e00000u, 0u, 0x00000101u, 0x64766463u, 0x006e616du,
            0x03e00008u, 0x24000007u, // 7: sceCdSeek
            0x03e00008u, 0x24000025u, // 37: sceCdCallback
            0u, 0u,
        };

        // HandlerCancel: CpuSuspendIntr(0x10b00), then spin 6000 iterations so the
        // critical-section guard yields and the host cancels the RPC while intr == 0.
        const uint32_t cancelCode[] = {
            mipsAddiu(29, 29, -16), mipsSw(31, 12, 29),
            mipsLui(4, 1), mipsOri(4, 4, 0x0b00u),
            mipsJal(kStubSuspendIntr), 0u,
            mipsAddiu(8, 0, 6000),
            mipsAddiu(8, 8, -1), mipsBne(8, 0, -2), 0u,
            mipsLui(4, 1), mipsOri(4, 4, 0x0b00u), mipsLw(4, 0, 4),
            mipsJal(kStubResumeIntr), 0u,
            mipsLw(31, 12, 29), mipsMove(2, 0), mipsAddiu(29, 29, 16), mipsJr(31), 0u,
        };

        // HandlerSeek: CpuSuspendIntr(0x10b04), perform 20 NOPs (crosses tiny slices),
        // call sceCdSeek(1), then CpuResumeIntr, and return buffer 0x10b10.
        std::vector<uint32_t> seekCode = {
            mipsAddiu(29, 29, -16), mipsSw(31, 12, 29),
            mipsLui(4, 1), mipsOri(4, 4, 0x0b04u),
            mipsJal(kStubSuspendIntr), 0u,
        };
        for (int i = 0; i < 20; ++i) seekCode.push_back(0u);
        seekCode.insert(seekCode.end(), {
            mipsAddiu(4, 0, 1),
            mipsJal(kStubCdSeek), 0u,
            mipsLui(4, 1), mipsOri(4, 4, 0x0b04u), mipsLw(4, 0, 4),
            mipsJal(kStubResumeIntr), 0u,
            mipsLui(2, 1), mipsOri(2, 2, 0x0b10u),
            mipsLw(31, 12, 29), mipsAddiu(29, 29, 16), mipsJr(31), 0u,
        });

        // HandlerDelay: CpuSuspendIntr(0x10b08), DelayThread(50), CpuResumeIntr, mark 0x10b20 = 1.
        const uint32_t delayCode[] = {
            mipsAddiu(29, 29, -16), mipsSw(31, 12, 29),
            mipsLui(4, 1), mipsOri(4, 4, 0x0b08u),
            mipsJal(kStubSuspendIntr), 0u,
            mipsAddiu(4, 0, 50),
            mipsJal(kStubDelay), 0u,
            mipsLui(4, 1), mipsOri(4, 4, 0x0b08u), mipsLw(4, 0, 4),
            mipsJal(kStubResumeIntr), 0u,
            mipsLui(8, 1), mipsOri(8, 8, 0x0b20u),
            mipsAddiu(9, 0, 1), mipsSw(9, 0, 8),
            mipsLui(2, 1), mipsOri(2, 2, 0x0b20u),
            mipsLw(31, 12, 29), mipsAddiu(29, 29, 16), mipsJr(31), 0u,
        };

        // CDVD callback at 0x105c0: increment counter at 0x10b14.
        const uint32_t cbCode[] = {
            mipsLui(8, 1), mipsOri(8, 8, 0x0b14u),
            mipsLw(9, 0, 8), 0u, mipsAddiu(9, 9, 1), mipsSw(9, 0, 8),
            mipsJr(31), 0u,
        };

        ElfHeader elf{};
        elf.ident[0] = 0x7fu; elf.ident[1] = 'E'; elf.ident[2] = 'L'; elf.ident[3] = 'F';
        elf.ident[4] = 1u; elf.ident[5] = 1u; elf.ident[6] = 1u;
        elf.type = 2u; elf.machine = 8u; elf.version = 1u;
        elf.entry = kLoadAddress; elf.phoff = sizeof(ElfHeader);
        elf.ehsize = sizeof(ElfHeader); elf.phentsize = sizeof(ProgramHeader); elf.phnum = 1u;

        ProgramHeader program{};
        program.type = 1u; program.offset = kCodeOffset;
        program.vaddr = kLoadAddress; program.paddr = kLoadAddress;
        program.filesz = 0x640u; program.memsz = 0xc00u;
        program.flags = 7u; program.align = 4u;

        std::memset(host.guest.data(), 0, 0x1000u);
        std::memcpy(host.guest.data() + kFileAddress, &elf, sizeof(elf));
        std::memcpy(host.guest.data() + kFileAddress + sizeof(elf), &program, sizeof(program));
        auto writeSeg = [&](uint32_t off, const void *src, size_t bytes)
        {
            std::memcpy(host.guest.data() + kFileAddress + kCodeOffset + off, src, bytes);
        };
        writeSeg(0u, reg.data(), reg.size() * sizeof(uint32_t));
        writeSeg(kSifImport, sifImport, sizeof(sifImport));
        writeSeg(kThbaseImport, thImport, sizeof(thImport));
        writeSeg(kIntrmanImport, intrImport, sizeof(intrImport));
        writeSeg(kCdvdImport, cdImport, sizeof(cdImport));
        writeSeg(kHandlerCancel - kLoadAddress, cancelCode, sizeof(cancelCode));
        writeSeg(kHandlerSeek - kLoadAddress, seekCode.data(), seekCode.size() * sizeof(uint32_t));
        writeSeg(kHandlerDelay - kLoadAddress, delayCode, sizeof(delayCode));
        writeSeg(kCdCallback - kLoadAddress, cbCode, sizeof(cbCode));
    }

    bool testInterruptControlLifecycle()
    {
        Host host;
        IopSubsystem iop(host);
        writeInterruptLifecycleIrx(host);
        const ModuleLoadResult loaded = iop.loadModuleBuffer(0x100u);
        if (!check(loaded.handled && loaded.startResult == 0 && iop.canBindRpc(kSidIntrCancel),
                   "Interrupt lifecycle test module failed to register"))
            return false;

        // 1. Cancel an RPC whose leased thread suspended interrupts and exceeded the guard.
        RpcRequest cancelReq{};
        cancelReq.sid = kSidIntrCancel;
        const RpcBeginResult cancelBegun = iop.beginRpc(cancelReq, std::span<const uint8_t>{});
        if (!check(cancelBegun.kind == RpcBeginResult::Kind::Pending,
                   "Suspend-intr cancel RPC did not start pending"))
            return false;
        iop.runEeCycles(40000u); // enough IOP cycles (~5000) to enter CpuSuspendIntr & hit guard
        iop.cancelRpc(cancelBegun.ticket);
        const auto cancelled = iop.takeRpcCompletions();
        if (!check(cancelled.size() == 1u && cancelled.front().error != 0,
                   "Canceled suspend-intr RPC did not report error"))
            return false;

        // 2. Subsequent RPC enters CpuSuspendIntr, schedules sceCdSeek, crosses tiny EE steps,
        //    completes CpuResumeIntr, and the CDVD guest callback MUST fire (interruptControl == 1).
        constexpr uint32_t kMarker = 0x55AA1234u;
        if (!check(iop.writeMemory(0x10b10u, &kMarker, sizeof(kMarker)),
                   "Could not write seek marker"))
            return false;
        RpcRequest seekReq{};
        seekReq.sid = kSidIntrSeek;
        seekReq.receive = {0x820u, 4u};
        const RpcBeginResult seekBegun = iop.beginRpc(seekReq, std::span<const uint8_t>{});
        if (!check(seekBegun.kind != RpcBeginResult::Kind::Error,
                   "Seek RPC failed to start after canceled CpuSuspendIntr RPC"))
            return false;
        bool seekDone = (seekBegun.kind == RpcBeginResult::Kind::Immediate);
        for (int step = 0; step < 64 && !seekDone; ++step)
        {
            iop.runEeCycles(64u); // tiny 8-cycle slices crossing critical section
            for (const auto &c : iop.takeRpcCompletions())
                if (c.ticket == seekBegun.ticket && c.error == 0)
                    seekDone = true;
        }
        iop.runEeCycles(10000u);
        uint32_t cbCount = 0u;
        if (!check(seekDone && iop.readMemory(0x10b14u, &cbCount, sizeof(cbCount)) && cbCount == 1u,
                   "CDVD completion callback was blocked (interruptControl remained stuck at 0)"))
            return false;

        // 3. Thread that yields/delays while holding CpuSuspendIntr must not block
        //    callbacks/interrupts on other threads while sleeping, then completes safely.
        RpcRequest delayReq{};
        delayReq.sid = kSidIntrDelay;
        delayReq.receive = {0x824u, 4u};
        const RpcBeginResult delayBegun = iop.beginRpc(delayReq, std::span<const uint8_t>{});
        if (!check(delayBegun.kind == RpcBeginResult::Kind::Pending,
                   "Delay-under-suspend RPC did not start pending"))
            return false;
        iop.runEeCycles(160u); // enters CpuSuspendIntr -> DelayThread(50)
        // Trigger sceCdSeek on another thread while DelayThread is sleeping.
        const RpcBeginResult seek2 = iop.beginRpc(seekReq, std::span<const uint8_t>{});
        bool delayDone = false;
        bool seek2Done = (seek2.kind == RpcBeginResult::Kind::Immediate);
        for (int step = 0; step < 128 && (!delayDone || !seek2Done); ++step)
        {
            iop.runEeCycles(200u);
            for (const auto &c : iop.takeRpcCompletions())
            {
                if (c.ticket == delayBegun.ticket && c.error == 0) delayDone = true;
                if (c.ticket == seek2.ticket && c.error == 0) seek2Done = true;
            }
        }
        iop.runEeCycles(10000u);
        uint32_t delayFlag = 0u;
        (void)iop.readMemory(0x10b14u, &cbCount, sizeof(cbCount));
        (void)iop.readMemory(0x10b20u, &delayFlag, sizeof(delayFlag));
        if (!check(delayDone && seek2Done && delayFlag == 1u && cbCount == 2u,
                   "Yielding inside CpuSuspendIntr starved other threads or callbacks"))
            return false;

        return true;
    }
}

int main()
{
    Host host;
    IopSubsystem iop(host);
    writeServerIrx(host);
    const ModuleLoadResult loaded = iop.loadModuleBuffer(0x100u);
    if (!check(loaded.handled && loaded.startResult == 0 &&
               iop.canBindRpc(kSidA) && iop.canBindRpc(kSidB),
               "Synthetic RPC servers failed to register")) return 1;

    // Method 2 waits in short IOP delays for a flag. Method 3 sets it. Distinct
    // RPC queues and buffers let the second physical handler run while A waits.
    const uint32_t handlerA[] = {
        0x03e08021u,                 // s0 = original RPC return address
        0x3c080001u, 0x35080450u,   // t0 = flag
        0x8d090000u,                 // loop: lw t1, 0(t0)
        0x15200006u, 0u,            // bne t1, zero, done
        0x24040064u,                 // delay 100 us
        0x0c004065u, 0u,            // jal thbase DelayThread
        0x080040c3u, 0u,            // j loop
        0x3c020001u, 0x34420460u,   // v0 = response A
        0x02000008u, 0u,            // return via saved RPC address
    };
    const uint32_t handlerB[] = {
        0x3c080001u, 0x35080450u,   // method 3: t0 = flag
        0x24090001u, 0xad090000u,   // flag = 1
        0x3c020001u, 0x34420464u,   // v0 = response B
        0x03e00008u, 0u,
    };
    if (!check(iop.writeMemory(0x10300u, handlerA, sizeof(handlerA)) &&
               iop.writeMemory(0x10340u, handlerB, sizeof(handlerB)) &&
               iop.writeMemory(0x10460u, &kResponseA, sizeof(kResponseA)) &&
               iop.writeMemory(0x10464u, &kResponseB, sizeof(kResponseB)),
               "Could not install concurrent RPC handlers")) return 1;

    RpcRequest a{};
    a.sid = kSidA; a.function = 2u; a.receive = {0x800u, 4u};
    const RpcBeginResult begunA = iop.beginRpc(a, std::span<const uint8_t>{});
    if (!check(begunA.kind == RpcBeginResult::Kind::Pending && iop.hasPendingRpc(),
               "Method 2 must suspend without blocking the host")) return 1;
    if (!check(iop.takeRpcCompletions().empty(), "Method 2 completed before progress signal")) return 1;

    RpcRequest b{};
    b.sid = kSidB; b.function = 3u; b.receive = {0x804u, 4u};
    const RpcBeginResult begunB = iop.beginRpc(b, std::span<const uint8_t>{});
    if (!check(begunB.kind != RpcBeginResult::Kind::Error,
               "Method 3 could not enter while method 2 was waiting")) return 1;

    bool completedA = false;
    bool completedB = begunB.kind == RpcBeginResult::Kind::Immediate;
    RpcCompletion resultA{};
    RpcCompletion resultB{};
    for (unsigned step = 0; step < 1000u && (!completedA || !completedB); ++step)
    {
        iop.runEeCycles(10000u);
        for (RpcCompletion &completion : iop.takeRpcCompletions())
        {
            if (completion.ticket == begunA.ticket)
            {
                if (!check(!completedA, "Method 2 completed twice")) return 1;
                completedA = true;
                resultA = std::move(completion);
            }
            else if (begunB.kind == RpcBeginResult::Kind::Pending && completion.ticket == begunB.ticket)
            {
                if (!check(!completedB, "Method 3 completed twice")) return 1;
                completedB = true;
                resultB = std::move(completion);
            }
            else if (!check(false, "Unknown RPC completion ticket")) return 1;
        }
    }
    if (!completedA || !completedB || iop.hasPendingRpc())
    {
        uint32_t flag = 0u;
        (void)iop.readMemory(0x10450u, &flag, sizeof(flag));
        const auto snapshot = iop.debugSnapshot();
        std::cerr << "completedA=" << completedA << " completedB=" << completedB
                  << " pending=" << iop.hasPendingRpc() << " flag=" << flag
                  << " cycles=" << snapshot.emulatorCycles
                  << " threads=" << snapshot.emulatorThreads << '\n';
    }
    if (!check(completedA && completedB && !iop.hasPendingRpc(),
               "Both RPC methods must complete after the progress signal")) return 1;
    if (!check(resultA.error == 0 && resultA.reply.size() >= 4u &&
               std::memcmp(resultA.reply.data(), &kResponseA, 4u) == 0,
               "Method 2 reply was not preserved")) return 1;
    if (begunB.kind == RpcBeginResult::Kind::Pending &&
        !check(resultB.error == 0 && resultB.reply.size() >= 4u &&
               std::memcmp(resultB.reply.data(), &kResponseB, 4u) == 0,
               "Method 3 reply was not preserved")) return 1;
    if (!check(iop.takeRpcCompletions().empty(), "Completed RPC was delivered again")) return 1;

    // Cancellation must retire a leased IOP thread and publish exactly one
    // error result. A late wakeup must not resurrect the canceled request.
    constexpr uint32_t zero = 0u;
    if (!check(iop.writeMemory(0x10450u, &zero, sizeof(zero)),
               "Could not reset progress flag")) return 1;
    const RpcBeginResult canceled = iop.beginRpc(a, std::span<const uint8_t>{});
    if (!check(canceled.kind == RpcBeginResult::Kind::Pending,
               "Cancellation fixture did not begin")) return 1;
    iop.runEeCycles(10000u);
    iop.cancelRpc(canceled.ticket);
    const auto canceledCompletions = iop.takeRpcCompletions();
    if (!check(canceledCompletions.size() == 1u &&
               canceledCompletions.front().ticket == canceled.ticket &&
               canceledCompletions.front().error != 0 &&
               canceledCompletions.front().reply.empty() && !iop.hasPendingRpc(),
               "Cancel must report one error without a reply")) return 1;
    iop.runEeCycles(100000u);
    if (!check(iop.takeRpcCompletions().empty(),
               "Canceled RPC was delivered again")) return 1;
    std::cout << "Concurrent IOP RPC: method 3 released method 2 once\n";
    if (!testInterruptControlLifecycle())
        return 1;
    std::cout << "IOP interrupt control lifecycle: cancel/slice/yield preserved callbacks\n";
    return 0;
}
