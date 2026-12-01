import struct
import zlib
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

from tex1_tool import decode_tex1, encode_tex1_inplace, extract_pmb_textures, make_contact_sheet

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")
OVERLAY_DIR = Path(r"E:\GT3-Nativo\traducao_ptbr\overlay")
PREVIEW_DIR = Path(r"E:\GT3-Nativo\traducao_ptbr\preview_tex")
GT3_VOL_ISO_LBA = 1181

FONT_IMPACT = r"C:\Windows\Fonts\impact.ttf"
FONT_ARIAL_BI = r"C:\Windows\Fonts\arialbi.ttf"
FONT_ARIAL_B = r"C:\Windows\Fonts\arialbd.ttf"

SS = 4  # 4x supersampling for razor-sharp anti-aliased edges


def fit_font(draw, text, font_path, max_w, max_h, start_size):
    for sz in range(start_size, 12, -2):
        f = ImageFont.truetype(font_path, sz)
        bbox = draw.textbbox((0, 0), text, font=f)
        tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
        if tw <= max_w and th <= max_h:
            return f, bbox
    f = ImageFont.truetype(font_path, 12)
    return f, draw.textbbox((0, 0), text, font=f)


def shear_italic(im: Image.Image, shear: float = 0.22) -> Image.Image:
    """Apply clean GT3-style forward italic slant at 4x resolution."""
    w, h = im.size
    # Forward slant: top shifts right, bottom shifts left, centered around h/2
    xshift = shear * (h * 0.5)
    return im.transform(
        (w, h),
        Image.Transform.AFFINE,
        (1.0, shear, -xshift, 0.0, 1.0, 0.0),
        resample=Image.Resampling.BICUBIC,
    )


