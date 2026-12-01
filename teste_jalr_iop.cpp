#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_memory.h"

#include <cstdint>
#include <iostream>

using ps2x::iop::detail::IopCpuCore;
using ps2x::iop::detail::IopCpuState;
using ps2x::iop::detail::IopMemory;

int main()
{
    for (uint32_t destination : {8u, 31u})
    {
        IopMemory memory;
        IopCpuCore core(memory);
        IopCpuState cpu;
        cpu.pc = 0x100u;
        cpu.gpr[destination] = 0x200u;
        // jalr $destination, $destination followed by a delay-slot nop.
        memory.write32(0x100u, (destination << 21u) | (destination << 11u) | 9u);
        memory.write32(0x104u, 0u);
        if (!core.executeInstruction(cpu) || !core.executeInstruction(cpu) ||
            cpu.pc != 0x200u || cpu.gpr[destination] != 0x108u)
        {
            std::cerr << "JALR rd=rs falhou para registrador " << destination << '\n';
            return 1;
        }
    }
    std::cout << "JALR rd=rs: 2 casos passaram\n";
}
