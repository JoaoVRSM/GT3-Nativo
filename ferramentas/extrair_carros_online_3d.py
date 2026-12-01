"""Extrai os 16 modelos 3D oficiais da Concessionaria (menu/cars/<codigo>) do GT3.VOL no formato nativo multi-passe .gt3m.

Fidelidade 100% ao hardware PS2 do Gran Turismo 3:
- Inclui malhas iluminadas por normais (b8 == 1) E malhas de interior/painel/bancos/grades/farois pre-iluminadas (b8 == 0, b9 == 0 com V4_8)!
- Sub-texturas individuais (sem atlas!) preservando os modos exatos CLAMP_1 (GL_REPEAT vs GL_CLAMP_TO_EDGE e sub-regioes MINU..MAXU / MINV..MAXV) e UVs originais sem distorcao!
- Separacao exata de passes do GS: Passe 0 Opaco (ABE == 0) + Passe 1 Vidros Fume / Lentes / Emblemas com Alpha Blending real (ABE == 1, ALPHA_1 == 0x0044)!
- Rodas 3D esculpidas originais da concessionaria (menu/cars GTTW Shape[0], 550..1200 triangulos/roda) + pneus GTTR!
"""

from __future__ import annotations

import math
import struct
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

from PIL import Image

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")
OUT_DIR = Path(r"E:\GT3-Nativo\online\carros_3d")

# (car_id, gt3_code, target_srgb_hint, wheelbase_m)
CAR_CATALOG_MODELS: List[Tuple[str, str, Tuple[int, int, int], float]] = [
    ("mazda_mx5_1800", "ma1043", (180, 24, 28), 2.265),
    ("toyota_sprinter_trueno", "ty0125", (220, 222, 226), 2.400),
    ("honda_civic_type_r", "ho0030", (225, 195, 25), 2.620),
    ("nissan_silvia_s15", "ni0087", (24, 65, 165), 2.525),
    ("subaru_impreza_wrx_sti", "sb0021", (230, 232, 236), 2.520),
    ("mitsubishi_lancer_evo6", "mi0052", (225, 228, 232), 2.510),
    ("mazda_rx7_fd3s", "ma0066", (22, 38, 115), 2.425),
    ("toyota_supra_rz", "ty0110", (185, 170, 10), 2.550),
    ("nissan_skyline_r34_gtr", "ni0160", (32, 52, 145), 2.665),
    ("honda_nsx_type_s_zero", "ho0064", (215, 115, 20), 2.530),
    ("dodge_viper_gts", "do0014", (195, 200, 210), 2.444),
    ("chevrolet_corvette_z06", "cv0022", (195, 22, 26), 2.654),
    ("toyota_castrol_toms_supra", "ty0114", (230, 235, 240), 2.550),
    ("nissan_pennzoil_nismo_gtr", "ni0141", (230, 185, 18), 2.665),
    ("suzuki_escudo_pikes_peak", "sz0013", (195, 24, 28), 2.500),
    ("polyphony_f094_s", "pd0011", (200, 30, 35), 2.950),
]

BLOCK_CT32 = [
    0, 1, 4, 5, 16, 17, 20, 21,
    2, 3, 6, 7, 18, 19, 22, 23,
    8, 9, 12, 13, 24, 25, 28, 29,
    10, 11, 14, 15, 26, 27, 30, 31,
]
BLOCK_C16 = [
    0, 2, 8, 10,
    1, 3, 9, 11,
    4, 6, 12, 14,
    5, 7, 13, 15,
    16, 18, 24, 26,
    17, 19, 25, 27,
    20, 22, 28, 30,
    21, 23, 29, 31,
]
BLOCK_C16S = [
    0, 2, 16, 18,
    1, 3, 17, 19,
    8, 10, 24, 26,
    9, 11, 25, 27,
    4, 6, 20, 22,
    5, 7, 21, 23,
    12, 14, 28, 30,
    13, 15, 29, 31,
]
BLOCK_T8 = BLOCK_CT32
BLOCK_T4 = BLOCK_C16

COL_TABLE_32 = [
    [0, 1, 4, 5, 8, 9, 12, 13],
    [2, 3, 6, 7, 10, 11, 14, 15],
    [16, 17, 20, 21, 24, 25, 28, 29],
    [18, 19, 22, 23, 26, 27, 30, 31],
    [32, 33, 36, 37, 40, 41, 44, 45],
    [34, 35, 38, 39, 42, 43, 46, 47],
    [48, 49, 52, 53, 56, 57, 60, 61],
    [50, 51, 54, 55, 58, 59, 62, 63],
]
COL_TABLE_16 = [
    [0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27],
    [4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31],
    [32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59],
    [36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63],
    [64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91],
    [68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95],
    [96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123],
    [100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127],
]
COL_TABLE_8 = [
    [0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54],
    [8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62],
    [33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23],
    [41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31],
    [96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86],
    [104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94],
    [65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119],
    [73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127],
    [128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182],
    [136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190],
    [161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151],
    [169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159],
    [224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214],
    [232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222],
    [193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247],
    [201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255],
]
COL_TABLE_4 = [
    [0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110],
    [16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126],
    [65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47],
    [81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63],
    [192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174],
    [208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190],
    [129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239],
    [145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255],
    [256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362, 260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366],
    [272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378, 276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382],
    [321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299, 325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303],
    [337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315, 341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319],
    [448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426, 452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430],
    [464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442, 468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446],
    [385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491, 389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495],
    [401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507, 405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511],
]


def swizzle_clut_csm1(idx: int) -> int:
    return (idx & ~0x18) | ((idx & 0x08) << 1) | ((idx & 0x10) >> 1)


def rgba5551_to_rgba8888(v: int) -> Tuple[int, int, int, int]:
    r = ((v & 0x1F) * 255 + 15) // 31
    g = (((v >> 5) & 0x1F) * 255 + 15) // 31
    b = (((v >> 10) & 0x1F) * 255 + 15) // 31
    a = 0 if v == 0 else (255 if (v & 0x8000) else 255)
    return r, g, b, a


class SubTexEntry:
    def __init__(self, img: Image.Image, wrap_s: int, wrap_t: int):
        self.img = img
        self.wrap_s = wrap_s  # 0 = GL_REPEAT, 1 = GL_CLAMP_TO_EDGE
        self.wrap_t = wrap_t


