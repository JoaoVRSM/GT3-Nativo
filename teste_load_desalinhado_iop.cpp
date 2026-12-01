#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_memory.h"

#include <cstdint>
#include <initializer_list>
#include <iostream>

using ps2x::iop::detail::IopCpuCore;
using ps2x::iop::detail::IopCpuState;
using ps2x::iop::detail::IopMemory;

static uint32_t instruction(uint32_t opcode, uint32_t base, uint32_t target, uint32_t offset)
{
    return (opcode << 26u) | (base << 21u) | (target << 16u) | (offset & 0xffffu);
}

int main()
{
    for (uint32_t offset = 0; offset < 4u; ++offset)
        for (bool reverse : {false, true})
        {
            IopMemory memory;
            IopCpuCore core(memory);
            IopCpuState cpu;
            cpu.pc = 0x100u;
            cpu.gpr[4] = 0x201u + offset;
            cpu.gpr[5] = 0x300u;
            cpu.gpr[8] = 0xdeadbeefu;
            for (uint32_t index = 0; index < 12u; ++index)
                memory.write8(0x200u + index, static_cast<uint8_t>(0x11u + index * 0x13u));

            const uint32_t lwr = instruction(0x26u, 4u, 8u, 0u);
            const uint32_t lwl = instruction(0x22u, 4u, 8u, 3u);
            memory.write32(0x100u, reverse ? lwl : lwr);
            memory.write32(0x104u, reverse ? lwr : lwl);
            memory.write32(0x108u, 0u);
            memory.write32(0x10cu, instruction(0x2bu, 5u, 8u, 0u));
            for (uint32_t step = 0; step < 4u; ++step)
                if (!core.executeInstruction(cpu))
                    return 1;
            for (uint32_t byte = 0; byte < 4u; ++byte)
                if (memory.read8(0x300u + byte) != memory.read8(cpu.gpr[4] + byte))
                {
                    std::cerr << "LWL/LWR falhou: alinhamento=" << offset
                              << " ordem_invertida=" << reverse << " byte=" << byte << '\n';
                    return 1;
                }
        }
    std::cout << "LWL/LWR combinado: 8 casos passaram\n";
}
