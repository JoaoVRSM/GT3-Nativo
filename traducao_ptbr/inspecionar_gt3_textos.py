import struct
import re
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")
ISO_PATH = Path(r"E:\GT3-Nativo\jogo\disco\Gran Turismo 3 PAL v1.00.iso")


def find_vol_lba_in_iso():
    # Find GT3.VOL LBA in ISO by scanning ISO9660 or matching RoFS magic
    with open(VOL_PATH, "rb") as fv:
        vol_head = fv.read(2048)
    with open(ISO_PATH, "rb") as fi:
        # Check first 10000 sectors (20 MB)
        for lba in range(0, 10000):
            fi.seek(lba * 2048)
            sec = fi.read(64)
            if sec == vol_head[:64]:
                return lba
    return None


def inspect_mltx():
    with open(VOL_PATH, "rb") as f:
        f.seek(0xB0C7B * 2048)
        d = f.read(0x8751)
    magic, ver, off_str, count, lang_stride = struct.unpack_from("<4sIIII", d, 0)
    num_langs = (len(d) - off_str) // lang_stride
    print(f"MLTX: ver={ver} off_str=0x{off_str:x} count={count} lang_stride=0x{lang_stride:x} num_langs={num_langs} rem={(len(d)-off_str)%lang_stride}")
    # Print first 8 entries across all languages
    for i in range(min(8, count)):
        k_off, v_off = struct.unpack_from("<II", d, 0x14 + i * 8)
        k_end = d.index(b"\x00", k_off)
        key = d[k_off:k_end].decode("ascii", "ignore")
        print(f"  [{i:3d}] {key} (v_off=0x{v_off:x})")
        for lang in range(num_langs):
            p = off_str + lang * lang_stride + v_off
            e = d.index(b"\x00", p)
            val = d[p:e]
            if lang >= 1:
                print(f"        L{lang}: {val!r}")
    # Also find all 0x81 XX byte pairs in Spanish/French/German/Italian to map GT3 accent encoding!
    accents = set()
    for lang in range(2, num_langs):
        block = d[off_str + lang * lang_stride : off_str + (lang + 1) * lang_stride]
        for m in re.finditer(rb"\x81(.)", block):
            accents.add(m.group(1)[0])
    print("Observed 0x81 XX accent bytes in MLTX:", [f"0x{b:02x}({bytes([b]).decode('latin1')})" for b in sorted(accents)])


def inspect_fonts_and_pmbs():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

        def get_str(off):
            p = off & 0xFFFFFF
            end = vol_toc.index(b"\xff", p)
            return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

        def find_file(off, parts):
            cnt = struct.unpack_from("<I", vol_toc, off + 4)[0]
            for i in range(cnt):
                c = struct.unpack_from("<I", vol_toc, off + 8 + i * 4)[0]
                if c == 0:
                    continue
                h = struct.unpack_from("<I", vol_toc, c)[0]
                n = get_str(h & 0xFFFFFF)
                if n == parts[0]:
                    if len(parts) == 1:
                        return struct.unpack_from("<II", vol_toc, c + 4)
                    return find_file(c, parts[1:])
            return None

        for name, sec in [("font/menu.fnt", 0xB0762), ("font/system.fnt", 0xB0778)]:
            f.seek(sec * 2048)
            d = f.read(64)
            print(f"{name} hdr: {d[:32].hex()}")

        for lang in ("FR", "SP", "BR"):
            res = find_file(0x14, ["menu", lang, "gt_mode2.pmb"])
            if res:
                f.seek(res[0] * 2048)
                d = f.read(res[1])
                chars = sorted(set(m.group(1)[0] for m in re.finditer(rb"\x81([\xa0-\xff])", d)))
                rendered = [f"0x{b:02x}({bytes([b]).decode('latin1')})" for b in chars]
                print(f"menu/{lang}/gt_mode2.pmb 0x81 chars ({len(chars)}):", rendered)


if __name__ == "__main__":
    lba = find_vol_lba_in_iso()
    print(f"GT3.VOL LBA in ISO: {lba} (0x{lba:x})" if lba is not None else "GT3.VOL LBA not found in first 10000 sectors")
    inspect_mltx()
    inspect_fonts_and_pmbs()
