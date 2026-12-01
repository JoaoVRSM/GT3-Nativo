#include "emulator/core/iop_memory.h"
#include <stdexcept>
#include <iostream>

int main() {
    using ps2x::iop::detail::IopMemory;
    const auto check = [](bool ok) { if (!ok) throw std::runtime_error("Falha no teste de heap IOP"); };
    IopMemory memory;
    const auto capacity = IopMemory::HeapLimit - IopMemory::HeapBase;
    auto all = memory.allocate(capacity, 16);
    check(all == IopMemory::HeapBase && memory.maxFreeMemory() == 0);
    check(memory.freeAllocation(all) && memory.maxFreeMemory() == capacity);
    auto first = memory.allocate(4096, 16);
    auto second = memory.allocate(4096, 16);
    memory.write32(second, 0x12345678);
    check(first == all && second == first + 4096);
    check(memory.freeAllocation(first));
    auto reused = memory.allocate(2048, 256);
    check(reused == first && reused % 256 == 0 && memory.read32(second) == 0x12345678);
    check(memory.allocate(16, 16, second) == 0);
    check(memory.allocate(0xffffffffu, 16) == 0);
    check(memory.freeAllocation(second) && memory.freeAllocation(reused));
    check(memory.maxFreeMemory() == capacity);
    std::cout << "PASS: heap cheio/liberado, reutilizacao, alinhamento, nao sobreposicao e tamanho invalido.\n";
}
