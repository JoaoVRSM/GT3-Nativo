"""Converte CORE.GT3 descomprimido em ELF32 para pesquisa local.

Formato documentado por Nenkai: https://nenkai.github.io/gt-modding-hub/formats/ps2_core/
O ELF resultante preserva os bytes e enderecos; as secoes ainda precisam de analise.
"""
import argparse
import hashlib
import json
import struct
import zlib
from pathlib import Path


def convert(source, target, text_end=None, bss_end=None):
    raw = source.read_bytes()
    if len(raw) < 6 or raw[:2] != b'\x01\x01':
        raise ValueError('Esperado CORE.GT3 sem camada de criptografia.')
    expected = struct.unpack_from('<I', raw, 2)[0]
    if not 1 <= expected <= 32 * 1024 * 1024:
        raise ValueError('Tamanho de CORE invalido.')
    decoder = zlib.decompressobj(-15)
    data = decoder.decompress(raw[6:], expected + 1)
    if not decoder.eof or len(data) != expected:
        raise ValueError('CORE truncado ou tamanho de descompressao incorreto.')
    offset = 0

    def take(length):
        nonlocal offset
        if length < 0 or offset + length > len(data):
            raise ValueError('Cabecalho de CORE invalido.')
        result = data[offset:offset + length]
        offset += length
        return result

    for _ in range(2):
        take(struct.unpack('<H', take(2))[0])
    count, entry = struct.unpack('<II', take(8))
    if not 1 <= count <= 32:
        raise ValueError('Numero de segmentos invalido.')
    segments = []
    for _ in range(count):
        address, length = struct.unpack('<II', take(8))
        if address + length > 32 * 1024 * 1024:
            raise ValueError('Segmento fora da RAM de PS2.')
        segments.append((address, take(length)))
    if offset != len(data) or not any(a <= entry < a + len(b) for a, b in segments):
        raise ValueError('Estrutura ou entrada de CORE invalida.')
    names = bytearray(b'\0.shstrtab\0')
    section_names = []
    def name_index(name):
        index = len(names)
        names.extend(name.encode() + b'\0')
        return index
    program_count = count + (1 if text_end else 0)
    image = bytearray(52 + 32 * program_count)
    program_headers = []
    section_headers = [(0,) * 10]
    metadata = []
    for i, (address, content) in enumerate(segments):
        image += bytes((-len(image)) % 16)
        file_offset = len(image)
        image += content
        memory_size = max(len(content), (bss_end - address) if bss_end and i == 0 else 0)
        if text_end and i == 0:
            if not address < text_end < address + len(content) or text_end % 16:
                raise ValueError('Limite .text invalido.')
            text_size = text_end - address
            program_headers.append((1, file_offset, address, address, text_size, text_size, 5, 16))
            program_headers.append((1, file_offset + text_size, text_end, text_end,
                                    len(content) - text_size, memory_size - text_size, 6, 16))
            section_headers.append((name_index('.text'), 1, 6, address, file_offset, text_size, 0, 0, 16, 0))
            section_headers.append((name_index('.data'), 1, 3, text_end, file_offset + text_size, len(content) - text_size, 0, 0, 16, 0))
        else:
            program_headers.append((1, file_offset, address, address, len(content), memory_size, 7, 16))
            section_headers.append((name_index('.text' if i == 0 else f'.segment{i}'), 1, 7, address, file_offset, len(content), 0, 0, 16, 0))
        if bss_end and i == 0 and bss_end > address + len(content):
            section_headers.append((name_index('.bss'), 8, 3, address + len(content), 0, bss_end - address - len(content), 0, 0, 1, 0))
        metadata.append(dict(address=hex(address), bytes=len(content), sha256=hashlib.sha256(content).hexdigest()))
    names_offset = len(image)
    image += names
    section_headers.append((1, 3, 0, 0, names_offset, len(names), 0, 0, 1, 0))
    image += bytes((-len(image)) % 16)
    section_offset = len(image)
    for values in section_headers:
        image += struct.pack('<10I', *values)
    struct.pack_into('<16sHHIIIIIHHHHHH', image, 0,
                     b'\x7fELF\x01\x01\x01' + bytes(9), 2, 8, 1, entry, 52,
                     section_offset, 0x20924001, 52, 32, program_count, 40,
                     len(section_headers), len(section_headers) - 1)
    for i, values in enumerate(program_headers):
        struct.pack_into('<8I', image, 52 + 32 * i, *values)
    target.write_bytes(image)
    # Confere os segmentos do ELF contra os bytes originais do CORE.
    for header, (address, content) in zip(program_headers, segments):
        assert image[header[1]:header[1] + len(content)] == content
        assert header[2] == address
    report = dict(source_sha256=hashlib.sha256(raw).hexdigest(), entry=hex(entry),
                  segments=metadata, output_sha256=hashlib.sha256(image).hexdigest(),
                  text_end=hex(text_end) if text_end else None, bss_end=hex(bss_end) if bss_end else None,
                  note='Limites de secoes informados para pesquisa. Nenhuma execucao validada.')
    target.with_suffix('.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('core', type=Path)
    parser.add_argument('elf', type=Path)
    parser.add_argument('--fim-texto', type=lambda n: int(n, 0))
    parser.add_argument('--fim-bss', type=lambda n: int(n, 0))
    args = parser.parse_args()
    convert(args.core, args.elf, args.fim_texto, args.fim_bss)
