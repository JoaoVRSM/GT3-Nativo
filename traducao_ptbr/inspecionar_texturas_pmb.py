import struct
import zlib
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")


def find_menu_br_files():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

    def get_str(off):
        p = off & 0xFFFFFF
        end = vol_toc.index(b"\xff", p)
        return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

    res = {}
    cnt = struct.unpack_from("<I", vol_toc, 0x14 + 4)[0]
    for i in range(cnt):
        c = struct.unpack_from("<I", vol_toc, 0x14 + 8 + i * 4)[0]
        if c == 0:
            continue
        if get_str(struct.unpack_from("<I", vol_toc, c)[0] & 0xFFFFFF) == "menu":
            mc = struct.unpack_from("<I", vol_toc, c + 4)[0]
            for j in range(mc):
                c2 = struct.unpack_from("<I", vol_toc, c + 8 + j * 4)[0]
                if c2 == 0:
                    continue
                if get_str(struct.unpack_from("<I", vol_toc, c2)[0] & 0xFFFFFF) == "BR":
                    bc = struct.unpack_from("<I", vol_toc, c2 + 4)[0]
                    for k in range(bc):
                        c3 = struct.unpack_from("<I", vol_toc, c2 + 8 + k * 4)[0]
                        if c3 == 0:
                            continue
                        h3 = struct.unpack_from("<I", vol_toc, c3)[0]
                        fl = h3 >> 24
                        n3 = get_str(h3 & 0xFFFFFF)
                        if fl == 0:
                            sec, sz = struct.unpack_from("<II", vol_toc, c3 + 4)
                            res[n3] = (fl, sec, sz, sz)
                        elif fl == 2:
                            sec, usz, csz = struct.unpack_from("<III", vol_toc, c3 + 4)
                            res[n3] = (fl, sec, usz, csz)
    return res


def inspect_pmb_tex(name, info):
    fl, sec, usz, csz = info
    with open(VOL_PATH, "rb") as f:
        f.seek(sec * 2048)
        d = f.read(csz)
    if fl == 2 and d[:2] == b"\x1f\x8b":
        d = zlib.decompress(d, 16 + zlib.MAX_WBITS)
    print(f"=== {name} (fl={fl} sec=0x{sec:x} len={len(d)}) ===")
    if name.endswith(".pmb"):
        n_pages, hsz, unk, img_off = struct.unpack_from("<4I", d, 0)
        print(f"  PMB: n_pages={n_pages} hsz=0x{hsz:x} unk=0x{unk:x} img_off=0x{img_off:x}")
        print(f"  At img_off (0x{img_off:x}): {d[img_off:img_off+64].hex()}")
        print(f"  ASCII@img_off: {d[img_off:img_off+16]!r}")
        # Search for Tex1 magic in d
        pos = 0
        hits = []
        while True:
            idx = d.find(b"Tex1", pos)
            if idx == -1:
                break
            hits.append(idx)
            pos = idx + 4
        print(f"  'Tex1' occurrences: {len(hits)} -> {[hex(h) for h in hits[:10]]}")
    else:
        print(f"  IMGS hdr: {d[:64].hex()}")
        print(f"  ASCII: {d[:32]!r}")


if __name__ == "__main__":
    files = find_menu_br_files()
    for target in ("pause1.pmb", "pause2.pmb", "pause3.pmb", "qm_arc_result1.pmb", "arcade_menu.imgs", "arcade1.pmb"):
        if target in files:
            inspect_pmb_tex(target, files[target])
