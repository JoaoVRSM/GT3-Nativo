import struct
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")


def dump_mltx_all():
    with open(VOL_PATH, "rb") as f:
        f.seek(0xB0C7B * 2048)
        d = f.read(0x8751)
    magic, ver, off_str, count, lang_stride = struct.unpack_from("<4sIIII", d, 0)
    out = []
    for i in range(count):
        k_off, v_off = struct.unpack_from("<II", d, 0x14 + i * 8)
        k_end = d.index(b"\x00", k_off)
        key = d[k_off:k_end].decode("ascii", "ignore")
        # Next entry's v_off gives max slot size in bytes!
        if i + 1 < count:
            _, next_v_off = struct.unpack_from("<II", d, 0x14 + (i + 1) * 8)
            slot_size = next_v_off - v_off
        else:
            slot_size = lang_stride - v_off
        p = off_str + 2 * lang_stride + v_off
        e = d.index(b"\x00", p)
        en = d[p:e].decode("latin1")
        out.append((i, key, slot_size, en))
    print(f"=== text/realtime.dat: {len(out)} strings ===")
    for i, key, slot, en in out[:40]:
        print(f"  [{i:3d}] (max {slot:3d}B) {key}: {en!r}")
    print(f"  ... ({len(out) - 40} more)")
    # Save full list to JSON for easy translation
    import json
    Path(r"E:\GT3-Nativo\traducao_ptbr\realtime_en.json").write_text(
        json.dumps([{"id": i, "key": k, "max_bytes": s, "en": e} for i, k, s, e in out], indent=2, ensure_ascii=False),
        encoding="utf-8",
    )


def inspect_paramstr():
    with open(VOL_PATH, "rb") as f:
        f.seek(0xB0332 * 2048)
        d = f.read(0x512A)
    magic, count, flags, size = struct.unpack_from("<4sIII", d, 0)
    print(f"\n=== database/paramstr_eu.db: magic={magic} count={count} flags={flags} size=0x{size:x} ===")
    samples = []
    for i in range(min(30, count)):
        off = struct.unpack_from("<I", d, 16 + i * 4)[0]
        # STDB strings are length-prefixed (u16 len) or null-terminated? Let's check
        end = d.find(b"\x00", off)
        samples.append(d[off:min(end, off + 40)].decode("latin1", "ignore"))
    print("  First 30:", samples)


def inspect_pmb_strings():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

        def get_str(off):
            p = off & 0xFFFFFF
            end = vol_toc.index(b"\xff", p)
            return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

        def list_menu_br():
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
                            res = []
                            for k in range(bc):
                                c3 = struct.unpack_from("<I", vol_toc, c2 + 8 + k * 4)[0]
                                if c3 == 0:
                                    continue
                                h3 = struct.unpack_from("<I", vol_toc, c3)[0]
                                n3 = get_str(h3 & 0xFFFFFF)
                                if n3.endswith(".pmb"):
                                    sec, sz = struct.unpack_from("<II", vol_toc, c3 + 4)
                                    res.append((n3, sec, sz))
                            return res
            return []

        pmbs = list_menu_br()
        print(f"\n=== menu/BR/*.pmb: {len(pmbs)} files ===")
        # Inspect structure of gt_mode1.pmb and arcade1.pmb
        for target in ("arcade1.pmb", "gt_mode1.pmb", "setting1.pmb", "memorycard1.pmb"):
            for n, sec, sz in pmbs:
                if n == target:
                    f.seek(sec * 2048)
                    d = f.read(sz)
                    # PMB header: u32 count, u32 hdr_size(0x10), u32 ?, u32 img_offset
                    n_pages, hsz, unk, img_off = struct.unpack_from("<4I", d, 0)
                    print(f"  {n}: size={sz} n_pages={n_pages} hsz=0x{hsz:x} unk=0x{unk:x} img_off=0x{img_off:x}")
                    # Print readable English sentences in the non-image part (0..img_off)
                    import re
                    meta = d[:min(img_off, sz)]
                    # Find null-terminated strings with spaces (UI text!)
                    ui_strs = []
                    for m in re.finditer(rb"([A-Za-z0-9][A-Za-z0-9 ,.!?:;'\"/%()+-]{3,})\x00", meta):
                        s = m.group(1).decode("latin1")
                        if " " in s and not s.startswith(("sw_", "default", "hoge_")):
                            ui_strs.append((m.start(), s))
                    print(f"    UI strings with spaces in metadata (0..0x{img_off:x}): {len(ui_strs)}")
                    for off, s in ui_strs[:12]:
                        print(f"      @0x{off:x}: {s!r}")


if __name__ == "__main__":
    dump_mltx_all()
    inspect_paramstr()
    inspect_pmb_strings()
