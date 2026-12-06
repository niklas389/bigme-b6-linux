#!/usr/bin/env python3
"""Split the MediaTek log store at the end of an expdb dump into per-boot logs.

Usage: logstore_extract.py expdb.bin outdir
Layout (MT6765, 2026-12-06): ring buffer = last 2 MiB of expdb; index at end-0x200,
signature 0x5678ef90; entries (type, start, end) from end-0x200+0x34. type 1 = pl+lk log,
5 = preloader-only, 2 = other."""
import struct,re,sys,os
src,outdir=sys.argv[1],sys.argv[2]; os.makedirs(outdir,exist_ok=True)
d=open(src,'rb').read()
BASE=len(d)-0x200000; H=len(d)-0x200
o=H+0x34; ents=[]
while o+12<=len(d):
    t,s,e=struct.unpack_from('<3I',d,o)
    if (t,s,e)==(0,0,0): break
    ents.append((t,s,e)); o+=12
for n,(t,s,e) in enumerate(ents):
    blob=d[BASE+s:BASE+e] if e>=s else b''
    lines=[l for l in re.split(r'[\r\n]+',blob.decode('latin1')) if l.strip()]
    open(f'{outdir}/{n:02d}_type{t}.txt','w').write('\n'.join(lines))
    lk=[l for l in lines if re.match(r'\[\d+\] ',l)]
    print(f"{n:2d} type {t} {hex(s)}-{hex(e)} {len(blob):7d}B {len(lines):5d} lines | last LK: {lk[-1][:100] if lk else '-'}")
