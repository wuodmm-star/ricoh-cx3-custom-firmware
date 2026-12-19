"""The scan that listed 0x204db5c8..0x204dcc24 as unreferenced (v18 brick). Kept as evidence: see README.md.
"No reference from outside" is NOT proof that a block is unused."""
import os
import sys, pickle, time, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import refscan as R
idx = pickle.load(open(os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'film', 'idx.pkl'),'rb'))
fns = sorted(int(k[4:],16) for k in idx)
t=time.time(); c = R.build(); print('built %.0f s' % (time.time()-t), flush=True)
src=[a for a,v,k in c['br']+c['se']]; tgt=[v for a,v,k in c['br']+c['se']]
for load,size,rom in R.SECS:
    blob=np.frombuffer(R.d[rom+0x200:rom+0x200+size],np.uint8).astype(np.uint32)
    n=len(blob)-3
    v=(blob[:n]<<24)|(blob[1:n+1]<<16)|(blob[2:n+2]<<8)|blob[3:n+3]
    m=(v>=0x20000000)&(v<0x20800000)
    src+=list((np.nonzero(m)[0]+load).tolist()); tgt+=list(v[m].tolist())
src=np.array(src,np.int64); tgt=np.array(tgt,np.int64); o=np.argsort(tgt); src=src[o]; tgt=tgt[o]
print('refs', len(tgt), flush=True)
out=[]
for i,f in enumerate(fns[:-1]):
    lo,hi=f,fns[i+1]
    if hi-lo<120: continue
    a,b=np.searchsorted(tgt,lo),np.searchsorted(tgt,hi)
    s=src[a:b]
    if not np.any((s<lo)|(s>=hi)): out.append((hi-lo,lo,hi))
out.sort(reverse=True)
for n,lo,hi in out[:50]: print('%08x..%08x %5d' % (lo,hi,n))
print('total', sum(o[0] for o in out), 'in', len(out))
