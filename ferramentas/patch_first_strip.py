import os

path = 'PS2Recomp/ps2xRuntime/src/lib/gs/gs_cpu_backend.cpp'
with open(path, 'r', encoding='utf-8') as f:
    c = f.read()

old_code = """        const bool firstStrip = tex.tbp0 == 0u && ctx.frame.fbmsk == 0xFFFFFF00u &&
                                std::abs(stripX - ofx) <= 1 && std::abs(stripY - ofy) <= 1;"""

new_code = """        const bool firstStrip = ctx.frame.fbmsk == 0xFFFFFF00u &&
                                std::abs(stripX - ofx) <= 1 && std::abs(stripY - ofy) <= 1;"""

if old_code not in c:
    print("ERROR: old_code not found!")
    exit(1)

c = c.replace(old_code, new_code, 1)

# Also use ReadVramUnlocked instead of ReadTextureVramUnlocked for snapshot to guarantee reading fresh VRAM
old_read = "ReadTextureVramUnlocked(GS_PSM_CT32, sourceBase, 10u, x, y);"
new_read = "ReadVramUnlocked(GS_PSM_CT32, sourceBase, 10u, x, y);"

if old_read not in c:
    print("ERROR: old_read not found!")
    exit(1)

c = c.replace(old_read, new_read, 1)

with open(path, 'w', encoding='utf-8') as f:
    f.write(c)

print("SUCCESS: firstStrip condition and ReadVramUnlocked updated!")
