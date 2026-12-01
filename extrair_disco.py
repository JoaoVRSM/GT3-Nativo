"""Extrai os arquivos da raiz da ISO fornecida, sem modificar o disco original."""
from pathlib import Path
import json
import re
import struct

root = Path(__file__).resolve().parent
iso = root / 'jogo/disco/Gran Turismo 3 PAL v1.00.iso'
output = root / 'jogo/1d3a9010cda8'
manifest = []
with iso.open('rb') as disc:
    disc.seek(16 * 2048)
    pvd = disc.read(2048)
    if pvd[1:6] != b'CD001':
        raise RuntimeError('ISO9660 ausente')
    extent = struct.unpack_from('<I', pvd, 158)[0]
    size = struct.unpack_from('<I', pvd, 166)[0]
    disc.seek(extent * 2048)
    directory = disc.read(size)
    cursor = 0
    records = []
    while cursor < len(directory):
        length = directory[cursor]
        if not length:
            cursor = (cursor // 2048 + 1) * 2048
            continue
        record = directory[cursor:cursor + length]
        cursor += length
        if len(record) < 34 or record[25] & 2:
            continue
        name = record[33:33+record[32]].decode('ascii').split(';')[0]
        if not re.fullmatch(r'[A-Za-z0-9_.-]+', name) or name in ('.', '..'):
            raise RuntimeError('Nome de arquivo nao suportado')
        extent, size = struct.unpack_from('<I', record, 2)[0], struct.unpack_from('<I', record, 10)[0]
        if extent * 2048 + size > iso.stat().st_size:
            raise RuntimeError('Arquivo fora dos limites da ISO')
        records.append((name, extent, size))
    for name, extent, size in records:
        target = output / name
        disc.seek(extent * 2048)
        if target.exists():
            if target.stat().st_size != size:
                raise RuntimeError('Arquivo existente com tamanho divergente: ' + name)
            # Full comparison also makes the operation safely resumable.
            remaining = size
            with target.open('rb') as previous:
                while remaining:
                    n = min(8 * 1024 * 1024, remaining)
                    if disc.read(n) != previous.read(n):
                        raise RuntimeError('Arquivo existente divergente: ' + name)
                    remaining -= n
        else:
            partial = output / (name + '.partial')
            with partial.open('wb') as file:
                remaining = size
                while remaining:
                    block = disc.read(min(8 * 1024 * 1024, remaining))
                    if not block:
                        raise RuntimeError('ISO truncada')
                    file.write(block)
                    remaining -= len(block)
            partial.replace(target)
        manifest.append(dict(name=name, sector=extent, bytes=size))
        print(name, size, flush=True)
(output / 'arquivos-disco.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
