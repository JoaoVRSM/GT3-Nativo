"""Extrai somente SYSTEM.CNF e o ELF de boot de uma ISO9660 fornecida pelo usuario."""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

SECTOR = 2048


def extract(iso, destination):
    with iso.open('rb') as disc:
        size = iso.stat().st_size

        def read_at(offset, length):
            if offset < 0 or length < 0 or offset + length > size:
                raise ValueError('ISO truncada ou registro fora dos limites do arquivo.')
            disc.seek(offset)
            data = disc.read(length)
            if len(data) != length:
                raise ValueError('Falha ao ler a ISO.')
            return data

        pvd = None
        for sector in range(16, 80):
            block = read_at(sector * SECTOR, SECTOR)
            if block[1:6] != b'CD001':
                raise ValueError('Arquivo sem estrutura ISO9660 reconhecida; use uma ISO descomprimida.')
            if block[0] == 1:
                pvd = block
                break
            if block[0] == 255:
                break
        if pvd is None:
            raise ValueError('Descritor primario ISO9660 ausente.')
        if struct.unpack_from('<H', pvd, 128)[0] != SECTOR:
            raise ValueError('Tamanho de setor nao suportado.')

        def record(raw):
            return (struct.unpack_from('<I', raw, 2)[0],
                    struct.unpack_from('<I', raw, 10)[0], bool(raw[25] & 2))

        root = record(pvd[156:190])

        def lookup(parts):
            current = root
            for part in parts:
                extent, length, directory = current
                if not directory or length > 32 * 1024 * 1024:
                    raise ValueError('Diretorio ISO invalido ou grande demais.')
                entries = read_at(extent * SECTOR, length)
                offset = 0
                found = None
                while offset < len(entries):
                    n = entries[offset]
                    if n == 0:
                        offset = (offset // SECTOR + 1) * SECTOR
                        continue
                    raw = entries[offset:offset + n]
                    if n < 34 or len(raw) != n or 33 + raw[32] > n:
                        raise ValueError('Registro ISO invalido.')
                    name = raw[33:33 + raw[32]].decode('ascii', errors='replace').split(';')[0]
                    if name.upper() == part.upper():
                        found = record(raw)
                        break
                    offset += n
                if found is None:
                    raise ValueError('Arquivo ausente na ISO: ' + '/'.join(parts))
                current = found
            extent, length, directory = current
            if directory or length > 64 * 1024 * 1024:
                raise ValueError('Arquivo invalido ou grande demais.')
            return read_at(extent * SECTOR, length)

        cnf = lookup(['SYSTEM.CNF'])
        match = re.search(r'BOOT2\s*=\s*cdrom0:\\?([^\r\n;]+)', cnf.decode('ascii', errors='replace'), re.I)
        if not match:
            raise ValueError('SYSTEM.CNF nao informa um executavel BOOT2 de PS2.')
        parts = [p for p in match.group(1).strip().replace('\\', '/').split('/') if p]
        if not parts or any(p in ('.', '..') for p in parts):
            raise ValueError('Caminho de boot invalido.')
        elf = lookup(parts)
        if len(elf) < 52 or elf[:6] != b'\x7fELF\x01\x01' or struct.unpack_from('<H', elf, 18)[0] != 8:
            raise ValueError('O executavel nao e ELF32 MIPS little-endian.')
        destination.mkdir(parents=True, exist_ok=True)
        # Evita sobrescrever uma extracao anterior de outra regiao/versao.
        elf_hash = hashlib.sha256(elf).hexdigest()
        target = destination / elf_hash[:12]
        target.mkdir(exist_ok=True)
        (target / 'SYSTEM.CNF').write_bytes(cnf)
        (target / 'boot.elf').write_bytes(elf)
        metadata = dict(iso=str(iso.resolve()), boot='/'.join(parts),
                        volume=pvd[40:72].decode('ascii', errors='replace').strip(),
                        elf_sha256=elf_hash, elf_bytes=len(elf),
                        entry_point=hex(struct.unpack_from('<I', elf, 24)[0]),
                        note='Extracao concluida. Isto nao comprova recompilacao nem jogo funcionando.')
        (target / 'metadados.json').write_text(json.dumps(metadata, indent=2, ensure_ascii=False), encoding='utf-8')
        print(json.dumps(metadata, indent=2, ensure_ascii=False))
        print('Arquivos extraidos em:', target)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('iso', type=Path)
    parser.add_argument('--saida', type=Path, default=Path(__file__).resolve().parent / 'jogo')
    args = parser.parse_args()
    try:
        extract(args.iso, args.saida)
    except (ValueError, OSError) as error:
        parser.exit(1, 'Erro: ' + str(error) + '\n')
