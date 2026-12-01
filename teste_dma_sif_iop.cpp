#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/iop_emulator.h"
#include "emulator/services/iop_rpc.h"
#include "iop_compat_test_support.h"
#include <iostream>

using namespace ps2x::iop;
using namespace ps2x::iop::detail;
using iop_test::require;

static uint32_t jal(uint32_t target) { return 0x0c000000u | (target >> 2); }
static uint32_t move(unsigned to, unsigned from) { return (from << 21) | (to << 11) | 0x21; }
static void li(std::vector<uint32_t> &out, unsigned reg, uint32_t value) {
    out.push_back(0x3c000000u | (reg << 16) | (value >> 16));
    out.push_back(0x34000000u | (reg << 21) | (reg << 16) | (value & 65535));
}
static void words(iop_test::Irx &image, uint32_t offset, const std::vector<uint32_t> &values) {
    for (uint32_t word : values) { image.words(offset, {word}); offset += 4; }
}

static void testBridge() {
    iop_test::Host host;
    IopMemory memory;
    IopKernel kernel(memory);
    IopRpcBridge rpc(host, memory, kernel);
    constexpr uint32_t source = 0x2000, descriptor = 0x2100, destination = 0x800;
    for (uint32_t i = 0; i < 32; ++i) memory.write8(source + i, static_cast<uint8_t>(i ^ 0xa5));
    memory.write32(descriptor, source); memory.write32(descriptor + 4, destination);
    memory.write32(descriptor + 8, 32); memory.write32(descriptor + 12, 0);
    IopCpuState cpu{}; cpu.gpr[4] = descriptor; cpu.gpr[5] = 1; cpu.gpr[6] = 0x12340;
    cpu.gpr[7] = 0x56780; cpu.gpr[28] = 0x9abc0;
    require(rpc.dispatchSifManImport(32, cpu) && cpu.gpr[2] != 0, "DMAIntr nao retornou ID de transferencia");
    for (uint32_t i = 0; i < 32; ++i) require(host.guest[destination + i] == (i ^ 0xa5), "Bytes DMA incorretos");
    const auto callback = rpc.takeDmaCompletionCallback();
    require(callback && callback->address == 0x12340 && callback->argument == 0x56780 && callback->gp == 0x9abc0,
            "Callback perdeu endereco, argumento ou GP");
    require(!rpc.takeDmaCompletionCallback(), "Callback duplicado");
    host.fill(destination, 32);
    memory.write32(descriptor + 16, source); memory.write32(descriptor + 20, static_cast<uint32_t>(host.guest.size() - 2));
    memory.write32(descriptor + 24, 32); memory.write32(descriptor + 28, 0);
    cpu.gpr[5] = 2;
    require(rpc.dispatchSifManImport(32, cpu) && cpu.gpr[2] == 0, "Cadeia DMA invalida aceita");
    require(host.guest[destination] == 0xcc && !rpc.takeDmaCompletionCallback(), "Falha DMA copiou parcialmente ou agendou callback");
    cpu.gpr[5] = 1;
    require(rpc.dispatchSifManImport(7, cpu) && cpu.gpr[2] != 0 && !rpc.takeDmaCompletionCallback(), "DMA comum agendou callback");
    cpu.gpr[6] = 0;
    require(rpc.dispatchSifManImport(32, cpu) && cpu.gpr[2] != 0 && !rpc.takeDmaCompletionCallback(), "DMAIntr NULL divergiu de DMA comum");
    cpu.gpr[6] = 0x12340;
    require(rpc.dispatchSifManImport(32, cpu), "DMAIntr nao atendida"); rpc.reset();
    require(!rpc.takeDmaCompletionCallback(), "Reset manteve callback antigo");
}

