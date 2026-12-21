// SPDX-License-Identifier: GPL-2.0
#define _GNU_SOURCE
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/syscall.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e9+t.tv_nsec;}
#define T(name,n,call) do{double t=now();for(int i=0;i<(n);i++){call;}printf("%s %.1f\n",name,(now()-t)/(n));}while(0)
int main(void){char b[4096];int z=open("/dev/zero",O_RDONLY),f=open("/tmp/x",O_RDWR|O_CREAT,0600),p[2];(void)!write(f,b,1024);(void)!pipe(p);
T("getppid",500000,syscall(SYS_getppid));
T("read_1B_zero",300000,(void)!read(z,b,1));
T("pread_1KB_file",300000,(void)!pread(f,b,1024,0));
T("pipe_write+read_2calls",200000,((void)!write(p[1],b,1),(void)!read(p[0],b,1)));
return 0;}
