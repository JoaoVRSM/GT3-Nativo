"""Inspeciona pacotes capturados, sem alterar os dados do jogo."""
from pathlib import Path
import struct
path = Path(__file__).parent / 'logs/gif-coordenadas.bin'
data = path.read_bytes()
offset = index = 0
while offset + 12 <= len(data):
    size, pc, ra = struct.unpack_from('<III', data, offset)
    offset += 12
    packet = data[offset:offset+size]
    offset += size
    print(f'PACKET {index} bytes={size} pc={pc:x} ra={ra:x}')
    index += 1
    p = 0
    while p + 16 <= len(packet):
        lo,hi = struct.unpack_from('<QQ', packet,p);p+=16
        loops = lo & 0x7fff
        mode = (lo>>58)&3
        nreg = ((lo>>60)&15) or 16
        regs = [(hi>>(4*i))&15 for i in range(nreg)]
        if mode in (2,3):p+=loops*16;continue
        unit = 16 if mode==0 else 8
        for i in range(loops*nreg):
            if p+unit>len(packet):break
            values=struct.unpack_from('<QQ' if unit==16 else '<Q',packet,p)
            reg=regs[i%nreg]
            if reg in (4,5,12,13):
                print(f' vertex offset={p:x} mode={mode} reg={reg:x} raw='+','.join(f'{v:016x}' for v in values))
            p+=unit
        if mode==1 and loops*nreg%2:p+=8
