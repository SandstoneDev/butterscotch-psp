"""Compare resource IDs and bytecode payloads of old/new GMS1 compiler output."""
from pathlib import Path
import struct
import hashlib
import argparse
import json


def read(path):
    raw = path.read_bytes()
    u = lambda p: struct.unpack_from('<I',raw,p)[0]
    s = lambda p: raw[u(p):raw.index(0,u(p))].decode()
    chunks = {}
    p = 8
    while p < len(raw):
        tag = raw[p:p+4].decode()
        chunks[tag] = p+8
        p += 8+u(p+4)
    resources = {}
    code = {}
    metadata = {}
    for tag in ['SPRT','SOND','FONT','BGND','OBJT','ROOM','CODE','SCPT']:
        p = chunks[tag]
        entries = [u(p+4+4*i) for i in range(u(p))]
        resources[tag] = [s(e) for e in entries]
        if tag == 'CODE':
            for e in entries:
                start = e+12+struct.unpack_from('<i',raw,e+12)[0]
                code[s(e)] = raw[start:start+u(e+4)]
        if tag == 'SPRT':
            for e in entries:
                metadata[s(e)] = (raw[e+4:e+44],raw[e+48:e+56],u(e+56))
    return resources,code,metadata


def main(old,new):
    a,ac,am = read(old)
    b,bc,bm = read(new)
    assert a == b, 'resource names/IDs changed'
    different_code = [name for name in ac if ac[name] != bc[name]]
    assert not different_code, different_code
    assert all(am[n][:2] == bm[n][:2] for n in am), 'source dimensions/bounds/origins changed'
    frame_changes = {n:[am[n][2],bm[n][2]] for n in am if am[n][2] != bm[n][2]}
    print(json.dumps(dict(resource_counts={k:len(v) for k,v in b.items()},
        code_entries_identical=len(ac),bytecode_bytes=sum(map(len,ac.values())),
        bytecode_sha256=hashlib.sha256(b''.join(bc.values())).hexdigest(),
        restored_frame_counts=frame_changes,new_win_sha256=hashlib.sha256(new.read_bytes()).hexdigest()),indent=2))


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('old',type=Path)
    parser.add_argument('new',type=Path)
    args=parser.parse_args()
    main(args.old,args.new)