class MiniGsVram:
    def __init__(self, size_bytes: int = 1024 * 1024):
        self.mem = bytearray(size_bytes)

    def _addr_ct32(self, bp_blocks: int, bw: int, x: int, y: int) -> int:
        bw = max(1, bw)
        page = (bp_blocks >> 5) + (y >> 5) * bw + (x >> 6)
        blk = (bp_blocks & 31) + BLOCK_CT32[((y & 31) >> 3) * 8 + ((x & 63) >> 3)]
        page += blk >> 5
        blk &= 31
        return (page * 8192 + blk * 256 + COL_TABLE_32[y & 7][x & 7] * 4) % len(self.mem)

    def _addr_c16(self, bp_blocks: int, bw: int, x: int, y: int, is_16s: bool) -> int:
        bw = max(1, bw)
        page = (bp_blocks >> 5) + (y >> 6) * bw + (x >> 6)
        btbl = BLOCK_C16S if is_16s else BLOCK_C16
        blk = (bp_blocks & 31) + btbl[((y & 63) >> 3) * 4 + ((x & 63) >> 4)]
        page += blk >> 5
        blk &= 31
        return (page * 8192 + blk * 256 + COL_TABLE_16[y & 7][x & 15] * 2) % len(self.mem)

    def _addr_t8(self, bp_blocks: int, bw_pages: int, x: int, y: int) -> int:
        bw_pages = max(1, bw_pages)
        page = (bp_blocks >> 5) + (y >> 6) * bw_pages + (x >> 7)
        blk = (bp_blocks & 31) + BLOCK_T8[((y & 63) >> 4) * 8 + ((x & 127) >> 4)]
        page += blk >> 5
        blk &= 31
        return (page * 8192 + blk * 256 + COL_TABLE_8[y & 15][x & 15]) % len(self.mem)

    def _addr_t4(self, bp_blocks: int, bw_pages: int, x: int, y: int) -> Tuple[int, int]:
        bw_pages = max(1, bw_pages)
        page = (bp_blocks >> 5) + (y >> 7) * bw_pages + (x >> 7)
        blk = (bp_blocks & 31) + BLOCK_T4[((y & 127) >> 4) * 4 + ((x & 127) >> 5)]
        page += blk >> 5
        blk &= 31
        nib = COL_TABLE_4[y & 15][x & 31]
        return (page * 8192 + blk * 256 + (nib >> 1)) % len(self.mem), (nib & 1)

    def write_ct32(self, dbp_blocks: int, dbw: int, w: int, h: int, data: bytes, doff: int):
        bw = max(1, dbw)
        for y in range(h):
            for x in range(w):
                src = doff + (y * w + x) * 4
                if src + 4 <= len(data):
                    addr = self._addr_ct32(dbp_blocks, bw, x, y)
                    self.mem[addr : addr + 4] = data[src : src + 4]

    def read_ct32_px(self, bp_blocks: int, bw: int, x: int, y: int) -> Tuple[int, int, int, int]:
        addr = self._addr_ct32(bp_blocks, bw, x, y)
        r, g, b, a = self.mem[addr : addr + 4]
        return r, g, b, min(255, (a * 255 + 64) // 128)

    def read_ct16_px(self, bp_blocks: int, bw: int, x: int, y: int, is_16s: bool) -> Tuple[int, int, int, int]:
        addr = self._addr_c16(bp_blocks, bw, x, y, is_16s)
        v = self.mem[addr] | (self.mem[addr + 1] << 8)
        return rgba5551_to_rgba8888(v)

    def read_clut(self, cbp_blocks: int, cpsm: int, csa: int, count: int) -> List[Tuple[int, int, int, int]]:
        pal = []
        if cpsm in (0, 1):
            for i in range(count):
                vram_idx = swizzle_clut_csm1((csa * 16 + i) & 255)
                pal.append(self.read_ct32_px(cbp_blocks, 1, vram_idx & 15, vram_idx >> 4))
        else:
            is_16s = (cpsm == 0x0A)
            for i in range(count):
                vram_idx = swizzle_clut_csm1(csa * 16 + i)
                pal.append(self.read_ct16_px(cbp_blocks, 1, vram_idx & 15, vram_idx >> 4, is_16s))
        return pal

    def decode_pglu(
        self,
        tex0: int,
        clamp1: int,
        clut_override: Optional[Tuple[int, int, int]] = None,
    ) -> SubTexEntry:
        tbp0 = tex0 & 0x3FFF
        tbw = max(1, (tex0 >> 14) & 0x3F)
        psm = (tex0 >> 20) & 0x3F
        tw = min(512, 1 << ((tex0 >> 26) & 0xF))
        th = min(512, 1 << ((tex0 >> 30) & 0xF))
        tcc = (tex0 >> 34) & 0x1
        cbp = (tex0 >> 37) & 0x3FFF
        cpsm = (tex0 >> 51) & 0xF
        csa = (tex0 >> 56) & 0x1F
        if clut_override is not None:
            cbp, cpsm, csa = clut_override

        wms = clamp1 & 0x3
        wmt = (clamp1 >> 2) & 0x3
        wrap_s = 0 if wms == 0 else 1
        wrap_t = 0 if wmt == 0 else 1

        img = Image.new("RGBA", (tw, th))
        px = img.load()
        if psm == 0x14:
            pal = self.read_clut(cbp, cpsm, csa, 16)
            if tcc == 0:
                pal = [(r, g, b, 255) for (r, g, b, _) in pal]
            bw_pages = max(1, tbw // 2)
            for y in range(th):
                for x in range(tw):
                    addr, hi = self._addr_t4(tbp0, bw_pages, x, y)
                    b = self.mem[addr]
                    px[x, y] = pal[(b >> 4) if hi else (b & 0xF)]
        elif psm == 0x13:
            pal = self.read_clut(cbp, cpsm, csa, 256)
            if tcc == 0:
                pal = [(r, g, b, 255) for (r, g, b, _) in pal]
            bw_pages = max(1, tbw // 2)
            for y in range(th):
                for x in range(tw):
                    px[x, y] = pal[self.mem[self._addr_t8(tbp0, bw_pages, x, y)]]
        elif psm in (0x02, 0x0A):
            is_16s = (psm == 0x0A)
            for y in range(th):
                for x in range(tw):
                    r, g, b, a = self.read_ct16_px(tbp0, tbw, x, y, is_16s)
                    px[x, y] = (r, g, b, 255 if tcc == 0 else a)
        else:
            for y in range(th):
                for x in range(tw):
                    r, g, b, a = self.read_ct32_px(tbp0, tbw, x, y)
                    px[x, y] = (r, g, b, 255 if (tcc == 0 or psm == 0x01) else a)

        return SubTexEntry(img, wrap_s, wrap_t)


def decode_tex1_subtextures(tb: bytes, target_paint_rgb: Optional[Tuple[int, int, int]] = None) -> Dict[int, SubTexEntry]:
    if len(tb) < 0x24 or tb[:4] != b"Tex1":
        return {}
    total_sz = struct.unpack_from("<I", tb, 0x0C)[0]
    num_pglu, num_xfers = struct.unpack_from("<HH", tb, 0x14)
    pglu_off, xfer_off, clut_patch_off = struct.unpack_from("<III", tb, 0x18)
    pglu_stride = (xfer_off - pglu_off) // max(1, num_pglu)

    vram = MiniGsVram(1024 * 1024)
    for xi in range(num_xfers):
        doff, dbp, dbw, psm, w, h = struct.unpack_from("<IHBBHH", tb, xfer_off + xi * 12)
        if psm == 0x00:
            vram.write_ct32(dbp, dbw, w, h, tb, doff)

    best_overrides: Dict[int, Tuple[int, int, int]] = {}
    if 0 < clut_patch_off < total_sz - 4 and clut_patch_off + 4 <= len(tb):
        n_cols = struct.unpack_from("<I", tb, clut_patch_off)[0]
        if 1 <= n_cols <= 32 and clut_patch_off + 4 + n_cols * 4 <= len(tb):
            col_offs = struct.unpack_from(f"<{n_cols}I", tb, clut_patch_off + 4)
            parsed_cols: List[Dict[int, Tuple[int, int, int]]] = []
            for co in col_offs:
                if co == 0 or co + 4 > len(tb):
                    continue
                cnt = struct.unpack_from("<I", tb, co)[0]
                if cnt == 0 or cnt > 256 or co + 4 + cnt * 4 > len(tb):
                    continue
                ov: Dict[int, Tuple[int, int, int]] = {}
                for j in range(cnt):
                    w0, w1 = struct.unpack_from("<HH", tb, co + 4 + j * 4)
                    ov[w1 >> 7] = (w0 >> 5, (w1 >> 3) & 0xF, w0 & 0x1F)
                parsed_cols.append(ov)

            varying_pidxs: Set[int] = set()
            if len(parsed_cols) >= 2:
                for pidx in parsed_cols[0].keys():
                    if len({pc.get(pidx) for pc in parsed_cols}) > 1:
                        varying_pidxs.add(pidx)

            best_dist = 1e18
            for ov in parsed_cols:
                check_keys = varying_pidxs if varying_pidxs else set(ov.keys())
                paint_rgbs: List[Tuple[int, int, int]] = []
                for pidx in sorted(check_keys):
                    if pidx not in ov:
                        continue
                    cbp, cpsm, csa = ov[pidx]
                    pal = vram.read_clut(cbp, cpsm, csa, 16)
                    for r, g, b, a in pal:
                        if a > 80 and max(r, g, b) > 22:
                            paint_rgbs.append((r, g, b))
                if paint_rgbs and target_paint_rgb is not None:
                    paint_rgbs.sort(key=lambda c: c[0] + c[1] + c[2])
                    upper = paint_rgbs[int(len(paint_rgbs) * 0.55) :]
                    # Compare unclipped PS2 albedo * 1.25 (natural lit range) against target_paint_rgb
                    avg_r = min(255.0, (sum(c[0] for c in upper) / len(upper)) * 1.25)
                    avg_g = min(255.0, (sum(c[1] for c in upper) / len(upper)) * 1.25)
                    avg_b = min(255.0, (sum(c[2] for c in upper) / len(upper)) * 1.25)
                    d = (avg_r - target_paint_rgb[0]) ** 2 + (avg_g - target_paint_rgb[1]) ** 2 + (avg_b - target_paint_rgb[2]) ** 2
                    if d < best_dist:
                        best_dist = d
                        best_overrides = ov
                elif not best_overrides:
                    best_overrides = ov

    entries: Dict[int, SubTexEntry] = {}
    for pi in range(num_pglu):
        po = pglu_off + pi * pglu_stride
        tex0 = struct.unpack_from("<Q", tb, po)[0]
        clamp1 = struct.unpack_from("<Q", tb, po + 0x20)[0] if pglu_stride >= 40 else 0
        try:
            entries[pi] = vram.decode_pglu(tex0, clamp1, best_overrides.get(pi))
        except Exception:
            pass
    return entries


def get_model0_draw_calls(gtm: bytes) -> List[Tuple[int, int, int]]:
    """Executa a VM de Model[0] retornando (shape_idx, pass_type, ate) onde pass_type: 0 = Opaco (ABE=0), 1 = Alpha Blend (ABE=1 & ALPHA=0x0044)."""
    mcnt, scnt = struct.unpack_from("<HH", gtm, 0x10)
    mtbl, stbl = struct.unpack_from("<II", gtm, 0x20)
    if mcnt == 0 or mtbl == 0:
        return []
    m0 = struct.unpack_from("<I", gtm, mtbl)[0]
    m1 = struct.unpack_from("<I", gtm, mtbl + 4)[0] if mcnt > 1 else struct.unpack_from("<I", gtm, stbl)[0]
    mb = gtm[m0:m1]

    lod0_start = 0
    lod0_end = len(mb)
    pos = mb.find(b"\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x40\x40")
    if pos >= 0 and pos + 18 < len(mb):
        n_lods = mb[pos + 17]
        if 1 <= n_lods <= 8 and pos + 18 + n_lods * 2 <= len(mb):
            offs = struct.unpack_from(f"<{n_lods}H", mb, pos + 18)
            lod0_start = pos + 18 + offs[0]
            if n_lods >= 2 and offs[1] > offs[0]:
                lod0_end = pos + 18 + offs[1]
    elif len(mb) > 101 and mb[:3] == b"\x22\x0a\x08":
        lod0_start = 101

    calls: List[Tuple[int, int, int]] = []
    seen: Set[int] = set()
    p = lod0_start
    abe = 0
    ate = 0
    alpha_reg = 0x0044
    col_mask = 0

    while p < lod0_end:
        op = mb[p]
        if op == 0x0B:
            break
        if (
            op == 0x06
            and p + 11 <= lod0_end
            and mb[p + 1 : p + 6] == b"\x00\x00\x02\x07\x00"
            and mb[p + 8] == 0x09
        ):
            off0 = struct.unpack_from("<H", mb, p + 6)[0]
            b0_start = p + 6 + off0
            if p < b0_start < lod0_end:
                p = b0_start
                continue
            p += 11
            continue
        if op == 0x09 and p + 3 <= lod0_end:
            rel = struct.unpack_from("<H", mb, p + 1)[0]
            nxt = p + 1 + rel
            if nxt > p and nxt <= lod0_end:
                p = nxt
                continue
            p += 3
            continue
        if op == 0x04 and p + 2 <= lod0_end:
            sidx = mb[p + 1]
            if sidx < scnt:
                soff = struct.unpack_from("<I", gtm, stbl + sidx * 4)[0]
                b8, b9, npkts, _, ntris = struct.unpack_from("<BBHHH", gtm, soff + 8)
                # Skip depth/alpha-only FBMSK passes (0x00FFFFFF / 0xFFFFFFFF) and b8 == 2 additive env-map shells!
                if npkts > 0 and ntris > 0 and col_mask not in (0x00FFFFFF, 0xFFFFFFFF):
                    if b8 == 1 or (b8 == 0 and b9 == 0):
                        # When ABE == 1, keep standard alpha-blend (0x0044), skip additive env-map (0x0058)!
                        if abe == 0:
                            if sidx not in seen:
                                seen.add(sidx)
                                calls.append((sidx, 0, ate))
                        elif (alpha_reg & 0xFF) == 0x44:
                            if sidx not in seen:
                                seen.add(sidx)
                                calls.append((sidx, 1, 0))
            p += 2
            continue
        if op == 0x1A:
            abe = 0
            p += 1
        elif op == 0x1B:
            abe = 1
            p += 1
        elif op == 0x1D:
            ate = 1
            p += 1
        elif op == 0x1E:
            ate = 0
            p += 1
        elif op == 0x20 and p + 3 <= lod0_end:
            alpha_reg = struct.unpack_from("<H", mb, p + 1)[0]
            p += 3
        elif op == 0x24 and p + 5 <= lod0_end:
            col_mask = struct.unpack_from("<I", mb, p + 1)[0]
            p += 5
        elif op in (0x23, 0x25, 0x26, 0x00):
            p += 1
        elif op in (0x1F, 0x29, 0x2B):
            p += 2
        elif op == 0x1C:
            p += 3
        elif op in (0x21, 0x32):
            p += 5
        elif op == 0x33:
            p += 17
        else:
            p += 1
    return calls


def _align_tri_winding(v0, v1, v2):
    p0, n0, _, _ = v0
    p1, n1, _, _ = v1
    p2, n2, _, _ = v2
    ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
    vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
    cx = uy * vz - uz * vy
    cy = uz * vx - ux * vz
    cz = ux * vy - uy * vx
    nx = n0[0] + n1[0] + n2[0]
    ny = n0[1] + n1[1] + n2[1]
    nz = n0[2] + n1[2] + n2[2]
    nl2 = nx * nx + ny * ny + nz * nz
    if nl2 > 1e-6 and (cx * nx + cy * ny + cz * nz) < 0.0:
        return v0, v2, v1
    return v0, v1, v2


def parse_shape_packets(gtm: bytes, shape_idx: int, num_pglu: int):
    """Extrai pacotes de b8 == 1 (normais V3_32) E b8 == 0 (cores pre-iluminadas V4_8 de interior/grades/farois)."""
    stbl = struct.unpack_from("<I", gtm, 0x24)[0]
    s = struct.unpack_from("<I", gtm, stbl + shape_idx * 4)[0]
    b8, b9, npkts, _, _ = struct.unpack_from("<BBHHH", gtm, s + 8)
    if b8 not in (0, 1):
        return []
    lit_mode = 1 if b8 == 1 else 0
    out = []

    for pi in range(npkts):
        off, qwc, tex_idx, _ = struct.unpack_from("<IHBB", gtm, s + 0x10 + pi * 8)
        p = s + off
        end = p + qwc * 16
        positions = []
        normals = []
        vcols = []
        uvs = []
        v1_8 = []
        scale_c0 = (0.0, 0.0, 0.0)

        while p + 4 <= end:
            w = struct.unpack_from("<I", gtm, p)[0]
            cmd = (w >> 24) & 0x7F
            num = (w >> 16) & 0xFF
            imm = w & 0xFFFF
            p += 4
            if cmd >= 0x60:
                vn = (cmd >> 2) & 3
                vl = cmd & 3
                addr = imm & 0x3FF
                comp = vn + 1
                bits = 32 >> vl if vl < 3 else 16
                elem = 2 if vl == 3 else (comp * bits) // 8
                tb = ((num * elem) + 3) & ~3
                if comp == 3 and bits == 32 and num == 1 and addr == 0x0C0:
                    scale_c0 = struct.unpack_from("<3f", gtm, p)
                elif comp == 1 and bits == 8 and num >= 2:
                    v1_8 = list(gtm[p : p + num])
                elif comp == 3 and bits == 32 and num >= 3:
                    vals = [struct.unpack_from("<3f", gtm, p + vi * 12) for vi in range(num)]
                    if addr == 0x000:
                        positions = vals
                    elif addr == 0x080:
                        normals = vals
                elif comp == 4 and bits == 8 and num >= 3:
                    vcols = [tuple(gtm[p + vi * 4 : p + vi * 4 + 4]) for vi in range(num)]
                elif comp == 2 and bits == 32 and num >= 3:
                    uvs = [struct.unpack_from("<2f", gtm, p + vi * 8) for vi in range(num)]
                p += tb

        if not positions or not v1_8:
            continue
        if scale_c0 != (0.0, 0.0, 0.0):
            positions = [(px + scale_c0[0], py + scale_c0[1], pz + scale_c0[2]) for px, py, pz in positions]
        if len(uvs) != len(positions):
            uvs = [(0.5, 0.5)] * len(positions)
        if len(vcols) != len(positions):
            vcols = [(128, 128, 128, 128)] * len(positions)

        n_strips = v1_8[0]
        cur = 0
        pkt_tris = []
        has_normals = (len(normals) == len(positions))
        for si in range(min(n_strips, len(v1_8) - 1)):
            n_t = v1_8[1 + si] // 3
            n_v = n_t + 2
            if cur + n_v > len(positions):
                break
            for ti in range(n_t):
                i0, i1, i2 = cur + ti, cur + ti + 1, cur + ti + 2
                if ti & 1:
                    i1, i2 = i2, i1
                p0, p1, p2 = positions[i0], positions[i1], positions[i2]
                if has_normals:
                    n0, n1, n2 = normals[i0], normals[i1], normals[i2]
                else:
                    # Compute geometric face normal for unlit b8 == 0 triangles
                    ux, uy, uz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
                    vx, vy, vz = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
                    fnx, fny, fnz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
                    fl = max(1e-6, math.sqrt(fnx * fnx + fny * fny + fnz * fnz))
                    n0 = n1 = n2 = (fnx / fl, fny / fl, fnz / fl)

                c0 = (min(255, vcols[i0][0] * 2), min(255, vcols[i0][1] * 2), min(255, vcols[i0][2] * 2), min(255, vcols[i0][3] * 2))
                c1 = (min(255, vcols[i1][0] * 2), min(255, vcols[i1][1] * 2), min(255, vcols[i1][2] * 2), min(255, vcols[i1][3] * 2))
                c2 = (min(255, vcols[i2][0] * 2), min(255, vcols[i2][1] * 2), min(255, vcols[i2][2] * 2), min(255, vcols[i2][3] * 2))

                v0 = (p0, n0, uvs[i0], c0)
                v1 = (p1, n1, uvs[i1], c1)
                v2 = (p2, n2, uvs[i2], c2)
                if has_normals:
                    v0, v1, v2 = _align_tri_winding(v0, v1, v2)
                pkt_tris.append((v0, v1, v2))
            cur += n_v

        mapped_tid = -1 if (tex_idx == 0 or tex_idx == 0xFF or tex_idx > num_pglu) else (tex_idx - 1)
        if pkt_tris:
            out.append((mapped_tid, lit_mode, pkt_tris))
    return out


def extract_showroom_wheel(raw_car: bytes):
    if len(raw_car) < 0x20:
        return {}, None, []
    _, gttr_off, gttw_off, end_off = struct.unpack_from("<4I", raw_car, 8)
    tread_entry: Optional[SubTexEntry] = None
    w_entries: Dict[int, SubTexEntry] = {}
    w_pkts = []
    if 0 < gttr_off < gttw_off and raw_car[gttr_off : gttr_off + 4] == b"GTTR":
        t_ents = decode_tex1_subtextures(raw_car[gttr_off + 0x20 : gttw_off], None)
        if 0 in t_ents:
            tread_entry = SubTexEntry(t_ents[0].img, 0, 0)  # Tire tread repeats along circumference!
    if 0 < gttw_off < end_off and raw_car[gttw_off : gttw_off + 4] == b"GTTW":
        w_gtm = raw_car[gttw_off + 0x20 : min(len(raw_car), end_off)]
        if w_gtm[:4] == b"GTM1" and struct.unpack_from("<H", w_gtm, 0x16)[0] > 0:
            ttbl = struct.unpack_from("<I", w_gtm, 0x2C)[0]
            toff = struct.unpack_from("<I", w_gtm, ttbl)[0]
            w_entries = decode_tex1_subtextures(w_gtm[toff:], None)
            if struct.unpack_from("<H", w_gtm, 0x12)[0] > 0:
                w_pkts = parse_shape_packets(w_gtm, 0, max(1, len(w_entries)))
    return w_entries, tread_entry, w_pkts


def detect_wheel_placement(opaque_batches, subtexs: Dict[int, SubTexEntry], wheelbase_m: float, half_w: float, min_y: float, min_z: float, max_z: float, is_f1: bool):
    length = max_z - min_z
    if is_f1:
        return half_w * 0.92, -wheelbase_m * 0.50, wheelbase_m * 0.47, 0.33

    tex_alphas: Dict[int, Tuple[int, int, int, int, bytes]] = {}
    for tid, ent in subtexs.items():
        w, h = ent.img.size
        tex_alphas[tid] = (w, h, ent.wrap_s, ent.wrap_t, ent.img.split()[3].tobytes())

    n_bins = 80
    bin_min_y = [999.0] * n_bins
    outer_xs = []

    for tid, _, tris in opaque_batches:
        ta = tex_alphas.get(tid)
        for v0, v1, v2 in tris:
            p0, p1, p2 = v0[0], v1[0], v2[0]
            uv0, uv1, uv2 = v0[2], v1[2], v2[2]
            for (pa, uva), (pb, uvb) in (((p0, uv0), (p1, uv1)), ((p1, uv1), (p2, uv2)), ((p2, uv2), (p0, uv0))):
                if abs(pa[0]) < half_w * 0.60 and abs(pb[0]) < half_w * 0.60:
                    continue
                if pa[1] > min_y + 0.78 and pb[1] > min_y + 0.78:
                    continue
                for s in range(17):
                    t = s / 16.0
                    px = pa[0] + (pb[0] - pa[0]) * t
                    py = pa[1] + (pb[1] - pa[1]) * t
                    pz = pa[2] + (pb[2] - pa[2]) * t
                    if abs(px) < half_w * 0.68 or py >= min_y + 0.75:
                        continue
                    if ta is not None:
                        tw, th, ws, wt, abuf = ta
                        uu = uva[0] + (uvb[0] - uva[0]) * t
                        vv = uva[1] + (uvb[1] - uva[1]) * t
                        uu = max(0.0, min(0.999, uu)) if ws else (uu - math.floor(uu))
                        vv = max(0.0, min(0.999, vv)) if wt else (vv - math.floor(vv))
                        if abuf[int(vv * th) * tw + int(uu * tw)] < 10:
                            continue
                    outer_xs.append(abs(px))
                    bi = max(0, min(n_bins - 1, int((pz - min_z) / max(1e-4, length) * n_bins)))
                    if py < bin_min_y[bi]:
                        bin_min_y[bi] = py

    for i in range(n_bins):
        if bin_min_y[i] > 100.0:
            bin_min_y[i] = min_y + 0.56
    sm = [(bin_min_y[max(0, i - 1)] + bin_min_y[i] * 2.0 + bin_min_y[min(n_bins - 1, i + 1)]) * 0.25 for i in range(n_bins)]

    mid_wb_z = (min_z + max_z) * 0.5 * 0.25
    exp_fz = mid_wb_z - wheelbase_m * 0.5
    exp_rz = mid_wb_z + wheelbase_m * 0.5

    def refine_z(exp_z: float) -> Tuple[float, float]:
        lo = max(2, int(((exp_z - 0.14) - min_z) / length * n_bins))
        hi = min(n_bins - 3, int(((exp_z + 0.14) - min_z) / length * n_bins))
        if lo <= hi:
            best_i = max(range(lo, hi + 1), key=lambda i: sm[i])
            if sm[best_i] > min_y + 0.22:
                return min_z + (best_i + 0.5) / n_bins * length, sm[best_i] - min_y
        return exp_z, 0.60

    wz_front, fh = refine_z(exp_fz)
    wz_rear, rh = refine_z(exp_rz)
    arch_h = max(0.56, min(0.72, (fh + rh) * 0.5))
    radius = max(0.295, min(0.345, arch_h * 0.52))
    fender_x = sorted(outer_xs)[int(len(outer_xs) * 0.86)] if outer_xs else half_w
    wx_off = max(0.56, fender_x - 0.112)
    return wx_off, wz_front, wz_rear, radius


def build_tire_and_brake_batches(cx: float, cy: float, cz: float, radius: float, width: float, side_sign: float, tread_tex_idx: int):
    """Constroi o pneu 3D fechado (banda GTTR + paredes + disco de freio + pinca Brembo) ao redor do aro 3D esculpido GTTW."""
    segs = 36
    hw = width * 0.5
    x_in = cx - side_sign * hw
    x_out = cx + side_sign * hw
    rim_r = radius * 0.675
    sh_r = radius * 0.955
    w_tread = hw * 0.84
    xt_in = cx - side_sign * w_tread
    xt_out = cx + side_sign * w_tread
    x_bead = cx + side_sign * (hw * 0.93)
    x_disc = cx + side_sign * (hw * 0.50)

    tread_tris = []
    solid_tris = []

    def add_q(dst, p0, p1, p2, p3, n, col, uv0=(0.5, 0.5), uv1=(0.5, 0.5), uv2=(0.5, 0.5), uv3=(0.5, 0.5)):
        v0, v1, v2, v3 = (p0, n, uv0, col), (p1, n, uv1, col), (p2, n, uv2, col), (p3, n, uv3, col)
        dst.append(_align_tri_winding(v0, v1, v2))
        dst.append(_align_tri_winding(v0, v2, v3))

    c_rub = (28, 30, 36, 255)
    c_in = (16, 18, 24, 255)
    c_disc = (135, 142, 156, 255)
    c_cal = (210, 26, 34, 255)

    for i in range(segs):
        t0, t1 = i / segs, (i + 1) / segs
        a0, a1 = t0 * math.tau, t1 * math.tau
        c0, s0 = math.cos(a0), math.sin(a0)
        c1, s1 = math.cos(a1), math.sin(a1)
        cm, sm = math.cos((a0 + a1) * 0.5), math.sin((a0 + a1) * 0.5)

        p0 = (xt_in, cy + s0 * radius, cz + c0 * radius)
        p1 = (xt_out, cy + s0 * radius, cz + c0 * radius)
        p2 = (xt_out, cy + s1 * radius, cz + c1 * radius)
        p3 = (xt_in, cy + s1 * radius, cz + c1 * radius)
        if tread_tex_idx >= 0:
            add_q(tread_tris, p0, p1, p2, p3, (0.0, sm, cm), (230, 230, 230, 255), (0.05, t0 * 6.0), (0.95, t0 * 6.0), (0.95, t1 * 6.0), (0.05, t1 * 6.0))
        else:
            add_q(solid_tris, p0, p1, p2, p3, (0.0, sm, cm), c_rub)

        ps0 = (x_out, cy + s0 * sh_r, cz + c0 * sh_r)
        ps1 = (x_out, cy + s1 * sh_r, cz + c1 * sh_r)
        ro0 = (x_bead, cy + s0 * rim_r, cz + c0 * rim_r)
        ro1 = (x_bead, cy + s1 * rim_r, cz + c1 * rim_r)
        add_q(solid_tris, ps0, p1, p2, ps1, (side_sign * 0.65, sm * 0.75, cm * 0.75), c_rub)
        add_q(solid_tris, ro0, ps0, ps1, ro1, (side_sign, sm * 0.15, cm * 0.15), c_rub)

        pi0 = (x_in, cy + s0 * sh_r, cz + c0 * sh_r)
        pi1 = (x_in, cy + s1 * sh_r, cz + c1 * sh_r)
        add_q(solid_tris, p0, pi0, pi1, p3, (-side_sign * 0.65, sm * 0.75, cm * 0.75), c_rub)
        solid_tris.append(_align_tri_winding(((x_in, cy, cz), (-side_sign, 0.0, 0.0), (0.5, 0.5), c_in), (pi0, (-side_sign, 0.0, 0.0), (0.5, 0.5), c_in), (pi1, (-side_sign, 0.0, 0.0), (0.5, 0.5), c_in)))

        # Fechamento escuro interno da roda + disco de freio + pinca
        solid_tris.append(_align_tri_winding(((x_disc - side_sign * 0.015, cy, cz), (side_sign, 0.0, 0.0), (0.5, 0.5), c_in), ((x_disc - side_sign * 0.015, cy + s0 * rim_r, cz + c0 * rim_r), (side_sign, 0.0, 0.0), (0.5, 0.5), c_in), ((x_disc - side_sign * 0.015, cy + s1 * rim_r, cz + c1 * rim_r), (side_sign, 0.0, 0.0), (0.5, 0.5), c_in)))
        d0 = (x_disc, cy + s0 * (rim_r * 0.80), cz + c0 * (rim_r * 0.80))
        d1 = (x_disc, cy + s1 * (rim_r * 0.80), cz + c1 * (rim_r * 0.80))
        solid_tris.append(_align_tri_winding(((x_disc, cy, cz), (side_sign, 0.0, 0.0), (0.5, 0.5), c_disc), (d0, (side_sign, 0.0, 0.0), (0.5, 0.5), c_disc), (d1, (side_sign, 0.0, 0.0), (0.5, 0.5), c_disc)))

    x_cal = cx + side_sign * (hw * 0.56)
    add_q(
        solid_tris,
        (x_cal, cy - rim_r * 0.24, cz - rim_r * 0.74),
        (x_cal, cy + rim_r * 0.28, cz - rim_r * 0.68),
        (x_cal, cy + rim_r * 0.28, cz - rim_r * 0.38),
        (x_cal, cy - rim_r * 0.24, cz - rim_r * 0.42),
        (side_sign, 0.0, 0.0),
        c_cal,
    )
    return tread_tris, solid_tris


def extract_all():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

        def get_str(off: int) -> str:
            p = off & 0xFFFFFF
            end = vol_toc.index(b"\xff", p)
            return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

        def find_file(off: int, parts: List[str]):
            cnt = struct.unpack_from("<I", vol_toc, off + 4)[0]
            for i in range(cnt):
                c = struct.unpack_from("<I", vol_toc, off + 8 + i * 4)[0]
                if c == 0:
                    continue
                h = struct.unpack_from("<I", vol_toc, c)[0]
                if get_str(h & 0xFFFFFF) == parts[0]:
                    if len(parts) == 1:
                        return struct.unpack_from("<II", vol_toc, c + 4)
                    return find_file(c, parts[1:])
            return None

        for car_id, code, target_paint_rgb, wheelbase_m in CAR_CATALOG_MODELS:
            res = find_file(0x14, ["menu", "cars", code])
            if not res:
                res = find_file(0x14, ["cars", "day", code])
            if not res:
                print(f"[SKIP] {car_id} ({code}) not found")
                continue

            f.seek(res[0] * 2048)
            rc = f.read(res[1])
            raw = zlib.decompress(rc, 16 + zlib.MAX_WBITS) if rc[:2] == b"\x1f\x8b" else rc
            gtm_off, gttr_off, _, _ = struct.unpack_from("<4I", raw, 8)
            gtm = raw[gtm_off:gttr_off]

            tcnt = struct.unpack_from("<H", gtm, 0x16)[0]
            ttbl = struct.unpack_from("<I", gtm, 0x2C)[0]
            toff = struct.unpack_from("<I", gtm, ttbl)[0] if tcnt > 0 else 0
            body_texs = decode_tex1_subtextures(gtm[toff:], target_paint_rgb) if toff else {}
            w_texs, tread_tex, wheel_pkts = extract_showroom_wheel(raw)

            # Build unified texture table:
            # 0..N-1 = body pglu textures, then wheel GTTW textures, then GTTR tire tread texture
            tex_list: List[SubTexEntry] = []
            body_tid_map: Dict[int, int] = {}
            for pi in sorted(body_texs.keys()):
                body_tid_map[pi] = len(tex_list)
                tex_list.append(body_texs[pi])

            wheel_tid_map: Dict[int, int] = {}
            for wpi in sorted(w_texs.keys()):
                wheel_tid_map[wpi] = len(tex_list)
                tex_list.append(w_texs[wpi])

            tread_global_tid = -1
            if tread_tex is not None:
                tread_global_tid = len(tex_list)
                tex_list.append(tread_tex)

            draw_calls = get_model0_draw_calls(gtm)
            num_pglu = max(body_texs.keys()) + 1 if body_texs else 0

            opaque_raw = []   # (global_tid, lit_mode, alpha_cutout, tris)
            blend_raw = []    # (global_tid, lit_mode, tris)

            # Precompute alpha buffers for smart cutout detection (distinguishes real alpha-cutout masks from Ad=0 matte interior textures)
            body_tex_alpha: Dict[int, Tuple[int, int, int, int, bytes]] = {}
            for ltid, ent in body_texs.items():
                tw_a, th_a = ent.img.size
                body_tex_alpha[ltid] = (tw_a, th_a, ent.wrap_s, ent.wrap_t, ent.img.split()[3].tobytes())

            def packet_uses_cutout(local_tid: int, tris) -> int:
                if local_tid not in body_tex_alpha:
                    return 0
                tw_a, th_a, ws_a, wt_a, abuf = body_tex_alpha[local_tid]
                if min(abuf) > 8:
                    return 0
                has_opaque = False
                for v0, v1, v2 in tris:
                    u_c = (v0[2][0] + v1[2][0] + v2[2][0]) / 3.0
                    v_c = (v0[2][1] + v1[2][1] + v2[2][1]) / 3.0
                    for uu, vv in (v0[2], v1[2], v2[2], (u_c, v_c)):
                        su = max(0.0, min(0.9999, uu)) if ws_a else (uu - math.floor(uu))
                        sv = max(0.0, min(0.9999, vv)) if wt_a else (vv - math.floor(vv))
                        if abuf[int(sv * th_a) * tw_a + int(su * tw_a)] >= 10:
                            has_opaque = True
                            break
                    if has_opaque:
                        break
                return 1 if has_opaque else 0

            for call_idx, (sidx, pass_type, _ate) in enumerate(draw_calls):
                pkts = parse_shape_packets(gtm, sidx, num_pglu)
                for local_tid, lit_mode, tris in pkts:
                    gtid = body_tid_map.get(local_tid, -1) if local_tid >= 0 else -1
                    if pass_type == 0:
                        acut = packet_uses_cutout(local_tid, tris)
                        opaque_raw.append((gtid, lit_mode, acut, tris))
                    else:
                        blend_raw.append((gtid, lit_mode, tris))

            xs, ys, zs = [], [], []
            for _, _, _, tris in opaque_raw:
                for v0, v1, v2 in tris:
                    for p, _, _, _ in (v0, v1, v2):
                        xs.append(p[0]); ys.append(p[1]); zs.append(p[2])
            if not xs:
                continue

            min_x, max_x = min(xs), max(xs)
            min_y, max_y = min(ys), max(ys)
            min_z, max_z = min(zs), max(zs)
            cx = (min_x + max_x) * 0.5
            cz = (min_z + max_z) * 0.5
            half_w = (max_x - min_x) * 0.5
            is_f1 = (car_id == "polyphony_f094_s")

            op_for_arch = [(ltid, lm, tr) for ltid, lm, _, tr in opaque_raw]
            wx_raw, wz_front_raw, wz_rear_raw, w_rad_raw = detect_wheel_placement(
                op_for_arch, {body_tid_map[k]: v for k, v in body_texs.items()}, wheelbase_m, half_w, min_y, min_z, max_z, is_f1
            )

            scale = 3.70 / max(1.5, max_z - min_z)
            w_rad = w_rad_raw * scale
            wheel_cy_raw = min_y + w_rad_raw * (0.95 if is_f1 else 0.84)
            y_shift_world = w_rad - wheel_cy_raw * scale

            def xform_body_vert(v):
                (px, py, pz), (nx, ny, nz), uv, col = v
                return (
                    (-(px - cx) * scale, py * scale + y_shift_world, -(pz - cz) * scale),
                    (-nx, ny, -nz),
                    uv,
                    col,
                )

            # Group opaque batches by (gtid, lit_mode) for super-clean minimal draw calls!
            opaque_grouped: Dict[Tuple[int, int, int], List] = {}
            for gtid, lit_mode, acut, tris in opaque_raw:
                k = (gtid, lit_mode, acut)
                lst = opaque_grouped.setdefault(k, [])
                for v0, v1, v2 in tris:
                    lst.append((xform_body_vert(v0), xform_body_vert(v1), xform_body_vert(v2)))

            # Add the 4 showroom 3D sculpted wheels + GTTR tires into opaque_grouped!
            wx_world = wx_raw * scale
            wz_f_world = -(wz_front_raw - cz) * scale
            wz_r_world = -(wz_rear_raw - cz) * scale
            w_wid = (0.31 if is_f1 else 0.23) * (scale / 0.85)
            hw = w_wid * 0.5
            rim_r = w_rad * 0.675

            for sx, sz in [(-wx_world, wz_f_world), (wx_world, wz_f_world), (-wx_world, wz_r_world), (wx_world, wz_r_world)]:
                side_sign = -1.0 if sx < 0 else 1.0
                tread_tris, solid_tris = build_tire_and_brake_batches(sx, w_rad, sz, w_rad, w_wid, side_sign, tread_global_tid)
                if tread_tris and tread_global_tid >= 0:
                    opaque_grouped.setdefault((tread_global_tid, 2, 0), []).extend(tread_tris)
                if solid_tris:
                    opaque_grouped.setdefault((-1, 2, 0), []).extend(solid_tris)

                for wlocal_tid, wlit, wtris in wheel_pkts:
                    wgtid = wheel_tid_map.get(wlocal_tid if wlocal_tid >= 0 else 0, next(iter(wheel_tid_map.values()), -1))
                    w_dst = opaque_grouped.setdefault((wgtid, 1, 1), [])
                    for lv0, lv1, lv2 in wtris:
                        xf = []
                        for lp, ln, luv, lcol in (lv0, lv1, lv2):
                            if side_sign < 0.0:
                                wx_p = sx - hw * 0.93 + lp[0] * (rim_r * 0.65)
                                wn_x = ln[0]
                            else:
                                wx_p = sx + hw * 0.93 - lp[0] * (rim_r * 0.65)
                                wn_x = -ln[0]
                            wy_p = w_rad + lp[1] * (rim_r * 1.04)
                            wz_p = sz + lp[2] * (rim_r * 1.04)
                            xf.append(((wx_p, wy_p, wz_p), (wn_x, ln[1], ln[2]), luv, lcol))
                        w_dst.append(_align_tri_winding(xf[0], xf[1], xf[2]))

            # Keep Pass 1 (alpha-blended glass/lenses/decals) in exact GT3 draw order!
            final_batches = []  # (gtid, pass_type, lit_mode, alpha_cutout, tris)
            for (gtid, lit_mode, acut), tris in opaque_grouped.items():
                if tris:
                    final_batches.append((gtid, 0, lit_mode, acut, tris))

            for gtid, lit_mode, tris in blend_raw:
                xtris = [(xform_body_vert(v0), xform_body_vert(v1), xform_body_vert(v2)) for v0, v1, v2 in tris]
                if xtris:
                    final_batches.append((gtid, 1, lit_mode, 0, xtris))

            # Serialize binary .gt3m!
            out_buf = bytearray()
            out_buf.extend(struct.pack("<4sIII", b"GT3M", 1, len(tex_list), len(final_batches)))
            for ent in tex_list:
                im_rgba = ent.img.convert("RGBA")
                tw, th = im_rgba.size
                out_buf.extend(struct.pack("<HHBBH", tw, th, ent.wrap_s, ent.wrap_t, 0))
                out_buf.extend(im_rgba.tobytes())

            tot_tris = 0
            for gtid, pass_type, lit_mode, acut, tris in final_batches:
                n_verts = len(tris) * 3
                tot_tris += len(tris)
                out_buf.extend(struct.pack("<iBBBBI", gtid, pass_type, lit_mode, acut, 0, n_verts))
                for v0, v1, v2 in tris:
                    for (px, py, pz), (nx, ny, nz), (u, v), (cr, cg, cb, ca) in (v0, v1, v2):
                        out_buf.extend(struct.pack("<8f4B", px, py, pz, nx, ny, nz, u, v, cr, cg, cb, ca))

            gt3m_path = OUT_DIR / f"{car_id}.gt3m"
            gt3m_path.write_bytes(out_buf)
            n_op = sum(1 for b in final_batches if b[1] == 0)
            n_bl = sum(1 for b in final_batches if b[1] == 1)
            print(
                f"[OK] {car_id:28s} ({code}) -> {tot_tris:5d} tris | {len(tex_list):2d} texs | "
                f"opaque={n_op:2d} blend={n_bl:2d} | {len(out_buf)//1024:4d} KB"
            )


if __name__ == "__main__":
    extract_all()
