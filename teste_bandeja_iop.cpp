#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/imports/iop_cdvd.h"
#include "ps2x/iop/iop_host.h"
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace ps2x::iop;
using namespace ps2x::iop::detail;

class DiscHost final : public IopHost {
public:
    bool readGuest(uint32_t, void *, size_t) const override { return false; }
    bool writeGuest(uint32_t, const void *, size_t) override { return false; }
    bool zeroGuest(uint32_t, size_t) override { return false; }
    bool normalizeGuestAddress(uint32_t, uint32_t &) const override { return false; }
    uint32_t allocateIopHandle(IopHandleKind) override { return 1; }
    uint32_t allocateGuest(uint32_t, uint32_t) override { return 0; }
    void freeGuest(uint32_t) override {}
    void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
    std::string hostPath(HostPathKind kind) const override { return kind == HostPathKind::CdImage ? "test.iso" : ""; }
    std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
    uint64_t openHostFile(std::string_view) override { ++opens; return 1; }
    bool hostFileSize(uint64_t, uint64_t &size) const override { size = 2048; return true; }
    bool readHostFile(uint64_t, uint64_t offset, void *destination, size_t size, size_t &bytesRead) override {
        if (offset != 0 || size > 2048) { bytesRead = 0; return false; }
        ++reads; std::memset(destination, 0x5a, size); bytesRead = size; return true;
    }
    void closeHostFile(uint64_t) override { ++closes; }
    int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
    bool hasGuestFunction(uint32_t) const override { return false; }
    bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
    void log(LogLevel, std::string_view) override {}
    unsigned opens = 0, reads = 0, closes = 0;
};

int main() try {
    DiscHost host;
    IopMemory memory;
    IopKernel kernel(memory);
    IopCdvd cdvd(host, memory, kernel);
    constexpr uint32_t output = 0x10000, data = 0x11000;
    const auto require = [](bool okay, const char *message) { if (!okay) throw std::runtime_error(message); };
    const auto call = [&](uint16_t ordinal, uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0) {
        IopCpuState cpu{}; cpu.gpr[4] = a0; cpu.gpr[5] = a1; cpu.gpr[6] = a2;
        require(cdvd.dispatchImport(ordinal, cpu), "Importacao nao atendida"); return cpu.gpr[2];
    };
    const auto check = [&](uint32_t expected) {
        memory.write8(output - 1, 0xa5); memory.write8(output + 4, 0x5a);
        require(call(14, 2, output) == 1 && memory.read32(output) == expected, "Latch de mudanca incorreto");
        require(memory.read8(output - 1) == 0xa5 && memory.read8(output + 4) == 0x5a, "Escrita excedeu quatro bytes");
    };
    require(call(28) == 0x0a && call(12) == 0x14 && call(13) == 2, "Disco inicial indisponivel");
    check(1); check(0);
    require(memory.zeroRam(data, 2048), "Destino do teste fora da RAM");
    require(call(6, 0, 1, data) == 1 && memory.read8(data) == 0x5a, "Leitura inicial falhou");
    memory.write32(output, 0x12345678);
    require(call(14, 0, output) == 1 && memory.read32(output) == 0x12345678, "Open alterou traychk");
    require(host.closes == 1, "Open nao fechou imagem anterior");
    require(call(28) == 1 && call(12) == 0 && call(13) == 6, "Estado aberto inconsistente");
    memory.write8(data, 0xcc);
    require(call(6, 0, 1, data) == 0 && call(8) == 0x11, "Leitura com bandeja aberta aceita");
    require(host.reads == 1 && memory.read8(data) == 0xcc, "Bandeja aberta acessou disco ou destino");
    require(call(7, 10) == 0 && call(5) == 0, "Seek/Standby com bandeja aberta aceitos");
    require(call(14, 2, 0) == 0 && call(14, 2, IopMemory::RamSize - 2) == 0, "Ponteiro de check invalido aceito");
    check(1); check(0);
    require(call(14, 0) == 1, "Repetir open falhou"); check(0);
    require(call(14, 1, 0xffffffff) == 1, "Close tentou usar traychk");
    require(call(28) == 0x0a && call(12) == 0x14 && call(13) == 2, "Close nao restaurou disco");
    check(1); check(0);
    require(call(6, 0, 1, data) == 1 && host.opens == 2 && host.reads == 2 && call(8) == 0, "Leitura apos close falhou");
    require(call(14, 1) == 1, "Repetir close falhou"); check(0);
    require(call(14, 3, output) == 0 && call(28) == 0x0a, "Modo invalido alterou bandeja"); check(0);
    require(call(14, 0) == 1 && call(14, 1) == 1, "Ciclo de bandeja falhou"); check(1); check(0);
    cdvd.reset(); require(call(28) == 0x0a, "Reset nao restaurou bandeja"); check(1); check(0);
    std::cout << "PASS: bandeja open/close/check, latch consumivel, estados coerentes, leitura bloqueada/retomada, limites e reset.\n";
} catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
}
