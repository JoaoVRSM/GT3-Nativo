import struct
import zlib
from pathlib import Path
from PIL import Image, ImageDraw

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")


def unswizzle_clut256(clut_bytes):
    # PS2 PSMT8 CSM1 CLUT swaps blocks 1 and 2 in every 32-entry group
    cols = [struct.unpack_from("<4B", clut_bytes, i * 4) for i in range(256)]
    out = list(cols)
    for base in range(0, 256, 32):
        out[base + 8 : base + 16] = cols[base + 16 : base + 24]
        out[base + 16 : base + 24] = cols[base + 8 : base + 16]
    return out


def swizzle_clut256(cols):
    out = list(cols)
    for base in range(0, 256, 32):
        out[base + 8 : base + 16] = cols[base + 16 : base + 24]
        out[base + 16 : base + 24] = cols[base + 8 : base + 16]
    return b"".join(struct.pack("<4B", *c) for c in out)


def decode_tex1(buf: bytes):
    if buf[:4] != b"Tex1":
        return None
    num_pglu, num_xfers = struct.unpack_from("<HH", buf, 0x14)
    pglu_off, xfer_off = struct.unpack_from("<II", buf, 0x18)
    xfers = []
    for i in range(num_xfers):
        doff, dbp, dbw, psm, w, h = struct.unpack_from("<IHBBHH", buf, xfer_off + i * 12)
        xfers.append((doff, dbp, dbw, psm, w, h))
    if not xfers:
        return None

    # Find main pixel transfer (largest w*h) and optional CLUT transfer (psm==0, w*h in (16, 256))
    pix_x = xfers[0]
    clut_x = xfers[1] if len(xfers) >= 2 else None
    doff, dbp, dbw, psm, w, h = pix_x

    if psm == 0x14 and clut_x:  # PSMT4 (4bpp)
        c_off, _, _, c_psm, cw, ch = clut_x
        pal = []
        if c_psm == 0x02 or c_off + 64 > len(buf):  # PSMCT16 / 16-bit CLUT
            for i in range(16):
                val = struct.unpack_from("<H", buf, c_off + i * 2)[0]
                r = (val & 0x1F) << 3
                g = ((val >> 5) & 0x1F) << 3
                b = ((val >> 10) & 0x1F) << 3
                a = 255 if (val & 0x8000) else 0
                pal.append((r, g, b, a))
        else:
            for i in range(16):
                r, g, b, a = struct.unpack_from("<4B", buf, c_off + i * 4)
                pal.append((r, g, b, min(255, a * 2)))
        img = Image.new("RGBA", (w, h))
        px = img.load()
        row_bytes = (w + 1) // 2
        for y in range(h):
            for x in range(w):
                off_b = doff + y * row_bytes + (x >> 1)
                if off_b >= len(buf):
                    break
                byte = buf[off_b]
                idx = (byte & 0xF) if (x & 1) == 0 else (byte >> 4)
                px[x, y] = pal[idx]
        return img, {"psm": psm, "w": w, "h": h, "doff": doff, "pal": pal, "clut_x": clut_x}

    elif psm == 0x13 and clut_x:  # PSMT8 (8bpp)
        c_off = clut_x[0]
        raw_pal = unswizzle_clut256(buf[c_off : c_off + 1024])
        pal = [(r, g, b, min(255, a * 2)) for (r, g, b, a) in raw_pal]
        img = Image.new("RGBA", (w, h))
        px = img.load()
        for y in range(h):
            for x in range(w):
                idx = buf[doff + y * w + x]
                px[x, y] = pal[idx]
        return img, {"psm": psm, "w": w, "h": h, "doff": doff, "pal": pal, "clut_x": clut_x}

    elif psm == 0x00:  # PSMCT32
        img = Image.new("RGBA", (w, h))
        px = img.load()
        for y in range(h):
            for x in range(w):
                r, g, b, a = struct.unpack_from("<4B", buf, doff + (y * w + x) * 4)
                px[x, y] = (r, g, b, min(255, a * 2))
        return img, {"psm": psm, "w": w, "h": h, "doff": doff, "pal": None, "clut_x": None}
    return None


