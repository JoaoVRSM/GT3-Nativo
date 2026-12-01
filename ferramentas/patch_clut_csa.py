import os

path = r'PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp'
with open(path, 'rb') as f:
    data = f.read()

p1_old = b'''        if (tex0.csm == 0u)
        {
            const uint32_t sourceIndex = swizzleClutIndexCSM1(entry);
            sourceX = sourceIndex & 0x0Fu;
            sourceY = sourceIndex >> 4u;
        }
        else
        {
            sourceWidth = texclut.cbw != 0u ? static_cast<uint32_t>(texclut.cbw) : 1u;
            sourceX = (static_cast<uint32_t>(texclut.cou) << 4u) + entry;
            sourceY = static_cast<uint32_t>(texclut.cov);
        }

        uint32_t raw = ReadTextureVramUnlocked(tex0.cpsm, tex0.cbp, sourceWidth, sourceX, sourceY);
        // Experimento opt-in: o GS le a CLUT CSM1 em ordem linear de palavras da
        // VRAM (como o PCSX2), sem passar pelo swizzle de coluna do PSMCT32.
        // T4 nao troca os bits 3/4; T8 troca (entradas 8-15 <-> 16-23).
        static const bool clutRaw = std::getenv("GT3_GS_CLUT_RAW") != nullptr;
        if (clutRaw && tex0.csm == 0u && m_vram)
        {
            const uint32_t word = fourBit ? entry : swizzleClutIndexCSM1(entry);'''

p1_new = b'''        const uint32_t vramEntry = (fourBit ? destinationBase : 0u) + entry;
        if (tex0.csm == 0u)
        {
            const uint32_t sourceIndex = swizzleClutIndexCSM1(vramEntry);
            sourceX = sourceIndex & 0x0Fu;
            sourceY = sourceIndex >> 4u;
        }
        else
        {
            sourceWidth = texclut.cbw != 0u ? static_cast<uint32_t>(texclut.cbw) : 1u;
            sourceX = (static_cast<uint32_t>(texclut.cou) << 4u) + vramEntry;
            sourceY = static_cast<uint32_t>(texclut.cov);
        }

        uint32_t raw = ReadTextureVramUnlocked(tex0.cpsm, tex0.cbp, sourceWidth, sourceX, sourceY);
        // Experimento opt-in: o GS le a CLUT CSM1 em ordem linear de palavras da
        // VRAM (como o PCSX2), sem passar pelo swizzle de coluna do PSMCT32.
        // T4 nao troca os bits 3/4; T8 troca (entradas 8-15 <-> 16-23).
        static const bool clutRaw = std::getenv("GT3_GS_CLUT_RAW") != nullptr;
        if (clutRaw && tex0.csm == 0u && m_vram)
        {
            const uint32_t word = fourBit ? vramEntry : swizzleClutIndexCSM1(vramEntry);'''

p2_old = b'''        if (bankEmpty)
        {
            const uint32_t vramIndex = swizzleClutIndexCSM1(sourceIndex);'''

p2_new = b'''        if (bankEmpty)
        {
            const uint32_t vramIndex = swizzleClutIndexCSM1(clutBase + sourceIndex);'''

p3_old = b'''                    std::cerr << " source=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(i);
                        const uint32_t source = ReadTextureVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                                                                         vramIndex & 0x0Fu, vramIndex >> 4u);
                        std::cerr << (i == 0u ? "" : ",") << source;
                    }
                    // A CLUT load is allowed to observe an older texture-page
                    // snapshot until TEXFLUSH.  Emit the canonical local-memory
                    // view as well, so the race trace can distinguish a missing
                    // upload from an intentionally cached texture read.
                    std::cerr << " raw=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(i);'''

p3_new = b'''                    std::cerr << " source=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(base + i);
                        const uint32_t source = ReadTextureVramUnlocked(ctx.tex0.cpsm, ctx.tex0.cbp, 1u,
                                                                         vramIndex & 0x0Fu, vramIndex >> 4u);
                        std::cerr << (i == 0u ? "" : ",") << source;
                    }
                    // A CLUT load is allowed to observe an older texture-page
                    // snapshot until TEXFLUSH.  Emit the canonical local-memory
                    // view as well, so the race trace can distinguish a missing
                    // upload from an intentionally cached texture read.
                    std::cerr << " raw=";
                    for (uint32_t i = 0; i < 16u; ++i)
                    {
                        const uint32_t vramIndex = swizzleClutIndexCSM1(base + i);'''

def rep(text, old, new):
    old_crlf = old.replace(b'\n', b'\r\n')
    new_crlf = new.replace(b'\n', b'\r\n')
    if old_crlf in text:
        print('Found CRLF pattern!')
        return text.replace(old_crlf, new_crlf, 1)
    elif old in text:
        print('Found LF pattern!')
        return text.replace(old, new, 1)
    else:
        print('Pattern NOT found!')
        return text

data = rep(data, p1_old, p1_new)
data = rep(data, p2_old, p2_new)
data = rep(data, p3_old, p3_new)

with open(path, 'wb') as f:
    f.write(data)
print('Done!')
