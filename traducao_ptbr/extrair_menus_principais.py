import struct
import re
import json
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")


def get_menu_br_pmbs():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

    def get_str(off):
        p = off & 0xFFFFFF
        end = vol_toc.index(b"\xff", p)
        return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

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
                    res = {}
                    for k in range(bc):
                        c3 = struct.unpack_from("<I", vol_toc, c2 + 8 + k * 4)[0]
                        if c3 == 0:
                            continue
                        h3 = struct.unpack_from("<I", vol_toc, c3)[0]
                        fl = h3 >> 24
                        n3 = get_str(h3 & 0xFFFFFF)
                        if fl == 0 and n3.endswith(".pmb"):
                            sec, sz = struct.unpack_from("<II", vol_toc, c3 + 4)
                            res[n3] = (sec, sz)
                    return res
    return {}


def main():
    pmbs = get_menu_br_pmbs()
    targets = [
        "option1.pmb",
        "gt_mode2.pmb",
        "gt_mode201.pmb",
        "gt_mode401.pmb",
        "qm_arc_result1.pmb",
        "qm_arc_tt_free1.pmb",
        "qm_arc_tt_ltd1.pmb",
        "qm_gt_event1.pmb",
        "qm_gt_event_champ1.pmb",
        "qm_gt_result1.pmb",
        "qm_gt_result_champ1.pmb",
        "qm_gt_license1.pmb",
        "pause1.pmb",
        "replay_panel1.pmb",
        "replay_panel2.pmb",
    ]
    out = {}
    with open(VOL_PATH, "rb") as f:
        for name in targets:
            if name not in pmbs:
                continue
            sec, sz = pmbs[name]
            f.seek(sec * 2048)
            d = f.read(sz)
            _, _, _, img_off = struct.unpack_from("<4I", d, 0)
            meta = d[:min(img_off, sz)]
            seen = {}
            for m in re.finditer(rb"([A-Za-z0-9][A-Za-z0-9 ,.!?:;'\"/%()+-]{1,})\x00+\s*(sw_[0-9]+)", meta):
                s = m.group(1).decode("latin1")
                if not s.startswith(("sw_", "default", "hoge_")):
                    mb = m.start(2) - m.start(1)
                    if s not in seen or mb < seen[s]:
                        seen[s] = mb
            if seen:
                out[name] = seen
                print(f"=== {name} ({len(seen)} unique) ===")
                for s, mb in list(seen.items())[:40]:
                    print(f"  ({mb:3d}B) {s!r}")

    Path(r"E:\GT3-Nativo\traducao_ptbr\menus_principais_en.json").write_text(
        json.dumps(out, indent=2, ensure_ascii=False), encoding="utf-8"
    )


if __name__ == "__main__":
    main()
