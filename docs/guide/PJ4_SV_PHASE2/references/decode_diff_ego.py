#!/usr/bin/env python3
import argparse, struct, csv, zipfile, io, json
from pathlib import Path
import numpy as np

def decode(path):
    b=Path(path).read_bytes(); p=0; frames=[]
    while p<len(b):
        if p+4>len(b): raise ValueError(f'Truncated header at {p}')
        magic,t,n=struct.unpack_from('<BBh',b,p)
        if magic!=0xbf or n<4 or p+n>len(b): raise ValueError(f'Bad header at {p}')
        if t==0xf1 and n==60: a=np.frombuffer(b[p+4:p+n],'<f8').reshape(1,7)
        elif t==0x3d and (n-4)%24==0: a=np.frombuffer(b[p+4:p+n],'<f4').reshape(-1,6)
        elif t==0xe1 and (n-4)%12==0: a=np.frombuffer(b[p+4:p+n],'<f4').reshape(-1,3)
        else: raise ValueError(f'Unsupported type/length {t:#x}/{n} at {p}')
        if not np.isfinite(a).all(): raise ValueError(f'Non-finite data at {p}')
        frames.append((p,t,a)); p+=n
    return frames

def export(frames,out):
    spec={0xf1:('odom.csv',['x','y','z','qx','qy','qz','qw']),0x3d:('inflation.csv',['start_x','start_y','start_z','size_x','size_y','size_z']),0xe1:('trajectory.csv',['x','y','z'])}
    with zipfile.ZipFile(out,'w',zipfile.ZIP_DEFLATED) as z:
        for t,(name,cols) in spec.items():
            with z.open(name,'w') as raw:
                with io.TextIOWrapper(raw,encoding='utf-8',newline='') as f:
                    w=csv.writer(f);w.writerow(['packet_index','byte_offset','point_index']+cols)
                    for i,(p,typ,a) in enumerate(frames):
                        if typ==t:
                            for j,r in enumerate(a): w.writerow([i,p,j]+[float(v) for v in r])
        z.writestr('README.txt','Zero-based packet_index; no recorded timestamps. Coordinates are planner-local. Inflation start is lower corner; size is full edge length. Trajectory samples are constraint points of successful optimization.\n')

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('input');p.add_argument('--out',default='decoded_csv.zip');a=p.parse_args();f=decode(a.input);export(f,a.out);print('Decoded',len(f),'packets to',a.out)
