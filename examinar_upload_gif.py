"""Decodifica o fluxo bruto da primeira imagem PSMT8 capturada em GIF."""

from collections import Counter
from pathlib import Path
import struct
import zlib


root = Path(__file__).resolve().parent
raw = (root / "logs/gif-coordenadas.bin").read_bytes()
off = 0
while off + 12 <= len(raw):
    size, pc, ra = struct.unpack_from("<III", raw, off)
    packet = raw[off + 12:off + 12 + size]
    off += 12 + size
    if size > 200_000:
        break
else:
    raise ValueError("Nenhuma imagem grande encontrada")

width, height = 640, 448
pixels = packet[0x60:0x60 + width * height]
if len(pixels) != width * height:
    raise ValueError("Imagem truncada")


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


scanlines = b"".join(b"\0" + pixels[y * width:(y + 1) * width] for y in range(height))
png = (b"\x89PNG\r\n\x1a\n"
       + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(scanlines, 6))
       + chunk(b"IEND", b""))
out = root / "logs/upload-t8-bruto.png"
out.write_bytes(png)
palette = packet[0x460C0:0x464C0]
if len(palette) == 1024:
    rgb = bytes(value for index, value in enumerate(palette) if index % 4 != 3)
    indexed = (b"\x89PNG\r\n\x1a\n"
               + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
               + chunk(b"PLTE", rgb)
               + chunk(b"IDAT", zlib.compress(scanlines, 6))
               + chunk(b"IEND", b""))
    (root / "logs/upload-t8-palette-direta.png").write_bytes(indexed)
histogram = Counter(pixels)
print(f"pc={pc:x} ra={ra:x} pixels={len(pixels)} cores_indice={len(histogram)} ")
print(f"indices_mais_comuns={histogram.most_common(8)}")
print(out)