static void testInterruptAndWakeup() {
    constexpr uint32_t base = 0x10000, sid = 0xf00dd00d, gp = 0x13579bdf;
    constexpr uint32_t sif = base + 0x114, suspend = base + 0x154, resume = suspend + 8;
    constexpr uint32_t getThread = base + 0x194, sleep = getThread + 8, wakeup = sleep + 8;
    constexpr uint32_t regRpc = base + 0x1d4, handler = base + 0x300, callback = base + 0x500;
    constexpr uint32_t state = base + 0x600, descriptor = base + 0x640, source = base + 0x680;
    iop_test::Host host;
    IopEmulator emulator(host);
    iop_test::Irx image(base, 0x1000);
    std::vector<uint32_t> entry{0x27bdffe0, 0xafbf001c};
    li(entry, 28, gp); li(entry, 4, base + 0x840); li(entry, 5, sid);
    li(entry, 6, handler); li(entry, 7, base + 0x800);
    entry.insert(entry.end(), {0xafa00010, 0xafa00014, 0xafa00018, jal(regRpc), 0,
        0x8fbf001c, 0x00001021, 0x27bd0020, 0x03e00008, 0});
    words(image, 0, entry);
    image.words(0x100, {0x41e00000, 0, 0x0101, 0x6d666973, 0x00006e61, 0x03e00008, 0x24000020, 0, 0});
    image.words(0x140, {0x41e00000, 0, 0x0101, 0x72746e69, 0x006e616d,
        0x03e00008, 0x24000011, 0x03e00008, 0x24000012, 0, 0});
    image.words(0x180, {0x41e00000, 0, 0x0101, 0x61626874, 0x00006573,
        0x03e00008, 0x24000014, 0x03e00008, 0x24000018, 0x03e00008, 0x24000019, 0, 0});
    image.words(0x1c0, {0x41e00000, 0, 0x0101, 0x63666973, 0x0000646d, 0x03e00008, 0x24000011, 0, 0});
    std::vector<uint32_t> code{0x27bdffe0, 0xafbf001c, 0xafb00018, 0xafb20014};
    li(code, 18, state);
    code.insert(code.end(), {jal(getThread), 0, move(16, 2), 0xae420010, 0x27a40010, jal(suspend), 0});
    li(code, 4, descriptor); li(code, 5, 1); li(code, 6, callback);
    code.insert(code.end(), {move(7, 16), jal(sif), 0, 0xae420018, 0x240803e8,
        0x2508ffff, 0x1500fffe, 0, // 1000 loop iterations while interrupts disabled
        0x8e490000, 0, 0xae49000c, // snapshot callback count before resume
        0x8fa40010, 0, jal(resume), 0, jal(sleep), 0,
        0x8e490000, 0, 0xae490008, // proof SleepThread returned after callback wakeup
        move(2, 18), 0x8fbf001c, 0x8fb00018, 0x8fb20014, 0x27bd0020, 0x03e00008, 0});
    words(image, 0x300, code);
    std::vector<uint32_t> cb{0x27bdfff0, 0xafbf000c}; li(cb, 8, state);
    cb.insert(cb.end(), {0x8d090000, 0, 0x25290001, 0xad090000, 0xad1c0004, 0xad040014,
        jal(wakeup), 0, 0x8fbf000c, 0x27bd0010, 0x03e00008, 0});
    words(image, 0x500, cb);
    image.words(0x640, {source, 0x800, 32, 0});
    image.words(0x680, {0x01234567, 0x89abcdef, 1, 2, 3, 4, 5, 6});
    image.install(host);
    const auto loaded = emulator.loadModuleBuffer(0x1000, nullptr, 0);
    require(loaded.handled && loaded.moduleId > 0, "Fixture IRX nao carregou");
    require(emulator.hasRpcServer(sid), "Fixture RPC nao registrou");
    RpcRequest request{}; request.sid = sid; request.function = 3; request.receive = {0x900, 28};
    const auto result = emulator.handleRpc(request);
    require(result.handled && result.signalCompletion, "DMAIntr nao permitiu concluir RPC");
    require(host.word(0x900) == 1, "Callback nao executou exatamente uma vez");
    require(host.word(0x904) == gp, "Callback perdeu GP original");
    require(host.word(0x908) == 1, "SleepThread nao retomou apos WakeupThread");
    require(host.word(0x90c) == 0, "Callback executou antes de CpuResumeIntr");
    require(host.word(0x910) != 0 && host.word(0x910) == host.word(0x914), "Callback perdeu argumento ID do thread");
    require(host.word(0x918) != 0, "DMAIntr retornou ID zero");
    require(host.word(0x800) == 0x01234567 && host.word(0x804) == 0x89abcdef, "DMA para EE nao copiou bytes reais");
}

int main() try {
    testBridge(); testInterruptAndWakeup();
    std::cout << "PASS: DMAIntr copia real, falhas atomicas, callback unico, argumento/GP, adiamento de interrupcao e WakeupThread/SleepThread.\n";
} catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n'; return 1;
}
