
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
typedef void (*__eglMustCastToProperFunctionPointerType)(void);
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int EGLint;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLSync;
typedef void *EGLImage;
typedef void *EGLClientBuffer;
typedef void *EGLNativeDisplayType;
typedef void *EGLNativeWindowType;
typedef void *EGLNativePixmapType;
typedef intptr_t EGLAttrib;
typedef uint64_t EGLuint64KHR;
typedef uint64_t EGLTime;
typedef unsigned int GLboolean;
typedef signed char GLbyte;
typedef unsigned char GLubyte;
typedef char GLchar;
typedef short GLshort;
typedef unsigned short GLushort;
typedef int GLint;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef float GLfloat;
typedef float GLclampf;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef void *GLsync;
typedef void (*GLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
typedef struct { unsigned char *data; size_t len, cap, off; } Buf;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int sock = -1;
static unsigned char *kept;
static void *mapped_guest;
static size_t mapped_len;
static int pix_align = 4;
static void buf_init(Buf *b){ b->data=NULL; b->len=b->cap=b->off=0; }
static void buf_free(Buf *b){ free(b->data); buf_init(b); }
static void buf_need(Buf *b, size_t n){ if(b->len+n<=b->cap) return; size_t cap=b->cap?b->cap:256; while(cap<b->len+n) cap*=2; b->data=realloc(b->data,cap); b->cap=cap; }
static void buf_put(Buf *b,const void *p,size_t n){ buf_need(b,n); if(n) memcpy(b->data+b->len,p,n); b->len+=n; }
static void buf_u64(Buf *b,uint64_t v){ buf_put(b,&v,8); }
static void buf_f32(Buf *b,float f){ uint32_t u; memcpy(&u,&f,4); buf_u64(b,u); }
static uint64_t buf_get_u64(Buf *b){ uint64_t v=0; if(b->off+8<=b->len) memcpy(&v,b->data+b->off,8); b->off+=8; return v; }
static void pack_bytes(Buf *b,const void *p,size_t n){ buf_u64(b,p?(uint64_t)n:UINT64_MAX); if(p&&n) buf_put(b,p,n); }
static void pack_cstr(Buf *b,const char *s){ pack_bytes(b,s,s?strlen(s)+1:0); }
static void pack_maybe_len(Buf *b,const char *s,int length){ if(!s){ pack_bytes(b,NULL,0); return;} pack_bytes(b,s,length>=0?(size_t)length:strlen(s)+1); }
static void pack_counted_in(Buf *b,const void *p,size_t n){ if(!p){ buf_u64(b,UINT64_MAX); return;} pack_bytes(b,p,n); }
static void pack_i32s(Buf *b,int count,const int *v){ buf_u64(b,(uint64_t)(count<0?0:count)); if(v&&count>0) buf_put(b,v,(size_t)count*4); }
static void pack_strings(Buf *b,int count,const char *const *s){ buf_u64(b,(uint64_t)count); for(int i=0;i<count;i++) pack_cstr(b,s?s[i]:NULL); }
static void pack_attrib(Buf *b,const int *a){ int n=0; if(a) while(a[n]!=0x3038 && n<64) n++; buf_u64(b,(uint64_t)n); if(a&&n) buf_put(b,a,(size_t)n*4); buf_u64(b,0x3038); }
static void take_out(Buf *b,void *dst,size_t max){ uint64_t n=buf_get_u64(b); if(n==UINT64_MAX) return; if(dst&&n) memcpy(dst,b->data+b->off,n<max?n:max); b->off+=(size_t)n; }
static void take_packed(Buf *b,void *dst){ uint64_t n=buf_get_u64(b); if(n==UINT64_MAX) return; if(dst&&n) memcpy(dst,b->data+b->off,(size_t)n); b->off+=(size_t)n; }
/* Value counts follow the GLES query tables. -1 means the host packed the live count. */
static int gl_state_count(unsigned pname){
    switch(pname){
    case 0x846Du: case 0x846Eu: case 0x0B70u: case 0x0D3Au: case 0x825Du: return 2;
    case 0x91BEu: case 0x91BFu: return 3;
    case 0x8005u: case 0x0C22u: case 0x0C23u: case 0x0C10u: case 0x0BA2u: return 4;
    case 0x86A3u: case 0x87FFu: case 0x8DF8u: return -1;
    default: return 1;
    }
}
static size_t gl_state_bytes(unsigned pname, size_t elem){
    int n=gl_state_count(pname);
    if(n<0) return (size_t)-1;
    return (size_t)n*elem;
}
static void take_state(Buf *b, void *dst, unsigned pname, size_t elem){
    size_t bytes=gl_state_bytes(pname, elem);
    if(bytes==(size_t)-1) take_packed(b, dst);
    else take_out(b, dst, bytes);
}
static size_t gl_tex_param_bytes(unsigned pname, size_t elem){
    return pname==0x1004u ? 4*elem : elem;
}
static size_t gl_vertex_attrib_bytes(unsigned pname, size_t elem){
    return pname==0x8626u ? 4*elem : elem;
}
static size_t gl_multisample_bytes(unsigned pname){
    return pname==0x8E50u ? 8 : 4;
}
static size_t gl_uniform_block_bytes(unsigned pname){
    return pname==0x8A43u ? (size_t)-1 : 4;
}
static const char *guest_keep_cstr(Buf *b){ uint64_t n=buf_get_u64(b); free(kept); kept=NULL; if(n==UINT64_MAX||!n) return NULL; kept=malloc(n); memcpy(kept,b->data+b->off,n); b->off+=n; return (char*)kept; }
static void *guest_keep_map(Buf *b){ uint64_t n=buf_get_u64(b); free(mapped_guest); mapped_guest=NULL; mapped_len=0; if(n==UINT64_MAX||!n) return NULL; mapped_guest=malloc(n); memcpy(mapped_guest,b->data+b->off,n); mapped_len=n; b->off+=n; return mapped_guest; }
static size_t pixel_bytes(int w,int h,int d,unsigned format,unsigned type){
    int comps=4; if(format==0x1907||format==0x8C40) comps=3; else if(format==0x1908||format==0x80E1||format==0x8227) comps=4; else if(format==0x190A||format==0x8228) comps=2; else if(format==0x1909||format==0x1906||format==0x8D94) comps=1;
    int size=comps; if(type==0x1403||type==0x140B||type==0x8363) size=comps*2; else if(type==0x1405||type==0x1406) size=comps*4; else if(type==0x8368||type==0x8033||type==0x8034) size=2;
    if(w<0) w=0; if(h<0) h=0; if(d<1) d=1;
    size_t row=(size_t)w*(size_t)size; size_t align=(size_t)pix_align; if(align>1) row=(row+align-1)&~(align-1);
    (void)format; return row*(size_t)h*(size_t)d;
}
static int connect_host(void){
    if(sock>=0) return 0;
    const char *path=getenv("MOI3_GL_SOCK");
    if(!path) path="/tmp/moi3-gl.sock";
    sock=socket(AF_UNIX,SOCK_STREAM,0); if(sock<0) return -1;
    struct sockaddr_un addr; memset(&addr,0,sizeof addr); addr.sun_family=AF_UNIX; strncpy(addr.sun_path,path,sizeof addr.sun_path-1);
    if(connect(sock,(struct sockaddr*)&addr,sizeof addr)!=0){ close(sock); sock=-1; fprintf(stderr,"gl-shim: cannot connect to %s\n", path); return -1; }
    return 0;
}
static int write_all(int fd,const void *p,size_t n){ const unsigned char *c=p; while(n){ ssize_t w=write(fd,c,n); if(w<=0) return -1; c+=w; n-=(size_t)w;} return 0; }
static int read_all(int fd,void *p,size_t n){ unsigned char *c=p; while(n){ ssize_t r=read(fd,c,n); if(r<=0) return -1; c+=r; n-=(size_t)r;} return 0; }
static int rpc(uint32_t op,Buf *in,Buf *out){
    pthread_mutex_lock(&lock); int rc=-1;
    if(connect_host()==0){
        uint32_t hdr[2]={op,(uint32_t)in->len};
        if(write_all(sock,hdr,8)==0 && write_all(sock,in->data,in->len)==0){
            uint32_t rh[2];
            if(read_all(sock,rh,8)==0){ buf_need(out, rh[1]?rh[1]:1); out->len=rh[1]; if(rh[1]==0 || read_all(sock,out->data,rh[1])==0) rc = rh[0]==0?0:-1; }
        }
    }
    pthread_mutex_unlock(&lock); return rc;
}

EGLBoolean eglBindAPI(EGLenum api) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)api);
    if (rpc(1, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(2, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint * attrib_list, EGLConfig * configs, EGLint config_size, EGLint * num_config) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    pack_attrib(&in, (const int *)attrib_list);
    buf_u64(&in, configs ? 1 : 0);
    buf_u64(&in, (uint64_t)(uintptr_t)config_size);
    buf_u64(&in, num_config ? 1 : 0);
    if (rpc(3, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, configs, 64);
    take_out(&out, num_config, num_config ? sizeof(*num_config) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLint eglClientWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags, EGLTime timeout) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)flags);
    buf_u64(&in, (uint64_t)(uintptr_t)timeout);
    if (rpc(4, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLint result = (EGLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, EGLNativePixmapType target) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    if (rpc(5, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context, const EGLint * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, (uint64_t)(uintptr_t)share_context);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(6, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLContext result = (EGLContext)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLImage eglCreateImage(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buffer, const EGLAttrib * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)ctx);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(7, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLImage result = (EGLImage)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype, EGLClientBuffer buffer, EGLConfig config, const EGLint * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)buftype);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(8, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(9, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config, EGLNativePixmapType pixmap, const EGLint * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, (uint64_t)(uintptr_t)pixmap);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(10, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig config, void * native_pixmap, const EGLAttrib * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, native_pixmap ? 1 : 0);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(11, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    take_out(&out, native_pixmap, 64);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config, void * native_window, const EGLAttrib * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, native_window ? 1 : 0);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(12, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    take_out(&out, native_window, 64);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSync eglCreateSync(EGLDisplay dpy, EGLenum type, const EGLAttrib * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(13, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSync result = (EGLSync)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, EGLNativeWindowType win, const EGLint * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, (uint64_t)(uintptr_t)win);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(14, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)ctx);
    if (rpc(15, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglDestroyImage(EGLDisplay dpy, EGLImage image) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)image);
    if (rpc(16, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    if (rpc(17, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglDestroySync(EGLDisplay dpy, EGLSync sync) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    if (rpc(18, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)config);
    buf_u64(&in, (uint64_t)(uintptr_t)attribute);
    buf_u64(&in, value ? 1 : 0);
    if (rpc(19, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, value, value ? sizeof(*value) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig * configs, EGLint config_size, EGLint * num_config) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, configs ? 1 : 0);
    buf_u64(&in, (uint64_t)(uintptr_t)config_size);
    buf_u64(&in, num_config ? 1 : 0);
    if (rpc(20, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, configs, configs ? config_size * sizeof(EGLConfig) : 0);
    take_out(&out, num_config, num_config ? sizeof(*num_config) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLContext eglGetCurrentContext(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(21, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLContext result = (EGLContext)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLDisplay eglGetCurrentDisplay(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(22, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLDisplay result = (EGLDisplay)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLSurface eglGetCurrentSurface(EGLint readdraw) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)readdraw);
    if (rpc(23, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLSurface result = (EGLSurface)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType display_id) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)display_id);
    if (rpc(24, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLDisplay result = (EGLDisplay)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLint eglGetError(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(25, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLint result = (EGLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLDisplay eglGetPlatformDisplay(EGLenum platform, void * native_display, const EGLAttrib * attrib_list) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)platform);
    buf_u64(&in, native_display ? 1 : 0);
    pack_attrib(&in, (const int *)attrib_list);
    if (rpc(26, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLDisplay result = (EGLDisplay)buf_get_u64(&out);
    take_out(&out, native_display, 64);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglGetSyncAttrib(EGLDisplay dpy, EGLSync sync, EGLint attribute, EGLAttrib * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)attribute);
    buf_u64(&in, value ? 1 : 0);
    if (rpc(28, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, value, value ? sizeof(*value) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglInitialize(EGLDisplay dpy, EGLint * major, EGLint * minor) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, major ? 1 : 0);
    buf_u64(&in, minor ? 1 : 0);
    if (rpc(29, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, major, major ? sizeof(*major) : 0);
    take_out(&out, minor, minor ? sizeof(*minor) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)draw);
    buf_u64(&in, (uint64_t)(uintptr_t)read);
    buf_u64(&in, (uint64_t)(uintptr_t)ctx);
    if (rpc(30, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLenum eglQueryAPI(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(31, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLenum result = (EGLenum)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute, EGLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)ctx);
    buf_u64(&in, (uint64_t)(uintptr_t)attribute);
    buf_u64(&in, value ? 1 : 0);
    if (rpc(32, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, value, value ? sizeof(*value) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

const char * eglQueryString(EGLDisplay dpy, EGLint name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)name);
    if (rpc(33, &in, &out) != 0) { buf_free(&in); buf_free(&out); return NULL; }
    const char *result = guest_keep_cstr(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    buf_u64(&in, (uint64_t)(uintptr_t)attribute);
    buf_u64(&in, value ? 1 : 0);
    if (rpc(34, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    take_out(&out, value, value ? sizeof(*value) : 0);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(35, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglReleaseThread(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(36, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    buf_u64(&in, (uint64_t)(uintptr_t)attribute);
    buf_u64(&in, (uint64_t)(uintptr_t)value);
    if (rpc(37, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)surface);
    if (rpc(38, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)interval);
    if (rpc(39, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglTerminate(EGLDisplay dpy) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    if (rpc(40, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglWaitClient(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(41, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglWaitGL(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(42, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglWaitNative(EGLint engine) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)engine);
    if (rpc(43, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

EGLBoolean eglWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)dpy);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)flags);
    if (rpc(44, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    EGLBoolean result = (EGLBoolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glActiveShaderProgram(GLuint pipeline, GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(45, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glActiveTexture(GLenum texture) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    if (rpc(46, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glAttachShader(GLuint program, GLuint shader) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    if (rpc(47, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBeginQuery(GLenum target, GLuint id) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    if (rpc(48, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBeginTransformFeedback(GLenum primitiveMode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)primitiveMode);
    if (rpc(49, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindAttribLocation(GLuint program, GLuint index, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_cstr(&in, name);
    if (rpc(50, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

/* Diagnostic only: record the pointer, stride, and ARRAY_BUFFER the guest passes. */
static GLuint guest_prog, guest_vao, guest_array;
static int guest_logged_p2;
#define GUEST_VAO_MAX 64
#define GUEST_ATTR_MAX 8
static struct {
    GLuint vao;
    int used;
    struct { int set; uint64_t pointer; int is_null; GLsizei stride; GLuint buffer; GLint size; GLenum type; } attr[GUEST_ATTR_MAX];
} guest_vao_state[GUEST_VAO_MAX];
static FILE *guest_attrib_log(void) {
    static FILE *f;
    if (!f) {
        const char *log_path = getenv("MOI3_ATTRIB_LOG");
        if (!log_path) return NULL;
        f = fopen(log_path, "a");
        if (f) setvbuf(f, NULL, _IOLBF, 0);
    }
    return f;
}
static int guest_vao_slot(GLuint vao) {
    int free_slot = -1;
    for (int i = 0; i < GUEST_VAO_MAX; i++) {
        if (guest_vao_state[i].used && guest_vao_state[i].vao == vao) return i;
        if (!guest_vao_state[i].used && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return 0;
    guest_vao_state[free_slot].used = 1;
    guest_vao_state[free_slot].vao = vao;
    return free_slot;
}
static void guest_note_attrib(GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer, uint64_t packed) {
    FILE *f = guest_attrib_log();
    if (f) fprintf(f, "guest attrib call program=%u vao=%u index=%u size=%d type=0x%x stride=%d pointer=%s packed=0x%llx array_buffer=%u\n",
        guest_prog, guest_vao, index, size, type, stride,
        pointer ? "non-null" : "null", (unsigned long long)packed, guest_array);
    if (index >= GUEST_ATTR_MAX) return;
    int slot = guest_vao_slot(guest_vao);
    guest_vao_state[slot].attr[index].set = 1;
    guest_vao_state[slot].attr[index].is_null = pointer == NULL;
    guest_vao_state[slot].attr[index].pointer = pointer ? (uint64_t)(uintptr_t)pointer : 0;
    guest_vao_state[slot].attr[index].stride = stride;
    guest_vao_state[slot].attr[index].buffer = guest_array;
    guest_vao_state[slot].attr[index].size = size;
    guest_vao_state[slot].attr[index].type = type;
}
static void guest_log_program2_draw(const char *kind) {
    if (guest_logged_p2 || guest_prog != 2) return;
    guest_logged_p2 = 1;
    FILE *f = guest_attrib_log();
    if (!f) return;
    int slot = guest_vao_slot(guest_vao);
    fprintf(f, "guest program2 draw %s vao=%u array_buffer=%u\n", kind, guest_vao, guest_array);
    for (int i = 0; i < GUEST_ATTR_MAX; i++) {
        if (!guest_vao_state[slot].attr[i].set) {
            fprintf(f, "guest program2 attrib %d unset\n", i);
            continue;
        }
        fprintf(f, "guest program2 attrib %d pointer=%s value=%llu stride=%d bound_buffer=%u size=%d type=0x%x\n",
            i,
            guest_vao_state[slot].attr[i].is_null ? "null" : "non-null",
            (unsigned long long)guest_vao_state[slot].attr[i].pointer,
            guest_vao_state[slot].attr[i].stride,
            guest_vao_state[slot].attr[i].buffer,
            guest_vao_state[slot].attr[i].size,
            guest_vao_state[slot].attr[i].type);
    }
}

void glBindBuffer(GLenum target, GLuint buffer) {
    if (target == 0x8892) guest_array = buffer;
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(51, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindBufferBase(GLenum target, GLuint index, GLuint buffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(52, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindBufferRange(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    if (rpc(53, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindFramebuffer(GLenum target, GLuint framebuffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)framebuffer);
    if (rpc(54, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindImageTexture(GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)unit);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)layered);
    buf_u64(&in, (uint64_t)(uintptr_t)layer);
    buf_u64(&in, (uint64_t)(uintptr_t)access);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    if (rpc(55, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindProgramPipeline(GLuint pipeline) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    if (rpc(56, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindRenderbuffer(GLenum target, GLuint renderbuffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)renderbuffer);
    if (rpc(57, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindSampler(GLuint unit, GLuint sampler) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)unit);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    if (rpc(58, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindTexture(GLenum target, GLuint texture) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    if (rpc(59, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindTransformFeedback(GLenum target, GLuint id) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    if (rpc(60, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindVertexArray(GLuint array) {
    guest_vao = array;
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)array);
    if (rpc(61, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBindVertexBuffer(GLuint bindingindex, GLuint buffer, GLintptr offset, GLsizei stride) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)bindingindex);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)stride);
    if (rpc(62, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendBarrier(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(63, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, red);
    buf_f32(&in, green);
    buf_f32(&in, blue);
    buf_f32(&in, alpha);
    if (rpc(64, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendEquation(GLenum mode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    if (rpc(65, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendEquationi(GLuint buf, GLenum mode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buf);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    if (rpc(66, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendEquationSeparate(GLenum modeRGB, GLenum modeAlpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)modeRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)modeAlpha);
    if (rpc(67, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendEquationSeparatei(GLuint buf, GLenum modeRGB, GLenum modeAlpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buf);
    buf_u64(&in, (uint64_t)(uintptr_t)modeRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)modeAlpha);
    if (rpc(68, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendFunc(GLenum sfactor, GLenum dfactor) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sfactor);
    buf_u64(&in, (uint64_t)(uintptr_t)dfactor);
    if (rpc(69, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendFunci(GLuint buf, GLenum src, GLenum dst) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buf);
    buf_u64(&in, (uint64_t)(uintptr_t)src);
    buf_u64(&in, (uint64_t)(uintptr_t)dst);
    if (rpc(70, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendFuncSeparate(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sfactorRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)dfactorRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)sfactorAlpha);
    buf_u64(&in, (uint64_t)(uintptr_t)dfactorAlpha);
    if (rpc(71, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlendFuncSeparatei(GLuint buf, GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buf);
    buf_u64(&in, (uint64_t)(uintptr_t)srcRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)dstRGB);
    buf_u64(&in, (uint64_t)(uintptr_t)srcAlpha);
    buf_u64(&in, (uint64_t)(uintptr_t)dstAlpha);
    if (rpc(72, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBlitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)srcX0);
    buf_u64(&in, (uint64_t)(uintptr_t)srcY0);
    buf_u64(&in, (uint64_t)(uintptr_t)srcX1);
    buf_u64(&in, (uint64_t)(uintptr_t)srcY1);
    buf_u64(&in, (uint64_t)(uintptr_t)dstX0);
    buf_u64(&in, (uint64_t)(uintptr_t)dstY0);
    buf_u64(&in, (uint64_t)(uintptr_t)dstX1);
    buf_u64(&in, (uint64_t)(uintptr_t)dstY1);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    buf_u64(&in, (uint64_t)(uintptr_t)filter);
    if (rpc(73, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBufferData(GLenum target, GLsizeiptr size, const void * data, GLenum usage) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    pack_counted_in(&in, data, size);
    buf_u64(&in, (uint64_t)(uintptr_t)usage);
    if (rpc(74, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    pack_counted_in(&in, data, size);
    if (rpc(75, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLenum glCheckFramebufferStatus(GLenum target) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    if (rpc(76, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLenum result = (GLenum)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glClear(GLbitfield mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(77, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)drawbuffer);
    buf_f32(&in, depth);
    buf_u64(&in, (uint64_t)(uintptr_t)stencil);
    if (rpc(78, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)drawbuffer);
    pack_counted_in(&in, value, 16);
    if (rpc(79, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)drawbuffer);
    pack_counted_in(&in, value, 16);
    if (rpc(80, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)drawbuffer);
    pack_counted_in(&in, value, 16);
    if (rpc(81, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, red);
    buf_f32(&in, green);
    buf_f32(&in, blue);
    buf_f32(&in, alpha);
    if (rpc(82, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearDepthf(GLfloat d) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, d);
    if (rpc(83, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glClearStencil(GLint s) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)s);
    if (rpc(84, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLenum glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)flags);
    buf_u64(&in, (uint64_t)(uintptr_t)timeout);
    if (rpc(85, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLenum result = (GLenum)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)red);
    buf_u64(&in, (uint64_t)(uintptr_t)green);
    buf_u64(&in, (uint64_t)(uintptr_t)blue);
    buf_u64(&in, (uint64_t)(uintptr_t)alpha);
    if (rpc(86, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glColorMaski(GLuint index, GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)r);
    buf_u64(&in, (uint64_t)(uintptr_t)g);
    buf_u64(&in, (uint64_t)(uintptr_t)b);
    buf_u64(&in, (uint64_t)(uintptr_t)a);
    if (rpc(87, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCompileShader(GLuint shader) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    if (rpc(88, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)border);
    buf_u64(&in, (uint64_t)(uintptr_t)imageSize);
    pack_counted_in(&in, data, imageSize);
    if (rpc(89, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCompressedTexImage3D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLsizei imageSize, const void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    buf_u64(&in, (uint64_t)(uintptr_t)border);
    buf_u64(&in, (uint64_t)(uintptr_t)imageSize);
    pack_counted_in(&in, data, imageSize);
    if (rpc(90, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)imageSize);
    pack_counted_in(&in, data, imageSize);
    if (rpc(91, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCompressedTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLsizei imageSize, const void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)zoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)imageSize);
    pack_counted_in(&in, data, imageSize);
    if (rpc(92, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCopyBufferSubData(GLenum readTarget, GLenum writeTarget, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)readTarget);
    buf_u64(&in, (uint64_t)(uintptr_t)writeTarget);
    buf_u64(&in, (uint64_t)(uintptr_t)readOffset);
    buf_u64(&in, (uint64_t)(uintptr_t)writeOffset);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    if (rpc(93, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCopyImageSubData(GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ, GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)srcName);
    buf_u64(&in, (uint64_t)(uintptr_t)srcTarget);
    buf_u64(&in, (uint64_t)(uintptr_t)srcLevel);
    buf_u64(&in, (uint64_t)(uintptr_t)srcX);
    buf_u64(&in, (uint64_t)(uintptr_t)srcY);
    buf_u64(&in, (uint64_t)(uintptr_t)srcZ);
    buf_u64(&in, (uint64_t)(uintptr_t)dstName);
    buf_u64(&in, (uint64_t)(uintptr_t)dstTarget);
    buf_u64(&in, (uint64_t)(uintptr_t)dstLevel);
    buf_u64(&in, (uint64_t)(uintptr_t)dstX);
    buf_u64(&in, (uint64_t)(uintptr_t)dstY);
    buf_u64(&in, (uint64_t)(uintptr_t)dstZ);
    buf_u64(&in, (uint64_t)(uintptr_t)srcWidth);
    buf_u64(&in, (uint64_t)(uintptr_t)srcHeight);
    buf_u64(&in, (uint64_t)(uintptr_t)srcDepth);
    if (rpc(94, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)border);
    if (rpc(95, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(96, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glCopyTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)zoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(97, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLuint glCreateProgram(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(98, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLuint glCreateShader(GLenum type) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    if (rpc(99, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLuint glCreateShaderProgramv(GLenum type, GLsizei count, const GLchar *const* strings) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_strings(&in, count, (const char *const *)strings);
    if (rpc(100, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glCullFace(GLenum mode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    if (rpc(101, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDebugMessageCallback(GLDEBUGPROC callback, const void * userParam) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)callback);
    buf_u64(&in, userParam ? (uint64_t)(uintptr_t)userParam : UINT64_MAX);
    if (rpc(102, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDebugMessageControl(GLenum source, GLenum type, GLenum severity, GLsizei count, const GLuint * ids, GLboolean enabled) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)source);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)severity);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, ids, count > 0 ? count * 4 : 0);
    buf_u64(&in, (uint64_t)(uintptr_t)enabled);
    if (rpc(103, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDebugMessageInsert(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar * buf) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)source);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    buf_u64(&in, (uint64_t)(uintptr_t)severity);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    pack_maybe_len(&in, buf, length);
    if (rpc(104, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteBuffers(GLsizei n, const GLuint * buffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, buffers, n * 4);
    if (rpc(105, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteFramebuffers(GLsizei n, const GLuint * framebuffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, framebuffers, n * 4);
    if (rpc(106, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteProgram(GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(107, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteProgramPipelines(GLsizei n, const GLuint * pipelines) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, pipelines, n * 4);
    if (rpc(108, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteQueries(GLsizei n, const GLuint * ids) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, ids, n * 4);
    if (rpc(109, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteRenderbuffers(GLsizei n, const GLuint * renderbuffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, renderbuffers, n * 4);
    if (rpc(110, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteSamplers(GLsizei count, const GLuint * samplers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, samplers, count * 4);
    if (rpc(111, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteShader(GLuint shader) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    if (rpc(112, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteSync(GLsync sync) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    if (rpc(113, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteTextures(GLsizei n, const GLuint * textures) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, textures, n * 4);
    if (rpc(114, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteTransformFeedbacks(GLsizei n, const GLuint * ids) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, ids, n * 4);
    if (rpc(115, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDeleteVertexArrays(GLsizei n, const GLuint * arrays) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, arrays, n * 4);
    if (rpc(116, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDepthFunc(GLenum func) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)func);
    if (rpc(117, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDepthMask(GLboolean flag) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)flag);
    if (rpc(118, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDepthRangef(GLfloat n, GLfloat f) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, n);
    buf_f32(&in, f);
    if (rpc(119, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDetachShader(GLuint program, GLuint shader) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    if (rpc(120, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDisable(GLenum cap) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)cap);
    if (rpc(121, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDisablei(GLenum target, GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(122, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDisableVertexAttribArray(GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(123, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDispatchCompute(GLuint num_groups_x, GLuint num_groups_y, GLuint num_groups_z) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)num_groups_x);
    buf_u64(&in, (uint64_t)(uintptr_t)num_groups_y);
    buf_u64(&in, (uint64_t)(uintptr_t)num_groups_z);
    if (rpc(124, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDispatchComputeIndirect(GLintptr indirect) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)indirect);
    if (rpc(125, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    guest_log_program2_draw("drawArrays");
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)first);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    if (rpc(126, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawArraysIndirect(GLenum mode, const void * indirect) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)indirect);
    if (rpc(127, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instancecount) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)first);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)instancecount);
    if (rpc(128, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawBuffers(GLsizei n, const GLenum * bufs) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    pack_counted_in(&in, bufs, n * 4);
    if (rpc(129, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void * indices) {
    guest_log_program2_draw("drawElements");
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    if (rpc(130, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void * indices, GLint basevertex) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    buf_u64(&in, (uint64_t)(uintptr_t)basevertex);
    if (rpc(131, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawElementsIndirect(GLenum mode, GLenum type, const void * indirect) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indirect);
    if (rpc(132, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void * indices, GLsizei instancecount) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    buf_u64(&in, (uint64_t)(uintptr_t)instancecount);
    if (rpc(133, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void * indices, GLsizei instancecount, GLint basevertex) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    buf_u64(&in, (uint64_t)(uintptr_t)instancecount);
    buf_u64(&in, (uint64_t)(uintptr_t)basevertex);
    if (rpc(134, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void * indices) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)start);
    buf_u64(&in, (uint64_t)(uintptr_t)end);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    if (rpc(135, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void * indices, GLint basevertex) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    buf_u64(&in, (uint64_t)(uintptr_t)start);
    buf_u64(&in, (uint64_t)(uintptr_t)end);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)indices);
    buf_u64(&in, (uint64_t)(uintptr_t)basevertex);
    if (rpc(136, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glEnable(GLenum cap) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)cap);
    if (rpc(137, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glEnablei(GLenum target, GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(138, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glEnableVertexAttribArray(GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(139, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glEndQuery(GLenum target) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    if (rpc(140, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glEndTransformFeedback(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(141, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLsync glFenceSync(GLenum condition, GLbitfield flags) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)condition);
    buf_u64(&in, (uint64_t)(uintptr_t)flags);
    if (rpc(142, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLsync result = (GLsync)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glFinish(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(143, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFlush(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(144, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFlushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    if (rpc(145, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFramebufferParameteri(GLenum target, GLenum pname, GLint param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)param);
    if (rpc(146, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)attachment);
    buf_u64(&in, (uint64_t)(uintptr_t)renderbuffertarget);
    buf_u64(&in, (uint64_t)(uintptr_t)renderbuffer);
    if (rpc(147, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFramebufferTexture(GLenum target, GLenum attachment, GLuint texture, GLint level) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)attachment);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    if (rpc(148, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)attachment);
    buf_u64(&in, (uint64_t)(uintptr_t)textarget);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    if (rpc(149, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFramebufferTextureLayer(GLenum target, GLenum attachment, GLuint texture, GLint level, GLint layer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)attachment);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)layer);
    if (rpc(150, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glFrontFace(GLenum mode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    if (rpc(151, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glGenBuffers(GLsizei n, GLuint * buffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, buffers ? 1 : 0);
    if (rpc(152, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, buffers, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenerateMipmap(GLenum target) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    if (rpc(153, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glGenFramebuffers(GLsizei n, GLuint * framebuffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, framebuffers ? 1 : 0);
    if (rpc(154, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, framebuffers, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenProgramPipelines(GLsizei n, GLuint * pipelines) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, pipelines ? 1 : 0);
    if (rpc(155, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, pipelines, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenQueries(GLsizei n, GLuint * ids) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, ids ? 1 : 0);
    if (rpc(156, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, ids, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenRenderbuffers(GLsizei n, GLuint * renderbuffers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, renderbuffers ? 1 : 0);
    if (rpc(157, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, renderbuffers, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenSamplers(GLsizei count, GLuint * samplers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, samplers ? 1 : 0);
    if (rpc(158, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, samplers, count * 4);
    buf_free(&in); buf_free(&out);
}

void glGenTextures(GLsizei n, GLuint * textures) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, textures ? 1 : 0);
    if (rpc(159, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, textures, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenTransformFeedbacks(GLsizei n, GLuint * ids) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, ids ? 1 : 0);
    if (rpc(160, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, ids, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGenVertexArrays(GLsizei n, GLuint * arrays) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)n);
    buf_u64(&in, arrays ? 1 : 0);
    if (rpc(161, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, arrays, n * 4);
    buf_free(&in); buf_free(&out);
}

void glGetActiveAttrib(GLuint program, GLuint index, GLsizei bufSize, GLsizei * length, GLint * size, GLenum * type, GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, size ? 1 : 0);
    buf_u64(&in, type ? 1 : 0);
    buf_u64(&in, name ? 1 : 0);
    if (rpc(162, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, size, size ? sizeof(*size) : 0);
    take_out(&out, type, type ? sizeof(*type) : 0);
    take_out(&out, name, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetActiveUniform(GLuint program, GLuint index, GLsizei bufSize, GLsizei * length, GLint * size, GLenum * type, GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, size ? 1 : 0);
    buf_u64(&in, type ? 1 : 0);
    buf_u64(&in, name ? 1 : 0);
    if (rpc(163, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, size, size ? sizeof(*size) : 0);
    take_out(&out, type, type ? sizeof(*type) : 0);
    take_out(&out, name, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetActiveUniformBlockiv(GLuint program, GLuint uniformBlockIndex, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformBlockIndex);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(164, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    if (gl_uniform_block_bytes(pname)==(size_t)-1) take_packed(&out, params); else take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetActiveUniformBlockName(GLuint program, GLuint uniformBlockIndex, GLsizei bufSize, GLsizei * length, GLchar * uniformBlockName) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformBlockIndex);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, uniformBlockName ? 1 : 0);
    if (rpc(165, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, uniformBlockName, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetActiveUniformsiv(GLuint program, GLsizei uniformCount, const GLuint * uniformIndices, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformCount);
    pack_counted_in(&in, uniformIndices, uniformCount * 4);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(166, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, uniformCount * 4);
    buf_free(&in); buf_free(&out);
}

void glGetAttachedShaders(GLuint program, GLsizei maxCount, GLsizei * count, GLuint * shaders) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)maxCount);
    buf_u64(&in, count ? 1 : 0);
    buf_u64(&in, shaders ? 1 : 0);
    if (rpc(167, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, count, count ? sizeof(*count) : 0);
    take_out(&out, shaders, maxCount * 4);
    buf_free(&in); buf_free(&out);
}

GLint glGetAttribLocation(GLuint program, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    pack_cstr(&in, name);
    if (rpc(168, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLint result = (GLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetBooleani_v(GLenum target, GLuint index, GLboolean * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(169, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, data, 1);
    buf_free(&in); buf_free(&out);
}

void glGetBooleanv(GLenum pname, GLboolean * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(170, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_state(&out, data, pname, 1);
    buf_free(&in); buf_free(&out);
}

void glGetBufferParameteri64v(GLenum target, GLenum pname, GLint64 * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(171, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 8);
    buf_free(&in); buf_free(&out);
}

void glGetBufferParameteriv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(172, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetBufferPointerv(GLenum target, GLenum pname, void ** params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(173, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, sizeof(void *));
    buf_free(&in); buf_free(&out);
}

GLuint glGetDebugMessageLog(GLuint count, GLsizei bufSize, GLenum * sources, GLenum * types, GLuint * ids, GLenum * severities, GLsizei * lengths, GLchar * messageLog) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, sources ? 1 : 0);
    buf_u64(&in, types ? 1 : 0);
    buf_u64(&in, ids ? 1 : 0);
    buf_u64(&in, severities ? 1 : 0);
    buf_u64(&in, lengths ? 1 : 0);
    buf_u64(&in, messageLog ? 1 : 0);
    if (rpc(174, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    take_out(&out, sources, count * 4);
    take_out(&out, types, count * 4);
    take_out(&out, ids, count * 4);
    take_out(&out, severities, count * 4);
    take_out(&out, lengths, count * 4);
    take_out(&out, messageLog, bufSize);
    buf_free(&in); buf_free(&out);
    return result;
}

GLenum glGetError(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(175, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLenum result = (GLenum)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetFloatv(GLenum pname, GLfloat * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(176, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_state(&out, data, pname, sizeof(GLfloat));
    buf_free(&in); buf_free(&out);
}

GLint glGetFragDataLocation(GLuint program, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    pack_cstr(&in, name);
    if (rpc(177, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLint result = (GLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetFramebufferAttachmentParameteriv(GLenum target, GLenum attachment, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)attachment);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(178, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetFramebufferParameteriv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(179, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

GLenum glGetGraphicsResetStatus(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(180, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLenum result = (GLenum)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetInteger64i_v(GLenum target, GLuint index, GLint64 * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(181, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, data, 8);
    buf_free(&in); buf_free(&out);
}

void glGetInteger64v(GLenum pname, GLint64 * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(182, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_state(&out, data, pname, sizeof(GLint64));
    buf_free(&in); buf_free(&out);
}

void glGetIntegeri_v(GLenum target, GLuint index, GLint * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(183, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, data, 4);
    buf_free(&in); buf_free(&out);
}

void glGetIntegerv(GLenum pname, GLint * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(184, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_state(&out, data, pname, sizeof(GLint));
    buf_free(&in); buf_free(&out);
}

void glGetInternalformativ(GLenum target, GLenum internalformat, GLenum pname, GLsizei count, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(185, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, count * 4);
    buf_free(&in); buf_free(&out);
}

void glGetMultisamplefv(GLenum pname, GLuint index, GLfloat * val) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, val ? 1 : 0);
    if (rpc(186, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, val, gl_multisample_bytes(pname));
    buf_free(&in); buf_free(&out);
}

void glGetnUniformfv(GLuint program, GLint location, GLsizei bufSize, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(187, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetnUniformiv(GLuint program, GLint location, GLsizei bufSize, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(188, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetnUniformuiv(GLuint program, GLint location, GLsizei bufSize, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(189, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetObjectLabel(GLenum identifier, GLuint name, GLsizei bufSize, GLsizei * length, GLchar * label) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)identifier);
    buf_u64(&in, (uint64_t)(uintptr_t)name);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, label ? 1 : 0);
    if (rpc(190, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, label, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetObjectPtrLabel(const void * ptr, GLsizei bufSize, GLsizei * length, GLchar * label) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, ptr ? (uint64_t)(uintptr_t)ptr : UINT64_MAX);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, label ? 1 : 0);
    if (rpc(191, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, label, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetPointerv(GLenum pname, void ** params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(192, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, sizeof(void *));
    buf_free(&in); buf_free(&out);
}

void glGetProgramBinary(GLuint program, GLsizei bufSize, GLsizei * length, GLenum * binaryFormat, void * binary) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, binaryFormat ? 1 : 0);
    buf_u64(&in, binary ? 1 : 0);
    if (rpc(193, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, binaryFormat, sizeof(GLenum));
    take_out(&out, binary, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetProgramInfoLog(GLuint program, GLsizei bufSize, GLsizei * length, GLchar * infoLog) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, infoLog ? 1 : 0);
    if (rpc(194, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, infoLog, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetProgramInterfaceiv(GLuint program, GLenum programInterface, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)programInterface);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(195, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetProgramiv(GLuint program, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(196, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetProgramPipelineInfoLog(GLuint pipeline, GLsizei bufSize, GLsizei * length, GLchar * infoLog) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, infoLog ? 1 : 0);
    if (rpc(197, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, infoLog, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetProgramPipelineiv(GLuint pipeline, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(198, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

GLuint glGetProgramResourceIndex(GLuint program, GLenum programInterface, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)programInterface);
    pack_cstr(&in, name);
    if (rpc(199, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetProgramResourceiv(GLuint program, GLenum programInterface, GLuint index, GLsizei propCount, const GLenum * props, GLsizei bufSize, GLsizei * length, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)programInterface);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)propCount);
    pack_counted_in(&in, props, propCount * 4);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(200, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, params, bufSize * 4);
    buf_free(&in); buf_free(&out);
}

GLint glGetProgramResourceLocation(GLuint program, GLenum programInterface, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)programInterface);
    pack_cstr(&in, name);
    if (rpc(201, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLint result = (GLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetProgramResourceName(GLuint program, GLenum programInterface, GLuint index, GLsizei bufSize, GLsizei * length, GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)programInterface);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, name ? 1 : 0);
    if (rpc(202, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, name, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetQueryiv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(203, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(204, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetRenderbufferParameteriv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(205, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetSamplerParameterfv(GLuint sampler, GLenum pname, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(206, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLfloat)));
    buf_free(&in); buf_free(&out);
}

void glGetSamplerParameterIiv(GLuint sampler, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(207, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glGetSamplerParameterIuiv(GLuint sampler, GLenum pname, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(208, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLuint)));
    buf_free(&in); buf_free(&out);
}

void glGetSamplerParameteriv(GLuint sampler, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(209, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glGetShaderInfoLog(GLuint shader, GLsizei bufSize, GLsizei * length, GLchar * infoLog) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, infoLog ? 1 : 0);
    if (rpc(210, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, infoLog, bufSize);
    buf_free(&in); buf_free(&out);
}

void glGetShaderiv(GLuint shader, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(211, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetShaderPrecisionFormat(GLenum shadertype, GLenum precisiontype, GLint * range, GLint * precision) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shadertype);
    buf_u64(&in, (uint64_t)(uintptr_t)precisiontype);
    buf_u64(&in, range ? 1 : 0);
    buf_u64(&in, precision ? 1 : 0);
    if (rpc(212, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, range, 8);
    take_out(&out, precision, 4);
    buf_free(&in); buf_free(&out);
}

void glGetShaderSource(GLuint shader, GLsizei bufSize, GLsizei * length, GLchar * source) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, source ? 1 : 0);
    if (rpc(213, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, source, bufSize);
    buf_free(&in); buf_free(&out);
}

const GLubyte * glGetString(GLenum name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)name);
    if (rpc(214, &in, &out) != 0) { buf_free(&in); buf_free(&out); return NULL; }
    const char *result = guest_keep_cstr(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

const GLubyte * glGetStringi(GLenum name, GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)name);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(215, &in, &out) != 0) { buf_free(&in); buf_free(&out); return NULL; }
    const char *result = guest_keep_cstr(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetSynciv(GLsync sync, GLenum pname, GLsizei count, GLsizei * length, GLint * values) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, values ? 1 : 0);
    if (rpc(216, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, values, count * 4);
    buf_free(&in); buf_free(&out);
}

void glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(217, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(218, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, 4);
    buf_free(&in); buf_free(&out);
}

void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(219, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLfloat)));
    buf_free(&in); buf_free(&out);
}

void glGetTexParameterIiv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(220, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glGetTexParameterIuiv(GLenum target, GLenum pname, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(221, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLuint)));
    buf_free(&in); buf_free(&out);
}

void glGetTexParameteriv(GLenum target, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(222, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_tex_param_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glGetTransformFeedbackVarying(GLuint program, GLuint index, GLsizei bufSize, GLsizei * length, GLsizei * size, GLenum * type, GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, length ? 1 : 0);
    buf_u64(&in, size ? 1 : 0);
    buf_u64(&in, type ? 1 : 0);
    buf_u64(&in, name ? 1 : 0);
    if (rpc(223, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, length, length ? sizeof(*length) : 0);
    take_out(&out, size, size ? sizeof(*size) : 0);
    take_out(&out, type, type ? sizeof(*type) : 0);
    take_out(&out, name, bufSize);
    buf_free(&in); buf_free(&out);
}

GLuint glGetUniformBlockIndex(GLuint program, const GLchar * uniformBlockName) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    pack_cstr(&in, uniformBlockName);
    if (rpc(224, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLuint result = (GLuint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetUniformfv(GLuint program, GLint location, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(225, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_packed(&out, params);
    buf_free(&in); buf_free(&out);
}

void glGetUniformIndices(GLuint program, GLsizei uniformCount, const GLchar *const* uniformNames, GLuint * uniformIndices) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformCount);
    pack_strings(&in, uniformCount, (const char *const *)uniformNames);
    buf_u64(&in, uniformIndices ? 1 : 0);
    if (rpc(226, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, uniformIndices, uniformCount * 4);
    buf_free(&in); buf_free(&out);
}

void glGetUniformiv(GLuint program, GLint location, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(227, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_packed(&out, params);
    buf_free(&in); buf_free(&out);
}

GLint glGetUniformLocation(GLuint program, const GLchar * name) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    pack_cstr(&in, name);
    if (rpc(228, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLint result = (GLint)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glGetUniformuiv(GLuint program, GLint location, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(229, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_packed(&out, params);
    buf_free(&in); buf_free(&out);
}

void glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(230, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_vertex_attrib_bytes(pname, sizeof(GLfloat)));
    buf_free(&in); buf_free(&out);
}

void glGetVertexAttribIiv(GLuint index, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(231, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_vertex_attrib_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glGetVertexAttribIuiv(GLuint index, GLenum pname, GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(232, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_vertex_attrib_bytes(pname, sizeof(GLuint)));
    buf_free(&in); buf_free(&out);
}

void glGetVertexAttribiv(GLuint index, GLenum pname, GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, params ? 1 : 0);
    if (rpc(233, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, params, gl_vertex_attrib_bytes(pname, sizeof(GLint)));
    buf_free(&in); buf_free(&out);
}

void glHint(GLenum target, GLenum mode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)mode);
    if (rpc(234, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glInvalidateFramebuffer(GLenum target, GLsizei numAttachments, const GLenum * attachments) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)numAttachments);
    pack_counted_in(&in, attachments, numAttachments * 4);
    if (rpc(235, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glInvalidateSubFramebuffer(GLenum target, GLsizei numAttachments, const GLenum * attachments, GLint x, GLint y, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)numAttachments);
    pack_counted_in(&in, attachments, numAttachments * 4);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(236, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLboolean glIsBuffer(GLuint buffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(237, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsEnabled(GLenum cap) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)cap);
    if (rpc(238, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsEnabledi(GLenum target, GLuint index) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    if (rpc(239, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsFramebuffer(GLuint framebuffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)framebuffer);
    if (rpc(240, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsProgram(GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(241, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsProgramPipeline(GLuint pipeline) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    if (rpc(242, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsQuery(GLuint id) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    if (rpc(243, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsRenderbuffer(GLuint renderbuffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)renderbuffer);
    if (rpc(244, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsSampler(GLuint sampler) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    if (rpc(245, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsShader(GLuint shader) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    if (rpc(246, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsSync(GLsync sync) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    if (rpc(247, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsTexture(GLuint texture) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)texture);
    if (rpc(248, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsTransformFeedback(GLuint id) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    if (rpc(249, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

GLboolean glIsVertexArray(GLuint array) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)array);
    if (rpc(250, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glLineWidth(GLfloat width) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, width);
    if (rpc(251, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glLinkProgram(GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(252, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void * glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    buf_u64(&in, (uint64_t)(uintptr_t)access);
    if (rpc(253, &in, &out) != 0) { buf_free(&in); buf_free(&out); return NULL; }
    void *result = guest_keep_map(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glMemoryBarrier(GLbitfield barriers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)barriers);
    if (rpc(254, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glMemoryBarrierByRegion(GLbitfield barriers) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)barriers);
    if (rpc(255, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glMinSampleShading(GLfloat value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, value);
    if (rpc(256, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glObjectLabel(GLenum identifier, GLuint name, GLsizei length, const GLchar * label) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)identifier);
    buf_u64(&in, (uint64_t)(uintptr_t)name);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    pack_maybe_len(&in, label, length);
    if (rpc(257, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glObjectPtrLabel(const void * ptr, GLsizei length, const GLchar * label) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, ptr ? (uint64_t)(uintptr_t)ptr : UINT64_MAX);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    pack_maybe_len(&in, label, length);
    if (rpc(258, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPatchParameteri(GLenum pname, GLint value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)value);
    if (rpc(259, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPauseTransformFeedback(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(260, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPixelStorei(GLenum pname, GLint param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)param);
    if (rpc(261, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPolygonOffset(GLfloat factor, GLfloat units) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, factor);
    buf_f32(&in, units);
    if (rpc(262, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPopDebugGroup(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(263, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPrimitiveBoundingBox(GLfloat minX, GLfloat minY, GLfloat minZ, GLfloat minW, GLfloat maxX, GLfloat maxY, GLfloat maxZ, GLfloat maxW) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, minX);
    buf_f32(&in, minY);
    buf_f32(&in, minZ);
    buf_f32(&in, minW);
    buf_f32(&in, maxX);
    buf_f32(&in, maxY);
    buf_f32(&in, maxZ);
    buf_f32(&in, maxW);
    if (rpc(264, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramBinary(GLuint program, GLenum binaryFormat, const void * binary, GLsizei length) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)binaryFormat);
    pack_counted_in(&in, binary, length);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    if (rpc(265, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramParameteri(GLuint program, GLenum pname, GLint value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)value);
    if (rpc(266, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1f(GLuint program, GLint location, GLfloat v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    if (rpc(267, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1fv(GLuint program, GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(268, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1i(GLuint program, GLint location, GLint v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    if (rpc(269, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1iv(GLuint program, GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(270, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1ui(GLuint program, GLint location, GLuint v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    if (rpc(271, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform1uiv(GLuint program, GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(272, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2f(GLuint program, GLint location, GLfloat v0, GLfloat v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    if (rpc(273, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2fv(GLuint program, GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(274, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2i(GLuint program, GLint location, GLint v0, GLint v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    if (rpc(275, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2iv(GLuint program, GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(276, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2ui(GLuint program, GLint location, GLuint v0, GLuint v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    if (rpc(277, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform2uiv(GLuint program, GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(278, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3f(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    buf_f32(&in, v2);
    if (rpc(279, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3fv(GLuint program, GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(280, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3i(GLuint program, GLint location, GLint v0, GLint v1, GLint v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    if (rpc(281, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3iv(GLuint program, GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(282, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3ui(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    if (rpc(283, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform3uiv(GLuint program, GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(284, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4f(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    buf_f32(&in, v2);
    buf_f32(&in, v3);
    if (rpc(285, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4fv(GLuint program, GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(286, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4i(GLuint program, GLint location, GLint v0, GLint v1, GLint v2, GLint v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    buf_u64(&in, (uint64_t)(uintptr_t)v3);
    if (rpc(287, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4iv(GLuint program, GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(288, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4ui(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    buf_u64(&in, (uint64_t)(uintptr_t)v3);
    if (rpc(289, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniform4uiv(GLuint program, GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(290, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix2fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(291, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix2x3fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 6 * 4);
    if (rpc(292, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix2x4fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 8 * 4);
    if (rpc(293, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix3fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 9 * 4);
    if (rpc(294, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix3x2fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 6 * 4);
    if (rpc(295, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix3x4fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 12 * 4);
    if (rpc(296, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix4fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 16 * 4);
    if (rpc(297, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix4x2fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 8 * 4);
    if (rpc(298, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glProgramUniformMatrix4x3fv(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 12 * 4);
    if (rpc(299, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glPushDebugGroup(GLenum source, GLuint id, GLsizei length, const GLchar * message) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)source);
    buf_u64(&in, (uint64_t)(uintptr_t)id);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    pack_maybe_len(&in, message, length);
    if (rpc(300, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glReadBuffer(GLenum src) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)src);
    if (rpc(301, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glReadnPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLsizei bufSize, void * data) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)bufSize);
    buf_u64(&in, data ? 1 : 0);
    if (rpc(302, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, data, pixel_bytes(width, height, 1, format, type));
    buf_free(&in); buf_free(&out);
}

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void * pixels) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, pixels ? 1 : 0);
    if (rpc(303, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    take_out(&out, pixels, pixel_bytes(width, height, 1, format, type));
    buf_free(&in); buf_free(&out);
}

void glReleaseShaderCompiler(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(304, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glRenderbufferStorage(GLenum target, GLenum internalformat, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(305, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glRenderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)samples);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(306, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glResumeTransformFeedback(void) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    if (rpc(307, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSampleCoverage(GLfloat value, GLboolean invert) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_f32(&in, value);
    buf_u64(&in, (uint64_t)(uintptr_t)invert);
    if (rpc(308, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSampleMaski(GLuint maskNumber, GLbitfield mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)maskNumber);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(309, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_f32(&in, param);
    if (rpc(310, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameterfv(GLuint sampler, GLenum pname, const GLfloat * param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, param, 16);
    if (rpc(311, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameteri(GLuint sampler, GLenum pname, GLint param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)param);
    if (rpc(312, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameterIiv(GLuint sampler, GLenum pname, const GLint * param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, param, 16);
    if (rpc(313, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameterIuiv(GLuint sampler, GLenum pname, const GLuint * param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, param, 16);
    if (rpc(314, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glSamplerParameteriv(GLuint sampler, GLenum pname, const GLint * param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sampler);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, param, 16);
    if (rpc(315, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glScissor(GLint x, GLint y, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(316, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glShaderBinary(GLsizei count, const GLuint * shaders, GLenum binaryFormat, const void * binary, GLsizei length) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, shaders, length);
    buf_u64(&in, (uint64_t)(uintptr_t)binaryFormat);
    pack_counted_in(&in, binary, length);
    buf_u64(&in, (uint64_t)(uintptr_t)length);
    if (rpc(317, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glShaderSource(GLuint shader, GLsizei count, const GLchar *const* string, const GLint * length) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)shader);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_strings(&in, count, (const char *const *)string);
    pack_i32s(&in, count, length);
    if (rpc(318, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilFunc(GLenum func, GLint ref, GLuint mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)func);
    buf_u64(&in, (uint64_t)(uintptr_t)ref);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(319, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)face);
    buf_u64(&in, (uint64_t)(uintptr_t)func);
    buf_u64(&in, (uint64_t)(uintptr_t)ref);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(320, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilMask(GLuint mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(321, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilMaskSeparate(GLenum face, GLuint mask) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)face);
    buf_u64(&in, (uint64_t)(uintptr_t)mask);
    if (rpc(322, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilOp(GLenum fail, GLenum zfail, GLenum zpass) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)fail);
    buf_u64(&in, (uint64_t)(uintptr_t)zfail);
    buf_u64(&in, (uint64_t)(uintptr_t)zpass);
    if (rpc(323, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)face);
    buf_u64(&in, (uint64_t)(uintptr_t)sfail);
    buf_u64(&in, (uint64_t)(uintptr_t)dpfail);
    buf_u64(&in, (uint64_t)(uintptr_t)dppass);
    if (rpc(324, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexBuffer(GLenum target, GLenum internalformat, GLuint buffer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    if (rpc(325, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexBufferRange(GLenum target, GLenum internalformat, GLuint buffer, GLintptr offset, GLsizeiptr size) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)buffer);
    buf_u64(&in, (uint64_t)(uintptr_t)offset);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    if (rpc(326, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void * pixels) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)border);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    pack_counted_in(&in, pixels, pixel_bytes(width, height, 1, format, type));
    if (rpc(327, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexImage3D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void * pixels) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    buf_u64(&in, (uint64_t)(uintptr_t)border);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    pack_counted_in(&in, pixels, pixel_bytes(width, height, depth, format, type));
    if (rpc(328, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_f32(&in, param);
    if (rpc(329, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameterfv(GLenum target, GLenum pname, const GLfloat * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, params, 16);
    if (rpc(330, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    buf_u64(&in, (uint64_t)(uintptr_t)param);
    if (rpc(331, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameterIiv(GLenum target, GLenum pname, const GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, params, 16);
    if (rpc(332, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameterIuiv(GLenum target, GLenum pname, const GLuint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, params, 16);
    if (rpc(333, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexParameteriv(GLenum target, GLenum pname, const GLint * params) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)pname);
    pack_counted_in(&in, params, 16);
    if (rpc(334, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)levels);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(335, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexStorage2DMultisample(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)samples);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)fixedsamplelocations);
    if (rpc(336, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexStorage3D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)levels);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    if (rpc(337, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexStorage3DMultisample(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)samples);
    buf_u64(&in, (uint64_t)(uintptr_t)internalformat);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    buf_u64(&in, (uint64_t)(uintptr_t)fixedsamplelocations);
    if (rpc(338, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void * pixels) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    pack_counted_in(&in, pixels, pixel_bytes(width, height, 1, format, type));
    if (rpc(339, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void * pixels) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    buf_u64(&in, (uint64_t)(uintptr_t)level);
    buf_u64(&in, (uint64_t)(uintptr_t)xoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)yoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)zoffset);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    buf_u64(&in, (uint64_t)(uintptr_t)depth);
    buf_u64(&in, (uint64_t)(uintptr_t)format);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    pack_counted_in(&in, pixels, pixel_bytes(width, height, depth, format, type));
    if (rpc(340, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glTransformFeedbackVaryings(GLuint program, GLsizei count, const GLchar *const* varyings, GLenum bufferMode) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_strings(&in, count, (const char *const *)varyings);
    buf_u64(&in, (uint64_t)(uintptr_t)bufferMode);
    if (rpc(341, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1f(GLint location, GLfloat v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    if (rpc(342, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1fv(GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(343, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1i(GLint location, GLint v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    if (rpc(344, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1iv(GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(345, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1ui(GLint location, GLuint v0) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    if (rpc(346, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform1uiv(GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 1 * 4);
    if (rpc(347, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2f(GLint location, GLfloat v0, GLfloat v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    if (rpc(348, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2fv(GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(349, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2i(GLint location, GLint v0, GLint v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    if (rpc(350, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2iv(GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(351, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2ui(GLint location, GLuint v0, GLuint v1) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    if (rpc(352, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform2uiv(GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 2 * 4);
    if (rpc(353, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3f(GLint location, GLfloat v0, GLfloat v1, GLfloat v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    buf_f32(&in, v2);
    if (rpc(354, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3fv(GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(355, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3i(GLint location, GLint v0, GLint v1, GLint v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    if (rpc(356, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3iv(GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(357, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3ui(GLint location, GLuint v0, GLuint v1, GLuint v2) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    if (rpc(358, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform3uiv(GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 3 * 4);
    if (rpc(359, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4f(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_f32(&in, v0);
    buf_f32(&in, v1);
    buf_f32(&in, v2);
    buf_f32(&in, v3);
    if (rpc(360, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4fv(GLint location, GLsizei count, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(361, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4i(GLint location, GLint v0, GLint v1, GLint v2, GLint v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    buf_u64(&in, (uint64_t)(uintptr_t)v3);
    if (rpc(362, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4iv(GLint location, GLsizei count, const GLint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(363, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4ui(GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)v0);
    buf_u64(&in, (uint64_t)(uintptr_t)v1);
    buf_u64(&in, (uint64_t)(uintptr_t)v2);
    buf_u64(&in, (uint64_t)(uintptr_t)v3);
    if (rpc(364, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniform4uiv(GLint location, GLsizei count, const GLuint * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(365, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformBlockBinding(GLuint program, GLuint uniformBlockIndex, GLuint uniformBlockBinding) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformBlockIndex);
    buf_u64(&in, (uint64_t)(uintptr_t)uniformBlockBinding);
    if (rpc(366, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix2fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 4 * 4);
    if (rpc(367, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix2x3fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 6 * 4);
    if (rpc(368, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix2x4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 8 * 4);
    if (rpc(369, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix3fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 9 * 4);
    if (rpc(370, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix3x2fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 6 * 4);
    if (rpc(371, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix3x4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 12 * 4);
    if (rpc(372, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 16 * 4);
    if (rpc(373, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix4x2fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 8 * 4);
    if (rpc(374, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUniformMatrix4x3fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat * value) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)location);
    buf_u64(&in, (uint64_t)(uintptr_t)count);
    buf_u64(&in, (uint64_t)(uintptr_t)transpose);
    pack_counted_in(&in, value, count * 12 * 4);
    if (rpc(375, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

GLboolean glUnmapBuffer(GLenum target) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)target);
    if (rpc(376, &in, &out) != 0) { buf_free(&in); buf_free(&out); return 0; }
    GLboolean result = (GLboolean)buf_get_u64(&out);
    buf_free(&in); buf_free(&out);
    return result;
}

void glUseProgram(GLuint program) {
    guest_prog = program;
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(377, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glUseProgramStages(GLuint pipeline, GLbitfield stages, GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    buf_u64(&in, (uint64_t)(uintptr_t)stages);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(378, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glValidateProgram(GLuint program) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)program);
    if (rpc(379, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glValidateProgramPipeline(GLuint pipeline) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)pipeline);
    if (rpc(380, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib1f(GLuint index, GLfloat x) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_f32(&in, x);
    if (rpc(381, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib1fv(GLuint index, const GLfloat * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 4);
    if (rpc(382, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib2f(GLuint index, GLfloat x, GLfloat y) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_f32(&in, x);
    buf_f32(&in, y);
    if (rpc(383, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib2fv(GLuint index, const GLfloat * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 8);
    if (rpc(384, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib3f(GLuint index, GLfloat x, GLfloat y, GLfloat z) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_f32(&in, x);
    buf_f32(&in, y);
    buf_f32(&in, z);
    if (rpc(385, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib3fv(GLuint index, const GLfloat * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 12);
    if (rpc(386, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_f32(&in, x);
    buf_f32(&in, y);
    buf_f32(&in, z);
    buf_f32(&in, w);
    if (rpc(387, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttrib4fv(GLuint index, const GLfloat * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 16);
    if (rpc(388, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribBinding(GLuint attribindex, GLuint bindingindex) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)attribindex);
    buf_u64(&in, (uint64_t)(uintptr_t)bindingindex);
    if (rpc(389, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribDivisor(GLuint index, GLuint divisor) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)divisor);
    if (rpc(390, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribFormat(GLuint attribindex, GLint size, GLenum type, GLboolean normalized, GLuint relativeoffset) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)attribindex);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)normalized);
    buf_u64(&in, (uint64_t)(uintptr_t)relativeoffset);
    if (rpc(391, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribI4i(GLuint index, GLint x, GLint y, GLint z, GLint w) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)z);
    buf_u64(&in, (uint64_t)(uintptr_t)w);
    if (rpc(392, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribI4iv(GLuint index, const GLint * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 16);
    if (rpc(393, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribI4ui(GLuint index, GLuint x, GLuint y, GLuint z, GLuint w) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)z);
    buf_u64(&in, (uint64_t)(uintptr_t)w);
    if (rpc(394, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribI4uiv(GLuint index, const GLuint * v) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    pack_counted_in(&in, v, 16);
    if (rpc(395, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribIFormat(GLuint attribindex, GLint size, GLenum type, GLuint relativeoffset) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)attribindex);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)relativeoffset);
    if (rpc(396, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribIPointer(GLuint index, GLint size, GLenum type, GLsizei stride, const void * pointer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)stride);
    uint64_t packed = pointer ? (uint64_t)(uintptr_t)pointer : UINT64_MAX;
    guest_note_attrib(index, size, type, stride, pointer, packed);
    buf_u64(&in, packed);
    if (rpc(397, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void * pointer) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)index);
    buf_u64(&in, (uint64_t)(uintptr_t)size);
    buf_u64(&in, (uint64_t)(uintptr_t)type);
    buf_u64(&in, (uint64_t)(uintptr_t)normalized);
    buf_u64(&in, (uint64_t)(uintptr_t)stride);
    uint64_t packed = pointer ? (uint64_t)(uintptr_t)pointer : UINT64_MAX;
    guest_note_attrib(index, size, type, stride, pointer, packed);
    buf_u64(&in, packed);
    if (rpc(398, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glVertexBindingDivisor(GLuint bindingindex, GLuint divisor) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)bindingindex);
    buf_u64(&in, (uint64_t)(uintptr_t)divisor);
    if (rpc(399, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)x);
    buf_u64(&in, (uint64_t)(uintptr_t)y);
    buf_u64(&in, (uint64_t)(uintptr_t)width);
    buf_u64(&in, (uint64_t)(uintptr_t)height);
    if (rpc(400, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

void glWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    Buf in, out;
    buf_init(&in); buf_init(&out);
    buf_u64(&in, (uint64_t)(uintptr_t)sync);
    buf_u64(&in, (uint64_t)(uintptr_t)flags);
    buf_u64(&in, (uint64_t)(uintptr_t)timeout);
    if (rpc(401, &in, &out) != 0) { buf_free(&in); buf_free(&out); return; }
    buf_free(&in); buf_free(&out);
}

__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *procname) {
    if (!procname) return 0;
    if (strcmp(procname, "eglBindAPI") == 0) return (__eglMustCastToProperFunctionPointerType)eglBindAPI;
    if (strcmp(procname, "eglBindTexImage") == 0) return (__eglMustCastToProperFunctionPointerType)eglBindTexImage;
    if (strcmp(procname, "eglChooseConfig") == 0) return (__eglMustCastToProperFunctionPointerType)eglChooseConfig;
    if (strcmp(procname, "eglClientWaitSync") == 0) return (__eglMustCastToProperFunctionPointerType)eglClientWaitSync;
    if (strcmp(procname, "eglCopyBuffers") == 0) return (__eglMustCastToProperFunctionPointerType)eglCopyBuffers;
    if (strcmp(procname, "eglCreateContext") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreateContext;
    if (strcmp(procname, "eglCreateImage") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreateImage;
    if (strcmp(procname, "eglCreatePbufferFromClientBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreatePbufferFromClientBuffer;
    if (strcmp(procname, "eglCreatePbufferSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreatePbufferSurface;
    if (strcmp(procname, "eglCreatePixmapSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreatePixmapSurface;
    if (strcmp(procname, "eglCreatePlatformPixmapSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreatePlatformPixmapSurface;
    if (strcmp(procname, "eglCreatePlatformWindowSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreatePlatformWindowSurface;
    if (strcmp(procname, "eglCreateSync") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreateSync;
    if (strcmp(procname, "eglCreateWindowSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglCreateWindowSurface;
    if (strcmp(procname, "eglDestroyContext") == 0) return (__eglMustCastToProperFunctionPointerType)eglDestroyContext;
    if (strcmp(procname, "eglDestroyImage") == 0) return (__eglMustCastToProperFunctionPointerType)eglDestroyImage;
    if (strcmp(procname, "eglDestroySurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglDestroySurface;
    if (strcmp(procname, "eglDestroySync") == 0) return (__eglMustCastToProperFunctionPointerType)eglDestroySync;
    if (strcmp(procname, "eglGetConfigAttrib") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetConfigAttrib;
    if (strcmp(procname, "eglGetConfigs") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetConfigs;
    if (strcmp(procname, "eglGetCurrentContext") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetCurrentContext;
    if (strcmp(procname, "eglGetCurrentDisplay") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetCurrentDisplay;
    if (strcmp(procname, "eglGetCurrentSurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetCurrentSurface;
    if (strcmp(procname, "eglGetDisplay") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetDisplay;
    if (strcmp(procname, "eglGetError") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetError;
    if (strcmp(procname, "eglGetPlatformDisplay") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetPlatformDisplay;
    if (strcmp(procname, "eglGetProcAddress") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetProcAddress;
    if (strcmp(procname, "eglGetSyncAttrib") == 0) return (__eglMustCastToProperFunctionPointerType)eglGetSyncAttrib;
    if (strcmp(procname, "eglInitialize") == 0) return (__eglMustCastToProperFunctionPointerType)eglInitialize;
    if (strcmp(procname, "eglMakeCurrent") == 0) return (__eglMustCastToProperFunctionPointerType)eglMakeCurrent;
    if (strcmp(procname, "eglQueryAPI") == 0) return (__eglMustCastToProperFunctionPointerType)eglQueryAPI;
    if (strcmp(procname, "eglQueryContext") == 0) return (__eglMustCastToProperFunctionPointerType)eglQueryContext;
    if (strcmp(procname, "eglQueryString") == 0) return (__eglMustCastToProperFunctionPointerType)eglQueryString;
    if (strcmp(procname, "eglQuerySurface") == 0) return (__eglMustCastToProperFunctionPointerType)eglQuerySurface;
    if (strcmp(procname, "eglReleaseTexImage") == 0) return (__eglMustCastToProperFunctionPointerType)eglReleaseTexImage;
    if (strcmp(procname, "eglReleaseThread") == 0) return (__eglMustCastToProperFunctionPointerType)eglReleaseThread;
    if (strcmp(procname, "eglSurfaceAttrib") == 0) return (__eglMustCastToProperFunctionPointerType)eglSurfaceAttrib;
    if (strcmp(procname, "eglSwapBuffers") == 0) return (__eglMustCastToProperFunctionPointerType)eglSwapBuffers;
    if (strcmp(procname, "eglSwapInterval") == 0) return (__eglMustCastToProperFunctionPointerType)eglSwapInterval;
    if (strcmp(procname, "eglTerminate") == 0) return (__eglMustCastToProperFunctionPointerType)eglTerminate;
    if (strcmp(procname, "eglWaitClient") == 0) return (__eglMustCastToProperFunctionPointerType)eglWaitClient;
    if (strcmp(procname, "eglWaitGL") == 0) return (__eglMustCastToProperFunctionPointerType)eglWaitGL;
    if (strcmp(procname, "eglWaitNative") == 0) return (__eglMustCastToProperFunctionPointerType)eglWaitNative;
    if (strcmp(procname, "eglWaitSync") == 0) return (__eglMustCastToProperFunctionPointerType)eglWaitSync;
    if (strcmp(procname, "glActiveShaderProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glActiveShaderProgram;
    if (strcmp(procname, "glActiveTexture") == 0) return (__eglMustCastToProperFunctionPointerType)glActiveTexture;
    if (strcmp(procname, "glAttachShader") == 0) return (__eglMustCastToProperFunctionPointerType)glAttachShader;
    if (strcmp(procname, "glBeginQuery") == 0) return (__eglMustCastToProperFunctionPointerType)glBeginQuery;
    if (strcmp(procname, "glBeginTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glBeginTransformFeedback;
    if (strcmp(procname, "glBindAttribLocation") == 0) return (__eglMustCastToProperFunctionPointerType)glBindAttribLocation;
    if (strcmp(procname, "glBindBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glBindBuffer;
    if (strcmp(procname, "glBindBufferBase") == 0) return (__eglMustCastToProperFunctionPointerType)glBindBufferBase;
    if (strcmp(procname, "glBindBufferRange") == 0) return (__eglMustCastToProperFunctionPointerType)glBindBufferRange;
    if (strcmp(procname, "glBindFramebuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glBindFramebuffer;
    if (strcmp(procname, "glBindImageTexture") == 0) return (__eglMustCastToProperFunctionPointerType)glBindImageTexture;
    if (strcmp(procname, "glBindProgramPipeline") == 0) return (__eglMustCastToProperFunctionPointerType)glBindProgramPipeline;
    if (strcmp(procname, "glBindRenderbuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glBindRenderbuffer;
    if (strcmp(procname, "glBindSampler") == 0) return (__eglMustCastToProperFunctionPointerType)glBindSampler;
    if (strcmp(procname, "glBindTexture") == 0) return (__eglMustCastToProperFunctionPointerType)glBindTexture;
    if (strcmp(procname, "glBindTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glBindTransformFeedback;
    if (strcmp(procname, "glBindVertexArray") == 0) return (__eglMustCastToProperFunctionPointerType)glBindVertexArray;
    if (strcmp(procname, "glBindVertexBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glBindVertexBuffer;
    if (strcmp(procname, "glBlendBarrier") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendBarrier;
    if (strcmp(procname, "glBlendColor") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendColor;
    if (strcmp(procname, "glBlendEquation") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendEquation;
    if (strcmp(procname, "glBlendEquationi") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendEquationi;
    if (strcmp(procname, "glBlendEquationSeparate") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendEquationSeparate;
    if (strcmp(procname, "glBlendEquationSeparatei") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendEquationSeparatei;
    if (strcmp(procname, "glBlendFunc") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendFunc;
    if (strcmp(procname, "glBlendFunci") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendFunci;
    if (strcmp(procname, "glBlendFuncSeparate") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendFuncSeparate;
    if (strcmp(procname, "glBlendFuncSeparatei") == 0) return (__eglMustCastToProperFunctionPointerType)glBlendFuncSeparatei;
    if (strcmp(procname, "glBlitFramebuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glBlitFramebuffer;
    if (strcmp(procname, "glBufferData") == 0) return (__eglMustCastToProperFunctionPointerType)glBufferData;
    if (strcmp(procname, "glBufferSubData") == 0) return (__eglMustCastToProperFunctionPointerType)glBufferSubData;
    if (strcmp(procname, "glCheckFramebufferStatus") == 0) return (__eglMustCastToProperFunctionPointerType)glCheckFramebufferStatus;
    if (strcmp(procname, "glClear") == 0) return (__eglMustCastToProperFunctionPointerType)glClear;
    if (strcmp(procname, "glClearBufferfi") == 0) return (__eglMustCastToProperFunctionPointerType)glClearBufferfi;
    if (strcmp(procname, "glClearBufferfv") == 0) return (__eglMustCastToProperFunctionPointerType)glClearBufferfv;
    if (strcmp(procname, "glClearBufferiv") == 0) return (__eglMustCastToProperFunctionPointerType)glClearBufferiv;
    if (strcmp(procname, "glClearBufferuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glClearBufferuiv;
    if (strcmp(procname, "glClearColor") == 0) return (__eglMustCastToProperFunctionPointerType)glClearColor;
    if (strcmp(procname, "glClearDepthf") == 0) return (__eglMustCastToProperFunctionPointerType)glClearDepthf;
    if (strcmp(procname, "glClearStencil") == 0) return (__eglMustCastToProperFunctionPointerType)glClearStencil;
    if (strcmp(procname, "glClientWaitSync") == 0) return (__eglMustCastToProperFunctionPointerType)glClientWaitSync;
    if (strcmp(procname, "glColorMask") == 0) return (__eglMustCastToProperFunctionPointerType)glColorMask;
    if (strcmp(procname, "glColorMaski") == 0) return (__eglMustCastToProperFunctionPointerType)glColorMaski;
    if (strcmp(procname, "glCompileShader") == 0) return (__eglMustCastToProperFunctionPointerType)glCompileShader;
    if (strcmp(procname, "glCompressedTexImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glCompressedTexImage2D;
    if (strcmp(procname, "glCompressedTexImage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glCompressedTexImage3D;
    if (strcmp(procname, "glCompressedTexSubImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glCompressedTexSubImage2D;
    if (strcmp(procname, "glCompressedTexSubImage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glCompressedTexSubImage3D;
    if (strcmp(procname, "glCopyBufferSubData") == 0) return (__eglMustCastToProperFunctionPointerType)glCopyBufferSubData;
    if (strcmp(procname, "glCopyImageSubData") == 0) return (__eglMustCastToProperFunctionPointerType)glCopyImageSubData;
    if (strcmp(procname, "glCopyTexImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glCopyTexImage2D;
    if (strcmp(procname, "glCopyTexSubImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glCopyTexSubImage2D;
    if (strcmp(procname, "glCopyTexSubImage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glCopyTexSubImage3D;
    if (strcmp(procname, "glCreateProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glCreateProgram;
    if (strcmp(procname, "glCreateShader") == 0) return (__eglMustCastToProperFunctionPointerType)glCreateShader;
    if (strcmp(procname, "glCreateShaderProgramv") == 0) return (__eglMustCastToProperFunctionPointerType)glCreateShaderProgramv;
    if (strcmp(procname, "glCullFace") == 0) return (__eglMustCastToProperFunctionPointerType)glCullFace;
    if (strcmp(procname, "glDebugMessageCallback") == 0) return (__eglMustCastToProperFunctionPointerType)glDebugMessageCallback;
    if (strcmp(procname, "glDebugMessageControl") == 0) return (__eglMustCastToProperFunctionPointerType)glDebugMessageControl;
    if (strcmp(procname, "glDebugMessageInsert") == 0) return (__eglMustCastToProperFunctionPointerType)glDebugMessageInsert;
    if (strcmp(procname, "glDeleteBuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteBuffers;
    if (strcmp(procname, "glDeleteFramebuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteFramebuffers;
    if (strcmp(procname, "glDeleteProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteProgram;
    if (strcmp(procname, "glDeleteProgramPipelines") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteProgramPipelines;
    if (strcmp(procname, "glDeleteQueries") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteQueries;
    if (strcmp(procname, "glDeleteRenderbuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteRenderbuffers;
    if (strcmp(procname, "glDeleteSamplers") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteSamplers;
    if (strcmp(procname, "glDeleteShader") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteShader;
    if (strcmp(procname, "glDeleteSync") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteSync;
    if (strcmp(procname, "glDeleteTextures") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteTextures;
    if (strcmp(procname, "glDeleteTransformFeedbacks") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteTransformFeedbacks;
    if (strcmp(procname, "glDeleteVertexArrays") == 0) return (__eglMustCastToProperFunctionPointerType)glDeleteVertexArrays;
    if (strcmp(procname, "glDepthFunc") == 0) return (__eglMustCastToProperFunctionPointerType)glDepthFunc;
    if (strcmp(procname, "glDepthMask") == 0) return (__eglMustCastToProperFunctionPointerType)glDepthMask;
    if (strcmp(procname, "glDepthRangef") == 0) return (__eglMustCastToProperFunctionPointerType)glDepthRangef;
    if (strcmp(procname, "glDetachShader") == 0) return (__eglMustCastToProperFunctionPointerType)glDetachShader;
    if (strcmp(procname, "glDisable") == 0) return (__eglMustCastToProperFunctionPointerType)glDisable;
    if (strcmp(procname, "glDisablei") == 0) return (__eglMustCastToProperFunctionPointerType)glDisablei;
    if (strcmp(procname, "glDisableVertexAttribArray") == 0) return (__eglMustCastToProperFunctionPointerType)glDisableVertexAttribArray;
    if (strcmp(procname, "glDispatchCompute") == 0) return (__eglMustCastToProperFunctionPointerType)glDispatchCompute;
    if (strcmp(procname, "glDispatchComputeIndirect") == 0) return (__eglMustCastToProperFunctionPointerType)glDispatchComputeIndirect;
    if (strcmp(procname, "glDrawArrays") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawArrays;
    if (strcmp(procname, "glDrawArraysIndirect") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawArraysIndirect;
    if (strcmp(procname, "glDrawArraysInstanced") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawArraysInstanced;
    if (strcmp(procname, "glDrawBuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawBuffers;
    if (strcmp(procname, "glDrawElements") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawElements;
    if (strcmp(procname, "glDrawElementsBaseVertex") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawElementsBaseVertex;
    if (strcmp(procname, "glDrawElementsIndirect") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawElementsIndirect;
    if (strcmp(procname, "glDrawElementsInstanced") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawElementsInstanced;
    if (strcmp(procname, "glDrawElementsInstancedBaseVertex") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawElementsInstancedBaseVertex;
    if (strcmp(procname, "glDrawRangeElements") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawRangeElements;
    if (strcmp(procname, "glDrawRangeElementsBaseVertex") == 0) return (__eglMustCastToProperFunctionPointerType)glDrawRangeElementsBaseVertex;
    if (strcmp(procname, "glEnable") == 0) return (__eglMustCastToProperFunctionPointerType)glEnable;
    if (strcmp(procname, "glEnablei") == 0) return (__eglMustCastToProperFunctionPointerType)glEnablei;
    if (strcmp(procname, "glEnableVertexAttribArray") == 0) return (__eglMustCastToProperFunctionPointerType)glEnableVertexAttribArray;
    if (strcmp(procname, "glEndQuery") == 0) return (__eglMustCastToProperFunctionPointerType)glEndQuery;
    if (strcmp(procname, "glEndTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glEndTransformFeedback;
    if (strcmp(procname, "glFenceSync") == 0) return (__eglMustCastToProperFunctionPointerType)glFenceSync;
    if (strcmp(procname, "glFinish") == 0) return (__eglMustCastToProperFunctionPointerType)glFinish;
    if (strcmp(procname, "glFlush") == 0) return (__eglMustCastToProperFunctionPointerType)glFlush;
    if (strcmp(procname, "glFlushMappedBufferRange") == 0) return (__eglMustCastToProperFunctionPointerType)glFlushMappedBufferRange;
    if (strcmp(procname, "glFramebufferParameteri") == 0) return (__eglMustCastToProperFunctionPointerType)glFramebufferParameteri;
    if (strcmp(procname, "glFramebufferRenderbuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glFramebufferRenderbuffer;
    if (strcmp(procname, "glFramebufferTexture") == 0) return (__eglMustCastToProperFunctionPointerType)glFramebufferTexture;
    if (strcmp(procname, "glFramebufferTexture2D") == 0) return (__eglMustCastToProperFunctionPointerType)glFramebufferTexture2D;
    if (strcmp(procname, "glFramebufferTextureLayer") == 0) return (__eglMustCastToProperFunctionPointerType)glFramebufferTextureLayer;
    if (strcmp(procname, "glFrontFace") == 0) return (__eglMustCastToProperFunctionPointerType)glFrontFace;
    if (strcmp(procname, "glGenBuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glGenBuffers;
    if (strcmp(procname, "glGenerateMipmap") == 0) return (__eglMustCastToProperFunctionPointerType)glGenerateMipmap;
    if (strcmp(procname, "glGenFramebuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glGenFramebuffers;
    if (strcmp(procname, "glGenProgramPipelines") == 0) return (__eglMustCastToProperFunctionPointerType)glGenProgramPipelines;
    if (strcmp(procname, "glGenQueries") == 0) return (__eglMustCastToProperFunctionPointerType)glGenQueries;
    if (strcmp(procname, "glGenRenderbuffers") == 0) return (__eglMustCastToProperFunctionPointerType)glGenRenderbuffers;
    if (strcmp(procname, "glGenSamplers") == 0) return (__eglMustCastToProperFunctionPointerType)glGenSamplers;
    if (strcmp(procname, "glGenTextures") == 0) return (__eglMustCastToProperFunctionPointerType)glGenTextures;
    if (strcmp(procname, "glGenTransformFeedbacks") == 0) return (__eglMustCastToProperFunctionPointerType)glGenTransformFeedbacks;
    if (strcmp(procname, "glGenVertexArrays") == 0) return (__eglMustCastToProperFunctionPointerType)glGenVertexArrays;
    if (strcmp(procname, "glGetActiveAttrib") == 0) return (__eglMustCastToProperFunctionPointerType)glGetActiveAttrib;
    if (strcmp(procname, "glGetActiveUniform") == 0) return (__eglMustCastToProperFunctionPointerType)glGetActiveUniform;
    if (strcmp(procname, "glGetActiveUniformBlockiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetActiveUniformBlockiv;
    if (strcmp(procname, "glGetActiveUniformBlockName") == 0) return (__eglMustCastToProperFunctionPointerType)glGetActiveUniformBlockName;
    if (strcmp(procname, "glGetActiveUniformsiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetActiveUniformsiv;
    if (strcmp(procname, "glGetAttachedShaders") == 0) return (__eglMustCastToProperFunctionPointerType)glGetAttachedShaders;
    if (strcmp(procname, "glGetAttribLocation") == 0) return (__eglMustCastToProperFunctionPointerType)glGetAttribLocation;
    if (strcmp(procname, "glGetBooleani_v") == 0) return (__eglMustCastToProperFunctionPointerType)glGetBooleani_v;
    if (strcmp(procname, "glGetBooleanv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetBooleanv;
    if (strcmp(procname, "glGetBufferParameteri64v") == 0) return (__eglMustCastToProperFunctionPointerType)glGetBufferParameteri64v;
    if (strcmp(procname, "glGetBufferParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetBufferParameteriv;
    if (strcmp(procname, "glGetBufferPointerv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetBufferPointerv;
    if (strcmp(procname, "glGetDebugMessageLog") == 0) return (__eglMustCastToProperFunctionPointerType)glGetDebugMessageLog;
    if (strcmp(procname, "glGetError") == 0) return (__eglMustCastToProperFunctionPointerType)glGetError;
    if (strcmp(procname, "glGetFloatv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetFloatv;
    if (strcmp(procname, "glGetFragDataLocation") == 0) return (__eglMustCastToProperFunctionPointerType)glGetFragDataLocation;
    if (strcmp(procname, "glGetFramebufferAttachmentParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetFramebufferAttachmentParameteriv;
    if (strcmp(procname, "glGetFramebufferParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetFramebufferParameteriv;
    if (strcmp(procname, "glGetGraphicsResetStatus") == 0) return (__eglMustCastToProperFunctionPointerType)glGetGraphicsResetStatus;
    if (strcmp(procname, "glGetInteger64i_v") == 0) return (__eglMustCastToProperFunctionPointerType)glGetInteger64i_v;
    if (strcmp(procname, "glGetInteger64v") == 0) return (__eglMustCastToProperFunctionPointerType)glGetInteger64v;
    if (strcmp(procname, "glGetIntegeri_v") == 0) return (__eglMustCastToProperFunctionPointerType)glGetIntegeri_v;
    if (strcmp(procname, "glGetIntegerv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetIntegerv;
    if (strcmp(procname, "glGetInternalformativ") == 0) return (__eglMustCastToProperFunctionPointerType)glGetInternalformativ;
    if (strcmp(procname, "glGetMultisamplefv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetMultisamplefv;
    if (strcmp(procname, "glGetnUniformfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetnUniformfv;
    if (strcmp(procname, "glGetnUniformiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetnUniformiv;
    if (strcmp(procname, "glGetnUniformuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetnUniformuiv;
    if (strcmp(procname, "glGetObjectLabel") == 0) return (__eglMustCastToProperFunctionPointerType)glGetObjectLabel;
    if (strcmp(procname, "glGetObjectPtrLabel") == 0) return (__eglMustCastToProperFunctionPointerType)glGetObjectPtrLabel;
    if (strcmp(procname, "glGetPointerv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetPointerv;
    if (strcmp(procname, "glGetProgramBinary") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramBinary;
    if (strcmp(procname, "glGetProgramInfoLog") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramInfoLog;
    if (strcmp(procname, "glGetProgramInterfaceiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramInterfaceiv;
    if (strcmp(procname, "glGetProgramiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramiv;
    if (strcmp(procname, "glGetProgramPipelineInfoLog") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramPipelineInfoLog;
    if (strcmp(procname, "glGetProgramPipelineiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramPipelineiv;
    if (strcmp(procname, "glGetProgramResourceIndex") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramResourceIndex;
    if (strcmp(procname, "glGetProgramResourceiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramResourceiv;
    if (strcmp(procname, "glGetProgramResourceLocation") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramResourceLocation;
    if (strcmp(procname, "glGetProgramResourceName") == 0) return (__eglMustCastToProperFunctionPointerType)glGetProgramResourceName;
    if (strcmp(procname, "glGetQueryiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetQueryiv;
    if (strcmp(procname, "glGetQueryObjectuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetQueryObjectuiv;
    if (strcmp(procname, "glGetRenderbufferParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetRenderbufferParameteriv;
    if (strcmp(procname, "glGetSamplerParameterfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetSamplerParameterfv;
    if (strcmp(procname, "glGetSamplerParameterIiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetSamplerParameterIiv;
    if (strcmp(procname, "glGetSamplerParameterIuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetSamplerParameterIuiv;
    if (strcmp(procname, "glGetSamplerParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetSamplerParameteriv;
    if (strcmp(procname, "glGetShaderInfoLog") == 0) return (__eglMustCastToProperFunctionPointerType)glGetShaderInfoLog;
    if (strcmp(procname, "glGetShaderiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetShaderiv;
    if (strcmp(procname, "glGetShaderPrecisionFormat") == 0) return (__eglMustCastToProperFunctionPointerType)glGetShaderPrecisionFormat;
    if (strcmp(procname, "glGetShaderSource") == 0) return (__eglMustCastToProperFunctionPointerType)glGetShaderSource;
    if (strcmp(procname, "glGetString") == 0) return (__eglMustCastToProperFunctionPointerType)glGetString;
    if (strcmp(procname, "glGetStringi") == 0) return (__eglMustCastToProperFunctionPointerType)glGetStringi;
    if (strcmp(procname, "glGetSynciv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetSynciv;
    if (strcmp(procname, "glGetTexLevelParameterfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexLevelParameterfv;
    if (strcmp(procname, "glGetTexLevelParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexLevelParameteriv;
    if (strcmp(procname, "glGetTexParameterfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexParameterfv;
    if (strcmp(procname, "glGetTexParameterIiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexParameterIiv;
    if (strcmp(procname, "glGetTexParameterIuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexParameterIuiv;
    if (strcmp(procname, "glGetTexParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTexParameteriv;
    if (strcmp(procname, "glGetTransformFeedbackVarying") == 0) return (__eglMustCastToProperFunctionPointerType)glGetTransformFeedbackVarying;
    if (strcmp(procname, "glGetUniformBlockIndex") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformBlockIndex;
    if (strcmp(procname, "glGetUniformfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformfv;
    if (strcmp(procname, "glGetUniformIndices") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformIndices;
    if (strcmp(procname, "glGetUniformiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformiv;
    if (strcmp(procname, "glGetUniformLocation") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformLocation;
    if (strcmp(procname, "glGetUniformuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetUniformuiv;
    if (strcmp(procname, "glGetVertexAttribfv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetVertexAttribfv;
    if (strcmp(procname, "glGetVertexAttribIiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetVertexAttribIiv;
    if (strcmp(procname, "glGetVertexAttribIuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetVertexAttribIuiv;
    if (strcmp(procname, "glGetVertexAttribiv") == 0) return (__eglMustCastToProperFunctionPointerType)glGetVertexAttribiv;
    if (strcmp(procname, "glHint") == 0) return (__eglMustCastToProperFunctionPointerType)glHint;
    if (strcmp(procname, "glInvalidateFramebuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glInvalidateFramebuffer;
    if (strcmp(procname, "glInvalidateSubFramebuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glInvalidateSubFramebuffer;
    if (strcmp(procname, "glIsBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glIsBuffer;
    if (strcmp(procname, "glIsEnabled") == 0) return (__eglMustCastToProperFunctionPointerType)glIsEnabled;
    if (strcmp(procname, "glIsEnabledi") == 0) return (__eglMustCastToProperFunctionPointerType)glIsEnabledi;
    if (strcmp(procname, "glIsFramebuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glIsFramebuffer;
    if (strcmp(procname, "glIsProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glIsProgram;
    if (strcmp(procname, "glIsProgramPipeline") == 0) return (__eglMustCastToProperFunctionPointerType)glIsProgramPipeline;
    if (strcmp(procname, "glIsQuery") == 0) return (__eglMustCastToProperFunctionPointerType)glIsQuery;
    if (strcmp(procname, "glIsRenderbuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glIsRenderbuffer;
    if (strcmp(procname, "glIsSampler") == 0) return (__eglMustCastToProperFunctionPointerType)glIsSampler;
    if (strcmp(procname, "glIsShader") == 0) return (__eglMustCastToProperFunctionPointerType)glIsShader;
    if (strcmp(procname, "glIsSync") == 0) return (__eglMustCastToProperFunctionPointerType)glIsSync;
    if (strcmp(procname, "glIsTexture") == 0) return (__eglMustCastToProperFunctionPointerType)glIsTexture;
    if (strcmp(procname, "glIsTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glIsTransformFeedback;
    if (strcmp(procname, "glIsVertexArray") == 0) return (__eglMustCastToProperFunctionPointerType)glIsVertexArray;
    if (strcmp(procname, "glLineWidth") == 0) return (__eglMustCastToProperFunctionPointerType)glLineWidth;
    if (strcmp(procname, "glLinkProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glLinkProgram;
    if (strcmp(procname, "glMapBufferRange") == 0) return (__eglMustCastToProperFunctionPointerType)glMapBufferRange;
    if (strcmp(procname, "glMemoryBarrier") == 0) return (__eglMustCastToProperFunctionPointerType)glMemoryBarrier;
    if (strcmp(procname, "glMemoryBarrierByRegion") == 0) return (__eglMustCastToProperFunctionPointerType)glMemoryBarrierByRegion;
    if (strcmp(procname, "glMinSampleShading") == 0) return (__eglMustCastToProperFunctionPointerType)glMinSampleShading;
    if (strcmp(procname, "glObjectLabel") == 0) return (__eglMustCastToProperFunctionPointerType)glObjectLabel;
    if (strcmp(procname, "glObjectPtrLabel") == 0) return (__eglMustCastToProperFunctionPointerType)glObjectPtrLabel;
    if (strcmp(procname, "glPatchParameteri") == 0) return (__eglMustCastToProperFunctionPointerType)glPatchParameteri;
    if (strcmp(procname, "glPauseTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glPauseTransformFeedback;
    if (strcmp(procname, "glPixelStorei") == 0) return (__eglMustCastToProperFunctionPointerType)glPixelStorei;
    if (strcmp(procname, "glPolygonOffset") == 0) return (__eglMustCastToProperFunctionPointerType)glPolygonOffset;
    if (strcmp(procname, "glPopDebugGroup") == 0) return (__eglMustCastToProperFunctionPointerType)glPopDebugGroup;
    if (strcmp(procname, "glPrimitiveBoundingBox") == 0) return (__eglMustCastToProperFunctionPointerType)glPrimitiveBoundingBox;
    if (strcmp(procname, "glProgramBinary") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramBinary;
    if (strcmp(procname, "glProgramParameteri") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramParameteri;
    if (strcmp(procname, "glProgramUniform1f") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1f;
    if (strcmp(procname, "glProgramUniform1fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1fv;
    if (strcmp(procname, "glProgramUniform1i") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1i;
    if (strcmp(procname, "glProgramUniform1iv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1iv;
    if (strcmp(procname, "glProgramUniform1ui") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1ui;
    if (strcmp(procname, "glProgramUniform1uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform1uiv;
    if (strcmp(procname, "glProgramUniform2f") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2f;
    if (strcmp(procname, "glProgramUniform2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2fv;
    if (strcmp(procname, "glProgramUniform2i") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2i;
    if (strcmp(procname, "glProgramUniform2iv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2iv;
    if (strcmp(procname, "glProgramUniform2ui") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2ui;
    if (strcmp(procname, "glProgramUniform2uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform2uiv;
    if (strcmp(procname, "glProgramUniform3f") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3f;
    if (strcmp(procname, "glProgramUniform3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3fv;
    if (strcmp(procname, "glProgramUniform3i") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3i;
    if (strcmp(procname, "glProgramUniform3iv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3iv;
    if (strcmp(procname, "glProgramUniform3ui") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3ui;
    if (strcmp(procname, "glProgramUniform3uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform3uiv;
    if (strcmp(procname, "glProgramUniform4f") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4f;
    if (strcmp(procname, "glProgramUniform4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4fv;
    if (strcmp(procname, "glProgramUniform4i") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4i;
    if (strcmp(procname, "glProgramUniform4iv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4iv;
    if (strcmp(procname, "glProgramUniform4ui") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4ui;
    if (strcmp(procname, "glProgramUniform4uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniform4uiv;
    if (strcmp(procname, "glProgramUniformMatrix2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix2fv;
    if (strcmp(procname, "glProgramUniformMatrix2x3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix2x3fv;
    if (strcmp(procname, "glProgramUniformMatrix2x4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix2x4fv;
    if (strcmp(procname, "glProgramUniformMatrix3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix3fv;
    if (strcmp(procname, "glProgramUniformMatrix3x2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix3x2fv;
    if (strcmp(procname, "glProgramUniformMatrix3x4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix3x4fv;
    if (strcmp(procname, "glProgramUniformMatrix4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix4fv;
    if (strcmp(procname, "glProgramUniformMatrix4x2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix4x2fv;
    if (strcmp(procname, "glProgramUniformMatrix4x3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glProgramUniformMatrix4x3fv;
    if (strcmp(procname, "glPushDebugGroup") == 0) return (__eglMustCastToProperFunctionPointerType)glPushDebugGroup;
    if (strcmp(procname, "glReadBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glReadBuffer;
    if (strcmp(procname, "glReadnPixels") == 0) return (__eglMustCastToProperFunctionPointerType)glReadnPixels;
    if (strcmp(procname, "glReadPixels") == 0) return (__eglMustCastToProperFunctionPointerType)glReadPixels;
    if (strcmp(procname, "glReleaseShaderCompiler") == 0) return (__eglMustCastToProperFunctionPointerType)glReleaseShaderCompiler;
    if (strcmp(procname, "glRenderbufferStorage") == 0) return (__eglMustCastToProperFunctionPointerType)glRenderbufferStorage;
    if (strcmp(procname, "glRenderbufferStorageMultisample") == 0) return (__eglMustCastToProperFunctionPointerType)glRenderbufferStorageMultisample;
    if (strcmp(procname, "glResumeTransformFeedback") == 0) return (__eglMustCastToProperFunctionPointerType)glResumeTransformFeedback;
    if (strcmp(procname, "glSampleCoverage") == 0) return (__eglMustCastToProperFunctionPointerType)glSampleCoverage;
    if (strcmp(procname, "glSampleMaski") == 0) return (__eglMustCastToProperFunctionPointerType)glSampleMaski;
    if (strcmp(procname, "glSamplerParameterf") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameterf;
    if (strcmp(procname, "glSamplerParameterfv") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameterfv;
    if (strcmp(procname, "glSamplerParameteri") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameteri;
    if (strcmp(procname, "glSamplerParameterIiv") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameterIiv;
    if (strcmp(procname, "glSamplerParameterIuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameterIuiv;
    if (strcmp(procname, "glSamplerParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glSamplerParameteriv;
    if (strcmp(procname, "glScissor") == 0) return (__eglMustCastToProperFunctionPointerType)glScissor;
    if (strcmp(procname, "glShaderBinary") == 0) return (__eglMustCastToProperFunctionPointerType)glShaderBinary;
    if (strcmp(procname, "glShaderSource") == 0) return (__eglMustCastToProperFunctionPointerType)glShaderSource;
    if (strcmp(procname, "glStencilFunc") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilFunc;
    if (strcmp(procname, "glStencilFuncSeparate") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilFuncSeparate;
    if (strcmp(procname, "glStencilMask") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilMask;
    if (strcmp(procname, "glStencilMaskSeparate") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilMaskSeparate;
    if (strcmp(procname, "glStencilOp") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilOp;
    if (strcmp(procname, "glStencilOpSeparate") == 0) return (__eglMustCastToProperFunctionPointerType)glStencilOpSeparate;
    if (strcmp(procname, "glTexBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glTexBuffer;
    if (strcmp(procname, "glTexBufferRange") == 0) return (__eglMustCastToProperFunctionPointerType)glTexBufferRange;
    if (strcmp(procname, "glTexImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexImage2D;
    if (strcmp(procname, "glTexImage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexImage3D;
    if (strcmp(procname, "glTexParameterf") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameterf;
    if (strcmp(procname, "glTexParameterfv") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameterfv;
    if (strcmp(procname, "glTexParameteri") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameteri;
    if (strcmp(procname, "glTexParameterIiv") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameterIiv;
    if (strcmp(procname, "glTexParameterIuiv") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameterIuiv;
    if (strcmp(procname, "glTexParameteriv") == 0) return (__eglMustCastToProperFunctionPointerType)glTexParameteriv;
    if (strcmp(procname, "glTexStorage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexStorage2D;
    if (strcmp(procname, "glTexStorage2DMultisample") == 0) return (__eglMustCastToProperFunctionPointerType)glTexStorage2DMultisample;
    if (strcmp(procname, "glTexStorage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexStorage3D;
    if (strcmp(procname, "glTexStorage3DMultisample") == 0) return (__eglMustCastToProperFunctionPointerType)glTexStorage3DMultisample;
    if (strcmp(procname, "glTexSubImage2D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexSubImage2D;
    if (strcmp(procname, "glTexSubImage3D") == 0) return (__eglMustCastToProperFunctionPointerType)glTexSubImage3D;
    if (strcmp(procname, "glTransformFeedbackVaryings") == 0) return (__eglMustCastToProperFunctionPointerType)glTransformFeedbackVaryings;
    if (strcmp(procname, "glUniform1f") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1f;
    if (strcmp(procname, "glUniform1fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1fv;
    if (strcmp(procname, "glUniform1i") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1i;
    if (strcmp(procname, "glUniform1iv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1iv;
    if (strcmp(procname, "glUniform1ui") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1ui;
    if (strcmp(procname, "glUniform1uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform1uiv;
    if (strcmp(procname, "glUniform2f") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2f;
    if (strcmp(procname, "glUniform2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2fv;
    if (strcmp(procname, "glUniform2i") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2i;
    if (strcmp(procname, "glUniform2iv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2iv;
    if (strcmp(procname, "glUniform2ui") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2ui;
    if (strcmp(procname, "glUniform2uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform2uiv;
    if (strcmp(procname, "glUniform3f") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3f;
    if (strcmp(procname, "glUniform3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3fv;
    if (strcmp(procname, "glUniform3i") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3i;
    if (strcmp(procname, "glUniform3iv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3iv;
    if (strcmp(procname, "glUniform3ui") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3ui;
    if (strcmp(procname, "glUniform3uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform3uiv;
    if (strcmp(procname, "glUniform4f") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4f;
    if (strcmp(procname, "glUniform4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4fv;
    if (strcmp(procname, "glUniform4i") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4i;
    if (strcmp(procname, "glUniform4iv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4iv;
    if (strcmp(procname, "glUniform4ui") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4ui;
    if (strcmp(procname, "glUniform4uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniform4uiv;
    if (strcmp(procname, "glUniformBlockBinding") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformBlockBinding;
    if (strcmp(procname, "glUniformMatrix2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix2fv;
    if (strcmp(procname, "glUniformMatrix2x3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix2x3fv;
    if (strcmp(procname, "glUniformMatrix2x4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix2x4fv;
    if (strcmp(procname, "glUniformMatrix3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix3fv;
    if (strcmp(procname, "glUniformMatrix3x2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix3x2fv;
    if (strcmp(procname, "glUniformMatrix3x4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix3x4fv;
    if (strcmp(procname, "glUniformMatrix4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix4fv;
    if (strcmp(procname, "glUniformMatrix4x2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix4x2fv;
    if (strcmp(procname, "glUniformMatrix4x3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glUniformMatrix4x3fv;
    if (strcmp(procname, "glUnmapBuffer") == 0) return (__eglMustCastToProperFunctionPointerType)glUnmapBuffer;
    if (strcmp(procname, "glUseProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glUseProgram;
    if (strcmp(procname, "glUseProgramStages") == 0) return (__eglMustCastToProperFunctionPointerType)glUseProgramStages;
    if (strcmp(procname, "glValidateProgram") == 0) return (__eglMustCastToProperFunctionPointerType)glValidateProgram;
    if (strcmp(procname, "glValidateProgramPipeline") == 0) return (__eglMustCastToProperFunctionPointerType)glValidateProgramPipeline;
    if (strcmp(procname, "glVertexAttrib1f") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib1f;
    if (strcmp(procname, "glVertexAttrib1fv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib1fv;
    if (strcmp(procname, "glVertexAttrib2f") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib2f;
    if (strcmp(procname, "glVertexAttrib2fv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib2fv;
    if (strcmp(procname, "glVertexAttrib3f") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib3f;
    if (strcmp(procname, "glVertexAttrib3fv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib3fv;
    if (strcmp(procname, "glVertexAttrib4f") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib4f;
    if (strcmp(procname, "glVertexAttrib4fv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttrib4fv;
    if (strcmp(procname, "glVertexAttribBinding") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribBinding;
    if (strcmp(procname, "glVertexAttribDivisor") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribDivisor;
    if (strcmp(procname, "glVertexAttribFormat") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribFormat;
    if (strcmp(procname, "glVertexAttribI4i") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribI4i;
    if (strcmp(procname, "glVertexAttribI4iv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribI4iv;
    if (strcmp(procname, "glVertexAttribI4ui") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribI4ui;
    if (strcmp(procname, "glVertexAttribI4uiv") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribI4uiv;
    if (strcmp(procname, "glVertexAttribIFormat") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribIFormat;
    if (strcmp(procname, "glVertexAttribIPointer") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribIPointer;
    if (strcmp(procname, "glVertexAttribPointer") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexAttribPointer;
    if (strcmp(procname, "glVertexBindingDivisor") == 0) return (__eglMustCastToProperFunctionPointerType)glVertexBindingDivisor;
    if (strcmp(procname, "glViewport") == 0) return (__eglMustCastToProperFunctionPointerType)glViewport;
    if (strcmp(procname, "glWaitSync") == 0) return (__eglMustCastToProperFunctionPointerType)glWaitSync;
    return 0;
}
