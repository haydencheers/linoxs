// SPDX-License-Identifier: GPL-2.0
/* gpu-test.sh: textures of integers, filled in four ways, OpenGL ES 3 without a
 * window. Each number printed is to be 77. "buffer" is the one that needs
 * gpu/spirv.c. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static GLuint sh(GLenum t,const char*s){GLuint x=glCreateShader(t);const char*v[]={"#version 300 es\nprecision highp float;precision highp int;precision highp sampler2D;precision highp usampler2D;precision highp isampler2D;\n#ifdef GL_EXT_texture_buffer\n#endif\nprecision highp sampler2DArray;\n",s};glShaderSource(x,2,v,0);glCompileShader(x);GLint k;glGetShaderiv(x,GL_COMPILE_STATUS,&k);if(!k){char b[900];glGetShaderInfoLog(x,900,0,b);puts(b);}return x;}
static GLuint prog(const char*v,const char*f){GLuint p=glCreateProgram();glAttachShader(p,sh(GL_VERTEX_SHADER,v));glAttachShader(p,sh(GL_FRAGMENT_SHADER,f));glBindAttribLocation(p,0,"a");glBindAttribLocation(p,1,"d");glLinkProgram(p);GLint k;glGetProgramiv(p,GL_LINK_STATUS,&k);if(!k){char b[900];glGetProgramInfoLog(p,900,0,b);puts(b);}glUseProgram(p);return p;}
static void check(const char*n,int r,int g,int b,int a){unsigned char p[4];glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,p);int e=glGetError();int ok=abs(p[0]-r)<3&&abs(p[1]-g)<3&&abs(p[2]-b)<3&&abs(p[3]-a)<3&&!e;printf("%s %-28s %d,%d,%d,%d want %d,%d,%d,%d err %x\n",ok?"ok  ":"BAD ",n,p[0],p[1],p[2],p[3],r,g,b,a,e);glClearColor(0,0,0,0);glClear(GL_COLOR_BUFFER_BIT);}
#define VS "in vec2 a;out vec2 u;void main(){u=a*.5+.5;gl_Position=vec4(a,0,1);}"
static GLuint tex(GLenum t,int inf,GLenum f,GLenum ty,const void*d,int store){GLuint x;glGenTextures(1,&x);glBindTexture(t,x);glTexParameteri(t,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(t,GL_TEXTURE_MAG_FILTER,GL_NEAREST);glTexParameteri(t,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(t,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
 if(store){glTexStorage2D(t,1,inf,64,64);if(d)glTexSubImage2D(t,0,0,0,64,64,f,ty,d);}else glTexImage2D(t,0,inf,64,64,0,f,ty,d);return x;}
static void tri(void){glDrawArrays(GL_TRIANGLES,0,3);}
int main(void){
 PFNEGLGETPLATFORMDISPLAYEXTPROC gp=(void*)eglGetProcAddress("eglGetPlatformDisplayEXT");
 EGLDisplay d=gp(EGL_PLATFORM_SURFACELESS_MESA,0,0);eglInitialize(d,0,0);eglBindAPI(EGL_OPENGL_ES_API);
 EGLint ca[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_SURFACE_TYPE,0,EGL_NONE},n;EGLConfig c;eglChooseConfig(d,ca,&c,1,&n);
 EGLint xa[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};EGLContext x=eglCreateContext(d,c,0,xa);eglMakeCurrent(d,0,0,x);printf("%s\n%s\n",glGetString(GL_RENDERER),glGetString(GL_VERSION));
 GLuint out=tex(GL_TEXTURE_2D,GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,0,1),fb;glGenFramebuffers(1,&fb);glBindFramebuffer(GL_FRAMEBUFFER,fb);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,out,0);glViewport(0,0,64,64);
 GLuint va,b,ib;glGenVertexArrays(1,&va);glBindVertexArray(va);glGenBuffers(1,&b);glBindBuffer(GL_ARRAY_BUFFER,b);float q[]={-1,-1,3,-1,-1,3};glBufferData(GL_ARRAY_BUFFER,sizeof q,q,GL_STATIC_DRAW);glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,0,0,0);
 static unsigned char px[64*64*4],r8[64*64];static float ff[64*64*4];static int ii[64*64*4];
 for(int i=0;i<64*64;i++){px[i*4]=40;px[i*4+1]=80;px[i*4+2]=120;px[i*4+3]=200;r8[i]=100;ff[i*4]=.25;ff[i*4+1]=.5;ff[i*4+2]=.75;ff[i*4+3]=1;ii[i*4]=10;ii[i*4+1]=20;ii[i*4+2]=30;ii[i*4+3]=40;}

 struct{const char*n;int inf;GLenum f,ty;int c,b,u;}F[]={{"R32I",GL_R32I,GL_RED_INTEGER,GL_INT,1,4,0},{"RG32I",GL_RG32I,GL_RG_INTEGER,GL_INT,2,4,0},{"RGBA32I",GL_RGBA32I,GL_RGBA_INTEGER,GL_INT,4,4,0},{"RGBA32UI",GL_RGBA32UI,GL_RGBA_INTEGER,GL_UNSIGNED_INT,4,4,1},{"RGBA16I",GL_RGBA16I,GL_RGBA_INTEGER,GL_SHORT,4,2,0},{"RGBA16UI",GL_RGBA16UI,GL_RGBA_INTEGER,GL_UNSIGNED_SHORT,4,2,1},{"RGBA8I",GL_RGBA8I,GL_RGBA_INTEGER,GL_BYTE,4,1,0},{"RGBA8UI",GL_RGBA8UI,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,4,1,1}};
 GLuint pi=prog(VS,"uniform isampler2D s;in vec2 u;out vec4 o;void main(){o=vec4(texelFetch(s,ivec2(u*64.),0).r)/255.;}"),pu=prog(VS,"uniform usampler2D s;in vec2 u;out vec4 o;void main(){o=vec4(texelFetch(s,ivec2(u*64.),0).r)/255.;}");
 GLuint wi=prog(VS,"out ivec4 o;void main(){o=ivec4(77);}"),wu=prog(VS,"out uvec4 o;void main(){o=uvec4(77u);}");GLuint f2;glGenFramebuffers(1,&f2);
 for(int k=0;k<8;k++){static char d[1<<20];for(int i=0;i<64*64*F[k].c;i++)if(F[k].b==4)((int*)d)[i]=77;else if(F[k].b==2)((short*)d)[i]=77;else d[i]=77;printf("%-9s",F[k].n);
  for(int how=0;how<4;how++){GLuint t=tex(GL_TEXTURE_2D,F[k].inf,F[k].f,F[k].ty,0,1);const char*H[]={"memory","buffer","clear","shader"};
   if(how==0)glTexSubImage2D(GL_TEXTURE_2D,0,0,0,64,64,F[k].f,F[k].ty,d);
   if(how==1){GLuint pb;glGenBuffers(1,&pb);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,pb);glBufferData(GL_PIXEL_UNPACK_BUFFER,sizeof d,d,GL_STREAM_DRAW);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,64,64,F[k].f,F[k].ty,0);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);}
   if(how>1){glBindFramebuffer(GL_FRAMEBUFFER,f2);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t,0);int v[4]={77,77,77,77};if(how==2){if(F[k].u)glClearBufferuiv(GL_COLOR,0,(void*)v);else glClearBufferiv(GL_COLOR,0,v);}else{glUseProgram(F[k].u?wu:wi);tri();}glBindFramebuffer(GL_FRAMEBUFFER,fb);}
   glBindTexture(GL_TEXTURE_2D,t);glUseProgram(F[k].u?pu:pi);tri();unsigned char q[4];glReadPixels(20,20,1,1,GL_RGBA,GL_UNSIGNED_BYTE,q);printf("  %s %d",H[how],q[0]);}
  printf("  err %x\n",glGetError());}
 return 0;}
