#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""queue-bench.py: a request through shared memory to another core and back,
against a system call that leaves the VM (plan P.6a). Build first:
spikes/hvf-trap/build.sh. Run it from the repository, with nothing else running."""
import re,statistics as st,subprocess
P='build/hvf-trap/hvf-trap'; D={}
V={'queue, VM to Mac':['--queue'],'queue, Mac to Mac':['--queue','--mac'],'queue, VM to Mac, background':['--queue','--background'],
   'exit and entry only':['--floor'],'system call, full frame':['--bench','--shim','framed-fp','build/guest/bench']}
def one(k,n):
    a=V[k]; a=[a[0],str(n)]+a[1:] if a[0]!='--bench' else a+[str(n)]
    r=subprocess.run([P]+a,capture_output=True,text=True,timeout=60)
    o=r.stdout+r.stderr
    if r.returncode not in(0,): raise SystemExit(f'{k}: {r.returncode} {o[-400:]}')
    m=re.search(r'mean ([\d.]+) ns(?:, (\d+) exits)?',o)
    if not m: raise SystemExit(f'{k}: no figure: {o[-600:]}')
    return float(m[1]),m[2]
for k in V: print('trial',k,one(k,200000),flush=True)
ks=list(V)
for r in range(10):
    for i in range(len(ks)):
        k=ks[(i+r)%len(ks)]; D.setdefault(k,[]).append(one(k,500000 if 'background' in k else 3000000 if 'queue' in k else 1000000)[0])
for k in ks: print(f'{k:32} median {st.median(D[k]):7.1f} ns   ({min(D[k]):.1f} to {max(D[k]):.1f})')