def encode_tex1_inplace(orig_buf: bytes, img: Image.Image, meta: dict) -> bytes:
    out = bytearray(orig_buf)
    w, h = meta["w"], meta["h"]
    psm = meta["psm"]
    doff = meta["doff"]
    pal = meta["pal"]
    px = img.convert("RGBA").load()

    if psm in (0x14, 0x13) and pal is not None:
        # Build fast nearest-color cache
        cache = {}
        def nearest(rgba):
            c = cache.get(rgba)
            if c is not None:
                return c
            r, g, b, a = rgba
            best_i = 0
            best_d = 1 << 30
            for i, (pr, pg, pb, pa) in enumerate(pal):
                da = a - pa
                dr = r - pr
                dg = g - pg
                db = b - pb
                d = da * da * 4 + dr * dr + dg * dg + db * db
                if d < best_d:
                    best_d = d
                    best_i = i
                    if d == 0:
                        break
            cache[rgba] = best_i
            return best_i

        if psm == 0x14:
            row_bytes = (w + 1) // 2
            for y in range(h):
                for x in range(0, w, 2):
                    i0 = nearest(px[x, y])
                    i1 = nearest(px[x + 1, y]) if x + 1 < w else 0
                    out[doff + y * row_bytes + (x >> 1)] = (i0 & 0xF) | ((i1 & 0xF) << 4)
        else:
            for y in range(h):
                for x in range(w):
                    out[doff + y * w + x] = nearest(px[x, y])
    elif psm == 0x00:
        for y in range(h):
            for x in range(w):
                r, g, b, a = px[x, y]
                struct.pack_into("<4B", out, doff + (y * w + x) * 4, r, g, b, min(128, (a + 1) // 2))
    return bytes(out)


def extract_pmb_textures(pmb_bytes: bytes):
    n_pages, hsz, tex_count, img_off = struct.unpack_from("<4I", pmb_bytes, 0)
    textures = []
    for i in range(tex_count):
        usz, off = struct.unpack_from("<II", pmb_bytes, img_off + i * 8)
        if off >= len(pmb_bytes):
            continue
        is_gz = pmb_bytes[off : off + 2] == b"\x1f\x8b"
        if is_gz:
            # Find end of gzip entry (next entry's offset or EOF)
            next_off = len(pmb_bytes)
            for j in range(i + 1, tex_count):
                _, noff = struct.unpack_from("<II", pmb_bytes, img_off + j * 8)
                if noff > off:
                    next_off = noff
                    break
            raw = zlib.decompress(pmb_bytes[off:next_off], 16 + zlib.MAX_WBITS)
        else:
            raw = pmb_bytes[off : off + usz]
        dec = decode_tex1(raw)
        if dec:
            textures.append((i, off, usz, is_gz, dec[0], dec[1]))
    return textures


def make_contact_sheet(textures, out_png: Path, cols=4):
    if not textures:
        return
    pad = 8
    label_h = 14
    cell_w = max(im.width for *_, im, _ in textures) + pad * 2
    cell_h = max(im.height for *_, im, _ in textures) + label_h + pad * 2
    cell_w = min(max(cell_w, 120), 320)
    cell_h = min(max(cell_h, 48), 200)
    rows = (len(textures) + cols - 1) // cols
    sheet = Image.new("RGBA", (cols * cell_w, rows * cell_h), (24, 24, 32, 255))
    draw = ImageDraw.Draw(sheet)
    for idx, (tid, off, usz, is_gz, im, meta) in enumerate(textures):
        r, c = divmod(idx, cols)
        x0, y0 = c * cell_w + pad, r * cell_h + pad
        draw.text((x0, y0), f"#{tid} {im.width}x{im.height} psm={meta['psm']:x}", fill=(255, 220, 120, 255))
        disp = im.copy()
        disp.thumbnail((cell_w - pad * 2, cell_h - label_h - pad * 2))
        sheet.alpha_composite(disp, (x0, y0 + label_h))
    sheet.save(out_png)
    print(f"[OK] Saved {out_png} ({len(textures)} textures)")


if __name__ == "__main__":
    out_dir = Path(r"E:\GT3-Nativo\traducao_ptbr\preview_tex")
    out_dir.mkdir(parents=True, exist_ok=True)
    with open(VOL_PATH, "rb") as f:
        for name, sec, sz in [
            ("pause1.pmb", 0x16068E, 8368),
            ("pause2.pmb", 0x160693, 6688),
            ("pause3.pmb", 0x160697, 10288),
            ("qm_arc_result1.pmb", 0x1606A4, 16648),
            ("qm_gt_event1.pmb", 0x1606C3, 13648),
            ("qm_gt_result1.pmb", 0x1609FB, 15136),
            ("arcade_mini1.pmb", 0x15ABB8, 6268),
            ("gtmode_mini1.pmb", 0x160497, 6596),
        ]:
            f.seek(sec * 2048)
            d = f.read(sz)
            texs = extract_pmb_textures(d)
            make_contact_sheet(texs, out_dir / f"{name}.png")