def render_pill_button(orig_img: Image.Image, text: str, bg_color=(255, 255, 255, 255), fg_color=(0, 0, 0, 255), pad_x=6, pad_y=3):
    """4x supersampled rounded pill button preserving exact original border/corners."""
    w, h = orig_img.size
    im = orig_img.copy()
    draw1 = ImageDraw.Draw(im)
    draw1.rectangle((pad_x, pad_y, w - 1 - pad_x, h - 1 - pad_y), fill=bg_color)

    # Render text at 4x resolution on transparent layer, then Lanczos downscale
    hi = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    f, bbox = fit_font(dhi, text, FONT_IMPACT, (w - pad_x * 2 - 4) * SS, (h - pad_y * 2 - 2) * SS, start_size=h * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (w * SS - tw) // 2 - bbox[0]
    y = (h * SS - th) // 2 - bbox[1]
    dhi.text((x, y), text, font=f, fill=fg_color)
    lo = hi.resize((w, h), Image.Resampling.LANCZOS)
    im.alpha_composite(lo)
    return im


def render_qm_card(orig_img: Image.Image, text: str):
    """4x supersampled Quick Menu card preserving top icon cleanly."""
    w, h = orig_img.size
    im = orig_img.copy()
    draw1 = ImageDraw.Draw(im)
    draw1.rectangle((6, 49, w - 7, 70), fill=(255, 255, 255, 255))

    box_w, box_h = w - 12, 21
    hi = Image.new("RGBA", (box_w * SS, box_h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    f, bbox = fit_font(dhi, text, FONT_IMPACT, (box_w - 4) * SS, (box_h - 2) * SS, start_size=box_h * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (box_w * SS - tw) // 2 - bbox[0]
    y = (box_h * SS - th) // 2 - bbox[1]
    dhi.text((x, y), text, font=f, fill=(0, 0, 0, 255))
    lo = hi.resize((box_w, box_h), Image.Resampling.LANCZOS)
    im.alpha_composite(lo, (6, 49))
    return im


def render_circle_button(orig_img: Image.Image, text: str):
    """4x supersampled circular YES/NO button."""
    w, h = orig_img.size
    im = orig_img.copy()
    draw1 = ImageDraw.Draw(im)
    draw1.ellipse((12, 12, w - 13, h - 13), fill=(255, 255, 255, 255))

    hi = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    f, bbox = fit_font(dhi, text, FONT_IMPACT, (w - 26) * SS, (h - 28) * SS, start_size=36 * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (w * SS - tw) // 2 - bbox[0]
    y = (h * SS - th) // 2 - bbox[1]
    dhi.text((x, y), text, font=f, fill=(0, 0, 0, 255))
    lo = hi.resize((w, h), Image.Resampling.LANCZOS)
    im.alpha_composite(lo)
    return im


def render_rect_bar(orig_img: Image.Image, text: str):
    """4x supersampled AUTOMATIC/RACING bar preserving original background & border."""
    w, h = orig_img.size
    im = orig_img.copy()
    bg = im.getpixel((6, h // 2))
    draw1 = ImageDraw.Draw(im)
    draw1.rectangle((5, 4, w - 6, h - 5), fill=bg)

    hi = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    f, bbox = fit_font(dhi, text, FONT_IMPACT, (w - 16) * SS, (h - 8) * SS, start_size=(h - 4) * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (w * SS - tw) // 2 - bbox[0]
    y = (h * SS - th) // 2 - bbox[1]
    dhi.text((x, y), text, font=f, fill=(0, 0, 0, 255))
    lo = hi.resize((w, h), Image.Resampling.LANCZOS)
    im.alpha_composite(lo)
    return im


def render_gt3_italic_label(orig_img: Image.Image, text: str, align="right", font_path=FONT_IMPACT, slant=0.22):
    """4x supersampled crisp white GT3-style slanted label (matches Arcade/League buttons)."""
    w, h = orig_img.size
    hi = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    f, bbox = fit_font(dhi, text, font_path, (w - 22) * SS, (h - 6) * SS, start_size=min(h - 4, 34) * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    if align == "right":
        x = (w - 12) * SS - tw - bbox[0]
    elif align == "center":
        x = (w * SS - tw) // 2 - bbox[0]
    else:
        x = 10 * SS - bbox[0]
    y = (h * SS - th) // 2 - bbox[1]
    dhi.text((x, y), text, font=f, fill=(255, 255, 255, 255))
    if slant != 0.0:
        hi = shear_italic(hi, slant)
    return hi.resize((w, h), Image.Resampling.LANCZOS)


def render_gt3_header_banner(orig_img: Image.Image, word1: str, word2: str, accent_rgb=(235, 30, 30)):
    """4x supersampled GT3 two-tone metallic header (e.g. MODO ARCADE, SELEÇÃO DE NÍVEL)."""
    w, h = orig_img.size
    hi = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    dhi = ImageDraw.Draw(hi)
    full = f"{word1} {word2}"
    f, bbox = fit_font(dhi, full, FONT_IMPACT, (w - 28) * SS, (h - 8) * SS, start_size=(h - 6) * SS)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x0 = (w * SS - tw) // 2 - bbox[0]
    y0 = (h * SS - th) // 2 - bbox[1]

    # Measure word1 + space to split colors cleanly
    b1 = dhi.textbbox((0, 0), word1 + " ", font=f)
    w1_adv = b1[2] - b1[0]

    # Outer white glow/border + inner dark chrome outline
    dhi.text((x0, y0), full, font=f, fill=(255, 255, 255, 255), stroke_width=3 * SS, stroke_fill=(255, 255, 255, 255))
    dhi.text((x0, y0), full, font=f, fill=(20, 20, 28, 255), stroke_width=2 * SS, stroke_fill=(20, 20, 28, 255))
    # Colored word1 + bright silver-white word2
    dhi.text((x0, y0), word1, font=f, fill=(*accent_rgb, 255))
    dhi.text((x0 + w1_adv, y0), word2, font=f, fill=(230, 235, 245, 255))

    hi = shear_italic(hi, 0.22)
    return hi.resize((w, h), Image.Resampling.LANCZOS)


PMB_TEX_PATCHES = {
    "pause1.pmb": (0x16068E, 8368, {
        0: lambda im: render_pill_button(im, "CANCELAR"),
        1: lambda im: render_pill_button(im, "CONTINUAR"),
        2: lambda im: render_pill_button(im, "SAIR"),
    }),
    "pause2.pmb": (0x160693, 6688, {
        0: lambda im: render_pill_button(im, "CONTINUAR"),
        1: lambda im: render_pill_button(im, "SAIR"),
        2: lambda im: render_pill_button(im, "OPÇÕES REPLAY"),
    }),
    "pause3.pmb": (0x160697, 10288, {
        0: lambda im: render_pill_button(im, "CANCELAR"),
        1: lambda im: render_pill_button(im, "CONTINUAR"),
        2: lambda im: render_pill_button(im, "SAIR"),
        4: lambda im: render_pill_button(im, "REINICIAR"),
    }),
    "qm_arc_result1.pmb": (0x1606A4, 16648, {
        0: lambda im: render_qm_card(im, "INICIAR"),
        2: lambda im: render_qm_card(im, "SALVAR..."),
        3: lambda im: render_qm_card(im, "OPÇÕES"),
        4: lambda im: render_qm_card(im, "SAIR"),
    }),
    "qm_gt_event1.pmb": (0x1606C3, 13648, {
        0: lambda im: render_qm_card(im, "INICIAR"),
        1: lambda im: render_qm_card(im, "CLASSIF."),
        2: lambda im: render_qm_card(im, "AJUSTES"),
        3: lambda im: render_qm_card(im, "OPÇÕES"),
        4: lambda im: render_qm_card(im, "SAIR"),
    }),
    "qm_gt_result1.pmb": (0x1609FB, 15136, {
        0: lambda im: render_qm_card(im, "INICIAR"),
        2: lambda im: render_qm_card(im, "SALVAR..."),
        3: lambda im: render_qm_card(im, "OPÇÕES"),
        4: lambda im: render_qm_card(im, "SAIR"),
    }),
    "arcade1.pmb": (0x15A66C, 2371496, {
        0: lambda im: render_pill_button(im, "JOGAR DUELO", pad_x=8, pad_y=6),
        1: lambda im: render_pill_button(im, "AO VIVO", pad_x=8, pad_y=6),
        31: lambda im: render_gt3_italic_label(im, "Itens Bônus", align="left"),
        78: lambda im: render_gt3_italic_label(im, "Fácil", align="left"),
        80: lambda im: render_gt3_italic_label(im, "Difícil", align="left"),
        82: lambda im: render_gt3_header_banner(im, "SELEÇÃO", "DE NÍVEL", accent_rgb=(35, 115, 255)),
        85: lambda im: render_gt3_italic_label(im, "Profissional", align="left"),
        91: lambda im: render_gt3_italic_label(im, "A P E R T E   S T A R T", align="center", font_path=FONT_ARIAL_B, slant=0.18),
        138: lambda im: render_rect_bar(im, "AUTOMÁTICO"),
        139: lambda im: render_rect_bar(im, "AUTOMÁTICO"),
        414: lambda im: render_rect_bar(im, "CORRIDA"),
        415: lambda im: render_rect_bar(im, "CORRIDA"),
        721: lambda im: render_gt3_italic_label(im, "Corrida Única", align="right"),
        722: lambda im: render_gt3_italic_label(im, "Contra o Tempo", align="right"),
        723: lambda im: render_gt3_italic_label(im, "Treino Livre", align="right"),
        724: lambda im: render_gt3_italic_label(im, "Duelo 2 Jogadores", align="right"),
        725: lambda im: render_gt3_italic_label(im, "Itens Bônus", align="right"),
        726: lambda im: render_gt3_italic_label(im, "Carregar Garagem", align="right"),
        727: lambda im: render_gt3_italic_label(im, "Modo Online", align="right"),
        728: lambda im: render_gt3_header_banner(im, "MODO", "ARCADE", accent_rgb=(235, 35, 35)),
    }),
    "gt_mode1.pmb": (0x15ABCA, 306432, {
        2: lambda im: render_circle_button(im, "SIM"),
        3: lambda im: render_circle_button(im, "NÃO"),
        14: lambda im: render_gt3_italic_label(im, "Treino & Ajustes", align="left", slant=0.0),
    }),
    "gt_mode501.pmb": (0x15E1B1, 574512, {
        0: lambda im: render_gt3_italic_label(im, "LIGA INICIANTE", align="left"),
        1: lambda im: render_gt3_italic_label(im, "LIGA AMADORA", align="left"),
        2: lambda im: render_gt3_italic_label(im, "LIGA PROFISSIONAL", align="left"),
        3: lambda im: render_gt3_italic_label(im, "EVENTO DE RALI", align="left"),
        4: lambda im: render_gt3_italic_label(im, "CORRIDA ENDURANCE", align="left"),
        6: lambda im: render_gt3_italic_label(im, "CORRER", align="left", slant=0.0),
    }),
}


def gzip_bytes(raw: bytes) -> bytes:
    co = zlib.compressobj(level=9, method=zlib.DEFLATED, wbits=16 + zlib.MAX_WBITS)
    return co.compress(raw) + co.flush()


def patch_pmb_textures(fname: str, sec: int, sz: int, patches: dict):
    ov_path = OVERLAY_DIR / fname
    if ov_path.exists():
        d = bytearray(ov_path.read_bytes())
    else:
        with open(VOL_PATH, "rb") as f:
            f.seek(sec * 2048)
            d = bytearray(f.read(sz))

    n_pages, hsz, tex_count, img_off = struct.unpack_from("<4I", d, 0)
    ok = 0
    skipped = 0

    # Extract all texture slots with exact original blobs
    slots = []
    for i in range(tex_count):
        usz, off = struct.unpack_from("<II", d, img_off + i * 8)
        next_off = len(d)
        for j in range(i + 1, tex_count):
            _, noff = struct.unpack_from("<II", d, img_off + j * 8)
            if noff > off:
                next_off = noff
                break
        slots.append([usz, off, bytes(d[off:next_off]), None])  # [usz, off, blob, tight_gz_or_None]

    need_repack = False
    for tid, fn in patches.items():
        if tid >= tex_count:
            continue
        usz, off, blob, _ = slots[tid]
        slot_cap = len(blob)
        is_gz = blob[:2] == b"\x1f\x8b"
        raw = zlib.decompress(blob, 16 + zlib.MAX_WBITS) if is_gz else blob[:usz]
        dec = decode_tex1(raw)
        if not dec:
            skipped += 1
            continue
        orig_im, meta = dec
        new_im = fn(orig_im)
        new_raw = encode_tex1_inplace(raw, new_im, meta)
        assert len(new_raw) == len(raw)

        if is_gz:
            new_gz = gzip_bytes(new_raw)
            pad = (4 - (len(new_gz) & 3)) & 3
            tight = new_gz + b"\x00" * pad
            slots[tid][3] = tight
            if len(new_gz) <= slot_cap:
                slots[tid][2] = new_gz + b"\x00" * (slot_cap - len(new_gz))
            else:
                slots[tid][2] = tight
                need_repack = True
        else:
            slots[tid][2] = new_raw + blob[usz:]
        ok += 1

    if need_repack:
        # Use exact tight gzip blobs (never rstrip!) so ISIZE trailer stays 100% intact
        first_off = slots[0][1]
        rebuilt = bytearray(d[:first_off])
        for i in range(tex_count):
            cur_off = len(rebuilt)
            struct.pack_into("<II", rebuilt, img_off + i * 8, slots[i][0], cur_off)
            blob_out = slots[i][3] if slots[i][3] is not None else slots[i][2]
            rebuilt.extend(blob_out)
        if len(rebuilt) < sz:
            rebuilt.extend(b"\x00" * (sz - len(rebuilt)))
        max_sector_bytes = ((sz + 2047) // 2048) * 2048
        if len(rebuilt) > max_sector_bytes:
            # Recompress untouched gzip slots at zlib level=9 to reclaim a few KB without losing a single pixel
            excess = len(rebuilt) - sz
            saved = 0
            for i in range(tex_count):
                if saved >= excess + 256:
                    break
                if slots[i][3] is None and slots[i][2][:2] == b"\x1f\x8b":
                    try:
                        orig_raw = zlib.decompress(slots[i][2], 16 + zlib.MAX_WBITS)
                        recomp = gzip_bytes(orig_raw)
                        pad = (4 - (len(recomp) & 3)) & 3
                        tight = recomp + b"\x00" * pad
                        if len(tight) < len(slots[i][2]):
                            saved += len(slots[i][2]) - len(tight)
                            slots[i][3] = tight
                    except Exception:
                        pass
            rebuilt = bytearray(d[:first_off])
            for i in range(tex_count):
                cur_off = len(rebuilt)
                struct.pack_into("<II", rebuilt, img_off + i * 8, slots[i][0], cur_off)
                blob_out = slots[i][3] if slots[i][3] is not None else slots[i][2]
                rebuilt.extend(blob_out)
            if len(rebuilt) < sz:
                rebuilt.extend(b"\x00" * (sz - len(rebuilt)))
        if len(rebuilt) <= max_sector_bytes:
            d = rebuilt
        else:
            raise RuntimeError(f"{fname}: repacked size {len(rebuilt)} exceeds sector budget {max_sector_bytes}")
    else:
        for i in range(tex_count):
            off = slots[i][1]
            d[off : off + len(slots[i][2])] = slots[i][2]

    # Self-verify EVERY texture in the resulting PMB decompresses and decodes cleanly!
    verified = extract_pmb_textures(bytes(d))
    assert len(verified) == tex_count, f"{fname}: expected {tex_count} valid textures, got {len(verified)}"

    ov_path.write_bytes(d)
    iso_lba = GT3_VOL_ISO_LBA + sec
    print(f"[OK] {fname}: {ok} HD 4x-SS textures translated & verified ({len(verified)}/{tex_count} valid) -> ISO LBA 0x{iso_lba:x}")
    return f"0x{iso_lba:x} {fname}"


def main():
    manifest_path = OVERLAY_DIR / "manifest.txt"
    existing = manifest_path.read_text(encoding="utf-8").splitlines() if manifest_path.exists() else [
        "# GT3 PAL v1.00 PT-BR ISO Sector Overlay Manifest",
        "# Format: <iso_lba_hex> <filename>",
    ]
    existing_fnames = {line.split()[1] for line in existing if line and not line.startswith("#") and len(line.split()) >= 2}

    for fname, (sec, sz, patches) in PMB_TEX_PATCHES.items():
        entry = patch_pmb_textures(fname, sec, sz, patches)
        if fname not in existing_fnames:
            existing.append(entry)
            existing_fnames.add(fname)

    manifest_path.write_text("\n".join(existing) + "\n", encoding="utf-8")
    print(f"[OK] Updated manifest ({len(existing_fnames)} overlay files total)")

    # Generate visual preview sheets of upgraded HD textures
    PREVIEW_DIR.mkdir(parents=True, exist_ok=True)
    for fn, ids in [
        ("arcade1.pmb", [78, 79, 80, 82, 85, 91, 138, 139, 414, 415, 721, 722, 723, 724, 725, 726, 727, 728]),
        ("gt_mode501.pmb", [0, 1, 2, 3, 4, 6]),
    ]:
        texs = [t for t in extract_pmb_textures((OVERLAY_DIR / fn).read_bytes()) if t[0] in ids]
        make_contact_sheet(texs, PREVIEW_DIR / f"ptbr_hd_{fn}.png", cols=4)


if __name__ == "__main__":
    main()
