"""Decodifica o dump binario produzido por GT3_TEST_XGKICK_DUMP."""

from __future__ import annotations

import argparse
import math
import struct
from pathlib import Path


REG_NAMES = {
    0x0: "PRIM",
    0x1: "RGBAQ",
    0x2: "ST",
    0x3: "UV",
    0x4: "XYZF2",
    0x5: "XYZ2",
    0xA: "FOG",
    0xC: "XYZF3",
    0xD: "XYZ3",
    0xE: "A_D",
    0xF: "NOP",
}


def f32(word: int) -> float:
    return struct.unpack("<f", struct.pack("<I", word))[0]


def payload_size(nloop: int, flg: int, nreg: int) -> int:
    if flg == 0:
        return nloop * nreg * 16
    if flg == 1:
        return ((nloop * nreg + 1) & ~1) * 8
    if flg == 2:
        return nloop * 16
    return 0


def parse_dump(path: Path) -> list[tuple[int, int, int, bytes]]:
    data = path.read_bytes()
    records: list[tuple[int, int, int, bytes]] = []
    offset = 0
    while offset + 12 <= len(data):
        size, source, cycle = struct.unpack_from("<III", data, offset)
        offset += 12
        if size == 0 or offset + size > len(data):
            raise ValueError(f"registro truncado em 0x{offset - 12:x}: tamanho={size}")
        records.append((size, source, cycle, data[offset : offset + size]))
        offset += size
    if offset != len(data):
        raise ValueError(f"{len(data) - offset} bytes sobrando no fim do dump")
    return records


def analyze_packet(packet: bytes) -> dict[str, object]:
    offset = 0
    tags = 0
    vertices = 0
    drawing_vertices = 0
    repeated_xy = 0
    invalid_q = 0
    max_abs_q = 0.0
    prim_types: set[int] = set()
    registers: dict[str, int] = {}
    samples: list[str] = []
    current_prim = 0
    current_s = 0.0
    current_t = 0.0
    current_q = 1.0
    previous_xy: tuple[int, int] | None = None

    while offset + 16 <= len(packet):
        tag_lo, tag_hi = struct.unpack_from("<QQ", packet, offset)
        nloop = tag_lo & 0x7FFF
        eop = (tag_lo >> 15) & 1
        pre = (tag_lo >> 46) & 1
        tag_prim = (tag_lo >> 47) & 0x7FF
        flg = (tag_lo >> 58) & 0x3
        nreg = (tag_lo >> 60) & 0xF or 16
        regs = [(tag_hi >> (i * 4)) & 0xF for i in range(nreg)]
        body_size = payload_size(nloop, flg, nreg)
        if body_size == 0 or offset + 16 + body_size > len(packet):
            break
        tags += 1
        if pre:
            current_prim = tag_prim
        prim_types.add(current_prim & 0x7)
        body = offset + 16

        if flg == 0:
            for item in range(nloop * nreg):
                reg = regs[item % nreg]
                lo, hi = struct.unpack_from("<QQ", packet, body + item * 16)
                name = REG_NAMES.get(reg, f"REG_{reg:X}")
                registers[name] = registers.get(name, 0) + 1
                if reg == 0x0:
                    current_prim = lo & 0x7FF
                    prim_types.add(current_prim & 0x7)
                elif reg == 0x2:
                    current_s = f32(lo & 0xFFFFFFFF)
                    current_t = f32((lo >> 32) & 0xFFFFFFFF)
                    current_q = f32(hi & 0xFFFFFFFF)
                elif reg == 0xE:
                    address = hi & 0xFF
                    if address == 0x00:
                        current_prim = lo & 0x7FF
                        prim_types.add(current_prim & 0x7)
                elif reg in (0x4, 0x5, 0xC, 0xD):
                    x = lo & 0xFFFF
                    y = (lo >> 32) & 0xFFFF
                    adc = bool((hi >> 47) & 1) if reg in (0x4, 0x5) else True
                    vertices += 1
                    drawing_vertices += int(not adc)
                    if previous_xy == (x, y):
                        repeated_xy += 1
                    previous_xy = (x, y)
                    q_bad = not math.isfinite(current_q) or abs(current_q) > 1.0e20
                    invalid_q += int(q_bad)
                    if math.isfinite(current_q):
                        max_abs_q = max(max_abs_q, abs(current_q))
                    if (q_bad or repeated_xy) and len(samples) < 12:
                        samples.append(
                            f"{name} xy={x / 16:.4f},{y / 16:.4f} "
                            f"stq={current_s:.9g},{current_t:.9g},{current_q:.9g} adc={int(adc)}"
                        )

        offset += 16 + body_size
        if eop:
            break

    return {
        "tags": tags,
        "bytes_consumed": offset,
        "vertices": vertices,
        "drawing_vertices": drawing_vertices,
        "repeated_xy": repeated_xy,
        "invalid_q": invalid_q,
        "max_abs_q": max_abs_q,
        "prim_types": sorted(prim_types),
        "registers": registers,
        "samples": samples,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    args = parser.parse_args()

    records = parse_dump(args.dump)
    totals = {"tags": 0, "vertices": 0, "drawing_vertices": 0, "repeated_xy": 0, "invalid_q": 0}
    print(f"dump={args.dump} records={len(records)} bytes={args.dump.stat().st_size}")
    for index, (size, source, cycle, packet) in enumerate(records):
        info = analyze_packet(packet)
        for key in totals:
            totals[key] += int(info[key])
        print(
            f"record={index:02d} size={size:5d} source=0x{source:04x} cycle={cycle:8d} "
            f"tags={info['tags']:2d} vertices={info['vertices']:4d} draw={info['drawing_vertices']:4d} "
            f"repeat={info['repeated_xy']:3d} invalid_q={info['invalid_q']:3d} "
            f"prim={info['prim_types']} regs={info['registers']}"
        )
        for sample in info["samples"]:
            print(f"  sample: {sample}")
    print("totals=" + " ".join(f"{key}={value}" for key, value in totals.items()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
