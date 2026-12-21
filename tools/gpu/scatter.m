// SPDX-License-Identifier: GPL-2.0
// Does Metal take scattered pages of a shared file, mapped next to each other, as one buffer?
#import <Metal/Metal.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <fcntl.h>
#define P 16384
static double now(void){ return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1e6; }
int main(void){ @autoreleasepool {
 setbuf(stdout,NULL);
 id<MTLDevice> d=MTLCreateSystemDefaultDevice(); printf("%s, hasUnifiedMemory %d, maxBuffer %.1f GB\n",d.name.UTF8String,d.hasUnifiedMemory,d.maxBufferLength/1e9);
 NSError *e=nil; id<MTLLibrary> l=[d newLibraryWithSource:@"kernel void f(device uint *a [[buffer(0)]], uint i [[thread_position_in_grid]]) { a[i] = a[i] * 3 + i; }" options:nil error:&e];
 id<MTLComputePipelineState> ps=[d newComputePipelineStateWithFunction:[l newFunctionWithName:@"f"] error:&e];
 id<MTLCommandQueue> q=[d newCommandQueue];
 char path[]="/tmp/linoxs-gpu.XXXXXX"; int how;
 for(how=0;how<2;how++){
  int fd; size_t all=1024L*P*16;
  if(how){ shm_unlink("/lxgpu"); fd=shm_open("/lxgpu",O_RDWR|O_CREAT|O_EXCL,0600); shm_unlink("/lxgpu"); } else { fd=mkstemp(path); unlink(path); }
  if(ftruncate(fd,all)){perror("ftruncate");return 1;}
  uint8_t *guest=mmap(0,all,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
  for(int n=1;n<=4096;n*=16){ size_t size=(size_t)n*P; double t=now();
   uint8_t *at=mmap(0,size,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
   // every page from elsewhere, in reverse and with gaps
   for(int i=0;i<n;i++){ size_t pg=(size_t)(n-1-i)*3+1; if(mmap(at+(size_t)i*P,P,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,pg*P)==MAP_FAILED){perror("mmap");return 1;} }
   double t1=now();
   for(int i=0;i<n;i++){ uint32_t *w=(uint32_t*)(guest+((size_t)(n-1-i)*3+1)*P); for(int k=0;k<P/4;k++) w[k]=i+k; }
   double t2=now();
   id<MTLBuffer> b=[d newBufferWithBytesNoCopy:at length:size options:MTLResourceStorageModeShared deallocator:nil];
   double t3=now();
   printf("%s, %d pages: map %.2f ms, buffer %.2f ms: %s",how?"shm":"file",n,t1-t,t3-t2,b?"yes":"NO");
   if(b){ id<MTLCommandBuffer> c=[q commandBuffer]; id<MTLComputeCommandEncoder> x=[c computeCommandEncoder]; [x setComputePipelineState:ps]; [x setBuffer:b offset:0 atIndex:0];
    [x dispatchThreads:MTLSizeMake(size/4,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)]; [x endEncoding]; [c commit]; [c waitUntilCompleted];
    size_t bad=0; for(int i=0;i<n;i++){ uint32_t *w=(uint32_t*)(guest+((size_t)(n-1-i)*3+1)*P); for(uint32_t k=0;k<P/4;k++) bad+= w[k]!=(uint32_t)(i+k)*3+(uint32_t)(i*(P/4)+k); }
    printf(", GPU wrote: %zu wrong of %zu, error %s\n",bad,size/4,c.error.localizedDescription.UTF8String?:"none");
    // a texture on it, as a window's picture would be
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:64 height:MIN(64,(int)(size/4096)) mipmapped:NO]; td.storageMode=MTLStorageModeShared; td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
    id<MTLTexture> tx=[b newTextureWithDescriptor:td offset:0 bytesPerRow:4096]; printf("    linear texture that can be drawn to: %s\n",tx?"yes":"NO");
   } else printf("\n");
  } }
 MTLHeapDescriptor *h=[MTLHeapDescriptor new]; h.size=1<<24; h.storageMode=MTLStorageModeShared; h.type=MTLHeapTypePlacement; printf("placement heap, shared: %s\n",[d newHeapWithDescriptor:h]?"yes":"NO");
}}
