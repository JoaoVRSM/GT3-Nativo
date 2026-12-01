"""Resume a trilha binaria de instrucoes VU1 emitida por GT3_TEST_VU_TRACE."""

import argparse
import struct
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("trilha", type=Path)
    args = parser.parse_args()
    raw = args.trilha.read_bytes()
    record_size = 8 + 664
    if len(raw) % record_size:
        raise ValueError(f"Tamanho de trilha invalido: {len(raw)}")

    prior_vi = None
    prior_vf = None
    for step, off in enumerate(range(0, len(raw), record_size)):
        lower, upper = struct.unpack_from("<II", raw, off)
        state = off + 8
        vf = struct.unpack_from("<128f", raw, state)
        vi = struct.unpack_from("<16i", raw, state + 512)
        pc = struct.unpack_from("<I", raw, state + 608)[0]
        top, itop = struct.unpack_from("<II", raw, state + 640)
        op = (lower >> 25) & 0x7F
        dest = (lower >> 21) & 15
        ft = (lower >> 16) & 31
        fs = (lower >> 11) & 31
        changes = []
        if prior_vi:
            changes.extend(f"vi{i}={v & 0xffff:04x}" for i, v in enumerate(vi) if v != prior_vi[i])
        if prior_vf:
            for i in range(1, 32):
                a, b = vf[i * 4:i * 4 + 4], prior_vf[i * 4:i * 4 + 4]
                if a != b:
                    changes.append(f"vf{i}=({','.join(f'{x:.3g}' for x in a)})")
        print(f"{step:03} pc={pc:04x} lo={lower:08x} hi={upper:08x} op={op:02x} d={dest:x} ft={ft} fs={fs} top={top:03x} {' '.join(changes)}")
        prior_vi, prior_vf = vi, vf


if __name__ == "__main__":
    main()
