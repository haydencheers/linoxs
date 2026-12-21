#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""container-rm.py LINOXS COUNT: containers made with --rm, 8 at a time, that
end by themselves, by rm -f, stop after restart, or ^C at any moment: each must
go, leave its name free and give the right status. LINOXS_HOME needs alpine:3."""
import subprocess, os, random, signal, sys, time
from concurrent.futures import ThreadPoolExecutor as P
X=sys.argv[1]; said={}
def r(*a):
    t=time.time(); p=subprocess.run([X,*a],stdin=subprocess.DEVNULL,capture_output=True,text=True,timeout=90)
    n=next((w for w in a if w.startswith('zs')),''); said.setdefault(n,[]).append((' '.join(a[:3]),p.returncode,p.stdout[-70:],p.stderr[-300:],round(time.time()-t,2)))
    return p
bad=[]; waits=[]
# In a job of a shell's background ^C is ignored, and then one before linoxs
# looks after it is lost; nobody who presses it has that.
signal.signal(signal.SIGINT,signal.default_int_handler)
def one(i):
    n=f'zs{i}'; k=i%5
    if k==0:
        a=r('run','--rm','--name',n,'alpine:3','sh','-c',f'echo {i}; exit 3'); ok=(a.returncode,a.stdout)==(3,f'{i}\n')
    elif k==1:
        a=r('run','-d','--rm','--name',n,'alpine:3','sleep','300'); b=r('rm','-f',n); ok=a.returncode==0 and b.returncode==0
    elif k==2:
        a=r('run','-d','--rm','--name',n,'alpine:3','sh','-c','exit 5'); b=r('wait',n); ok=a.returncode==0 and (b.stdout=='5\n' or 'no such container' in b.stderr); waits.append(b.stdout)
    elif k==3:   # Ctrl-C at any moment
        p=subprocess.Popen([X,'run','--rm','--name',n,'alpine:3','sleep','300'],stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True)
        time.sleep(random.random()*1.2); os.killpg(p.pid,signal.SIGINT); a=p
        try: p.wait(40); ok=True
        except subprocess.TimeoutExpired: ok=False; p.kill()
    else:
        a=r('run','-d','--rm','--name',n,'alpine:3','sleep','300'); r('restart','-t','0',n); b=r('stop','-t','0',n); ok=b.returncode==0
    if ok and r('run','--rm','--name',n,'alpine:3','true').returncode: ok=False   # the name is free
    if not ok: bad.append((i,k,a.returncode,getattr(a,'stderr','')))
with P(8) as p: list(p.map(one,range(int(sys.argv[2]))))
for b in bad: print(b[:3],*said.get(f'zs{b[0]}',[]),sep='\n  ')
print(f'{len(bad)} wrong, {len([l for l in r("ps","-a","--format","{{.Names}}").stdout.split() if l.startswith("zs")])} left')
