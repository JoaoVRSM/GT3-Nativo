import struct
import re
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")


def scan_all_menu_br():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

        def get_str(off):
            p = off & 0xFFFFFF
            end = vol_toc.index(b"\xff", p)
            return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

        cnt = struct.unpack_from("<I", vol_toc, 0x14 + 4)[0]
        pmbs = []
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
                            if fl == 0 and n3.endswith(".pmb"):
                                sec, sz = struct.unpack_from("<II", vol_toc, c3 + 4)
                                pmbs.append((n3, sec, sz))

        total_widgets = 0
        files_with_text = []
        for name, sec, sz in pmbs:
            f.seek(sec * 2048)
            d = f.read(sz)
            _, _, _, img_off = struct.unpack_from("<4I", d, 0)
            meta = d[:min(img_off, sz)]
            # Count widget text strings (followed by sw_ font)
            hits = list(re.finditer(rb"([A-Za-z0-9][A-Za-z0-9 ,.!?:;'\"/%()+-]{2,})\x00+\s*(sw_[0-9]+)", meta))
            if hits:
                samples = [m.group(1).decode("latin1") for m in hits[:4]]
                files_with_text.append((name, len(hits), samples))
                total_widgets += len(hits)

        print(f"Total menu/BR/*.pmb files: {len(pmbs)}, with widget text: {len(files_with_text)}, total text widgets: {total_widgets}")
        for name, cnt_h, samples in sorted(files_with_text, key=lambda x: -x[1])[:35]:
            print(f"  {name:<28} {cnt_h:4d} strings | e.g. {samples[:3]}")


if __name__ == "__main__":
    scan_all_menu_br()
