from pathlib import Path
import struct
b=(Path(__file__).parent/'logs/vif-entrada.bin').read_bytes()
off=index=0
cl=wl=1
while off+4<=len(b):
    size=struct.unpack_from('<I',b,off)[0];off+=4
    data=b[off:off+size];off+=size
    print('PACKET',index,'bytes',size);index+=1;p=0
    while p+4<=len(data):
        cmd=struct.unpack_from('<I',data,p)[0];where=p;p+=4
        op=(cmd>>24)&127;num=(cmd>>16)&255;imm=cmd&65535
        length=0
        if op==1:
            # CL=0 consumes no UNPACK source vectors; WL=0 encodes 256 writes.
            cl=imm&255
            wl=((imm>>8)&255) or 256
        if op==0x20:length=4
        if op in (0x30,0x31):length=16
        if op==0x4a:length=(num or 256)*8
        if op in (0x50,0x51):length=(imm or 65536)*16
        if op&0x60==0x60:
            vn=(op>>2)&3;vl=op&3;n=num or 256
            source=n if cl>=wl else (n//wl)*cl+min(n%wl,cl)
            bits=16 if vl==3 and vn==3 else (vn+1)*(32>>vl)
            length=((source*bits+7)//8+3)&~3
        if op and op!=0x4a:
            print(f' @{where:05x} op={op:02x} num={num} imm={imm:04x} bytes={length}')
            if op&0x60==0x60 and 0xc0 <= (imm&1023) <=0xc8:
                print(' payload',data[p:p+length].hex())
        p+=length
        if p>len(data):print('TRUNCATED',p-len(data));break
