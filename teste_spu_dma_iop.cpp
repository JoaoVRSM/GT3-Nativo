#include "emulator/core/iop_memory.h"
#include <cstdlib>
#include <iostream>

int main()
{
    using ps2x::iop::detail::IopMemory;
    const auto check = [](bool ok, const char *msg)
    {
        if (!ok)
        {
            std::cerr << "FALHA: " << msg << std::endl;
            std::exit(1);
        }
    };

    IopMemory memory;

    // Test 1: SPU0 DMA write sequence (IOP RAM -> SPU2 RAM at TSA)
    // Channel 4 SPU0: MADR=0x1F8010C0, BCR=0x1F8010C4, CHCR=0x1F8010C8
    constexpr uint32_t kSpu0Madr = 0x1F8010C0u;
    constexpr uint32_t kSpu0Bcr = 0x1F8010C4u;
    constexpr uint32_t kSpu0Chcr = 0x1F8010C8u;

    const uint32_t testIopBuffer = 0x00090000u;
    const uint32_t pattern0 = 0x12345678u;
    const uint32_t pattern1 = 0x9ABCDEF0u;
    memory.write32(testIopBuffer, pattern0);
    memory.write32(testIopBuffer + 4u, pattern1);

    // Set Core 0 TSA = 0x02800 halfwords (byte offset 0x05000 in SPU2 RAM)
    memory.write16(0x1F9001A8u, 0x0000u);
    memory.write16(0x1F9001AAu, 0x2800u);
    memory.write16(0x1F90019Au, 0xC020u);

    memory.write32(kSpu0Madr, testIopBuffer);
    // 64 words per block, 4 blocks = 256 words = 1024 bytes
    memory.write32(kSpu0Bcr, 64u | (4u << 16u));
    // PS2 DMAC CHCR: bit 24 = start, bit 0 = 1 (Main RAM -> Device)
    memory.write32(kSpu0Chcr, (1u << 24u) | 1u);

    auto dma0 = memory.takeDmaStart();
    check(dma0.has_value(), "SPU0 DMA start nao disparado");
    check(dma0->iopAddress == testIopBuffer, "SPU0 MADR incorreto");
    check(dma0->spuAddress == 0x05000u, "SPU0 TSA byte address incorreto");
    check(dma0->sizeBytes == 1024u, "SPU0 sizeBytes incorreto");
    check(!dma0->secondCore, "SPU0 secondCore deveria ser falso");
    check(dma0->toSpu, "SPU0 toSpu deveria ser verdadeiro");
    check(!dma0->isAutoDma, "SPU0 ADMA deveria estar desligado");
    check(dma0->irq == 0x24, "SPU0 IRQ incorreto");
    check(memory.spu2Ram().size() == IopMemory::Spu2RamSize, "SPU2 RAM deveria ter 2 MiB");

    uint32_t spuWord0 = static_cast<uint32_t>(memory.spu2Ram()[0x05000u]) |
                        (static_cast<uint32_t>(memory.spu2Ram()[0x05001u]) << 8u) |
                        (static_cast<uint32_t>(memory.spu2Ram()[0x05002u]) << 16u) |
                        (static_cast<uint32_t>(memory.spu2Ram()[0x05003u]) << 24u);
    check(spuWord0 == pattern0, "SPU2 RAM nao recebeu payload DMA no offset TSA");

    // Second call should return empty (consumed)
    check(!memory.takeDmaStart().has_value(), "takeDmaStart deveria estar vazio");

    // Test 2: SPU1 DMA read sequence (Device -> IOP RAM)
    constexpr uint32_t kSpu1Madr = 0x1F801500u;
    constexpr uint32_t kSpu1Bcr = 0x1F801504u;
    constexpr uint32_t kSpu1Chcr = 0x1F801508u;

    const uint32_t testIopBuffer1 = 0x000A0000u;
    memory.write16(0x1F9005A8u, 0x0000u);
    memory.write16(0x1F9005AAu, 0x2800u);
    memory.write32(kSpu1Madr, testIopBuffer1);
    memory.write32(kSpu1Bcr, 32u | (2u << 16u));
    // Bit 0 = 0 (Device -> Main RAM)
    memory.write32(kSpu1Chcr, (1u << 24u));

    auto dma1 = memory.takeDmaStart();
    check(dma1.has_value(), "SPU1 DMA start nao disparado");
    check(dma1->iopAddress == testIopBuffer1, "SPU1 MADR incorreto");
    check(dma1->sizeBytes == 256u, "SPU1 sizeBytes incorreto");
    check(dma1->secondCore, "SPU1 secondCore deveria ser verdadeiro");
    check(!dma1->toSpu, "SPU1 toSpu deveria ser falso");
    check(dma1->irq == 0x28, "SPU1 IRQ incorreto");
    check(memory.read32(testIopBuffer1) == pattern0, "SPU1 DMA read deveria copiar da SPU2 RAM para IOP RAM");

    // Test 2b: Manual FIFO write via SPUDATA (0x1F9001AC) auto-increments TSA
    memory.write16(0x1F9001A8u, 0x0001u);
    memory.write16(0x1F9001AAu, 0x0000u); // halfword 0x10000 = byte 0x20000
    memory.write16(0x1F9001ACu, 0xBEEFu);
    memory.write16(0x1F9001ACu, 0xCAFEu);
    check(memory.spu2Ram()[0x20000u] == 0xEFu && memory.spu2Ram()[0x20001u] == 0xBEu,
          "SPUDATA primeira escrita falhou");
    check(memory.spu2Ram()[0x20002u] == 0xFEu && memory.spu2Ram()[0x20003u] == 0xCAu,
          "SPUDATA nao auto-incrementou TSA");

    // Drain any queued reg writes from above
    while (memory.takeSpu2RegWrite().has_value())
    {
    }
    while (memory.takeSpu2RamWrite().has_value())
    {
    }

    // Test 3: Key-ON / Key-OFF events on SPU2 hardware registers
    // Core 0 Key-ON: KONL=0x1F9001A0 (voices 0..15), KONH=0x1F9001A2 (voices 16..23)
    memory.write16(0x1F9001A0u, 0x0005u); // Key on voices 0 and 2
    auto key0 = memory.takeKeyOnEvent();
    check(key0.has_value(), "Key-ON Core 0 KONL nao disparado");
    check(key0->voiceMask == 0x00000005u, "Voice mask Core 0 KONL incorreta");
    check(!key0->secondCore, "Key-ON Core 0 secondCore incorreto");
    check(!memory.takeKeyOnEvent().has_value(), "takeKeyOnEvent deveria estar vazio");

    memory.write16(0x1F9005A2u, 0x0003u); // Core 1 KONH voices 16 and 17
    auto key1 = memory.takeKeyOnEvent();
    check(key1.has_value(), "Key-ON Core 1 KONH nao disparado");
    check(key1->voiceMask == 0x00030000u, "Voice mask Core 1 KONH incorreta");
    check(key1->secondCore, "Key-ON Core 1 secondCore incorreto");

    memory.write16(0x1F9001A4u, 0x0004u); // Core 0 KOFFL voice 2
    auto koff0 = memory.takeKeyOffEvent();
    check(koff0.has_value() && koff0->voiceMask == 0x0004u && !koff0->secondCore,
          "Key-OFF Core 0 KOFFL incorreto");

    // Test 4: SPU2 Voice parameters (VOLL, VOLR, PITCH, SSA, LSAX)
    memory.write32(0x1F900000u, 0x3FFFu | (0x1FFFu << 16u));
    memory.write32(0x1F900004u, 0x1000u); // 4096 = 1.0x pitch
    memory.write16(0x1F9001C0u, 0x0000u);
    memory.write16(0x1F9001C2u, 0x2800u);
    auto params0 = memory.getSpuVoiceParams(0, false);
    check(params0.volL == 0x3FFFu, "Voice 0 volL incorreto");
    check(params0.volR == 0x1FFFu, "Voice 0 volR incorreto");
    check(params0.pitch == 0x1000u, "Voice 0 pitch incorreto");
    check(params0.ssaByteAddr == 0x05000u, "Voice 0 SSA byte address incorreto");
    check(params0.volume >= 0.99f && params0.volume <= 1.01f, "Voice 0 volume float incorreto");
    check(params0.pitchRatio >= 0.99f && params0.pitchRatio <= 1.01f, "Voice 0 pitchRatio float incorreto");

    memory.write32(0x1F900420u, 0x2000u | (0x2000u << 16u));
    memory.write32(0x1F900424u, 0x0800u); // 2048 = 0.5x pitch
    auto params2 = memory.getSpuVoiceParams(2, true);
    check(params2.volL == 0x2000u, "Voice 2 Core 1 volL incorreto");
    check(params2.pitch == 0x0800u, "Voice 2 Core 1 pitch incorreto");
    check(params2.pitchRatio >= 0.49f && params2.pitchRatio <= 0.51f, "Voice 2 Core 1 pitchRatio float incorreto");
    check(params2.volume >= 0.49f && params2.volume <= 0.51f, "Voice 2 Core 1 volume float incorreto");

    std::cout << "PASS: SPU0/SPU1 DMA (CHCR bit0=1->toSpu), SPU2 RAM 2MiB, SPUDATA FIFO, KON/KOFF (0x1A0..0x1A6) e parametros de voz validados com sucesso.\n";
    return 0;
}
