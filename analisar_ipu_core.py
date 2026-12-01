"""Localiza no CORE recompilado os acessos aos registradores IPU e aos canais DMA 3/4."""
from pathlib import Path
import re

root = Path(__file__).resolve().parent
out = root / 'jogo/1d3a9010cda8/core-refinado-output'
pat = re.compile(r'//\s*(0x[0-9a-f]+):\s*0x[0-9a-f]+\s+(ori|addiu)\s+\$\w+,\s*\$\w+,\s*(0x(?:2000|2010|2020|2030|B000|B010|B020|B030|B400|B410|B420|B430))\b', re.I)
hits = {}
for f in sorted(out.glob('sub_*.cpp')):
    text = f.read_text(errors='replace')
    if 'lui' not in text or '0x1000' not in text:
        continue
    for m in pat.finditer(text):
        hits.setdefault(f.name, []).append(f'{m.group(1)} {m.group(2)} {m.group(3)}')
for name, items in hits.items():
    print(name)
    for item in items:
        print('   ', item)
