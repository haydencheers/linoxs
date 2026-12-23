// SPDX-License-Identifier: GPL-2.0
/* Could Linux programs be macOS processes? What macOS does with a Linux system
 * call, with a program's fixed low address, and what a request to another
 * process costs (decision 0027). Build and run:
 *   cc -O2 -w -o build/native-process spikes/native-process/probe.c && build/native-process */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <errno.h>
#include <string.h>
#include <os/os_sync_wait_on_address.h>
static double now(void){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
int main(void){
  /* 1: an unpatched Linux getpid: x8=172, svc #0; x16 is what macOS reads */
  register long x0 __asm__("x0")=0, x8 __asm__("x8")=172, x16 __asm__("x16")=20 /* macOS getpid */;
  __asm__ volatile("svc #0":"+r"(x0):"r"(x8),"r"(x16):"cc","memory","x1");
  printf("svc #0 with a Linux number in x8, 20 in x16: macOS answered %ld (getpid is %d)\n",x0,getpid());
  /* 2: where a non-PIE Linux program must be */
  void*p=mmap((void*)0x400000,0x10000,PROT_READ|PROT_WRITE,MAP_FIXED|MAP_ANON|MAP_PRIVATE,-1,0);
  printf("map at 0x400000: %s\n",p==MAP_FAILED?strerror(errno):"ok");
  /* 3: a request to another process and back */
  _Atomic unsigned *s=mmap(0,16384,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANON,-1,0);
  int a[2],b[2];pipe(a);pipe(b);enum{N=100000};char c=0;
  for(int round=0;round<3;round++){
    pid_t k=fork(); if(!k){for(int i=0;i<N;i++){read(a[0],&c,1);write(b[1],&c,1);}_exit(0);}
    double t=now();for(int i=0;i<N;i++){write(a[1],&c,1);read(b[0],&c,1);}t=now()-t;waitpid(k,0,0);
    printf("pipe: %.0f ns there and back\n",t/N);
    s[0]=0; k=fork();
    if(!k){for(unsigned i=0;i<N;i++){while(atomic_load(s)!=2*i+1){unsigned v=atomic_load(s);if(v!=2*i+1)os_sync_wait_on_address(s,v,4,OS_SYNC_WAIT_ON_ADDRESS_SHARED);}atomic_store(s,2*i+2);os_sync_wake_by_address_any(s,4,OS_SYNC_WAKE_BY_ADDRESS_SHARED);}_exit(0);}
    t=now();for(unsigned i=0;i<N;i++){atomic_store(s,2*i+1);os_sync_wake_by_address_any(s,4,OS_SYNC_WAKE_BY_ADDRESS_SHARED);while(atomic_load(s)!=2*i+2){unsigned v=atomic_load(s);if(v!=2*i+2)os_sync_wait_on_address(s,v,4,OS_SYNC_WAIT_ON_ADDRESS_SHARED);}}t=now()-t;waitpid(k,0,0);
    printf("shared memory with sleep and wake: %.0f ns there and back\n",t/N);
  }
}
