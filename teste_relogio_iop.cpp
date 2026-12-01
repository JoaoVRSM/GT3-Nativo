#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/imports/iop_cdvd.h"
#include "iop_compat_test_support.h"
#include <iostream>
#include <stdexcept>

int main() {
    using namespace ps2x::iop::detail;
    iop_test::Host host;
    IopMemory memory;
    IopKernel kernel(memory);
    IopCdvd cdvd(host, memory, kernel);
    IopCpuState cpu{};
    constexpr uint32_t address = 0x10000;
    memory.write8(address - 1, 0xa5);
    memory.write8(address + 8, 0x5a);
    cpu.gpr[4] = address;
    if (!cdvd.dispatchImport(24, cpu) || cpu.gpr[2] != 1)
        throw std::runtime_error("ReadClock nao retornou sucesso");
    if (memory.read8(address) != 0 || memory.read8(address + 4) != 0)
        throw std::runtime_error("Status ou padding incorreto");
    const auto readBcd = [&](uint32_t offset) {
        const auto b = memory.read8(address + offset);
        if ((b & 15) > 9 || (b >> 4) > 9)
            throw std::runtime_error("Formato BCD invalido");
        return (b >> 4) * 10 + (b & 15);
    };
    if (readBcd(1) > 60 || readBcd(2) > 59 || readBcd(3) > 23 ||
        readBcd(5) < 1 || readBcd(5) > 31 || readBcd(6) < 1 || readBcd(6) > 12)
        throw std::runtime_error("Campos fora dos limites");
    (void)readBcd(7);
    if (memory.read8(address - 1) != 0xa5 || memory.read8(address + 8) != 0x5a)
        throw std::runtime_error("Escrita ultrapassou oito bytes");
    for (auto invalid : {0u, IopMemory::RamSize - 4}) {
        cpu.gpr[4] = invalid;
        if (!cdvd.dispatchImport(24, cpu) || cpu.gpr[2] != 0)
            throw std::runtime_error("Ponteiro invalido foi aceito");
    }
    std::cout << "PASS: RTC BCD, campos validos, oito bytes e ponteiros invalidos.\n";
}
