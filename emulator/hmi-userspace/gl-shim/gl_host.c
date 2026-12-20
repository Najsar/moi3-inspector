
#define GL_GLEXT_PROTOTYPES
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
typedef struct { unsigned char *data; size_t len, cap, off; } Buf;
static Display *xdpy; static Window xwin; static Window xsrc; static EGLDisplay host_dpy; static int window_ready;
#define HMI_W 1560
#define HMI_H 700
static int win_w = HMI_W, win_h = HMI_H;
static unsigned char *last_frame;
static int touch_fd = -1;
static int pointer_down;
static int last_hx, last_hy;
static const char *touch_sock_path(void) {
    const char *path = getenv("MOI3_TOUCH_SOCK");
    return path ? path : "/tmp/moi3-touch.sock";
}
static void touch_connect(void) {
    struct sockaddr_un addr;
    if (touch_fd >= 0) return;
    touch_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (touch_fd < 0) return;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, touch_sock_path(), sizeof addr.sun_path - 1);
    if (connect(touch_fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(touch_fd);
        touch_fd = -1;
    }
}
static void send_gesture(int gesture, int x, int y) {
    char line[64];
    int n;
    touch_connect();
    if (touch_fd < 0) {
        fprintf(stderr, "gl-host: touch socket not ready gesture=%d x=%d y=%d\n", gesture, x, y);
        return;
    }
    n = snprintf(line, sizeof line, "%d %d %d\n", gesture, x, y);
    if (write(touch_fd, line, (size_t)n) != n) {
        close(touch_fd);
        touch_fd = -1;
        fprintf(stderr, "gl-host: touch socket write failed\n");
        return;
    }
    fprintf(stderr, "gl-host: touch gesture=%d x=%d y=%d\n", gesture, x, y);
}
static void fit_rect(int *ox, int *oy, int *dw, int *dh) {
    double sx = (double)win_w / (double)HMI_W;
    double sy = (double)win_h / (double)HMI_H;
    double s = sx < sy ? sx : sy;
    if (s <= 0) s = 1;
    *dw = (int)(HMI_W * s + 0.5);
    *dh = (int)(HMI_H * s + 0.5);
    if (*dw < 1) *dw = 1;
    if (*dh < 1) *dh = 1;
    *ox = (win_w - *dw) / 2;
    *oy = (win_h - *dh) / 2;
}
static int map_pointer(int mx, int my, int *hx, int *hy) {
    int ox, oy, dw, dh;
    fit_rect(&ox, &oy, &dw, &dh);
    if (mx < ox || my < oy || mx >= ox + dw || my >= oy + dh) return 0;
    *hx = (mx - ox) * HMI_W / dw;
    *hy = (my - oy) * HMI_H / dh;
    if (*hx < 0) *hx = 0;
    if (*hy < 0) *hy = 0;
    if (*hx >= HMI_W) *hx = HMI_W - 1;
    if (*hy >= HMI_H) *hy = HMI_H - 1;
    return 1;
}
static void present_frame(void) {
    XWindowAttributes wa;
    XImage *img;
    int ox, oy, dw, dh, x, y;
    unsigned char *buf;
    int bpp;
    if (!xdpy || !xwin || !last_frame || win_w <= 0 || win_h <= 0) return;
    XGetWindowAttributes(xdpy, xwin, &wa);
    win_w = wa.width;
    win_h = wa.height;
    fit_rect(&ox, &oy, &dw, &dh);
    bpp = wa.depth > 16 ? 4 : 2;
    buf = calloc((size_t)win_w * (size_t)win_h, (size_t)bpp);
    if (!buf) return;
    for (y = 0; y < dh; y++) {
        int sy = y * HMI_H / dh;
        for (x = 0; x < dw; x++) {
            int sx = x * HMI_W / dw;
            const unsigned char *p = last_frame + ((size_t)sy * HMI_W + (size_t)sx) * 4;
            int dx = ox + x, dy = oy + y;
            unsigned long pixel;
            if (dx < 0 || dy < 0 || dx >= win_w || dy >= win_h) continue;
            pixel = ((unsigned long)p[0] << 16) | ((unsigned long)p[1] << 8) | (unsigned long)p[2];
            if (bpp == 4) {
                unsigned char *d = buf + ((size_t)dy * (size_t)win_w + (size_t)dx) * 4;
                d[0] = (unsigned char)(pixel & 0xff);
                d[1] = (unsigned char)((pixel >> 8) & 0xff);
                d[2] = (unsigned char)((pixel >> 16) & 0xff);
                d[3] = 0;
            } else {
                unsigned short v = (unsigned short)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3));
                memcpy(buf + ((size_t)dy * (size_t)win_w + (size_t)dx) * 2, &v, 2);
            }
        }
    }
    img = XCreateImage(xdpy, wa.visual, (unsigned)wa.depth, ZPixmap, 0, (char *)buf, (unsigned)win_w, (unsigned)win_h, 32, 0);
    if (img) {
        GC gc = XCreateGC(xdpy, xwin, 0, NULL);
        XPutImage(xdpy, xwin, gc, img, 0, 0, 0, 0, (unsigned)win_w, (unsigned)win_h);
        XFreeGC(xdpy, gc);
        img->data = NULL;
        XDestroyImage(img);
    }
    free(buf);
    XFlush(xdpy);
}
static void capture_frame(void) {
    unsigned char *px = malloc((size_t)HMI_W * (size_t)HMI_H * 4);
    int y;
    if (!px) return;
    GLint prev_read = 0, prev_pack = 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_pack);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glFinish();
    glReadPixels(0, 0, HMI_W, HMI_H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prev_read);
    glPixelStorei(GL_PACK_ALIGNMENT, prev_pack);
    if (!last_frame) last_frame = malloc((size_t)HMI_W * (size_t)HMI_H * 4);
    if (last_frame) {
        for (y = 0; y < HMI_H; y++)
            memcpy(last_frame + (size_t)y * HMI_W * 4, px + (size_t)(HMI_H - 1 - y) * HMI_W * 4, (size_t)HMI_W * 4);
    }
    free(px);
    present_frame();
}
static void handle_x_events(void) {
    if (!xdpy) return;
    while (XPending(xdpy)) {
        XEvent ev;
        XNextEvent(xdpy, &ev);
        if (ev.type == MapNotify && ev.xmap.window == xsrc) {
            XUnmapWindow(xdpy, xsrc);
        } else if (ev.type == ConfigureNotify && ev.xconfigure.window == xwin) {
            win_w = ev.xconfigure.width;
            win_h = ev.xconfigure.height;
            present_frame();
        } else if (ev.type == Expose && ev.xexpose.window == xwin && ev.xexpose.count == 0) {
            present_frame();
        } else if (ev.type == ButtonPress && ev.xbutton.window == xwin && ev.xbutton.button == Button1) {
            int hx, hy;
            if (map_pointer(ev.xbutton.x, ev.xbutton.y, &hx, &hy)) {
                pointer_down = 1;
                last_hx = hx;
                last_hy = hy;
                send_gesture(4, hx, hy);
            }
        } else if (ev.type == MotionNotify && ev.xmotion.window == xwin && pointer_down) {
            int hx, hy;
            if (map_pointer(ev.xmotion.x, ev.xmotion.y, &hx, &hy)) {
                last_hx = hx;
                last_hy = hy;
                send_gesture(5, hx, hy);
            }
        } else if (ev.type == ButtonRelease && ev.xbutton.window == xwin && ev.xbutton.button == Button1) {
            int hx, hy;
            if (pointer_down) {
                if (map_pointer(ev.xbutton.x, ev.xbutton.y, &hx, &hy)) {
                    last_hx = hx;
                    last_hy = hy;
                }
                send_gesture(3, last_hx, last_hy);
                pointer_down = 0;
            }
        }
    }
}
static unsigned long count_clear, count_draw_arrays, count_draw_elements, count_draw_other, count_tex_upload, count_swap;
static int logged_viewport, logged_clear_color, logged_framebuffer, logged_draw_framebuffer;
static int logged_pre_swap_color;
static int logged_first_draw_state;
static int watched_draws;
static unsigned char *first_draw_before_px;
static int first_draw_w, first_draw_h, first_draw_fb;
static void log_gl_counts(void){
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    fprintf(stderr, "gl-host: %04d-%02d-%02d %02d:%02d:%02d.%03ld counts clear=%lu drawArrays=%lu drawElements=%lu drawOther=%lu texUpload=%lu swap=%lu\n",
        tm.tm_year+1900, tm.tm_mon+1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec/1000000,
        count_clear, count_draw_arrays, count_draw_elements, count_draw_other, count_tex_upload, count_swap);
}
static void buf_init(Buf *b){ b->data=NULL; b->len=b->cap=b->off=0; }
static void buf_free(Buf *b){ free(b->data); buf_init(b); }
static void buf_need(Buf *b,size_t n){ if(b->len+n<=b->cap) return; size_t cap=b->cap?b->cap:256; while(cap<b->len+n) cap*=2; b->data=realloc(b->data,cap); b->cap=cap; }
static void buf_put(Buf *b,const void *p,size_t n){ buf_need(b,n); if(n) memcpy(b->data+b->len,p,n); b->len+=n; }
static void buf_u64(Buf *b,uint64_t v){ buf_put(b,&v,8); }
static uint64_t buf_get_u64(Buf *b){ uint64_t v=0; if(b->off+8<=b->len) memcpy(&v,b->data+b->off,8); b->off+=8; return v; }
static float buf_get_f32(Buf *b){ uint32_t u=(uint32_t)buf_get_u64(b); float f; memcpy(&f,&u,4); return f; }
static void pack_bytes(Buf *b,const void *p,size_t n){ buf_u64(b,p?(uint64_t)n:UINT64_MAX); if(p&&n) buf_put(b,p,n); }
static int host_state_count(GLenum pname){
    switch(pname){
    case GL_ALIASED_POINT_SIZE_RANGE: case GL_ALIASED_LINE_WIDTH_RANGE:
    case GL_DEPTH_RANGE: case GL_MAX_VIEWPORT_DIMS:
    case 0x825D: /* GL_VIEWPORT_BOUNDS_RANGE */
        return 2;
#ifdef GL_MAX_COMPUTE_WORK_GROUP_COUNT
    case GL_MAX_COMPUTE_WORK_GROUP_COUNT: case GL_MAX_COMPUTE_WORK_GROUP_SIZE:
        return 3;
#endif
    case GL_BLEND_COLOR: case GL_COLOR_CLEAR_VALUE: case GL_COLOR_WRITEMASK:
    case GL_SCISSOR_BOX: case GL_VIEWPORT:
        return 4;
    case GL_COMPRESSED_TEXTURE_FORMATS: {
        GLint n=0; glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &n); return n<0?0:n;
    }
    case GL_PROGRAM_BINARY_FORMATS: {
        GLint n=0; glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &n); return n<0?0:n;
    }
    case GL_SHADER_BINARY_FORMATS: {
        GLint n=0; glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, &n); return n<0?0:n;
    }
    default:
        return 1;
    }
}
static size_t host_state_bytes(GLenum pname, size_t elem){
    int n=host_state_count(pname);
    return (size_t)(n<0?0:n)*elem;
}
static size_t host_tex_param_bytes(GLenum pname, size_t elem){
    return pname==GL_TEXTURE_BORDER_COLOR ? 4*elem : elem;
}
static size_t host_vertex_attrib_bytes(GLenum pname, size_t elem){
    return pname==GL_CURRENT_VERTEX_ATTRIB ? 4*elem : elem;
}
static size_t host_multisample_bytes(GLenum pname){
    return pname==GL_SAMPLE_POSITION ? 8 : 4;
}
static size_t host_uniform_block_bytes(GLuint program, GLuint index, GLenum pname){
    if(pname!=GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES) return 4;
    GLint n=0;
    glGetActiveUniformBlockiv(program, index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &n);
    return n<0 ? 0 : (size_t)n*4;
}
static int host_type_components(GLenum type){
    switch(type){
    case GL_FLOAT_VEC2: case GL_INT_VEC2: case GL_UNSIGNED_INT_VEC2: case GL_BOOL_VEC2: return 2;
    case GL_FLOAT_VEC3: case GL_INT_VEC3: case GL_UNSIGNED_INT_VEC3: case GL_BOOL_VEC3: return 3;
    case GL_FLOAT_VEC4: case GL_INT_VEC4: case GL_UNSIGNED_INT_VEC4: case GL_BOOL_VEC4:
    case GL_FLOAT_MAT2: return 4;
    case GL_FLOAT_MAT3: return 9;
    case GL_FLOAT_MAT4: return 16;
    case GL_FLOAT_MAT2x3: case GL_FLOAT_MAT3x2: return 6;
    case GL_FLOAT_MAT2x4: case GL_FLOAT_MAT4x2: return 8;
    case GL_FLOAT_MAT3x4: case GL_FLOAT_MAT4x3: return 12;
    default: return 1;
    }
}
static size_t host_uniform_bytes(GLuint program, GLint location){
    if(location<0) return 0;
    GLint count=0, maxLen=0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxLen);
    if(count<=0) return 4;
    if(maxLen<1) maxLen=1;
    char *name=malloc((size_t)maxLen);
    if(!name) return 4;
    size_t bytes=4;
    for(GLint i=0;i<count;i++){
        GLint size=0; GLenum type=0; GLsizei len=0;
        glGetActiveUniform(program, (GLuint)i, maxLen, &len, &size, &type, name);
        GLint base=glGetUniformLocation(program, name);
        if(base<0) continue;
        if(location>=base && location<base+(size>0?size:1)){
            int comps=host_type_components(type);
            bytes=(size_t)comps*4;
            break;
        }
    }
    free(name);
    return bytes;
}
static void pack_cstr(Buf *b,const char *s){ pack_bytes(b,s,s?strlen(s)+1:0); }
static void *unpack_blob(Buf *b){ uint64_t n=buf_get_u64(b); if(n==UINT64_MAX) return NULL; void *p=malloc(n?n:1); if(n) memcpy(p,b->data+b->off,n); b->off+=n; return p; }
static char *unpack_cstr(Buf *b){ return unpack_blob(b); }
static int *unpack_i32s(Buf *b){
    uint64_t n=buf_get_u64(b);
    /* Guest pack_i32s writes the count even when the length pointer is NULL,
       and then writes no integers. A missing array must stay NULL. */
    if(!n || b->off>b->len || n>(b->len-b->off)/4) return NULL;
    int *p=malloc((size_t)n*4);
    memcpy(p,b->data+b->off,(size_t)n*4);
    b->off+=n*4;
    return p;
}
static const char **unpack_strings(Buf *b){ uint64_t n=buf_get_u64(b); const char **s=calloc((size_t)n+1,sizeof(char*)); for(uint64_t i=0;i<n;i++) s[i]=unpack_cstr(b); return s; }
static int *unpack_attrib(Buf *b){ uint64_t n=buf_get_u64(b); int *a=malloc(((size_t)n+1)*4); if(n) memcpy(a,b->data+b->off,(size_t)n*4); b->off+=n*4; a[n]=(int)buf_get_u64(b); return a; }
/* Guest pack_counted_in writes UINT64_MAX for a null pointer. That value is not a host allocation. */
static const void *guest_ptr(Buf *b){ uint64_t v=buf_get_u64(b); if(v==UINT64_MAX) return NULL; return (const void *)(uintptr_t)v; }
static EGLDisplay mesa_display(void){
    if(host_dpy) return host_dpy;
    xdpy = XOpenDisplay(NULL);
    if(xdpy) host_dpy = eglGetDisplay((EGLNativeDisplayType)xdpy);
    if(!host_dpy || host_dpy==EGL_NO_DISPLAY) host_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    return host_dpy;
}
static void ensure_window(void){
    if(window_ready) return;
    if(!xdpy) xdpy = XOpenDisplay(NULL);
    if(!xdpy){ fprintf(stderr,"gl-host: no X display\n"); return; }
    int screen=DefaultScreen(xdpy);
    XSizeHints hints;
    /* EGL draws the full HMI frame on the source window. The visible window shows a scaled copy. */
    xsrc=XCreateSimpleWindow(xdpy, RootWindow(xdpy,screen), -4000, 0, HMI_W, HMI_H, 0, BlackPixel(xdpy,screen), BlackPixel(xdpy,screen));
    XStoreName(xdpy, xsrc, "moi3-hmi-gl-src");
    XSelectInput(xdpy, xsrc, StructureNotifyMask);
    XMapWindow(xdpy, xsrc);
    XUnmapWindow(xdpy, xsrc);
    xwin=XCreateSimpleWindow(xdpy, RootWindow(xdpy,screen), 0, 0, 1280, 640, 0, BlackPixel(xdpy,screen), BlackPixel(xdpy,screen));
    XStoreName(xdpy, xwin, "moi3-hmi-gl");
    memset(&hints, 0, sizeof hints);
    hints.flags = PAspect | PMinSize;
    hints.min_width = 624;
    hints.min_height = 280;
    hints.min_aspect.x = HMI_W; hints.min_aspect.y = HMI_H;
    hints.max_aspect.x = HMI_W; hints.max_aspect.y = HMI_H;
    XSetWMNormalHints(xdpy, xwin, &hints);
    XSelectInput(xdpy, xwin, StructureNotifyMask | ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask);
    XMapWindow(xdpy, xwin); XFlush(xdpy); window_ready=1;
    fprintf(stderr,"gl-host: mapped X window 1280x640 frame %dx%d\n", HMI_W, HMI_H);
}
static GLenum drain_gl_error(void){
    GLenum first=GL_NO_ERROR, err;
    while((err=glGetError())!=GL_NO_ERROR){
        if(first==GL_NO_ERROR) first=err;
    }
    return first;
}
/* One snapshot of draw state around the first draw. */
static void log_first_draw_state(const char *when){
    GLenum err=drain_gl_error();
    GLboolean mask[4]={0,0,0,0};
    GLint box[4]={0,0,0,0};
    GLint program=0, linked=0;
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    GLboolean blend=glIsEnabled(GL_BLEND);
    GLboolean scissor=glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if(program) glGetProgramiv((GLuint)program, GL_LINK_STATUS, &linked);
    fprintf(stderr, "gl-host: first-draw state %s error=0x%x colorMask=%d %d %d %d blend=%d scissor=%d box=%d %d %d %d program=%d linked=%d\n",
        when, err, mask[0], mask[1], mask[2], mask[3], blend, scissor, box[0], box[1], box[2], box[3], program, linked);
}
static int component_size(GLenum type){
    switch(type){
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    default: return 4;
    }
}
static float component_as_float(const unsigned char *p, GLenum type, GLboolean normalized){
    switch(type){
    case GL_FLOAT: { float v; memcpy(&v, p, 4); return v; }
    case GL_UNSIGNED_BYTE: return normalized ? p[0]/255.0f : (float)p[0];
    case GL_BYTE: { signed char v; memcpy(&v, p, 1); return normalized ? (v/127.0f) : (float)v; }
    case GL_UNSIGNED_SHORT: { unsigned short v; memcpy(&v, p, 2); return normalized ? v/65535.0f : (float)v; }
    case GL_SHORT: { short v; memcpy(&v, p, 2); return normalized ? (v/32767.0f) : (float)v; }
    default: { float v; memcpy(&v, p, 4); return v; }
    }
}
static void summarize_color_buffer(const char *when, int fb, int w, int h, const unsigned char *px, const unsigned char *before){
    unsigned maxc=0; int differs=0, changed=0;
    unsigned char sr=0, sg=0, sb=0;
    size_t n=(size_t)w*(size_t)h;
    for(size_t i=0;i<n;i++){
        unsigned char r=px[i*4], g=px[i*4+1], b=px[i*4+2];
        if(i==0){ sr=r; sg=g; sb=b; }
        if(r>maxc) maxc=r;
        if(g>maxc) maxc=g;
        if(b>maxc) maxc=b;
        if(r!=1 || g!=3 || b!=5) differs=1;
        if(before && (r!=before[i*4] || g!=before[i*4+1] || b!=before[i*4+2])) changed=1;
    }
    if(before)
        fprintf(stderr, "gl-host: first-draw color %s fb=%d %dx%d max=%u differs_from_1_3_5=%d changed=%d sample=%u %u %u\n",
            when, fb, w, h, maxc, differs, changed, sr, sg, sb);
    else
        fprintf(stderr, "gl-host: first-draw color %s fb=%d %dx%d max=%u differs_from_1_3_5=%d sample=%u %u %u\n",
            when, fb, w, h, maxc, differs, sr, sg, sb);
}
static unsigned char *read_draw_color(int *fb_out, int *w_out, int *h_out){
    GLint draw_fb=0, prev_read=0, prev_pack=4;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_pack);
    int w=1280, h=640;
    EGLSurface surf=eglGetCurrentSurface(EGL_DRAW);
    if(surf!=EGL_NO_SURFACE && host_dpy){
        EGLint qw=0, qh=0;
        eglQuerySurface(host_dpy, surf, EGL_WIDTH, &qw);
        eglQuerySurface(host_dpy, surf, EGL_HEIGHT, &qh);
        if(qw>1 && qh>1){ w=qw; h=qh; }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw_fb);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glFinish();
    unsigned char *px=malloc((size_t)w*(size_t)h*4);
    if(px) glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prev_read);
    glPixelStorei(GL_PACK_ALIGNMENT, prev_pack);
    *fb_out=draw_fb; *w_out=w; *h_out=h;
    return px;
}
static uint64_t peek_blob_len(Buf *in){
    uint64_t n=0;
    if(in->off+8<=in->len) memcpy(&n, in->data+in->off, 8);
    return n;
}
static GLenum buffer_binding_pname(GLenum target){
    if(target==GL_ARRAY_BUFFER) return GL_ARRAY_BUFFER_BINDING;
    if(target==GL_ELEMENT_ARRAY_BUFFER) return GL_ELEMENT_ARRAY_BUFFER_BINDING;
    return GL_ARRAY_BUFFER_BINDING;
}
static void log_buffer_upload(const char *op, GLenum target, GLintptr offset, GLsizeiptr size, uint64_t packed, const void *data){
    GLint bound=0, after=0;
    glGetIntegerv(buffer_binding_pname(target), &bound);
    glGetBufferParameteriv(target, GL_BUFFER_SIZE, &after);
    uint64_t got = (packed==UINT64_MAX) ? 0 : packed;
    int len_ok = (data==NULL) ? (size==0 || packed==UINT64_MAX) : (got==(uint64_t)size);
    int content_ok = 0;
    if(data && size>0 && after>=offset+size){
        void *mapped=glMapBufferRange(target, offset, size, GL_MAP_READ_BIT);
        if(mapped){
            content_ok = memcmp(mapped, data, (size_t)size)==0;
            glUnmapBuffer(target);
        }
    } else if((!data || size==0) && after==size) {
        content_ok = 1;
    }
    fprintf(stderr, "gl-host: buffer upload %s target=0x%x buffer=%d req=%ld packed=%llu got=%llu glsize=%d len_ok=%d content_ok=%d\n",
        op, target, bound, (long)size, (unsigned long long)packed, (unsigned long long)got, after, len_ok, content_ok);
}
static void log_buffer1_vertices(GLint first, GLsizei count){
    GLint prev=0, bufsize=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
    glBindBuffer(GL_ARRAY_BUFFER, 1);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &bufsize);
    fprintf(stderr, "gl-host: buffer 1 size=%d vertex_read first=%d count=%d\n", bufsize, first, count);
    for(GLsizei v=0; v<count; v++){
        GLintptr at=(GLintptr)(first+v)*8;
        unsigned char raw[8];
        if(at<0 || at+8>bufsize){
            fprintf(stderr, "gl-host: buffer 1 vertex %d out of range\n", first+v);
            continue;
        }
        void *mapped=glMapBufferRange(GL_ARRAY_BUFFER, at, 8, GL_MAP_READ_BIT);
        if(!mapped){
            fprintf(stderr, "gl-host: buffer 1 vertex %d map failed\n", first+v);
            break;
        }
        memcpy(raw, mapped, 8);
        glUnmapBuffer(GL_ARRAY_BUFFER);
        float fx, fy;
        uint32_t ix, iy;
        memcpy(&fx, raw, 4); memcpy(&fy, raw+4, 4);
        memcpy(&ix, raw, 4); memcpy(&iy, raw+4, 4);
        fprintf(stderr, "gl-host: buffer 1 vertex %d floats=%.9g %.9g raw=%u %u hex=%08x %08x\n",
            first+v, fx, fy, ix, iy, ix, iy);
    }
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);
}
static void log_first_draw_inputs(GLenum mode, GLint first, GLsizei count){
    GLint src_rgb=0, dst_rgb=0, src_a=0, dst_a=0, tex=0, active=0, max_attribs=0;
    glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    fprintf(stderr, "gl-host: first-draw inputs mode=0x%x first=%d count=%d blendSrcRGB=0x%x blendDstRGB=0x%x blendSrcA=0x%x blendDstA=0x%x activeTex=0x%x tex2d=%d\n",
        mode, first, count, src_rgb, dst_rgb, src_a, dst_a, active, tex);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &max_attribs);
    if(max_attribs>16) max_attribs=16;
    GLint prev_array=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array);
    int enabled_count=0;
    for(GLint i=0;i<max_attribs;i++){
        GLint enabled=0, size=0, type=0, stride=0, normalized=0, buffer=0;
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
        if(!enabled) continue;
        enabled_count++;
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized);
        glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
        void *ptr=NULL;
        glGetVertexAttribPointerv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
        GLintptr offset=(GLintptr)(uintptr_t)ptr;
        fprintf(stderr, "gl-host: first-draw attrib %d size=%d type=0x%x stride=%d norm=%d buffer=%d offset=%ld",
            i, size, type, stride, normalized, buffer, (long)offset);
        if(buffer>0 && size>0){
            glBindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
            GLint bufsize=0;
            glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &bufsize);
            int csize=component_size((GLenum)type);
            int use_stride=stride ? stride : size*csize;
            int want=8;
            fprintf(stderr, " bufsize=%d floats=", bufsize);
            for(int n=0;n<want;n++){
                int vert=n / (size>0?size:1);
                int comp=n % (size>0?size:1);
                GLintptr at=offset + (GLintptr)vert*use_stride + (GLintptr)comp*csize;
                if(at<0 || at+csize>bufsize){ fprintf(stderr, " na"); continue; }
                unsigned char raw[4]={0,0,0,0};
                void *mapped=glMapBufferRange(GL_ARRAY_BUFFER, at, csize, GL_MAP_READ_BIT);
                if(!mapped){ fprintf(stderr, " mapfail"); break; }
                memcpy(raw, mapped, (size_t)csize);
                glUnmapBuffer(GL_ARRAY_BUFFER);
                fprintf(stderr, " %.6g", component_as_float(raw, (GLenum)type, (GLboolean)normalized));
            }
        } else {
            fprintf(stderr, " floats=unavailable");
        }
        fprintf(stderr, "\n");
    }
    if(!enabled_count) fprintf(stderr, "gl-host: first-draw attrib none enabled\n");
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_array);
    log_buffer1_vertices(first, count);
    first_draw_before_px=read_draw_color(&first_draw_fb, &first_draw_w, &first_draw_h);
    if(first_draw_before_px)
        summarize_color_buffer("before", first_draw_fb, first_draw_w, first_draw_h, first_draw_before_px, NULL);
    else
        fprintf(stderr, "gl-host: first-draw color before read failed\n");
}
static void log_first_draw_after(void){
    int fb=0, w=0, h=0;
    unsigned char *px=read_draw_color(&fb, &w, &h);
    if(!px){ fprintf(stderr, "gl-host: first-draw color after read failed\n"); return; }
    if(first_draw_before_px && fb==first_draw_fb && w==first_draw_w && h==first_draw_h)
        summarize_color_buffer("after", fb, w, h, px, first_draw_before_px);
    else
        summarize_color_buffer("after", fb, w, h, px, NULL);
    free(px);
    free(first_draw_before_px);
    first_draw_before_px=NULL;
}
static void log_shader_strings(const char *where, GLuint id, GLenum type, GLsizei count, const GLchar *const *strings){
    fprintf(stderr, "gl-host: %s id=%u type=0x%x count=%d source-begin\n", where, id, type, count);
    for(GLsizei i=0;i<count;i++){
        if(strings && strings[i]) fputs(strings[i], stderr);
        fputc('\n', stderr);
    }
    fprintf(stderr, "gl-host: %s id=%u source-end\n", where, id);
}
static void log_program_uniforms(GLuint program);
static void scan_live_shaders(void){
    for(GLuint id=1; id<=32; id++){
        if(glIsShader(id)){
            GLint type=0, len=0, compiled=0;
            glGetShaderiv(id, GL_SHADER_TYPE, &type);
            glGetShaderiv(id, GL_SHADER_SOURCE_LENGTH, &len);
            glGetShaderiv(id, GL_COMPILE_STATUS, &compiled);
            fprintf(stderr, "gl-host: live shader %u type=0x%x compiled=%d source_len=%d\n", id, type, compiled, len);
            if(len<1) len=1;
            if(len>65536) len=65536;
            char *src=malloc((size_t)len);
            if(src){
                src[0]=0;
                glGetShaderSource(id, len, NULL, src);
                fprintf(stderr, "gl-host: live shader %u source-begin\n%s\ngl-host: live shader %u source-end\n", id, src, id);
                free(src);
            }
        }
        if(glIsProgram(id)){
            GLint linked=0, attached=0;
            glGetProgramiv(id, GL_LINK_STATUS, &linked);
            glGetProgramiv(id, GL_ATTACHED_SHADERS, &attached);
            fprintf(stderr, "gl-host: live program %u linked=%d attached=%d\n", id, linked, attached);
            log_program_uniforms(id);
        }
    }
}
static void log_program_sources(GLuint program){
    GLuint shaders[8];
    GLsizei n=0;
    glGetAttachedShaders(program, 8, &n, shaders);
    fprintf(stderr, "gl-host: program %u attached=%d\n", program, n);
    for(GLsizei i=0;i<n;i++){
        GLint type=0, len=0;
        glGetShaderiv(shaders[i], GL_SHADER_TYPE, &type);
        glGetShaderiv(shaders[i], GL_SHADER_SOURCE_LENGTH, &len);
        if(len<1) len=1;
        char *src=malloc((size_t)len);
        if(!src) continue;
        src[0]=0;
        glGetShaderSource(shaders[i], len, NULL, src);
        fprintf(stderr, "gl-host: program %u shader %u type=0x%x source-begin\n%s\ngl-host: program %u shader %u source-end\n",
            program, shaders[i], type, src, program, shaders[i]);
        free(src);
    }
}
static void log_program_uniforms(GLuint program){
    GLint n=0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &n);
    fprintf(stderr, "gl-host: program %u active_uniforms=%d\n", program, n);
    for(GLint i=0;i<n;i++){
        char name[128];
        GLsizei namelen=0;
        GLint size=0;
        GLenum type=0;
        glGetActiveUniform(program, (GLuint)i, (GLsizei)sizeof name, &namelen, &size, &type, name);
        GLint loc=glGetUniformLocation(program, name);
        fprintf(stderr, "gl-host: uniform %s loc=%d size=%d type=0x%x", name, loc, size, type);
        if(loc<0){ fprintf(stderr, "\n"); continue; }
        int comps=1;
        int is_int=0;
        switch(type){
        case GL_FLOAT: comps=1; break;
        case GL_FLOAT_VEC2: comps=2; break;
        case GL_FLOAT_VEC3: comps=3; break;
        case GL_FLOAT_VEC4: comps=4; break;
        case GL_INT: case GL_BOOL: case GL_SAMPLER_2D: comps=1; is_int=1; break;
        case GL_INT_VEC2: case GL_BOOL_VEC2: comps=2; is_int=1; break;
        case GL_INT_VEC3: case GL_BOOL_VEC3: comps=3; is_int=1; break;
        case GL_INT_VEC4: case GL_BOOL_VEC4: comps=4; is_int=1; break;
        case GL_FLOAT_MAT2: comps=4; break;
        case GL_FLOAT_MAT3: comps=9; break;
        case GL_FLOAT_MAT4: comps=16; break;
        default: comps=1; break;
        }
        int elems=size>0?size:1;
        if(elems>4) elems=4;
        for(int e=0;e<elems;e++){
            if(is_int){
                GLint iv[4]={0,0,0,0};
                glGetUniformiv(program, loc+e, iv);
                fprintf(stderr, " i=");
                for(int c=0;c<comps && c<4;c++) fprintf(stderr, "%s%d", c?" ":"", iv[c]);
            } else {
                GLfloat fv[16];
                memset(fv, 0, sizeof fv);
                glGetUniformfv(program, loc+e, fv);
                fprintf(stderr, " f=");
                for(int c=0;c<comps;c++) fprintf(stderr, "%s%.6g", c?" ":"", fv[c]);
            }
        }
        fprintf(stderr, "\n");
    }
}
static unsigned char *watch_draw_before(int *tex_out){
    GLint tex=0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    *tex_out=tex;
    int fb=0, w=0, h=0;
    return read_draw_color(&fb, &w, &h);
}
static void log_drawn_xy(const char *kind, GLint first, GLsizei count, GLenum index_type, const void *indices){
    GLint enabled=0, size=0, type=0, stride=0, buffer=0;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
    if(!enabled || type!=GL_FLOAT || size<2 || buffer<=0 || count<=0){
        fprintf(stderr, "gl-host: drawn xy %s unavailable enabled=%d size=%d type=0x%x buffer=%d count=%d\n",
            kind, enabled, size, type, buffer, count);
        return;
    }
    GLint prev=0, bufsize=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &bufsize);
    int use_stride=stride ? stride : size*4;
    float xmin=0, ymin=0, xmax=0, ymax=0;
    float raw_x[64], raw_y[64], raw_z[64];
    int have=0, used=0;
    GLsizei n=count;
    if(n>64) n=64;
    GLint element_buffer=0;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &element_buffer);
    unsigned char index_bytes[64*4];
    int index_size=0;
    if(indices){
        if(index_type==GL_UNSIGNED_SHORT) index_size=2;
        else if(index_type==GL_UNSIGNED_BYTE) index_size=1;
        else if(index_type==GL_UNSIGNED_INT) index_size=4;
        if(index_size && element_buffer>0){
            GLint prev_element=0, element_size=0;
            glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_element);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)element_buffer);
            glGetBufferParameteriv(GL_ELEMENT_ARRAY_BUFFER, GL_BUFFER_SIZE, &element_size);
            GLintptr off=(GLintptr)(uintptr_t)indices;
            GLsizeiptr want=(GLsizeiptr)n*index_size;
            if(off<0 || off+want>element_size) n=0;
            else {
                void *mapped=glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, off, want, GL_MAP_READ_BIT);
                if(!mapped) n=0;
                else {
                    memcpy(index_bytes, mapped, (size_t)want);
                    glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
                }
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)prev_element);
            indices=index_bytes;
        } else {
            n=0;
        }
    }
    for(GLsizei i=0;i<n;i++){
        GLint vert=first+(GLint)i;
        if(indices){
            if(index_type==GL_UNSIGNED_SHORT) vert=((const unsigned short *)indices)[i];
            else if(index_type==GL_UNSIGNED_BYTE) vert=((const unsigned char *)indices)[i];
            else if(index_type==GL_UNSIGNED_INT) vert=(GLint)((const unsigned int *)indices)[i];
            else break;
        }
        GLintptr at=(GLintptr)vert*use_stride;
        if(at<0 || at+8>bufsize) continue;
        float xyz[3]={0,0,0};
        GLsizeiptr want=size>=3 ? 12 : 8;
        if(at+want>bufsize) want=8;
        void *mapped=glMapBufferRange(GL_ARRAY_BUFFER, at, want, GL_MAP_READ_BIT);
        if(!mapped) break;
        memcpy(xyz, mapped, (size_t)want);
        glUnmapBuffer(GL_ARRAY_BUFFER);
        used++;
        if(!have){ xmin=xmax=xyz[0]; ymin=ymax=xyz[1]; have=1; }
        else {
            if(xyz[0]<xmin) xmin=xyz[0];
            if(xyz[1]<ymin) ymin=xyz[1];
            if(xyz[0]>xmax) xmax=xyz[0];
            if(xyz[1]>ymax) ymax=xyz[1];
        }
        if(used<=64){
            /* stash raw positions for the window transform below */
            if(used==1){ raw_x[0]=xyz[0]; raw_y[0]=xyz[1]; raw_z[0]=xyz[2]; }
            raw_x[used-1]=xyz[0]; raw_y[used-1]=xyz[1]; raw_z[used-1]=xyz[2];
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);
    GLfloat color[4]={0,0,0,0};
    glGetVertexAttribfv(1, GL_CURRENT_VERTEX_ATTRIB, color);
    GLint color_enabled=0;
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &color_enabled);
    float win_x0=0, win_y0=0, win_x1=0, win_y1=0;
    int have_win=0, clipped=0;
    GLint prog=0, vp[4]={0,0,0,0};
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_VIEWPORT, vp);
    GLint loc=prog ? glGetUniformLocation((GLuint)prog, "u_modelViewProjectionMatrix") : -1;
    GLfloat m[16];
    memset(m, 0, sizeof m);
    if(loc>=0) glGetUniformfv((GLuint)prog, loc, m);
    for(int i=0;i<used && loc>=0;i++){
        float x=raw_x[i], y=raw_y[i], z=raw_z[i];
        float cx=m[0]*x + m[4]*y + m[8]*z + m[12];
        float cy=m[1]*x + m[5]*y + m[9]*z + m[13];
        float cw=m[3]*x + m[7]*y + m[11]*z + m[15];
        if(cw==0){ clipped++; continue; }
        float wx=vp[0] + (cx/cw + 1.0f) * vp[2] * 0.5f;
        float wy=vp[1] + (cy/cw + 1.0f) * vp[3] * 0.5f;
        if(!have_win){ win_x0=win_x1=wx; win_y0=win_y1=wy; have_win=1; }
        else {
            if(wx<win_x0) win_x0=wx;
            if(wy<win_y0) win_y0=wy;
            if(wx>win_x1) win_x1=wx;
            if(wy>win_y1) win_y1=wy;
        }
    }
    fprintf(stderr, "gl-host: drawn xy %s first=%d count=%d used=%d bounds=%.5g %.5g %.5g %.5g attrib1_enabled=%d attrib1=%g %g %g %g win=%d %.4g %.4g %.4g %.4g mvp=%d\n",
        kind, first, count, used, xmin, ymin, xmax, ymax, color_enabled, color[0], color[1], color[2], color[3], have_win, win_x0, win_y0, win_x1, win_y1, loc);
}
static void watch_draw_after(int draw_index, int tex, unsigned char *before){
    int fb=0, w=0, h=0;
    unsigned char *after=read_draw_color(&fb, &w, &h);
    int changed=0, white=0, x0=w, y0=h, x1=-1, y1=-1;
    GLint program=0, vp[4]={0,0,0,0};
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VIEWPORT, vp);
    if(before && after && w>0 && h>0){
        for(int y=0;y<h;y++){
            for(int x=0;x<w;x++){
                size_t i=(size_t)y*(size_t)w+(size_t)x;
                if(after[i*4]!=before[i*4] || after[i*4+1]!=before[i*4+1] || after[i*4+2]!=before[i*4+2]){
                    changed=1;
                    if(x<x0) x0=x;
                    if(y<y0) y0=y;
                    if(x>x1) x1=x;
                    if(y>y1) y1=y;
                }
                if(after[i*4]>200 && after[i*4+1]>200 && after[i*4+2]>200) white++;
            }
        }
    }
    GLint blend=glIsEnabled(GL_BLEND), scissor=glIsEnabled(GL_SCISSOR_TEST), bound_fb=0, src=0, dst=0;
    GLint box[4]={0,0,0,0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound_fb);
    glGetIntegerv(GL_BLEND_SRC_RGB, &src);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst);
    glGetIntegerv(GL_SCISSOR_BOX, box);
    float xmin=0, ymin=0, xmax=0, ymax=0;
    int have_xy=0;
    GLint enabled=0, size=0, type=0, stride=0, buffer=0;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
    if(enabled && type==GL_FLOAT && size>=2 && buffer>0){
        GLint prev=0, bufsize=0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &bufsize);
        int use_stride=stride ? stride : size*4;
        int verts=bufsize/use_stride;
        if(verts>256) verts=256;
        for(int v=0; v<verts; v++){
            float xy[2];
            void *mapped=glMapBufferRange(GL_ARRAY_BUFFER, (GLintptr)v*use_stride, 8, GL_MAP_READ_BIT);
            if(!mapped) break;
            memcpy(xy, mapped, 8);
            glUnmapBuffer(GL_ARRAY_BUFFER);
            if(!have_xy){ xmin=xmax=xy[0]; ymin=ymax=xy[1]; have_xy=1; }
            else {
                if(xy[0]<xmin) xmin=xy[0];
                if(xy[1]<ymin) ymin=xy[1];
                if(xy[0]>xmax) xmax=xy[0];
                if(xy[1]>ymax) ymax=xy[1];
            }
        }
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);
    }
    fprintf(stderr, "gl-host: watched draw %d program=%d tex2d=%d viewport=%d %d %d %d changed=%d white=%d bbox=%d %d %d %d error=0x%x fb=%d blend=%d src=0x%x dst=0x%x scissor=%d box=%d %d %d %d xy=%d %.4g %.4g %.4g %.4g\n",
        draw_index, program, tex, vp[0], vp[1], vp[2], vp[3], changed, white, x0, y0, x1, y1, drain_gl_error(), bound_fb, blend, src, dst, scissor, box[0], box[1], box[2], box[3], have_xy, xmin, ymin, xmax, ymax);
    if(after && w>0 && h>0 && (program==1 || program==2) && draw_index<=8){
        int fill=0, other=0, unique=0;
        unsigned char *seen=calloc(1, 1u<<21);
        unsigned minr=255, ming=255, minb=255, maxr=0, maxg=0, maxb=0;
        for(int i=0;i<w*h;i++){
            unsigned char r=after[i*4], g=after[i*4+1], b=after[i*4+2];
            if(r==1 && g==3 && b==5) fill++; else other++;
            if(r<minr) minr=r; if(g<ming) ming=g; if(b<minb) minb=b;
            if(r>maxr) maxr=r; if(g>maxg) maxg=g; if(b>maxb) maxb=b;
            if(seen){
                unsigned key=((unsigned)r<<16)|((unsigned)g<<8)|b;
                unsigned bit=key>>3, mask=1u<<(key&7);
                if(!(seen[bit]&mask)){ seen[bit]|=mask; unique++; }
            }
        }
        size_t mid=((size_t)(h/2)*w + w/2)*4;
        fprintf(stderr, "gl-host: draw %d client fill_1_3_5=%d other=%d unique=%d min=%u %u %u max=%u %u %u corner=%u %u %u mid=%u %u %u\n",
            draw_index, fill, other, unique, minr, ming, minb, maxr, maxg, maxb,
            after[0], after[1], after[2], after[mid], after[mid+1], after[mid+2]);
        free(seen);
    }
    free(before);
    free(after);
}
static int logged_background_readback;
static void compare_background_texture(const unsigned char *guest, int w, int h){
    if(logged_background_readback || !guest || w<=0 || h<=0) return;
    logged_background_readback=1;
    GLint prev_fb=0, prev_tex=0, prev_pack=4, unpack=4, row=0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fb);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_pack);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    GLuint fbo=0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 1, 0);
    GLenum status=glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    GLboolean scissor=glIsEnabled(GL_SCISSOR_TEST);
    if(scissor) glDisable(GL_SCISSOR_TEST);
    unsigned char *back=malloc((size_t)w*(size_t)h*4);
    int mismatch=0, fill=0, unique=0;
    unsigned char first[4]={0,0,0,0};
    if(back && status==GL_FRAMEBUFFER_COMPLETE){
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, back);
        memcpy(first, back, 4);
        unsigned char *seen=calloc(1, 1u<<21);
        for(int i=0;i<w*h;i++){
            if(memcmp(back+i*4, guest+i*4, 4)!=0) mismatch++;
            if(back[i*4]==1 && back[i*4+1]==3 && back[i*4+2]==5) fill++;
            if(seen){
                unsigned key=((unsigned)back[i*4]<<16)|((unsigned)back[i*4+1]<<8)|back[i*4+2];
                unsigned bit=key>>3, mask=1u<<(key&7);
                if(!(seen[bit]&mask)){ seen[bit]|=mask; unique++; }
            }
        }
        free(seen);
    }
    fprintf(stderr, "gl-host: texture 1 readback status=0x%x unpack=%d row=%d match=%d mismatch=%d fill_1_3_5=%d unique=%d first=%u %u %u %u error=0x%x\n",
        status, unpack, row, back && status==GL_FRAMEBUFFER_COMPLETE ? w*h-mismatch : 0, mismatch, fill, unique,
        first[0], first[1], first[2], first[3], drain_gl_error());
    free(back);
    if(scissor) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fb);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    glPixelStorei(GL_PACK_ALIGNMENT, prev_pack);
    glDeleteFramebuffers(1, &fbo);
}
static int read_buffer_bytes(GLenum target, GLintptr at, GLsizeiptr n, void *dst){
    GLint bytes=0;
    glGetBufferParameteriv(target, GL_BUFFER_SIZE, &bytes);
    if(at<0 || n<=0 || at+n>bytes) return 0;
    void *mapped=glMapBufferRange(target, at, n, GL_MAP_READ_BIT);
    if(!mapped) return 0;
    memcpy(dst, mapped, (size_t)n);
    glUnmapBuffer(target);
    return 1;
}
static int logged_background_draw_sample;
static void sample_background_draw(GLsizei count, GLenum type, const void *indices, GLint first){
    if(logged_background_draw_sample) return;
    GLint program=0, tex=0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    if(program!=2 || tex!=1) return;
    logged_background_draw_sample=1;
    GLint texw=0, texh=0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &texw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &texh);
    GLint enable_loc=glGetUniformLocation(2, "u_imageMatrixEnable");
    GLint matrix_loc=glGetUniformLocation(2, "u_imageMatrix");
    GLint sampler_loc=glGetUniformLocation(2, "u_imageSampler");
    GLint image_enable=0, sampler=0;
    GLfloat image_m[16];
    memset(image_m, 0, sizeof image_m);
    if(enable_loc>=0) glGetUniformiv(2, enable_loc, &image_enable);
    if(sampler_loc>=0) glGetUniformiv(2, sampler_loc, &sampler);
    if(matrix_loc>=0) glGetUniformfv(2, matrix_loc, image_m);
    fprintf(stderr, "gl-host: background draw uniforms tex=%dx%d imageEnable=%d sampler=%d imageMatrix=%.5g %.5g %.5g %.5g\n",
        texw, texh, image_enable, sampler, image_m[0], image_m[5], image_m[12], image_m[13]);
    GLint uv_enabled=0, uv_size=0, uv_type=0, uv_stride=0, uv_buffer=0;
    GLint pos_size=0, pos_stride=0, pos_buffer=0;
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &uv_enabled);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_SIZE, &uv_size);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_TYPE, &uv_type);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &uv_stride);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &uv_buffer);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &pos_size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &pos_stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &pos_buffer);
    void *uv_ptr=NULL, *pos_ptr=NULL;
    glGetVertexAttribPointerv(2, GL_VERTEX_ATTRIB_ARRAY_POINTER, &uv_ptr);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pos_ptr);
    GLint mag=0, minf=0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minf);
    fprintf(stderr, "gl-host: background draw uv_enabled=%d uv_size=%d uv_type=0x%x uv_stride=%d uv_buffer=%d uv_off=%ld pos_size=%d pos_stride=%d pos_buffer=%d pos_off=%ld filter=%d %d\n",
        uv_enabled, uv_size, uv_type, uv_stride, uv_buffer, (long)(intptr_t)uv_ptr,
        pos_size, pos_stride, pos_buffer, (long)(intptr_t)pos_ptr, minf, mag);
    float best_u=1e9f, best_v=1e9f, best_x=0, best_y=0, best_z=0;
    int found=0;
    if(uv_enabled && uv_type==GL_FLOAT && uv_size>=2 && uv_buffer>0 && pos_buffer>0){
        GLint prev=0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
        int uv_step=uv_stride ? uv_stride : uv_size*4;
        int pos_step=pos_stride ? pos_stride : pos_size*4;
        unsigned idx[8];
        int nidx=0;
        if(indices || type){
            GLint ebo=0, ibind=0;
            glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &ebo);
            if(ebo>0 && count>0 && count<=8){
                glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &ibind);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)ebo);
                unsigned char raw[32];
                int isz=type==GL_UNSIGNED_INT ? 4 : type==GL_UNSIGNED_BYTE ? 1 : 2;
                if(read_buffer_bytes(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)(intptr_t)indices, count*isz, raw)){
                    for(int i=0;i<count;i++){
                        if(isz==4) memcpy(&idx[nidx], raw+i*4, 4);
                        else if(isz==1) idx[nidx]=raw[i];
                        else { unsigned short s; memcpy(&s, raw+i*2, 2); idx[nidx]=s; }
                        nidx++;
                    }
                }
                glBindBuffer(GL_ARRAY_BUFFER, (GLuint)ibind);
            }
        }
        if(nidx==0){
            for(int i=0;i<count && i<8;i++) idx[nidx++]=(unsigned)(first+i);
        }
        fprintf(stderr, "gl-host: background draw indices");
        for(int i=0;i<nidx;i++) fprintf(stderr, " %u", idx[i]);
        fprintf(stderr, "\n");
        for(int n=0; n<nidx; n++){
            int vert=(int)idx[n];
            float uv[2]={0,0}, pos[3]={0,0,0};
            glBindBuffer(GL_ARRAY_BUFFER, (GLuint)uv_buffer);
            GLintptr uv_at=(GLintptr)(intptr_t)uv_ptr + (GLintptr)vert*uv_step;
            if(!read_buffer_bytes(GL_ARRAY_BUFFER, uv_at, 8, uv)) break;
            glBindBuffer(GL_ARRAY_BUFFER, (GLuint)pos_buffer);
            GLsizeiptr pos_want=pos_size>=3 ? 12 : 8;
            GLintptr pos_at=(GLintptr)(intptr_t)pos_ptr + (GLintptr)vert*pos_step;
            if(!read_buffer_bytes(GL_ARRAY_BUFFER, pos_at, pos_want, pos)) break;
            fprintf(stderr, "gl-host: background vertex %d pos=%.5g %.5g %.5g uv=%.5g %.5g\n", vert, pos[0], pos[1], pos[2], uv[0], uv[1]);
            float su=uv[0], sv=uv[1];
            if(image_enable){
                su=image_m[0]*uv[0] + image_m[4]*uv[1] + image_m[12];
                sv=image_m[1]*uv[0] + image_m[5]*uv[1] + image_m[13];
            }
            float want_u=texw>0 ? 0.5f/(float)texw : 0;
            float want_v=texh>0 ? 0.5f/(float)texh : 0;
            float du=su-want_u; if(du<0) du=-du;
            float dv=sv-want_v; if(dv<0) dv=-dv;
            if(!found || du+dv<best_u+best_v){
                best_u=du; best_v=dv; best_x=pos[0]; best_y=pos[1]; best_z=pos[2]; found=1;
            }
        }
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);
    }
    GLint vp[4]={0,0,0,0};
    glGetIntegerv(GL_VIEWPORT, vp);
    GLint loc=glGetUniformLocation(2, "u_modelViewProjectionMatrix");
    GLfloat m[16];
    memset(m, 0, sizeof m);
    if(loc>=0) glGetUniformfv(2, loc, m);
    float cx=m[0]*best_x + m[4]*best_y + m[8]*best_z + m[12];
    float cy=m[1]*best_x + m[5]*best_y + m[9]*best_z + m[13];
    float cw=m[3]*best_x + m[7]*best_y + m[11]*best_z + m[15];
    float wx=0, wy=0;
    if(cw!=0){
        wx=vp[0] + (cx/cw + 1.0f) * vp[2] * 0.5f;
        wy=vp[1] + (cy/cw + 1.0f) * vp[3] * 0.5f;
    }
    int fb=0, cwdt=0, chgt=0;
    unsigned char *px=read_draw_color(&fb, &cwdt, &chgt);
    int ix=(int)wx, iy=(int)wy;
    unsigned char sample[4]={0,0,0,0};
    int fill=0, other=0, unique=0;
    if(px && cwdt>0 && chgt>0){
        if(ix<0) ix=0;
        if(iy<0) iy=0;
        if(ix>=cwdt) ix=cwdt-1;
        if(iy>=chgt) iy=chgt-1;
        memcpy(sample, px+((size_t)iy*cwdt+ix)*4, 4);
        unsigned char *seen=calloc(1, 1u<<21);
        for(int i=0;i<cwdt*chgt;i++){
            if(px[i*4]==1 && px[i*4+1]==3 && px[i*4+2]==5) fill++; else other++;
            if(seen){
                unsigned key=((unsigned)px[i*4]<<16)|((unsigned)px[i*4+1]<<8)|px[i*4+2];
                unsigned bit=key>>3, mask=1u<<(key&7);
                if(!(seen[bit]&mask)){ seen[bit]|=mask; unique++; }
            }
        }
        free(seen);
    }
    fprintf(stderr, "gl-host: background draw sample found=%d uv0_pos=%.5g %.5g win=%.4g %.4g pixel=%d %d color=%u %u %u %u client_fill=%d client_other=%d unique=%d mvp=%d\n",
        found, best_x, best_y, wx, wy, ix, iy, sample[0], sample[1], sample[2], sample[3], fill, other, unique, loc);
    free(px);
}
static int logged_compare_p2, logged_compare_p3;
static void log_compare_draw(GLsizei count, GLenum type, const void *indices, GLint first){
    GLint program=0, tex=0, active=0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    if(program==2 && tex==1){ if(logged_compare_p2) return; logged_compare_p2=1; }
    else if(program==3 && tex==2){ if(logged_compare_p3) return; logged_compare_p3=1; }
    else return;
    GLint sampler=0, samp_loc=glGetUniformLocation((GLuint)program, "u_imageSampler");
    if(samp_loc>=0) glGetUniformiv((GLuint)program, samp_loc, &sampler);
    GLint wrap_s=0, wrap_t=0, minf=0, mag=0, texw=0, texh=0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap_s);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrap_t);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minf);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &texw);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &texh);
    fprintf(stderr, "gl-host: compare program=%d tex=%d active=0x%x sampler_loc=%d sampler=%d texsize=%dx%d wrap=%d %d filter=%d %d\n",
        program, tex, active, samp_loc, sampler, texw, texh, wrap_s, wrap_t, minf, mag);
    if(program==2){
        GLint en=0, en_loc=glGetUniformLocation(2, "u_imageMatrixEnable");
        GLint m_loc=glGetUniformLocation(2, "u_imageMatrix");
        GLfloat m[16];
        memset(m, 0, sizeof m);
        if(en_loc>=0) glGetUniformiv(2, en_loc, &en);
        if(m_loc>=0) glGetUniformfv(2, m_loc, m);
        fprintf(stderr, "gl-host: compare program=2 imageEnable=%d matrix", en);
        for(int i=0;i<16;i++) fprintf(stderr, " %.6g", m[i]);
        fprintf(stderr, "\n");
    }
    GLint prev=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev);
    for(int attr=0; attr<=2; attr++){
        GLint enabled=0, size=0, atype=0, stride=0, buffer=0, norm=0;
        void *ptr=NULL;
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_TYPE, &atype);
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
        glGetVertexAttribiv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &norm);
        glGetVertexAttribPointerv((GLuint)attr, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
        fprintf(stderr, "gl-host: compare program=%d attrib %d enabled=%d size=%d type=0x%x stride=%d norm=%d buffer=%d off=%ld\n",
            program, attr, enabled, size, atype, stride, norm, buffer, (long)(intptr_t)ptr);
    }
    unsigned verts[64];
    int nvert=0;
    if(type){
        GLint ebo=0;
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &ebo);
        int isz=type==GL_UNSIGNED_INT ? 4 : type==GL_UNSIGNED_BYTE ? 1 : 2;
        unsigned char raw[64*4];
        int n=count<64 ? count : 64;
        if(ebo>0) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)ebo);
        if(ebo>0 && read_buffer_bytes(GL_ELEMENT_ARRAY_BUFFER, (GLintptr)(intptr_t)indices, n*isz, raw)){
            for(int i=0;i<n;i++){
                unsigned v=0;
                if(isz==4) memcpy(&v, raw+i*4, 4);
                else if(isz==1) v=raw[i];
                else { unsigned short s; memcpy(&s, raw+i*2, 2); v=s; }
                int seen=0;
                for(int k=0;k<nvert;k++) if(verts[k]==v) seen=1;
                if(!seen && nvert<64) verts[nvert++]=v;
            }
        }
    } else {
        int n=count<64 ? count : 64;
        for(int i=0;i<n;i++) verts[nvert++]=(unsigned)(first+i);
    }
    GLint uv_size=0, uv_stride=0, uv_buffer=0, uv_type=0;
    void *uv_ptr=NULL;
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_SIZE, &uv_size);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &uv_stride);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &uv_buffer);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_TYPE, &uv_type);
    glGetVertexAttribPointerv(2, GL_VERTEX_ATTRIB_ARRAY_POINTER, &uv_ptr);
    GLint pos_stride=0, pos_buffer=0, pos_size=0;
    void *pos_ptr=NULL;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &pos_stride);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &pos_buffer);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &pos_size);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pos_ptr);
    float umin=0, umax=0, vmin=0, vmax=0;
    int have_uv=0;
    int uv_step=uv_stride ? uv_stride : (uv_size>0 ? uv_size*4 : 8);
    int pos_step=pos_stride ? pos_stride : (pos_size>0 ? pos_size*4 : 8);
    for(int n=0;n<nvert;n++){
        float pos[4]={0,0,0,0}, uv[4]={0,0,0,0}, rec[8];
        int got_pos=0, got_uv=0, recn=0;
        if(pos_buffer>0 && pos_size>=2){
            glBindBuffer(GL_ARRAY_BUFFER, (GLuint)pos_buffer);
            GLintptr at=(GLintptr)(intptr_t)pos_ptr + (GLintptr)verts[n]*pos_step;
            if(read_buffer_bytes(GL_ARRAY_BUFFER, at, pos_size>=3 ? 12 : 8, pos)) got_pos=1;
            int bytes=pos_step;
            if(bytes>32) bytes=32;
            GLintptr rec_at=(GLintptr)verts[n]*pos_step;
            if(bytes>=4 && read_buffer_bytes(GL_ARRAY_BUFFER, rec_at, bytes, rec)) recn=bytes/4;
        }
        if(uv_buffer>0 && uv_type==GL_FLOAT && uv_size>=2){
            glBindBuffer(GL_ARRAY_BUFFER, (GLuint)uv_buffer);
            GLintptr at=(GLintptr)(intptr_t)uv_ptr + (GLintptr)verts[n]*uv_step;
            if(read_buffer_bytes(GL_ARRAY_BUFFER, at, 8, uv)) got_uv=1;
        }
        if(got_uv){
            if(!have_uv){ umin=umax=uv[0]; vmin=vmax=uv[1]; have_uv=1; }
            else {
                if(uv[0]<umin) umin=uv[0]; if(uv[0]>umax) umax=uv[0];
                if(uv[1]<vmin) vmin=uv[1]; if(uv[1]>vmax) vmax=uv[1];
            }
        }
        if(n<4){
            fprintf(stderr, "gl-host: compare program=%d vert %u pos=%d %.6g %.6g uv=%d %.6g %.6g rec=",
                program, verts[n], got_pos, pos[0], pos[1], got_uv, uv[0], uv[1]);
            for(int i=0;i<recn;i++) fprintf(stderr, "%s%.6g", i?" ":"", rec[i]);
            fprintf(stderr, "\n");
        }
        if(program==2 && recn>=4 && n<4){
            int uv_byte=-1;
            for(int off=0; off+1<recn; off++){
                float a=rec[off], b=rec[off+1];
                if(a>0.f && a<=1.f && b>=0.f && b<=1.f){ uv_byte=off*4; break; }
                if(a>=0.f && a<=1.f && b>0.f && b<=1.f){ uv_byte=off*4; break; }
            }
            fprintf(stderr, "gl-host: compare program=2 vert %u uv_byte_offset=%d stride_bytes=%d\n",
                verts[n], uv_byte, recn*4);
        }
    }
    fprintf(stderr, "gl-host: compare program=%d verts=%d uv_range=%d %.6g %.6g %.6g %.6g\n",
        program, nvert, have_uv, umin, umax, vmin, vmax);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev);
}
/* One read of the default color buffer, immediately before the first real swap.
   The guest may leave an FBO bound, so the read is forced onto framebuffer 0. */
static void log_pre_swap_color(EGLSurface surface){
    if(logged_pre_swap_color) return;
    EGLint w=0,h=0;
    eglQuerySurface(host_dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(host_dpy, surface, EGL_HEIGHT, &h);
    if(w<=1 || h<=1) return;
    logged_pre_swap_color=1;
    GLint prev_read=0, prev_pack=4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_pack);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glFinish();
    unsigned char *px=malloc((size_t)w*(size_t)h*4);
    if(!px){ fprintf(stderr,"gl-host: pre-swap color buffer alloc failed\n"); return; }
    glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,px);
    unsigned maxc=0; int differs=0;
    unsigned char sr=0, sg=0, sb=0;
    for(size_t i=0, n=(size_t)w*(size_t)h; i<n; i++){
        unsigned char r=px[i*4], g=px[i*4+1], b=px[i*4+2];
        if(i==0){ sr=r; sg=g; sb=b; }
        if(r>maxc) maxc=r;
        if(g>maxc) maxc=g;
        if(b>maxc) maxc=b;
        if(r!=1 || g!=3 || b!=5) differs=1;
    }
    fprintf(stderr,"gl-host: pre-swap color buffer %dx%d max=%u differs_from_1_3_5=%d sample=%u %u %u read_fbo_was=%d\n",
        w, h, maxc, differs, sr, sg, sb, prev_read);
    free(px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prev_read);
    glPixelStorei(GL_PACK_ALIGNMENT, prev_pack);
}
static void write_ppm(EGLSurface surface){
    EGLint w=0,h=0; eglQuerySurface(host_dpy, surface, EGL_WIDTH, &w); eglQuerySurface(host_dpy, surface, EGL_HEIGHT, &h);
    if(w<=0||h<=0) return;
    unsigned char *px=malloc((size_t)w*(size_t)h*4);
    glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,px);
    const char *ppm=getenv("MOI3_FRAMEBUFFER");
    if(!ppm){ free(px); return; }
    FILE *f=fopen(ppm,"wb");
    if(f){ fprintf(f,"P6\n%d %d\n255\n", w, h); for(int y=h-1;y>=0;y--) for(int x=0;x<w;x++) fwrite(px+((size_t)y*w+x)*4,1,3,f); fclose(f);
        fprintf(stderr,"gl-host: wrote framebuffer %dx%d\n", w, h); }
    free(px);
}
static size_t out_cap_generic(void){ return 1<<16; }
typedef void (*HostFn)(Buf *, Buf *);
static HostFn table[512];

static void host_eglBindAPI(Buf *in, Buf *out) {
    EGLenum api = (EGLenum)buf_get_u64(in);
    EGLBoolean result = eglBindAPI(api);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglBindTexImage(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLint buffer = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglBindTexImage(dpy, surface, buffer);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglChooseConfig(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLConfig * configs = NULL;
    int configs_present = buf_get_u64(in) != 0;
    EGLint config_size = (EGLint)buf_get_u64(in);
    EGLint * num_config = NULL;
    int num_config_present = buf_get_u64(in) != 0;
    if (configs_present) configs = calloc(1, 65536);
    if (num_config_present) num_config = calloc(1, 65536);
    EGLBoolean result = eglChooseConfig(dpy, attrib_list, configs, config_size, num_config);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
    pack_bytes(out, configs, configs ? (size_t)config_size * sizeof(EGLConfig) : 0);
    free(configs);
    pack_bytes(out, num_config, num_config ? sizeof(*num_config) : 0);
    free(num_config);
}

static void host_eglClientWaitSync(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSync sync = (EGLSync)buf_get_u64(in);
    EGLint flags = (EGLint)buf_get_u64(in);
    EGLTime timeout = (EGLTime)buf_get_u64(in);
    EGLint result = eglClientWaitSync(dpy, sync, flags, timeout);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglCopyBuffers(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLNativePixmapType target = (EGLNativePixmapType)buf_get_u64(in);
    EGLBoolean result = eglCopyBuffers(dpy, surface, target);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglCreateContext(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    EGLContext share_context = (EGLContext)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLContext result = eglCreateContext(dpy, config, share_context, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreateImage(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLContext ctx = (EGLContext)buf_get_u64(in);
    EGLenum target = (EGLenum)buf_get_u64(in);
    EGLClientBuffer buffer = (EGLClientBuffer)buf_get_u64(in);
    const EGLAttrib * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLImage result = eglCreateImage(dpy, ctx, target, buffer, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreatePbufferFromClientBuffer(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLenum buftype = (EGLenum)buf_get_u64(in);
    EGLClientBuffer buffer = (EGLClientBuffer)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLSurface result = eglCreatePbufferFromClientBuffer(dpy, buftype, buffer, config, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreatePbufferSurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLSurface result = eglCreatePbufferSurface(dpy, config, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreatePixmapSurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    EGLNativePixmapType pixmap = (EGLNativePixmapType)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLSurface result = eglCreatePixmapSurface(dpy, config, pixmap, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreatePlatformPixmapSurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    void * native_pixmap = NULL;
    int native_pixmap_present = buf_get_u64(in) != 0;
    const EGLAttrib * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    if (native_pixmap_present) native_pixmap = calloc(1, 65536);
    EGLSurface result = eglCreatePlatformPixmapSurface(dpy, config, native_pixmap, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, native_pixmap, native_pixmap ? 64 : 0);
    free(native_pixmap);
    free((void *)attrib_list);
}

static void host_eglCreatePlatformWindowSurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    void * native_window = NULL;
    int native_window_present = buf_get_u64(in) != 0;
    const EGLAttrib * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    if (native_window_present) native_window = calloc(1, 65536);
    ensure_window();
    XMapWindow(xdpy, xsrc);
    EGLSurface result = eglCreateWindowSurface(dpy, config, (EGLNativeWindowType)xsrc, (const EGLint *)attrib_list);
    XUnmapWindow(xdpy, xsrc);
    XFlush(xdpy);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, native_window, native_window ? 64 : 0);
    free(native_window);
    free((void *)attrib_list);
}

static void host_eglCreateSync(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLenum type = (EGLenum)buf_get_u64(in);
    const EGLAttrib * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    EGLSync result = eglCreateSync(dpy, type, attrib_list);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglCreateWindowSurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    EGLNativeWindowType win = (EGLNativeWindowType)buf_get_u64(in);
    const EGLint * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    ensure_window();
    XMapWindow(xdpy, xsrc);
    EGLSurface result = eglCreateWindowSurface(dpy, config, (EGLNativeWindowType)xsrc, (const EGLint *)attrib_list);
    XUnmapWindow(xdpy, xsrc);
    XFlush(xdpy);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)attrib_list);
}

static void host_eglDestroyContext(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLContext ctx = (EGLContext)buf_get_u64(in);
    EGLBoolean result = eglDestroyContext(dpy, ctx);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglDestroyImage(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLImage image = (EGLImage)buf_get_u64(in);
    EGLBoolean result = eglDestroyImage(dpy, image);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglDestroySurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLBoolean result = eglDestroySurface(dpy, surface);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglDestroySync(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSync sync = (EGLSync)buf_get_u64(in);
    EGLBoolean result = eglDestroySync(dpy, sync);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglGetConfigAttrib(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig config = (EGLConfig)buf_get_u64(in);
    EGLint attribute = (EGLint)buf_get_u64(in);
    EGLint * value = NULL;
    int value_present = buf_get_u64(in) != 0;
    if (value_present) value = calloc(1, 65536);
    EGLBoolean result = eglGetConfigAttrib(dpy, config, attribute, value);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, value, value ? sizeof(*value) : 0);
    free(value);
}

static void host_eglGetConfigs(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLConfig * configs = NULL;
    int configs_present = buf_get_u64(in) != 0;
    EGLint config_size = (EGLint)buf_get_u64(in);
    EGLint * num_config = NULL;
    int num_config_present = buf_get_u64(in) != 0;
    if (configs_present) configs = calloc(1, 65536);
    if (num_config_present) num_config = calloc(1, 65536);
    EGLBoolean result = eglGetConfigs(dpy, configs, config_size, num_config);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, configs, configs ? (size_t)config_size * sizeof(EGLConfig) : 0);
    free(configs);
    pack_bytes(out, num_config, num_config ? sizeof(*num_config) : 0);
    free(num_config);
}

static void host_eglGetCurrentContext(Buf *in, Buf *out) {
    EGLContext result = eglGetCurrentContext();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglGetCurrentDisplay(Buf *in, Buf *out) {
    EGLDisplay result = eglGetCurrentDisplay();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglGetCurrentSurface(Buf *in, Buf *out) {
    EGLint readdraw = (EGLint)buf_get_u64(in);
    EGLSurface result = eglGetCurrentSurface(readdraw);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglGetDisplay(Buf *in, Buf *out) {
    EGLNativeDisplayType display_id = (EGLNativeDisplayType)buf_get_u64(in);
    host_dpy = mesa_display();
    buf_u64(out, (uint64_t)(uintptr_t)host_dpy);
}

static void host_eglGetError(Buf *in, Buf *out) {
    EGLint result = eglGetError();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglGetPlatformDisplay(Buf *in, Buf *out) {
    EGLenum platform = (EGLenum)buf_get_u64(in);
    void * native_display = NULL;
    int native_display_present = buf_get_u64(in) != 0;
    const EGLAttrib * attrib_list = NULL;
    attrib_list = unpack_attrib(in);
    if (native_display_present) native_display = calloc(1, 65536);
    host_dpy = mesa_display();
    buf_u64(out, (uint64_t)(uintptr_t)host_dpy);
    pack_bytes(out, native_display, native_display ? 64 : 0);
    free(native_display);
    free((void *)attrib_list);
}

static void host_eglGetSyncAttrib(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSync sync = (EGLSync)buf_get_u64(in);
    EGLint attribute = (EGLint)buf_get_u64(in);
    EGLAttrib * value = NULL;
    int value_present = buf_get_u64(in) != 0;
    if (value_present) value = calloc(1, 65536);
    EGLBoolean result = eglGetSyncAttrib(dpy, sync, attribute, value);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, value, value ? sizeof(*value) : 0);
    free(value);
}

static void host_eglInitialize(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLint * major = NULL;
    int major_present = buf_get_u64(in) != 0;
    EGLint * minor = NULL;
    int minor_present = buf_get_u64(in) != 0;
    if (major_present) major = calloc(1, 65536);
    if (minor_present) minor = calloc(1, 65536);
    EGLBoolean result = eglInitialize(dpy, major, minor);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, major, major ? sizeof(*major) : 0);
    free(major);
    pack_bytes(out, minor, minor ? sizeof(*minor) : 0);
    free(minor);
}

static void host_eglMakeCurrent(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface draw = (EGLSurface)buf_get_u64(in);
    EGLSurface read = (EGLSurface)buf_get_u64(in);
    EGLContext ctx = (EGLContext)buf_get_u64(in);
    EGLBoolean result = eglMakeCurrent(dpy, draw, read, ctx);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglQueryAPI(Buf *in, Buf *out) {
    EGLenum result = eglQueryAPI();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglQueryContext(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLContext ctx = (EGLContext)buf_get_u64(in);
    EGLint attribute = (EGLint)buf_get_u64(in);
    EGLint * value = NULL;
    int value_present = buf_get_u64(in) != 0;
    if (value_present) value = calloc(1, 65536);
    EGLBoolean result = eglQueryContext(dpy, ctx, attribute, value);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, value, value ? sizeof(*value) : 0);
    free(value);
}

static void host_eglQueryString(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLint name = (EGLint)buf_get_u64(in);
    const char *result = (const char *)eglQueryString(dpy, name);
    pack_cstr(out, result);
}

static void host_eglQuerySurface(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLint attribute = (EGLint)buf_get_u64(in);
    EGLint * value = NULL;
    int value_present = buf_get_u64(in) != 0;
    if (value_present) value = calloc(1, 65536);
    EGLBoolean result = eglQuerySurface(dpy, surface, attribute, value);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, value, value ? sizeof(*value) : 0);
    free(value);
}

static void host_eglReleaseTexImage(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLint buffer = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglReleaseTexImage(dpy, surface, buffer);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglReleaseThread(Buf *in, Buf *out) {
    EGLBoolean result = eglReleaseThread();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglSurfaceAttrib(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    EGLint attribute = (EGLint)buf_get_u64(in);
    EGLint value = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglSurfaceAttrib(dpy, surface, attribute, value);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglSwapBuffers(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSurface surface = (EGLSurface)buf_get_u64(in);
    log_pre_swap_color(surface);
    capture_frame();
    handle_x_events();
    EGLBoolean result = eglSwapBuffers(dpy, surface);
    write_ppm(surface);
    count_swap++;
    log_gl_counts();
    buf_u64(out, (uint64_t)result);
}

static void host_eglSwapInterval(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLint interval = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglSwapInterval(dpy, interval);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglTerminate(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLBoolean result = eglTerminate(dpy);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglWaitClient(Buf *in, Buf *out) {
    EGLBoolean result = eglWaitClient();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglWaitGL(Buf *in, Buf *out) {
    EGLBoolean result = eglWaitGL();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglWaitNative(Buf *in, Buf *out) {
    EGLint engine = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglWaitNative(engine);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_eglWaitSync(Buf *in, Buf *out) {
    EGLDisplay dpy = (EGLDisplay)buf_get_u64(in);
    EGLSync sync = (EGLSync)buf_get_u64(in);
    EGLint flags = (EGLint)buf_get_u64(in);
    EGLBoolean result = eglWaitSync(dpy, sync, flags);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glActiveShaderProgram(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    GLuint program = (GLuint)buf_get_u64(in);
    glActiveShaderProgram(pipeline, program);
}

static void host_glActiveTexture(Buf *in, Buf *out) {
    GLenum texture = (GLenum)buf_get_u64(in);
    glActiveTexture(texture);
}

static void host_glAttachShader(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint shader = (GLuint)buf_get_u64(in);
    glAttachShader(program, shader);
}

static void host_glBeginQuery(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint id = (GLuint)buf_get_u64(in);
    glBeginQuery(target, id);
}

static void host_glBeginTransformFeedback(Buf *in, Buf *out) {
    GLenum primitiveMode = (GLenum)buf_get_u64(in);
    glBeginTransformFeedback(primitiveMode);
}

static void host_glBindAttribLocation(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    fprintf(stderr, "gl-host: bindAttribLocation program=%u index=%u name=%s\n",
        program, index, name ? name : "(null)");
    glBindAttribLocation(program, index, name);
    free((void *)name);
}

static void host_glBindBuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    glBindBuffer(target, buffer);
}

static void host_glBindBufferBase(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    glBindBufferBase(target, index, buffer);
}

static void host_glBindBufferRange(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizeiptr size = (GLsizeiptr)buf_get_u64(in);
    glBindBufferRange(target, index, buffer, offset, size);
}

static void host_glBindFramebuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint framebuffer = (GLuint)buf_get_u64(in);
    glBindFramebuffer(target, framebuffer);
    if(!logged_framebuffer){
        logged_framebuffer=1;
        fprintf(stderr, "gl-host: first bindFramebuffer target=0x%x framebuffer=%u\n", target, framebuffer);
    }
}

static void host_glBindImageTexture(Buf *in, Buf *out) {
    GLuint unit = (GLuint)buf_get_u64(in);
    GLuint texture = (GLuint)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLboolean layered = (GLboolean)buf_get_u64(in);
    GLint layer = (GLint)buf_get_u64(in);
    GLenum access = (GLenum)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    glBindImageTexture(unit, texture, level, layered, layer, access, format);
}

static void host_glBindProgramPipeline(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    glBindProgramPipeline(pipeline);
}

static void host_glBindRenderbuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint renderbuffer = (GLuint)buf_get_u64(in);
    glBindRenderbuffer(target, renderbuffer);
}

static void host_glBindSampler(Buf *in, Buf *out) {
    GLuint unit = (GLuint)buf_get_u64(in);
    GLuint sampler = (GLuint)buf_get_u64(in);
    glBindSampler(unit, sampler);
}

static void host_glBindTexture(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint texture = (GLuint)buf_get_u64(in);
    glBindTexture(target, texture);
}

static void host_glBindTransformFeedback(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint id = (GLuint)buf_get_u64(in);
    glBindTransformFeedback(target, id);
}

static void host_glBindVertexArray(Buf *in, Buf *out) {
    GLuint array = (GLuint)buf_get_u64(in);
    glBindVertexArray(array);
}

static void host_glBindVertexBuffer(Buf *in, Buf *out) {
    GLuint bindingindex = (GLuint)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizei stride = (GLsizei)buf_get_u64(in);
    glBindVertexBuffer(bindingindex, buffer, offset, stride);
}

static void host_glBlendBarrier(Buf *in, Buf *out) {
    glBlendBarrier();
}

static void host_glBlendColor(Buf *in, Buf *out) {
    GLfloat red = buf_get_f32(in);
    GLfloat green = buf_get_f32(in);
    GLfloat blue = buf_get_f32(in);
    GLfloat alpha = buf_get_f32(in);
    glBlendColor(red, green, blue, alpha);
}

static void host_glBlendEquation(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    glBlendEquation(mode);
}

static void host_glBlendEquationi(Buf *in, Buf *out) {
    GLuint buf = (GLuint)buf_get_u64(in);
    GLenum mode = (GLenum)buf_get_u64(in);
    glBlendEquationi(buf, mode);
}

static void host_glBlendEquationSeparate(Buf *in, Buf *out) {
    GLenum modeRGB = (GLenum)buf_get_u64(in);
    GLenum modeAlpha = (GLenum)buf_get_u64(in);
    glBlendEquationSeparate(modeRGB, modeAlpha);
}

static void host_glBlendEquationSeparatei(Buf *in, Buf *out) {
    GLuint buf = (GLuint)buf_get_u64(in);
    GLenum modeRGB = (GLenum)buf_get_u64(in);
    GLenum modeAlpha = (GLenum)buf_get_u64(in);
    glBlendEquationSeparatei(buf, modeRGB, modeAlpha);
}

static void host_glBlendFunc(Buf *in, Buf *out) {
    GLenum sfactor = (GLenum)buf_get_u64(in);
    GLenum dfactor = (GLenum)buf_get_u64(in);
    glBlendFunc(sfactor, dfactor);
}

static void host_glBlendFunci(Buf *in, Buf *out) {
    GLuint buf = (GLuint)buf_get_u64(in);
    GLenum src = (GLenum)buf_get_u64(in);
    GLenum dst = (GLenum)buf_get_u64(in);
    glBlendFunci(buf, src, dst);
}

static void host_glBlendFuncSeparate(Buf *in, Buf *out) {
    GLenum sfactorRGB = (GLenum)buf_get_u64(in);
    GLenum dfactorRGB = (GLenum)buf_get_u64(in);
    GLenum sfactorAlpha = (GLenum)buf_get_u64(in);
    GLenum dfactorAlpha = (GLenum)buf_get_u64(in);
    glBlendFuncSeparate(sfactorRGB, dfactorRGB, sfactorAlpha, dfactorAlpha);
}

static void host_glBlendFuncSeparatei(Buf *in, Buf *out) {
    GLuint buf = (GLuint)buf_get_u64(in);
    GLenum srcRGB = (GLenum)buf_get_u64(in);
    GLenum dstRGB = (GLenum)buf_get_u64(in);
    GLenum srcAlpha = (GLenum)buf_get_u64(in);
    GLenum dstAlpha = (GLenum)buf_get_u64(in);
    glBlendFuncSeparatei(buf, srcRGB, dstRGB, srcAlpha, dstAlpha);
}

static void host_glBlitFramebuffer(Buf *in, Buf *out) {
    GLint srcX0 = (GLint)buf_get_u64(in);
    GLint srcY0 = (GLint)buf_get_u64(in);
    GLint srcX1 = (GLint)buf_get_u64(in);
    GLint srcY1 = (GLint)buf_get_u64(in);
    GLint dstX0 = (GLint)buf_get_u64(in);
    GLint dstY0 = (GLint)buf_get_u64(in);
    GLint dstX1 = (GLint)buf_get_u64(in);
    GLint dstY1 = (GLint)buf_get_u64(in);
    GLbitfield mask = (GLbitfield)buf_get_u64(in);
    GLenum filter = (GLenum)buf_get_u64(in);
    glBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
}

static void host_glBufferData(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizeiptr size = (GLsizeiptr)buf_get_u64(in);
    uint64_t packed = peek_blob_len(in);
    const void * data = NULL;
    data = unpack_blob(in);
    GLenum usage = (GLenum)buf_get_u64(in);
    glBufferData(target, size, data, usage);
    log_buffer_upload("data", target, 0, size, packed, data);
    free((void *)data);
}

static void host_glBufferSubData(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizeiptr size = (GLsizeiptr)buf_get_u64(in);
    uint64_t packed = peek_blob_len(in);
    const void * data = NULL;
    data = unpack_blob(in);
    glBufferSubData(target, offset, size, data);
    log_buffer_upload("subdata", target, offset, size, packed, data);
    free((void *)data);
}

static void host_glCheckFramebufferStatus(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum result = glCheckFramebufferStatus(target);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glClear(Buf *in, Buf *out) {
    GLbitfield mask = (GLbitfield)buf_get_u64(in);
    glClear(mask);
    count_clear++;
    if(count_clear<=8){
        GLfloat cc[4]={0,0,0,0};
        glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
        fprintf(stderr, "gl-host: clear %lu mask=0x%x color=%g %g %g %g\n", count_clear, mask, cc[0], cc[1], cc[2], cc[3]);
    }
}

static void host_glClearBufferfi(Buf *in, Buf *out) {
    GLenum buffer = (GLenum)buf_get_u64(in);
    GLint drawbuffer = (GLint)buf_get_u64(in);
    GLfloat depth = buf_get_f32(in);
    GLint stencil = (GLint)buf_get_u64(in);
    glClearBufferfi(buffer, drawbuffer, depth, stencil);
}

static void host_glClearBufferfv(Buf *in, Buf *out) {
    GLenum buffer = (GLenum)buf_get_u64(in);
    GLint drawbuffer = (GLint)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glClearBufferfv(buffer, drawbuffer, value);
    free((void *)value);
}

static void host_glClearBufferiv(Buf *in, Buf *out) {
    GLenum buffer = (GLenum)buf_get_u64(in);
    GLint drawbuffer = (GLint)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glClearBufferiv(buffer, drawbuffer, value);
    free((void *)value);
}

static void host_glClearBufferuiv(Buf *in, Buf *out) {
    GLenum buffer = (GLenum)buf_get_u64(in);
    GLint drawbuffer = (GLint)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glClearBufferuiv(buffer, drawbuffer, value);
    free((void *)value);
}

static void host_glClearColor(Buf *in, Buf *out) {
    GLfloat red = buf_get_f32(in);
    GLfloat green = buf_get_f32(in);
    GLfloat blue = buf_get_f32(in);
    GLfloat alpha = buf_get_f32(in);
    glClearColor(red, green, blue, alpha);
    if(!logged_clear_color){
        logged_clear_color=1;
        fprintf(stderr, "gl-host: first clearColor %f %f %f %f\n", red, green, blue, alpha);
    }
}

static void host_glClearDepthf(Buf *in, Buf *out) {
    GLfloat d = buf_get_f32(in);
    glClearDepthf(d);
}

static void host_glClearStencil(Buf *in, Buf *out) {
    GLint s = (GLint)buf_get_u64(in);
    glClearStencil(s);
}

static void host_glClientWaitSync(Buf *in, Buf *out) {
    GLsync sync = (GLsync)buf_get_u64(in);
    GLbitfield flags = (GLbitfield)buf_get_u64(in);
    GLuint64 timeout = (GLuint64)buf_get_u64(in);
    GLenum result = glClientWaitSync(sync, flags, timeout);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glColorMask(Buf *in, Buf *out) {
    GLboolean red = (GLboolean)buf_get_u64(in);
    GLboolean green = (GLboolean)buf_get_u64(in);
    GLboolean blue = (GLboolean)buf_get_u64(in);
    GLboolean alpha = (GLboolean)buf_get_u64(in);
    glColorMask(red, green, blue, alpha);
}

static void host_glColorMaski(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLboolean r = (GLboolean)buf_get_u64(in);
    GLboolean g = (GLboolean)buf_get_u64(in);
    GLboolean b = (GLboolean)buf_get_u64(in);
    GLboolean a = (GLboolean)buf_get_u64(in);
    glColorMaski(index, r, g, b, a);
}

static void host_glCompileShader(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    glCompileShader(shader);
}

static void host_glCompressedTexImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLint border = (GLint)buf_get_u64(in);
    GLsizei imageSize = (GLsizei)buf_get_u64(in);
    const void * data = NULL;
    data = unpack_blob(in);
    glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, data);
    free((void *)data);
    count_tex_upload++;
}

static void host_glCompressedTexImage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    GLint border = (GLint)buf_get_u64(in);
    GLsizei imageSize = (GLsizei)buf_get_u64(in);
    const void * data = NULL;
    data = unpack_blob(in);
    glCompressedTexImage3D(target, level, internalformat, width, height, depth, border, imageSize, data);
    free((void *)data);
    count_tex_upload++;
}

static void host_glCompressedTexSubImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLsizei imageSize = (GLsizei)buf_get_u64(in);
    const void * data = NULL;
    data = unpack_blob(in);
    glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, data);
    free((void *)data);
    count_tex_upload++;
}

static void host_glCompressedTexSubImage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLint zoffset = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLsizei imageSize = (GLsizei)buf_get_u64(in);
    const void * data = NULL;
    data = unpack_blob(in);
    glCompressedTexSubImage3D(target, level, xoffset, yoffset, zoffset, width, height, depth, format, imageSize, data);
    free((void *)data);
    count_tex_upload++;
}

static void host_glCopyBufferSubData(Buf *in, Buf *out) {
    GLenum readTarget = (GLenum)buf_get_u64(in);
    GLenum writeTarget = (GLenum)buf_get_u64(in);
    GLintptr readOffset = (GLintptr)buf_get_u64(in);
    GLintptr writeOffset = (GLintptr)buf_get_u64(in);
    GLsizeiptr size = (GLsizeiptr)buf_get_u64(in);
    glCopyBufferSubData(readTarget, writeTarget, readOffset, writeOffset, size);
}

static void host_glCopyImageSubData(Buf *in, Buf *out) {
    GLuint srcName = (GLuint)buf_get_u64(in);
    GLenum srcTarget = (GLenum)buf_get_u64(in);
    GLint srcLevel = (GLint)buf_get_u64(in);
    GLint srcX = (GLint)buf_get_u64(in);
    GLint srcY = (GLint)buf_get_u64(in);
    GLint srcZ = (GLint)buf_get_u64(in);
    GLuint dstName = (GLuint)buf_get_u64(in);
    GLenum dstTarget = (GLenum)buf_get_u64(in);
    GLint dstLevel = (GLint)buf_get_u64(in);
    GLint dstX = (GLint)buf_get_u64(in);
    GLint dstY = (GLint)buf_get_u64(in);
    GLint dstZ = (GLint)buf_get_u64(in);
    GLsizei srcWidth = (GLsizei)buf_get_u64(in);
    GLsizei srcHeight = (GLsizei)buf_get_u64(in);
    GLsizei srcDepth = (GLsizei)buf_get_u64(in);
    glCopyImageSubData(srcName, srcTarget, srcLevel, srcX, srcY, srcZ, dstName, dstTarget, dstLevel, dstX, dstY, dstZ, srcWidth, srcHeight, srcDepth);
}

static void host_glCopyTexImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLint border = (GLint)buf_get_u64(in);
    glCopyTexImage2D(target, level, internalformat, x, y, width, height, border);
}

static void host_glCopyTexSubImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glCopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width, height);
}

static void host_glCopyTexSubImage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLint zoffset = (GLint)buf_get_u64(in);
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glCopyTexSubImage3D(target, level, xoffset, yoffset, zoffset, x, y, width, height);
}

static void host_glCreateProgram(Buf *in, Buf *out) {
    GLuint result = glCreateProgram();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glCreateShader(Buf *in, Buf *out) {
    GLenum type = (GLenum)buf_get_u64(in);
    GLuint result = glCreateShader(type);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glCreateShaderProgramv(Buf *in, Buf *out) {
    GLenum type = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLchar *const* strings = NULL;
    strings = (void *)unpack_strings(in);
    GLuint result = glCreateShaderProgramv(type, count, strings);
    log_shader_strings("shader-program", result, type, count, strings);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)strings);
}

static void host_glCullFace(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    glCullFace(mode);
}

static void host_glDebugMessageCallback(Buf *in, Buf *out) {
    GLDEBUGPROC callback = (GLDEBUGPROC)buf_get_u64(in);
    const void * userParam = NULL;
    userParam = guest_ptr(in);
    glDebugMessageCallback(callback, userParam);
}

static void host_glDebugMessageControl(Buf *in, Buf *out) {
    GLenum source = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLenum severity = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * ids = NULL;
    ids = unpack_blob(in);
    GLboolean enabled = (GLboolean)buf_get_u64(in);
    glDebugMessageControl(source, type, severity, count, ids, enabled);
    free((void *)ids);
}

static void host_glDebugMessageInsert(Buf *in, Buf *out) {
    GLenum source = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLuint id = (GLuint)buf_get_u64(in);
    GLenum severity = (GLenum)buf_get_u64(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    const GLchar * buf = NULL;
    buf = unpack_cstr(in);
    glDebugMessageInsert(source, type, id, severity, length, buf);
    free((void *)buf);
}

static void host_glDeleteBuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * buffers = NULL;
    buffers = unpack_blob(in);
    glDeleteBuffers(n, buffers);
    free((void *)buffers);
}

static void host_glDeleteFramebuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * framebuffers = NULL;
    framebuffers = unpack_blob(in);
    glDeleteFramebuffers(n, framebuffers);
    free((void *)framebuffers);
}

static void host_glDeleteProgram(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    glDeleteProgram(program);
}

static void host_glDeleteProgramPipelines(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * pipelines = NULL;
    pipelines = unpack_blob(in);
    glDeleteProgramPipelines(n, pipelines);
    free((void *)pipelines);
}

static void host_glDeleteQueries(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * ids = NULL;
    ids = unpack_blob(in);
    glDeleteQueries(n, ids);
    free((void *)ids);
}

static void host_glDeleteRenderbuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * renderbuffers = NULL;
    renderbuffers = unpack_blob(in);
    glDeleteRenderbuffers(n, renderbuffers);
    free((void *)renderbuffers);
}

static void host_glDeleteSamplers(Buf *in, Buf *out) {
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * samplers = NULL;
    samplers = unpack_blob(in);
    glDeleteSamplers(count, samplers);
    free((void *)samplers);
}

static void host_glDeleteShader(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    glDeleteShader(shader);
}

static void host_glDeleteSync(Buf *in, Buf *out) {
    GLsync sync = (GLsync)buf_get_u64(in);
    glDeleteSync(sync);
}

static void host_glDeleteTextures(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * textures = NULL;
    textures = unpack_blob(in);
    glDeleteTextures(n, textures);
    free((void *)textures);
}

static void host_glDeleteTransformFeedbacks(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * ids = NULL;
    ids = unpack_blob(in);
    glDeleteTransformFeedbacks(n, ids);
    free((void *)ids);
}

static void host_glDeleteVertexArrays(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLuint * arrays = NULL;
    arrays = unpack_blob(in);
    glDeleteVertexArrays(n, arrays);
    free((void *)arrays);
}

static void host_glDepthFunc(Buf *in, Buf *out) {
    GLenum func = (GLenum)buf_get_u64(in);
    glDepthFunc(func);
}

static void host_glDepthMask(Buf *in, Buf *out) {
    GLboolean flag = (GLboolean)buf_get_u64(in);
    glDepthMask(flag);
}

static void host_glDepthRangef(Buf *in, Buf *out) {
    GLfloat n = buf_get_f32(in);
    GLfloat f = buf_get_f32(in);
    glDepthRangef(n, f);
}

static void host_glDetachShader(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint shader = (GLuint)buf_get_u64(in);
    glDetachShader(program, shader);
}

static void host_glDisable(Buf *in, Buf *out) {
    GLenum cap = (GLenum)buf_get_u64(in);
    glDisable(cap);
}

static void host_glDisablei(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    glDisablei(target, index);
}

static void host_glDisableVertexAttribArray(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    glDisableVertexAttribArray(index);
}

static void host_glDispatchCompute(Buf *in, Buf *out) {
    GLuint num_groups_x = (GLuint)buf_get_u64(in);
    GLuint num_groups_y = (GLuint)buf_get_u64(in);
    GLuint num_groups_z = (GLuint)buf_get_u64(in);
    glDispatchCompute(num_groups_x, num_groups_y, num_groups_z);
}

static void host_glDispatchComputeIndirect(Buf *in, Buf *out) {
    GLintptr indirect = (GLintptr)buf_get_u64(in);
    glDispatchComputeIndirect(indirect);
}

static void host_glDrawArrays(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLint first = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    if(!logged_first_draw_state){
        logged_first_draw_state=1;
        log_first_draw_state("before");
        log_first_draw_inputs(mode, first, count);
        log_program_sources(1);
        log_program_uniforms(1);
        scan_live_shaders();
    }
    int watch_tex=0;
    unsigned char *watch_before=NULL;
    if(watched_draws<40){
        watch_before=watch_draw_before(&watch_tex);
        log_drawn_xy("arrays", first, count, 0, NULL);
    }
    glDrawArrays(mode, first, count);
    if(watched_draws<40){
        watched_draws++;
        watch_draw_after(watched_draws, watch_tex, watch_before);
        sample_background_draw(count, 0, NULL, first);
        log_compare_draw(count, 0, NULL, first);
    }
    if(logged_first_draw_state==1){
        logged_first_draw_state=2;
        fprintf(stderr, "gl-host: first-draw state after error=0x%x\n", drain_gl_error());
        log_first_draw_after();
    }
    count_draw_arrays++;
    if(!logged_draw_framebuffer){
        GLint fb=0; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
        logged_draw_framebuffer=1;
        fprintf(stderr, "gl-host: framebuffer at first draw %d\n", fb);
    }
}

static void host_glDrawArraysIndirect(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    const void * indirect = NULL;
    indirect = guest_ptr(in);
    glDrawArraysIndirect(mode, indirect);
    count_draw_other++;
}

static void host_glDrawArraysInstanced(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLint first = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLsizei instancecount = (GLsizei)buf_get_u64(in);
    glDrawArraysInstanced(mode, first, count, instancecount);
    count_draw_other++;
}

static void host_glDrawBuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    const GLenum * bufs = NULL;
    bufs = unpack_blob(in);
    glDrawBuffers(n, bufs);
    free((void *)bufs);
}

static void host_glDrawElements(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    if(!logged_first_draw_state){
        logged_first_draw_state=1;
        log_first_draw_state("before");
        log_first_draw_inputs(mode, 0, count);
        log_program_sources(1);
        log_program_uniforms(1);
        scan_live_shaders();
    }
    int watch_tex=0;
    unsigned char *watch_before=NULL;
    if(watched_draws<40){
        watch_before=watch_draw_before(&watch_tex);
        log_drawn_xy("elements", 0, count, type, indices);
    }
    glDrawElements(mode, count, type, indices);
    if(watched_draws<40){
        watched_draws++;
        watch_draw_after(watched_draws, watch_tex, watch_before);
        sample_background_draw(count, type, indices, 0);
        log_compare_draw(count, type, indices, 0);
    }
    if(logged_first_draw_state==1){
        logged_first_draw_state=2;
        fprintf(stderr, "gl-host: first-draw state after error=0x%x\n", drain_gl_error());
        log_first_draw_after();
    }
    count_draw_elements++;
}

static void host_glDrawElementsBaseVertex(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    GLint basevertex = (GLint)buf_get_u64(in);
    glDrawElementsBaseVertex(mode, count, type, indices, basevertex);
    count_draw_other++;
}

static void host_glDrawElementsIndirect(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indirect = NULL;
    indirect = guest_ptr(in);
    glDrawElementsIndirect(mode, type, indirect);
    count_draw_other++;
}

static void host_glDrawElementsInstanced(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    GLsizei instancecount = (GLsizei)buf_get_u64(in);
    glDrawElementsInstanced(mode, count, type, indices, instancecount);
    count_draw_other++;
}

static void host_glDrawElementsInstancedBaseVertex(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    GLsizei instancecount = (GLsizei)buf_get_u64(in);
    GLint basevertex = (GLint)buf_get_u64(in);
    glDrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
    count_draw_other++;
}

static void host_glDrawRangeElements(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLuint start = (GLuint)buf_get_u64(in);
    GLuint end = (GLuint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    glDrawRangeElements(mode, start, end, count, type, indices);
    count_draw_other++;
}

static void host_glDrawRangeElementsBaseVertex(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    GLuint start = (GLuint)buf_get_u64(in);
    GLuint end = (GLuint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * indices = NULL;
    indices = guest_ptr(in);
    GLint basevertex = (GLint)buf_get_u64(in);
    glDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
    count_draw_other++;
}

static void host_glEnable(Buf *in, Buf *out) {
    GLenum cap = (GLenum)buf_get_u64(in);
    glEnable(cap);
}

static void host_glEnablei(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    glEnablei(target, index);
}

static void host_glEnableVertexAttribArray(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    glEnableVertexAttribArray(index);
}

static void host_glEndQuery(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    glEndQuery(target);
}

static void host_glEndTransformFeedback(Buf *in, Buf *out) {
    glEndTransformFeedback();
}

static void host_glFenceSync(Buf *in, Buf *out) {
    GLenum condition = (GLenum)buf_get_u64(in);
    GLbitfield flags = (GLbitfield)buf_get_u64(in);
    GLsync result = glFenceSync(condition, flags);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glFinish(Buf *in, Buf *out) {
    glFinish();
}

static void host_glFlush(Buf *in, Buf *out) {
    glFlush();
}

static void host_glFlushMappedBufferRange(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizeiptr length = (GLsizeiptr)buf_get_u64(in);
    glFlushMappedBufferRange(target, offset, length);
}

static void host_glFramebufferParameteri(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint param = (GLint)buf_get_u64(in);
    glFramebufferParameteri(target, pname, param);
}

static void host_glFramebufferRenderbuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum attachment = (GLenum)buf_get_u64(in);
    GLenum renderbuffertarget = (GLenum)buf_get_u64(in);
    GLuint renderbuffer = (GLuint)buf_get_u64(in);
    glFramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer);
}

static void host_glFramebufferTexture(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum attachment = (GLenum)buf_get_u64(in);
    GLuint texture = (GLuint)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    glFramebufferTexture(target, attachment, texture, level);
}

static void host_glFramebufferTexture2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum attachment = (GLenum)buf_get_u64(in);
    GLenum textarget = (GLenum)buf_get_u64(in);
    GLuint texture = (GLuint)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    glFramebufferTexture2D(target, attachment, textarget, texture, level);
}

static void host_glFramebufferTextureLayer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum attachment = (GLenum)buf_get_u64(in);
    GLuint texture = (GLuint)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint layer = (GLint)buf_get_u64(in);
    glFramebufferTextureLayer(target, attachment, texture, level, layer);
}

static void host_glFrontFace(Buf *in, Buf *out) {
    GLenum mode = (GLenum)buf_get_u64(in);
    glFrontFace(mode);
}

static void host_glGenBuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * buffers = NULL;
    int buffers_present = buf_get_u64(in) != 0;
    if (buffers_present) buffers = calloc(1, 65536);
    glGenBuffers(n, buffers);
    pack_bytes(out, buffers, buffers ? (size_t)n * 4 : 0);
    free(buffers);
}

static void host_glGenerateMipmap(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    glGenerateMipmap(target);
}

static void host_glGenFramebuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * framebuffers = NULL;
    int framebuffers_present = buf_get_u64(in) != 0;
    if (framebuffers_present) framebuffers = calloc(1, 65536);
    glGenFramebuffers(n, framebuffers);
    pack_bytes(out, framebuffers, framebuffers ? (size_t)n * 4 : 0);
    free(framebuffers);
}

static void host_glGenProgramPipelines(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * pipelines = NULL;
    int pipelines_present = buf_get_u64(in) != 0;
    if (pipelines_present) pipelines = calloc(1, 65536);
    glGenProgramPipelines(n, pipelines);
    pack_bytes(out, pipelines, pipelines ? (size_t)n * 4 : 0);
    free(pipelines);
}

static void host_glGenQueries(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * ids = NULL;
    int ids_present = buf_get_u64(in) != 0;
    if (ids_present) ids = calloc(1, 65536);
    glGenQueries(n, ids);
    pack_bytes(out, ids, ids ? (size_t)n * 4 : 0);
    free(ids);
}

static void host_glGenRenderbuffers(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * renderbuffers = NULL;
    int renderbuffers_present = buf_get_u64(in) != 0;
    if (renderbuffers_present) renderbuffers = calloc(1, 65536);
    glGenRenderbuffers(n, renderbuffers);
    pack_bytes(out, renderbuffers, renderbuffers ? (size_t)n * 4 : 0);
    free(renderbuffers);
}

static void host_glGenSamplers(Buf *in, Buf *out) {
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLuint * samplers = NULL;
    int samplers_present = buf_get_u64(in) != 0;
    if (samplers_present) samplers = calloc(1, 65536);
    glGenSamplers(count, samplers);
    pack_bytes(out, samplers, samplers ? (size_t)count * 4 : 0);
    free(samplers);
}

static void host_glGenTextures(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * textures = NULL;
    int textures_present = buf_get_u64(in) != 0;
    if (textures_present) textures = calloc(1, 65536);
    glGenTextures(n, textures);
    pack_bytes(out, textures, textures ? (size_t)n * 4 : 0);
    free(textures);
}

static void host_glGenTransformFeedbacks(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * ids = NULL;
    int ids_present = buf_get_u64(in) != 0;
    if (ids_present) ids = calloc(1, 65536);
    glGenTransformFeedbacks(n, ids);
    pack_bytes(out, ids, ids ? (size_t)n * 4 : 0);
    free(ids);
}

static void host_glGenVertexArrays(Buf *in, Buf *out) {
    GLsizei n = (GLsizei)buf_get_u64(in);
    GLuint * arrays = NULL;
    int arrays_present = buf_get_u64(in) != 0;
    if (arrays_present) arrays = calloc(1, 65536);
    glGenVertexArrays(n, arrays);
    pack_bytes(out, arrays, arrays ? (size_t)n * 4 : 0);
    free(arrays);
}

static void host_glGetActiveAttrib(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLint * size = NULL;
    int size_present = buf_get_u64(in) != 0;
    GLenum * type = NULL;
    int type_present = buf_get_u64(in) != 0;
    GLchar * name = NULL;
    int name_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (size_present) size = calloc(1, 65536);
    if (type_present) type = calloc(1, 65536);
    if (name_present) name = calloc(1, 65536);
    glGetActiveAttrib(program, index, bufSize, length, size, type, name);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, size, size ? sizeof(*size) : 0);
    free(size);
    pack_bytes(out, type, type ? sizeof(*type) : 0);
    free(type);
    pack_bytes(out, name, name ? bufSize : 0);
    free(name);
}

static void host_glGetActiveUniform(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLint * size = NULL;
    int size_present = buf_get_u64(in) != 0;
    GLenum * type = NULL;
    int type_present = buf_get_u64(in) != 0;
    GLchar * name = NULL;
    int name_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (size_present) size = calloc(1, 65536);
    if (type_present) type = calloc(1, 65536);
    if (name_present) name = calloc(1, 65536);
    glGetActiveUniform(program, index, bufSize, length, size, type, name);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, size, size ? sizeof(*size) : 0);
    free(size);
    pack_bytes(out, type, type ? sizeof(*type) : 0);
    free(type);
    pack_bytes(out, name, name ? bufSize : 0);
    free(name);
}

static void host_glGetActiveUniformBlockiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint uniformBlockIndex = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetActiveUniformBlockiv(program, uniformBlockIndex, pname, params);
    pack_bytes(out, params, params ? host_uniform_block_bytes(program, uniformBlockIndex, pname) : 0);
    free(params);
}

static void host_glGetActiveUniformBlockName(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint uniformBlockIndex = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * uniformBlockName = NULL;
    int uniformBlockName_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (uniformBlockName_present) uniformBlockName = calloc(1, 65536);
    glGetActiveUniformBlockName(program, uniformBlockIndex, bufSize, length, uniformBlockName);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, uniformBlockName, uniformBlockName ? bufSize : 0);
    free(uniformBlockName);
}

static void host_glGetActiveUniformsiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei uniformCount = (GLsizei)buf_get_u64(in);
    const GLuint * uniformIndices = NULL;
    uniformIndices = unpack_blob(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetActiveUniformsiv(program, uniformCount, uniformIndices, pname, params);
    free((void *)uniformIndices);
    pack_bytes(out, params, params && uniformCount > 0 ? (size_t)uniformCount * 4 : 0);
    free(params);
}

static void host_glGetAttachedShaders(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei maxCount = (GLsizei)buf_get_u64(in);
    GLsizei * count = NULL;
    int count_present = buf_get_u64(in) != 0;
    GLuint * shaders = NULL;
    int shaders_present = buf_get_u64(in) != 0;
    if (count_present) count = calloc(1, 65536);
    if (shaders_present) shaders = calloc(1, 65536);
    glGetAttachedShaders(program, maxCount, count, shaders);
    pack_bytes(out, count, count ? sizeof(*count) : 0);
    free(count);
    pack_bytes(out, shaders, shaders && maxCount > 0 ? (size_t)maxCount * 4 : 0);
    free(shaders);
}

static void host_glGetAttribLocation(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    GLint result = glGetAttribLocation(program, name);
    fprintf(stderr, "gl-host: getAttribLocation program=%u name=%s location=%d\n",
        program, name ? name : "(null)", result);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)name);
}

static void host_glGetBooleani_v(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLboolean * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetBooleani_v(target, index, data);
    pack_bytes(out, data, data ? 1 : 0);
    free(data);
}

static void host_glGetBooleanv(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLboolean * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetBooleanv(pname, data);
    pack_bytes(out, data, data ? host_state_bytes(pname, 1) : 0);
    free(data);
}

static void host_glGetBufferParameteri64v(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint64 * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetBufferParameteri64v(target, pname, params);
    pack_bytes(out, params, params ? 8 : 0);
    free(params);
}

static void host_glGetBufferParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetBufferParameteriv(target, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetBufferPointerv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    void ** params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetBufferPointerv(target, pname, params);
    pack_bytes(out, params, params ? sizeof(void *) : 0);
    free(params);
}

static void host_glGetDebugMessageLog(Buf *in, Buf *out) {
    GLuint count = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLenum * sources = NULL;
    int sources_present = buf_get_u64(in) != 0;
    GLenum * types = NULL;
    int types_present = buf_get_u64(in) != 0;
    GLuint * ids = NULL;
    int ids_present = buf_get_u64(in) != 0;
    GLenum * severities = NULL;
    int severities_present = buf_get_u64(in) != 0;
    GLsizei * lengths = NULL;
    int lengths_present = buf_get_u64(in) != 0;
    GLchar * messageLog = NULL;
    int messageLog_present = buf_get_u64(in) != 0;
    if (sources_present) sources = calloc(1, 65536);
    if (types_present) types = calloc(1, 65536);
    if (ids_present) ids = calloc(1, 65536);
    if (severities_present) severities = calloc(1, 65536);
    if (lengths_present) lengths = calloc(1, 65536);
    if (messageLog_present) messageLog = calloc(1, 65536);
    GLuint result = glGetDebugMessageLog(count, bufSize, sources, types, ids, severities, lengths, messageLog);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    pack_bytes(out, sources, sources && count > 0 ? (size_t)count * 4 : 0);
    free(sources);
    pack_bytes(out, types, types && count > 0 ? (size_t)count * 4 : 0);
    free(types);
    pack_bytes(out, ids, ids && count > 0 ? (size_t)count * 4 : 0);
    free(ids);
    pack_bytes(out, severities, severities && count > 0 ? (size_t)count * 4 : 0);
    free(severities);
    pack_bytes(out, lengths, lengths && count > 0 ? (size_t)count * 4 : 0);
    free(lengths);
    pack_bytes(out, messageLog, messageLog ? bufSize : 0);
    free(messageLog);
}

static void host_glGetError(Buf *in, Buf *out) {
    GLenum result = glGetError();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glGetFloatv(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetFloatv(pname, data);
    pack_bytes(out, data, data ? host_state_bytes(pname, sizeof(GLfloat)) : 0);
    free(data);
}

static void host_glGetFragDataLocation(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    GLint result = glGetFragDataLocation(program, name);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)name);
}

static void host_glGetFramebufferAttachmentParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum attachment = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetFramebufferAttachmentParameteriv(target, attachment, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetFramebufferParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetFramebufferParameteriv(target, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetGraphicsResetStatus(Buf *in, Buf *out) {
    GLenum result = glGetGraphicsResetStatus();
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glGetInteger64i_v(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLint64 * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetInteger64i_v(target, index, data);
    pack_bytes(out, data, data ? 8 : 0);
    free(data);
}

static void host_glGetInteger64v(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint64 * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetInteger64v(pname, data);
    pack_bytes(out, data, data ? host_state_bytes(pname, sizeof(GLint64)) : 0);
    free(data);
}

static void host_glGetIntegeri_v(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLint * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetIntegeri_v(target, index, data);
    pack_bytes(out, data, data ? 4 : 0);
    free(data);
}

static void host_glGetIntegerv(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glGetIntegerv(pname, data);
    pack_bytes(out, data, data ? host_state_bytes(pname, sizeof(GLint)) : 0);
    free(data);
}

static void host_glGetInternalformativ(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetInternalformativ(target, internalformat, pname, count, params);
    pack_bytes(out, params, params && count > 0 ? (size_t)count * 4 : 0);
    free(params);
}

static void host_glGetMultisamplefv(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLfloat * val = NULL;
    int val_present = buf_get_u64(in) != 0;
    if (val_present) val = calloc(1, 65536);
    glGetMultisamplefv(pname, index, val);
    pack_bytes(out, val, val ? host_multisample_bytes(pname) : 0);
    free(val);
}

static void host_glGetnUniformfv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetnUniformfv(program, location, bufSize, params);
    pack_bytes(out, params, params && bufSize > 0 ? (size_t)bufSize : 0);
    free(params);
}

static void host_glGetnUniformiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetnUniformiv(program, location, bufSize, params);
    pack_bytes(out, params, params && bufSize > 0 ? (size_t)bufSize : 0);
    free(params);
}

static void host_glGetnUniformuiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetnUniformuiv(program, location, bufSize, params);
    pack_bytes(out, params, params && bufSize > 0 ? (size_t)bufSize : 0);
    free(params);
}

static void host_glGetObjectLabel(Buf *in, Buf *out) {
    GLenum identifier = (GLenum)buf_get_u64(in);
    GLuint name = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * label = NULL;
    int label_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (label_present) label = calloc(1, 65536);
    glGetObjectLabel(identifier, name, bufSize, length, label);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, label, label ? bufSize : 0);
    free(label);
}

static void host_glGetObjectPtrLabel(Buf *in, Buf *out) {
    const void * ptr = NULL;
    ptr = guest_ptr(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * label = NULL;
    int label_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (label_present) label = calloc(1, 65536);
    glGetObjectPtrLabel(ptr, bufSize, length, label);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, label, label ? bufSize : 0);
    free(label);
}

static void host_glGetPointerv(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    void ** params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetPointerv(pname, params);
    pack_bytes(out, params, params ? sizeof(void *) : 0);
    free(params);
}

static void host_glGetProgramBinary(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLenum * binaryFormat = NULL;
    int binaryFormat_present = buf_get_u64(in) != 0;
    void * binary = NULL;
    int binary_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (binaryFormat_present) binaryFormat = calloc(1, 65536);
    if (binary_present) binary = calloc(1, 65536);
    glGetProgramBinary(program, bufSize, length, binaryFormat, binary);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, binaryFormat, binaryFormat ? sizeof(GLenum) : 0);
    free(binaryFormat);
    pack_bytes(out, binary, binary ? bufSize : 0);
    free(binary);
}

static void host_glGetProgramInfoLog(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * infoLog = NULL;
    int infoLog_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (infoLog_present) infoLog = calloc(1, 65536);
    glGetProgramInfoLog(program, bufSize, length, infoLog);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, infoLog, infoLog ? bufSize : 0);
    free(infoLog);
}

static void host_glGetProgramInterfaceiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum programInterface = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetProgramInterfaceiv(program, programInterface, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetProgramiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetProgramiv(program, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetProgramPipelineInfoLog(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * infoLog = NULL;
    int infoLog_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (infoLog_present) infoLog = calloc(1, 65536);
    glGetProgramPipelineInfoLog(pipeline, bufSize, length, infoLog);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, infoLog, infoLog ? bufSize : 0);
    free(infoLog);
}

static void host_glGetProgramPipelineiv(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetProgramPipelineiv(pipeline, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetProgramResourceIndex(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum programInterface = (GLenum)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    GLuint result = glGetProgramResourceIndex(program, programInterface, name);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)name);
}

static void host_glGetProgramResourceiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum programInterface = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLsizei propCount = (GLsizei)buf_get_u64(in);
    const GLenum * props = NULL;
    props = unpack_blob(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (params_present) params = calloc(1, 65536);
    glGetProgramResourceiv(program, programInterface, index, propCount, props, bufSize, length, params);
    free((void *)props);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, params, params && bufSize > 0 ? (size_t)bufSize * 4 : 0);
    free(params);
}

static void host_glGetProgramResourceLocation(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum programInterface = (GLenum)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    GLint result = glGetProgramResourceLocation(program, programInterface, name);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)name);
}

static void host_glGetProgramResourceName(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum programInterface = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * name = NULL;
    int name_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (name_present) name = calloc(1, 65536);
    glGetProgramResourceName(program, programInterface, index, bufSize, length, name);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, name, name ? bufSize : 0);
    free(name);
}

static void host_glGetQueryiv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetQueryiv(target, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetQueryObjectuiv(Buf *in, Buf *out) {
    GLuint id = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetQueryObjectuiv(id, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetRenderbufferParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetRenderbufferParameteriv(target, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetSamplerParameterfv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetSamplerParameterfv(sampler, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLfloat)) : 0);
    free(params);
}

static void host_glGetSamplerParameterIiv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetSamplerParameterIiv(sampler, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glGetSamplerParameterIuiv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetSamplerParameterIuiv(sampler, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLuint)) : 0);
    free(params);
}

static void host_glGetSamplerParameteriv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetSamplerParameteriv(sampler, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glGetShaderInfoLog(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * infoLog = NULL;
    int infoLog_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (infoLog_present) infoLog = calloc(1, 65536);
    glGetShaderInfoLog(shader, bufSize, length, infoLog);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, infoLog, infoLog ? bufSize : 0);
    free(infoLog);
}

static void host_glGetShaderiv(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetShaderiv(shader, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetShaderPrecisionFormat(Buf *in, Buf *out) {
    GLenum shadertype = (GLenum)buf_get_u64(in);
    GLenum precisiontype = (GLenum)buf_get_u64(in);
    GLint * range = NULL;
    int range_present = buf_get_u64(in) != 0;
    GLint * precision = NULL;
    int precision_present = buf_get_u64(in) != 0;
    if (range_present) range = calloc(1, 65536);
    if (precision_present) precision = calloc(1, 65536);
    glGetShaderPrecisionFormat(shadertype, precisiontype, range, precision);
    pack_bytes(out, range, range ? 8 : 0);
    free(range);
    pack_bytes(out, precision, precision ? 4 : 0);
    free(precision);
}

static void host_glGetShaderSource(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLchar * source = NULL;
    int source_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (source_present) source = calloc(1, 65536);
    glGetShaderSource(shader, bufSize, length, source);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, source, source ? bufSize : 0);
    free(source);
}

static void host_glGetString(Buf *in, Buf *out) {
    GLenum name = (GLenum)buf_get_u64(in);
    const char *result = (const char *)glGetString(name);
    pack_cstr(out, result);
}

static void host_glGetStringi(Buf *in, Buf *out) {
    GLenum name = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    const char *result = (const char *)glGetStringi(name, index);
    pack_cstr(out, result);
}

static void host_glGetSynciv(Buf *in, Buf *out) {
    GLsync sync = (GLsync)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLint * values = NULL;
    int values_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (values_present) values = calloc(1, 65536);
    glGetSynciv(sync, pname, count, length, values);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, values, values && count > 0 ? (size_t)count * 4 : 0);
    free(values);
}

static void host_glGetTexLevelParameterfv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexLevelParameterfv(target, level, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetTexLevelParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexLevelParameteriv(target, level, pname, params);
    pack_bytes(out, params, params ? 4 : 0);
    free(params);
}

static void host_glGetTexParameterfv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexParameterfv(target, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLfloat)) : 0);
    free(params);
}

static void host_glGetTexParameterIiv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexParameterIiv(target, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glGetTexParameterIuiv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexParameterIuiv(target, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLuint)) : 0);
    free(params);
}

static void host_glGetTexParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetTexParameteriv(target, pname, params);
    pack_bytes(out, params, params ? host_tex_param_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glGetTransformFeedbackVarying(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    GLsizei * length = NULL;
    int length_present = buf_get_u64(in) != 0;
    GLsizei * size = NULL;
    int size_present = buf_get_u64(in) != 0;
    GLenum * type = NULL;
    int type_present = buf_get_u64(in) != 0;
    GLchar * name = NULL;
    int name_present = buf_get_u64(in) != 0;
    if (length_present) length = calloc(1, 65536);
    if (size_present) size = calloc(1, 65536);
    if (type_present) type = calloc(1, 65536);
    if (name_present) name = calloc(1, 65536);
    glGetTransformFeedbackVarying(program, index, bufSize, length, size, type, name);
    pack_bytes(out, length, length ? sizeof(*length) : 0);
    free(length);
    pack_bytes(out, size, size ? sizeof(*size) : 0);
    free(size);
    pack_bytes(out, type, type ? sizeof(*type) : 0);
    free(type);
    pack_bytes(out, name, name ? bufSize : 0);
    free(name);
}

static void host_glGetUniformBlockIndex(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    const GLchar * uniformBlockName = NULL;
    uniformBlockName = unpack_cstr(in);
    GLuint result = glGetUniformBlockIndex(program, uniformBlockName);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)uniformBlockName);
}

static void host_glGetUniformfv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetUniformfv(program, location, params);
    pack_bytes(out, params, params ? host_uniform_bytes(program, location) : 0);
    free(params);
}

static void host_glGetUniformIndices(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei uniformCount = (GLsizei)buf_get_u64(in);
    const GLchar *const* uniformNames = NULL;
    uniformNames = (void *)unpack_strings(in);
    GLuint * uniformIndices = NULL;
    int uniformIndices_present = buf_get_u64(in) != 0;
    if (uniformIndices_present) uniformIndices = calloc(1, 65536);
    glGetUniformIndices(program, uniformCount, uniformNames, uniformIndices);
    free((void *)uniformNames);
    pack_bytes(out, uniformIndices, uniformIndices && uniformCount > 0 ? (size_t)uniformCount * 4 : 0);
    free(uniformIndices);
}

static void host_glGetUniformiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetUniformiv(program, location, params);
    pack_bytes(out, params, params ? host_uniform_bytes(program, location) : 0);
    free(params);
}

static void host_glGetUniformLocation(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    const GLchar * name = NULL;
    name = unpack_cstr(in);
    GLint result = glGetUniformLocation(program, name);
    buf_u64(out, (uint64_t)(uintptr_t)result);
    free((void *)name);
}

static void host_glGetUniformuiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetUniformuiv(program, location, params);
    pack_bytes(out, params, params ? host_uniform_bytes(program, location) : 0);
    free(params);
}

static void host_glGetVertexAttribfv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetVertexAttribfv(index, pname, params);
    pack_bytes(out, params, params ? host_vertex_attrib_bytes(pname, sizeof(GLfloat)) : 0);
    free(params);
}

static void host_glGetVertexAttribIiv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetVertexAttribIiv(index, pname, params);
    pack_bytes(out, params, params ? host_vertex_attrib_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glGetVertexAttribIuiv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLuint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetVertexAttribIuiv(index, pname, params);
    pack_bytes(out, params, params ? host_vertex_attrib_bytes(pname, sizeof(GLuint)) : 0);
    free(params);
}

static void host_glGetVertexAttribiv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint * params = NULL;
    int params_present = buf_get_u64(in) != 0;
    if (params_present) params = calloc(1, 65536);
    glGetVertexAttribiv(index, pname, params);
    pack_bytes(out, params, params ? host_vertex_attrib_bytes(pname, sizeof(GLint)) : 0);
    free(params);
}

static void host_glHint(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum mode = (GLenum)buf_get_u64(in);
    glHint(target, mode);
}

static void host_glInvalidateFramebuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei numAttachments = (GLsizei)buf_get_u64(in);
    const GLenum * attachments = NULL;
    attachments = unpack_blob(in);
    glInvalidateFramebuffer(target, numAttachments, attachments);
    free((void *)attachments);
}

static void host_glInvalidateSubFramebuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei numAttachments = (GLsizei)buf_get_u64(in);
    const GLenum * attachments = NULL;
    attachments = unpack_blob(in);
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glInvalidateSubFramebuffer(target, numAttachments, attachments, x, y, width, height);
    free((void *)attachments);
}

static void host_glIsBuffer(Buf *in, Buf *out) {
    GLuint buffer = (GLuint)buf_get_u64(in);
    GLboolean result = glIsBuffer(buffer);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsEnabled(Buf *in, Buf *out) {
    GLenum cap = (GLenum)buf_get_u64(in);
    GLboolean result = glIsEnabled(cap);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsEnabledi(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLuint index = (GLuint)buf_get_u64(in);
    GLboolean result = glIsEnabledi(target, index);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsFramebuffer(Buf *in, Buf *out) {
    GLuint framebuffer = (GLuint)buf_get_u64(in);
    GLboolean result = glIsFramebuffer(framebuffer);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsProgram(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLboolean result = glIsProgram(program);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsProgramPipeline(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    GLboolean result = glIsProgramPipeline(pipeline);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsQuery(Buf *in, Buf *out) {
    GLuint id = (GLuint)buf_get_u64(in);
    GLboolean result = glIsQuery(id);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsRenderbuffer(Buf *in, Buf *out) {
    GLuint renderbuffer = (GLuint)buf_get_u64(in);
    GLboolean result = glIsRenderbuffer(renderbuffer);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsSampler(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLboolean result = glIsSampler(sampler);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsShader(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    GLboolean result = glIsShader(shader);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsSync(Buf *in, Buf *out) {
    GLsync sync = (GLsync)buf_get_u64(in);
    GLboolean result = glIsSync(sync);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsTexture(Buf *in, Buf *out) {
    GLuint texture = (GLuint)buf_get_u64(in);
    GLboolean result = glIsTexture(texture);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsTransformFeedback(Buf *in, Buf *out) {
    GLuint id = (GLuint)buf_get_u64(in);
    GLboolean result = glIsTransformFeedback(id);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glIsVertexArray(Buf *in, Buf *out) {
    GLuint array = (GLuint)buf_get_u64(in);
    GLboolean result = glIsVertexArray(array);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glLineWidth(Buf *in, Buf *out) {
    GLfloat width = buf_get_f32(in);
    glLineWidth(width);
}

static void host_glLinkProgram(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    glLinkProgram(program);
    GLint linked=0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    fprintf(stderr, "gl-host: link program %u linked=%d\n", program, linked);
    if(program==1) log_program_sources(program);
}

static void host_glMapBufferRange(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizeiptr length = (GLsizeiptr)buf_get_u64(in);
    GLbitfield access = (GLbitfield)buf_get_u64(in);
    void *mapped = glMapBufferRange(target, offset, length, access);
    pack_bytes(out, mapped, mapped ? (size_t)length : 0);
}

static void host_glMemoryBarrier(Buf *in, Buf *out) {
    GLbitfield barriers = (GLbitfield)buf_get_u64(in);
    glMemoryBarrier(barriers);
}

static void host_glMemoryBarrierByRegion(Buf *in, Buf *out) {
    GLbitfield barriers = (GLbitfield)buf_get_u64(in);
    glMemoryBarrierByRegion(barriers);
}

static void host_glMinSampleShading(Buf *in, Buf *out) {
    GLfloat value = buf_get_f32(in);
    glMinSampleShading(value);
}

static void host_glObjectLabel(Buf *in, Buf *out) {
    GLenum identifier = (GLenum)buf_get_u64(in);
    GLuint name = (GLuint)buf_get_u64(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    const GLchar * label = NULL;
    label = unpack_cstr(in);
    glObjectLabel(identifier, name, length, label);
    free((void *)label);
}

static void host_glObjectPtrLabel(Buf *in, Buf *out) {
    const void * ptr = NULL;
    ptr = guest_ptr(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    const GLchar * label = NULL;
    label = unpack_cstr(in);
    glObjectPtrLabel(ptr, length, label);
    free((void *)label);
}

static void host_glPatchParameteri(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint value = (GLint)buf_get_u64(in);
    glPatchParameteri(pname, value);
}

static void host_glPauseTransformFeedback(Buf *in, Buf *out) {
    glPauseTransformFeedback();
}

static void host_glPixelStorei(Buf *in, Buf *out) {
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint param = (GLint)buf_get_u64(in);
    glPixelStorei(pname, param);
}

static void host_glPolygonOffset(Buf *in, Buf *out) {
    GLfloat factor = buf_get_f32(in);
    GLfloat units = buf_get_f32(in);
    glPolygonOffset(factor, units);
}

static void host_glPopDebugGroup(Buf *in, Buf *out) {
    glPopDebugGroup();
}

static void host_glPrimitiveBoundingBox(Buf *in, Buf *out) {
    GLfloat minX = buf_get_f32(in);
    GLfloat minY = buf_get_f32(in);
    GLfloat minZ = buf_get_f32(in);
    GLfloat minW = buf_get_f32(in);
    GLfloat maxX = buf_get_f32(in);
    GLfloat maxY = buf_get_f32(in);
    GLfloat maxZ = buf_get_f32(in);
    GLfloat maxW = buf_get_f32(in);
    glPrimitiveBoundingBox(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}

static void host_glProgramBinary(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum binaryFormat = (GLenum)buf_get_u64(in);
    const void * binary = NULL;
    binary = unpack_blob(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    glProgramBinary(program, binaryFormat, binary, length);
    {
        GLint linked=0, uniforms=0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
        fprintf(stderr, "gl-host: program binary program=%u format=0x%x length=%d linked=%d uniforms=%d\n",
            program, binaryFormat, length, linked, uniforms);
        if(binary && length>0){
            const unsigned char *p=binary;
            int i=0;
            while(i<length){
                if(p[i]>=32 && p[i]<127){
                    int j=i;
                    while(j<length && p[j]>=32 && p[j]<127) j++;
                    if(j-i>=12){
                        fprintf(stderr, "gl-host: program binary %u text ", program);
                        fwrite(p+i, 1, (size_t)(j-i), stderr);
                        fputc('\n', stderr);
                    }
                    i=j;
                } else i++;
            }
        }
        log_program_uniforms(program);
    }
    free((void *)binary);
}

static void host_glProgramParameteri(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint value = (GLint)buf_get_u64(in);
    glProgramParameteri(program, pname, value);
}

static void host_glProgramUniform1f(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    glProgramUniform1f(program, location, v0);
}

static void host_glProgramUniform1fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniform1fv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform1i(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    glProgramUniform1i(program, location, v0);
}

static void host_glProgramUniform1iv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform1iv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform1ui(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    glProgramUniform1ui(program, location, v0);
}

static void host_glProgramUniform1uiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform1uiv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform2f(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    glProgramUniform2f(program, location, v0, v1);
}

static void host_glProgramUniform2fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniform2fv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform2i(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    glProgramUniform2i(program, location, v0, v1);
}

static void host_glProgramUniform2iv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform2iv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform2ui(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    glProgramUniform2ui(program, location, v0, v1);
}

static void host_glProgramUniform2uiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform2uiv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform3f(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    GLfloat v2 = buf_get_f32(in);
    glProgramUniform3f(program, location, v0, v1, v2);
}

static void host_glProgramUniform3fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniform3fv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform3i(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    GLint v2 = (GLint)buf_get_u64(in);
    glProgramUniform3i(program, location, v0, v1, v2);
}

static void host_glProgramUniform3iv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform3iv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform3ui(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    GLuint v2 = (GLuint)buf_get_u64(in);
    glProgramUniform3ui(program, location, v0, v1, v2);
}

static void host_glProgramUniform3uiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform3uiv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform4f(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    GLfloat v2 = buf_get_f32(in);
    GLfloat v3 = buf_get_f32(in);
    glProgramUniform4f(program, location, v0, v1, v2, v3);
}

static void host_glProgramUniform4fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniform4fv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform4i(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    GLint v2 = (GLint)buf_get_u64(in);
    GLint v3 = (GLint)buf_get_u64(in);
    glProgramUniform4i(program, location, v0, v1, v2, v3);
}

static void host_glProgramUniform4iv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform4iv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniform4ui(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    GLuint v2 = (GLuint)buf_get_u64(in);
    GLuint v3 = (GLuint)buf_get_u64(in);
    glProgramUniform4ui(program, location, v0, v1, v2, v3);
}

static void host_glProgramUniform4uiv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glProgramUniform4uiv(program, location, count, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix2fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix2fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix2x3fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix2x3fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix2x4fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix2x4fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix3fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix3fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix3x2fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix3x2fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix3x4fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix3x4fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix4fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix4fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix4x2fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix4x2fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glProgramUniformMatrix4x3fv(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glProgramUniformMatrix4x3fv(program, location, count, transpose, value);
    free((void *)value);
}

static void host_glPushDebugGroup(Buf *in, Buf *out) {
    GLenum source = (GLenum)buf_get_u64(in);
    GLuint id = (GLuint)buf_get_u64(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    const GLchar * message = NULL;
    message = unpack_cstr(in);
    glPushDebugGroup(source, id, length, message);
    free((void *)message);
}

static void host_glReadBuffer(Buf *in, Buf *out) {
    GLenum src = (GLenum)buf_get_u64(in);
    glReadBuffer(src);
}

static void host_glReadnPixels(Buf *in, Buf *out) {
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLsizei bufSize = (GLsizei)buf_get_u64(in);
    void * data = NULL;
    int data_present = buf_get_u64(in) != 0;
    if (data_present) data = calloc(1, 65536);
    glReadnPixels(x, y, width, height, format, type, bufSize, data);
    pack_bytes(out, data, data ? 65536 : 0);
    free(data);
}

static void host_glReadPixels(Buf *in, Buf *out) {
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    void * pixels = NULL;
    int pixels_present = buf_get_u64(in) != 0;
    if (pixels_present) pixels = calloc(1, 65536);
    glReadPixels(x, y, width, height, format, type, pixels);
    pack_bytes(out, pixels, pixels ? 65536 : 0);
    free(pixels);
}

static void host_glReleaseShaderCompiler(Buf *in, Buf *out) {
    glReleaseShaderCompiler();
}

static void host_glRenderbufferStorage(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glRenderbufferStorage(target, internalformat, width, height);
}

static void host_glRenderbufferStorageMultisample(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei samples = (GLsizei)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glRenderbufferStorageMultisample(target, samples, internalformat, width, height);
}

static void host_glResumeTransformFeedback(Buf *in, Buf *out) {
    glResumeTransformFeedback();
}

static void host_glSampleCoverage(Buf *in, Buf *out) {
    GLfloat value = buf_get_f32(in);
    GLboolean invert = (GLboolean)buf_get_u64(in);
    glSampleCoverage(value, invert);
}

static void host_glSampleMaski(Buf *in, Buf *out) {
    GLuint maskNumber = (GLuint)buf_get_u64(in);
    GLbitfield mask = (GLbitfield)buf_get_u64(in);
    glSampleMaski(maskNumber, mask);
}

static void host_glSamplerParameterf(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat param = buf_get_f32(in);
    glSamplerParameterf(sampler, pname, param);
}

static void host_glSamplerParameterfv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLfloat * param = NULL;
    param = unpack_blob(in);
    glSamplerParameterfv(sampler, pname, param);
    free((void *)param);
}

static void host_glSamplerParameteri(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint param = (GLint)buf_get_u64(in);
    glSamplerParameteri(sampler, pname, param);
}

static void host_glSamplerParameterIiv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLint * param = NULL;
    param = unpack_blob(in);
    glSamplerParameterIiv(sampler, pname, param);
    free((void *)param);
}

static void host_glSamplerParameterIuiv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLuint * param = NULL;
    param = unpack_blob(in);
    glSamplerParameterIuiv(sampler, pname, param);
    free((void *)param);
}

static void host_glSamplerParameteriv(Buf *in, Buf *out) {
    GLuint sampler = (GLuint)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLint * param = NULL;
    param = unpack_blob(in);
    glSamplerParameteriv(sampler, pname, param);
    free((void *)param);
}

static void host_glScissor(Buf *in, Buf *out) {
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glScissor(x, y, width, height);
}

static void host_glShaderBinary(Buf *in, Buf *out) {
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * shaders = NULL;
    shaders = unpack_blob(in);
    GLenum binaryFormat = (GLenum)buf_get_u64(in);
    const void * binary = NULL;
    binary = unpack_blob(in);
    GLsizei length = (GLsizei)buf_get_u64(in);
    glShaderBinary(count, shaders, binaryFormat, binary, length);
    free((void *)shaders);
    free((void *)binary);
}

static void host_glShaderSource(Buf *in, Buf *out) {
    GLuint shader = (GLuint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLchar *const* string = NULL;
    string = (void *)unpack_strings(in);
    const GLint * length = NULL;
    length = unpack_i32s(in);
    fprintf(stderr, "gl-host: shader-source call shader=%u count=%d\n", shader, count);
    glShaderSource(shader, count, string, length);
    GLint type=0;
    glGetShaderiv(shader, GL_SHADER_TYPE, &type);
    log_shader_strings("shader-source", shader, (GLenum)type, count, string);
    free((void *)string);
    free((void *)length);
}

static void host_glStencilFunc(Buf *in, Buf *out) {
    GLenum func = (GLenum)buf_get_u64(in);
    GLint ref = (GLint)buf_get_u64(in);
    GLuint mask = (GLuint)buf_get_u64(in);
    glStencilFunc(func, ref, mask);
}

static void host_glStencilFuncSeparate(Buf *in, Buf *out) {
    GLenum face = (GLenum)buf_get_u64(in);
    GLenum func = (GLenum)buf_get_u64(in);
    GLint ref = (GLint)buf_get_u64(in);
    GLuint mask = (GLuint)buf_get_u64(in);
    glStencilFuncSeparate(face, func, ref, mask);
}

static void host_glStencilMask(Buf *in, Buf *out) {
    GLuint mask = (GLuint)buf_get_u64(in);
    glStencilMask(mask);
}

static void host_glStencilMaskSeparate(Buf *in, Buf *out) {
    GLenum face = (GLenum)buf_get_u64(in);
    GLuint mask = (GLuint)buf_get_u64(in);
    glStencilMaskSeparate(face, mask);
}

static void host_glStencilOp(Buf *in, Buf *out) {
    GLenum fail = (GLenum)buf_get_u64(in);
    GLenum zfail = (GLenum)buf_get_u64(in);
    GLenum zpass = (GLenum)buf_get_u64(in);
    glStencilOp(fail, zfail, zpass);
}

static void host_glStencilOpSeparate(Buf *in, Buf *out) {
    GLenum face = (GLenum)buf_get_u64(in);
    GLenum sfail = (GLenum)buf_get_u64(in);
    GLenum dpfail = (GLenum)buf_get_u64(in);
    GLenum dppass = (GLenum)buf_get_u64(in);
    glStencilOpSeparate(face, sfail, dpfail, dppass);
}

static void host_glTexBuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    glTexBuffer(target, internalformat, buffer);
}

static void host_glTexBufferRange(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLuint buffer = (GLuint)buf_get_u64(in);
    GLintptr offset = (GLintptr)buf_get_u64(in);
    GLsizeiptr size = (GLsizeiptr)buf_get_u64(in);
    glTexBufferRange(target, internalformat, buffer, offset, size);
}

static void host_glTexImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint internalformat = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLint border = (GLint)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * pixels = NULL;
    pixels = unpack_blob(in);
    glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
    {
        GLint bound=0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        int white=0, transparent=0, opaque=0;
        if(pixels && format==GL_RGBA && type==GL_UNSIGNED_BYTE && width>0 && height>0){
            const unsigned char *p=pixels;
            int n=width*height;
            if(n>2000000) n=0;
            for(int i=0;i<n;i++){
                unsigned char r=p[i*4], g=p[i*4+1], b=p[i*4+2], a=p[i*4+3];
                if(a==0) transparent++;
                else opaque++;
                if(a>200 && r>200 && g>200 && b>200) white++;
            }
        }
        fprintf(stderr, "gl-host: teximage2d tex=%d level=%d size=%dx%d fmt=0x%x type=0x%x pixels=%d white=%d transparent=%d opaque=%d\n",
            bound, level, width, height, format, type, pixels?1:0, white, transparent, opaque);
    }
    free((void *)pixels);
    count_tex_upload++;
}

static void host_glTexImage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint internalformat = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    GLint border = (GLint)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * pixels = NULL;
    pixels = unpack_blob(in);
    glTexImage3D(target, level, internalformat, width, height, depth, border, format, type, pixels);
    free((void *)pixels);
    count_tex_upload++;
}

static void host_glTexParameterf(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLfloat param = buf_get_f32(in);
    glTexParameterf(target, pname, param);
}

static void host_glTexParameterfv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLfloat * params = NULL;
    params = unpack_blob(in);
    glTexParameterfv(target, pname, params);
    free((void *)params);
}

static void host_glTexParameteri(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    GLint param = (GLint)buf_get_u64(in);
    glTexParameteri(target, pname, param);
}

static void host_glTexParameterIiv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLint * params = NULL;
    params = unpack_blob(in);
    glTexParameterIiv(target, pname, params);
    free((void *)params);
}

static void host_glTexParameterIuiv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLuint * params = NULL;
    params = unpack_blob(in);
    glTexParameterIuiv(target, pname, params);
    free((void *)params);
}

static void host_glTexParameteriv(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLenum pname = (GLenum)buf_get_u64(in);
    const GLint * params = NULL;
    params = unpack_blob(in);
    glTexParameteriv(target, pname, params);
    free((void *)params);
}

static void host_glTexStorage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei levels = (GLsizei)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glTexStorage2D(target, levels, internalformat, width, height);
}

static void host_glTexStorage2DMultisample(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei samples = (GLsizei)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLboolean fixedsamplelocations = (GLboolean)buf_get_u64(in);
    glTexStorage2DMultisample(target, samples, internalformat, width, height, fixedsamplelocations);
}

static void host_glTexStorage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei levels = (GLsizei)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    glTexStorage3D(target, levels, internalformat, width, height, depth);
}

static void host_glTexStorage3DMultisample(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLsizei samples = (GLsizei)buf_get_u64(in);
    GLenum internalformat = (GLenum)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    GLboolean fixedsamplelocations = (GLboolean)buf_get_u64(in);
    glTexStorage3DMultisample(target, samples, internalformat, width, height, depth, fixedsamplelocations);
}

static void host_glTexSubImage2D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * pixels = NULL;
    pixels = unpack_blob(in);
    glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
    {
        GLint bound=0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        int nonzero=0, white=0, transparent=0;
        if(pixels && type==GL_UNSIGNED_BYTE && width>0 && height>0){
            int n=width*height;
            const unsigned char *p=pixels;
            if(format==GL_ALPHA && n<=2000000){
                for(int i=0;i<n;i++) if(p[i]) nonzero++;
            } else if(format==GL_RGBA && n<=2000000){
                for(int i=0;i<n;i++){
                    if(p[i*4+3]==0) transparent++;
                    if(p[i*4]>200 && p[i*4+1]>200 && p[i*4+2]>200 && p[i*4+3]>200) white++;
                    if(p[i*4]||p[i*4+1]||p[i*4+2]||p[i*4+3]) nonzero++;
                }
            }
        }
        unsigned char sample[4]={0,0,0,0};
        if(pixels && format==GL_RGBA && type==GL_UNSIGNED_BYTE) memcpy(sample, pixels, 4);
        fprintf(stderr, "gl-host: texsub2d tex=%d at=%d,%d size=%dx%d fmt=0x%x type=0x%x pixels=%d nonzero=%d white=%d transparent=%d sample=%u %u %u %u\n",
            bound, xoffset, yoffset, width, height, format, type, pixels?1:0, nonzero, white, transparent, sample[0], sample[1], sample[2], sample[3]);
        if(pixels && format==GL_RGBA && type==GL_UNSIGNED_BYTE && width==1560 && height==700){
            const unsigned char *p=pixels;
            int n=width*height, fill=0, other=0, unique=0;
            unsigned char *seen=calloc(1, 1u<<21);
            unsigned minr=255, ming=255, minb=255, maxr=0, maxg=0, maxb=0;
            for(int i=0;i<n;i++){
                unsigned char r=p[i*4], g=p[i*4+1], b=p[i*4+2];
                if(r==1 && g==3 && b==5) fill++; else other++;
                if(r<minr) minr=r; if(g<ming) ming=g; if(b<minb) minb=b;
                if(r>maxr) maxr=r; if(g>maxg) maxg=g; if(b>maxb) maxb=b;
                if(seen){
                    unsigned key=((unsigned)r<<16)|((unsigned)g<<8)|b;
                    unsigned bit=key>>3, mask=1u<<(key&7);
                    if(!(seen[bit]&mask)){ seen[bit]|=mask; unique++; }
                }
            }
            unsigned char mid[4]={0,0,0,0};
            memcpy(mid, p+((size_t)(height/2)*width + width/2)*4, 4);
            fprintf(stderr, "gl-host: background upload fill_1_3_5=%d other=%d unique=%d min=%u %u %u max=%u %u %u mid=%u %u %u %u\n",
                fill, other, unique, minr, ming, minb, maxr, maxg, maxb, mid[0], mid[1], mid[2], mid[3]);
            free(seen);
            compare_background_texture(p, width, height);
        }
    }
    free((void *)pixels);
    count_tex_upload++;
}

static void host_glTexSubImage3D(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLint level = (GLint)buf_get_u64(in);
    GLint xoffset = (GLint)buf_get_u64(in);
    GLint yoffset = (GLint)buf_get_u64(in);
    GLint zoffset = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    GLsizei depth = (GLsizei)buf_get_u64(in);
    GLenum format = (GLenum)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    const void * pixels = NULL;
    pixels = unpack_blob(in);
    glTexSubImage3D(target, level, xoffset, yoffset, zoffset, width, height, depth, format, type, pixels);
    free((void *)pixels);
    count_tex_upload++;
}

static void host_glTransformFeedbackVaryings(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLchar *const* varyings = NULL;
    varyings = (void *)unpack_strings(in);
    GLenum bufferMode = (GLenum)buf_get_u64(in);
    glTransformFeedbackVaryings(program, count, varyings, bufferMode);
    free((void *)varyings);
}

static void host_glUniform1f(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    glUniform1f(location, v0);
}

static void host_glUniform1fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniform1fv(location, count, value);
    free((void *)value);
}

static void host_glUniform1i(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    glUniform1i(location, v0);
}

static void host_glUniform1iv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glUniform1iv(location, count, value);
    free((void *)value);
}

static void host_glUniform1ui(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    glUniform1ui(location, v0);
}

static void host_glUniform1uiv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glUniform1uiv(location, count, value);
    free((void *)value);
}

static void host_glUniform2f(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    glUniform2f(location, v0, v1);
}

static void host_glUniform2fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniform2fv(location, count, value);
    free((void *)value);
}

static void host_glUniform2i(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    glUniform2i(location, v0, v1);
}

static void host_glUniform2iv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glUniform2iv(location, count, value);
    free((void *)value);
}

static void host_glUniform2ui(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    glUniform2ui(location, v0, v1);
}

static void host_glUniform2uiv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glUniform2uiv(location, count, value);
    free((void *)value);
}

static void host_glUniform3f(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    GLfloat v2 = buf_get_f32(in);
    glUniform3f(location, v0, v1, v2);
}

static void host_glUniform3fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniform3fv(location, count, value);
    free((void *)value);
}

static void host_glUniform3i(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    GLint v2 = (GLint)buf_get_u64(in);
    glUniform3i(location, v0, v1, v2);
}

static void host_glUniform3iv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glUniform3iv(location, count, value);
    free((void *)value);
}

static void host_glUniform3ui(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    GLuint v2 = (GLuint)buf_get_u64(in);
    glUniform3ui(location, v0, v1, v2);
}

static void host_glUniform3uiv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glUniform3uiv(location, count, value);
    free((void *)value);
}

static void host_glUniform4f(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLfloat v0 = buf_get_f32(in);
    GLfloat v1 = buf_get_f32(in);
    GLfloat v2 = buf_get_f32(in);
    GLfloat v3 = buf_get_f32(in);
    glUniform4f(location, v0, v1, v2, v3);
}

static void host_glUniform4fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniform4fv(location, count, value);
    free((void *)value);
}

static void host_glUniform4i(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLint v0 = (GLint)buf_get_u64(in);
    GLint v1 = (GLint)buf_get_u64(in);
    GLint v2 = (GLint)buf_get_u64(in);
    GLint v3 = (GLint)buf_get_u64(in);
    glUniform4i(location, v0, v1, v2, v3);
}

static void host_glUniform4iv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLint * value = NULL;
    value = unpack_blob(in);
    glUniform4iv(location, count, value);
    free((void *)value);
}

static void host_glUniform4ui(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLuint v0 = (GLuint)buf_get_u64(in);
    GLuint v1 = (GLuint)buf_get_u64(in);
    GLuint v2 = (GLuint)buf_get_u64(in);
    GLuint v3 = (GLuint)buf_get_u64(in);
    glUniform4ui(location, v0, v1, v2, v3);
}

static void host_glUniform4uiv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    const GLuint * value = NULL;
    value = unpack_blob(in);
    glUniform4uiv(location, count, value);
    free((void *)value);
}

static void host_glUniformBlockBinding(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    GLuint uniformBlockIndex = (GLuint)buf_get_u64(in);
    GLuint uniformBlockBinding = (GLuint)buf_get_u64(in);
    glUniformBlockBinding(program, uniformBlockIndex, uniformBlockBinding);
}

static void host_glUniformMatrix2fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix2fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix2x3fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix2x3fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix2x4fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix2x4fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix3fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix3fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix3x2fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix3x2fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix3x4fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix3x4fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix4fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix4fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix4x2fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix4x2fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUniformMatrix4x3fv(Buf *in, Buf *out) {
    GLint location = (GLint)buf_get_u64(in);
    GLsizei count = (GLsizei)buf_get_u64(in);
    GLboolean transpose = (GLboolean)buf_get_u64(in);
    const GLfloat * value = NULL;
    value = unpack_blob(in);
    glUniformMatrix4x3fv(location, count, transpose, value);
    free((void *)value);
}

static void host_glUnmapBuffer(Buf *in, Buf *out) {
    GLenum target = (GLenum)buf_get_u64(in);
    GLboolean result = glUnmapBuffer(target);
    buf_u64(out, (uint64_t)(uintptr_t)result);
}

static void host_glUseProgram(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    glUseProgram(program);
}

static void host_glUseProgramStages(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    GLbitfield stages = (GLbitfield)buf_get_u64(in);
    GLuint program = (GLuint)buf_get_u64(in);
    glUseProgramStages(pipeline, stages, program);
}

static void host_glValidateProgram(Buf *in, Buf *out) {
    GLuint program = (GLuint)buf_get_u64(in);
    glValidateProgram(program);
}

static void host_glValidateProgramPipeline(Buf *in, Buf *out) {
    GLuint pipeline = (GLuint)buf_get_u64(in);
    glValidateProgramPipeline(pipeline);
}

static void host_glVertexAttrib1f(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLfloat x = buf_get_f32(in);
    glVertexAttrib1f(index, x);
}

static void host_glVertexAttrib1fv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLfloat * v = NULL;
    v = unpack_blob(in);
    glVertexAttrib1fv(index, v);
    free((void *)v);
}

static void host_glVertexAttrib2f(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLfloat x = buf_get_f32(in);
    GLfloat y = buf_get_f32(in);
    glVertexAttrib2f(index, x, y);
}

static void host_glVertexAttrib2fv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLfloat * v = NULL;
    v = unpack_blob(in);
    glVertexAttrib2fv(index, v);
    free((void *)v);
}

static void host_glVertexAttrib3f(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLfloat x = buf_get_f32(in);
    GLfloat y = buf_get_f32(in);
    GLfloat z = buf_get_f32(in);
    glVertexAttrib3f(index, x, y, z);
}

static void host_glVertexAttrib3fv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLfloat * v = NULL;
    v = unpack_blob(in);
    glVertexAttrib3fv(index, v);
    free((void *)v);
}

static void host_glVertexAttrib4f(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLfloat x = buf_get_f32(in);
    GLfloat y = buf_get_f32(in);
    GLfloat z = buf_get_f32(in);
    GLfloat w = buf_get_f32(in);
    glVertexAttrib4f(index, x, y, z, w);
}

static void host_glVertexAttrib4fv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLfloat * v = NULL;
    v = unpack_blob(in);
    glVertexAttrib4fv(index, v);
    free((void *)v);
}

static void host_glVertexAttribBinding(Buf *in, Buf *out) {
    GLuint attribindex = (GLuint)buf_get_u64(in);
    GLuint bindingindex = (GLuint)buf_get_u64(in);
    glVertexAttribBinding(attribindex, bindingindex);
}

static void host_glVertexAttribDivisor(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLuint divisor = (GLuint)buf_get_u64(in);
    glVertexAttribDivisor(index, divisor);
}

static void host_glVertexAttribFormat(Buf *in, Buf *out) {
    GLuint attribindex = (GLuint)buf_get_u64(in);
    GLint size = (GLint)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLboolean normalized = (GLboolean)buf_get_u64(in);
    GLuint relativeoffset = (GLuint)buf_get_u64(in);
    glVertexAttribFormat(attribindex, size, type, normalized, relativeoffset);
}

static void host_glVertexAttribI4i(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLint z = (GLint)buf_get_u64(in);
    GLint w = (GLint)buf_get_u64(in);
    glVertexAttribI4i(index, x, y, z, w);
}

static void host_glVertexAttribI4iv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLint * v = NULL;
    v = unpack_blob(in);
    glVertexAttribI4iv(index, v);
    free((void *)v);
}

static void host_glVertexAttribI4ui(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLuint x = (GLuint)buf_get_u64(in);
    GLuint y = (GLuint)buf_get_u64(in);
    GLuint z = (GLuint)buf_get_u64(in);
    GLuint w = (GLuint)buf_get_u64(in);
    glVertexAttribI4ui(index, x, y, z, w);
}

static void host_glVertexAttribI4uiv(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    const GLuint * v = NULL;
    v = unpack_blob(in);
    glVertexAttribI4uiv(index, v);
    free((void *)v);
}

static void host_glVertexAttribIFormat(Buf *in, Buf *out) {
    GLuint attribindex = (GLuint)buf_get_u64(in);
    GLint size = (GLint)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLuint relativeoffset = (GLuint)buf_get_u64(in);
    glVertexAttribIFormat(attribindex, size, type, relativeoffset);
}

static void host_glVertexAttribIPointer(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLint size = (GLint)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLsizei stride = (GLsizei)buf_get_u64(in);
    uint64_t offset = buf_get_u64(in);
    const void * pointer = offset==UINT64_MAX ? NULL : (const void *)(uintptr_t)offset;
    GLint array_buffer=0, program=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    fprintf(stderr, "gl-host: recv attribI index=%u stride=%d packed=0x%llx applied=%s array_buffer=%d program=%d\n",
        index, stride, (unsigned long long)offset, pointer ? "offset" : "null", array_buffer, program);
    glVertexAttribIPointer(index, size, type, stride, pointer);
}

static void host_glVertexAttribPointer(Buf *in, Buf *out) {
    GLuint index = (GLuint)buf_get_u64(in);
    GLint size = (GLint)buf_get_u64(in);
    GLenum type = (GLenum)buf_get_u64(in);
    GLboolean normalized = (GLboolean)buf_get_u64(in);
    GLsizei stride = (GLsizei)buf_get_u64(in);
    uint64_t offset = buf_get_u64(in);
    const void * pointer = offset==UINT64_MAX ? NULL : (const void *)(uintptr_t)offset;
    GLint array_buffer=0, program=0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    fprintf(stderr, "gl-host: recv attrib index=%u stride=%d packed=0x%llx applied=%s value=%llu array_buffer=%d program=%d\n",
        index, stride, (unsigned long long)offset, pointer ? "offset" : "null",
        (unsigned long long)(pointer ? offset : 0), array_buffer, program);
    glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}

static void host_glVertexBindingDivisor(Buf *in, Buf *out) {
    GLuint bindingindex = (GLuint)buf_get_u64(in);
    GLuint divisor = (GLuint)buf_get_u64(in);
    glVertexBindingDivisor(bindingindex, divisor);
}

static void host_glViewport(Buf *in, Buf *out) {
    GLint x = (GLint)buf_get_u64(in);
    GLint y = (GLint)buf_get_u64(in);
    GLsizei width = (GLsizei)buf_get_u64(in);
    GLsizei height = (GLsizei)buf_get_u64(in);
    glViewport(x, y, width, height);
    if(!logged_viewport){
        logged_viewport=1;
        fprintf(stderr, "gl-host: first viewport %d %d %d %d\n", x, y, width, height);
    } else {
        fprintf(stderr, "gl-host: viewport %d %d %d %d\n", x, y, width, height);
    }
}

static void host_glWaitSync(Buf *in, Buf *out) {
    GLsync sync = (GLsync)buf_get_u64(in);
    GLbitfield flags = (GLbitfield)buf_get_u64(in);
    GLuint64 timeout = (GLuint64)buf_get_u64(in);
    glWaitSync(sync, flags, timeout);
}

static void register_all(void) {
    table[1] = host_eglBindAPI;
    table[2] = host_eglBindTexImage;
    table[3] = host_eglChooseConfig;
    table[4] = host_eglClientWaitSync;
    table[5] = host_eglCopyBuffers;
    table[6] = host_eglCreateContext;
    table[7] = host_eglCreateImage;
    table[8] = host_eglCreatePbufferFromClientBuffer;
    table[9] = host_eglCreatePbufferSurface;
    table[10] = host_eglCreatePixmapSurface;
    table[11] = host_eglCreatePlatformPixmapSurface;
    table[12] = host_eglCreatePlatformWindowSurface;
    table[13] = host_eglCreateSync;
    table[14] = host_eglCreateWindowSurface;
    table[15] = host_eglDestroyContext;
    table[16] = host_eglDestroyImage;
    table[17] = host_eglDestroySurface;
    table[18] = host_eglDestroySync;
    table[19] = host_eglGetConfigAttrib;
    table[20] = host_eglGetConfigs;
    table[21] = host_eglGetCurrentContext;
    table[22] = host_eglGetCurrentDisplay;
    table[23] = host_eglGetCurrentSurface;
    table[24] = host_eglGetDisplay;
    table[25] = host_eglGetError;
    table[26] = host_eglGetPlatformDisplay;
    table[28] = host_eglGetSyncAttrib;
    table[29] = host_eglInitialize;
    table[30] = host_eglMakeCurrent;
    table[31] = host_eglQueryAPI;
    table[32] = host_eglQueryContext;
    table[33] = host_eglQueryString;
    table[34] = host_eglQuerySurface;
    table[35] = host_eglReleaseTexImage;
    table[36] = host_eglReleaseThread;
    table[37] = host_eglSurfaceAttrib;
    table[38] = host_eglSwapBuffers;
    table[39] = host_eglSwapInterval;
    table[40] = host_eglTerminate;
    table[41] = host_eglWaitClient;
    table[42] = host_eglWaitGL;
    table[43] = host_eglWaitNative;
    table[44] = host_eglWaitSync;
    table[45] = host_glActiveShaderProgram;
    table[46] = host_glActiveTexture;
    table[47] = host_glAttachShader;
    table[48] = host_glBeginQuery;
    table[49] = host_glBeginTransformFeedback;
    table[50] = host_glBindAttribLocation;
    table[51] = host_glBindBuffer;
    table[52] = host_glBindBufferBase;
    table[53] = host_glBindBufferRange;
    table[54] = host_glBindFramebuffer;
    table[55] = host_glBindImageTexture;
    table[56] = host_glBindProgramPipeline;
    table[57] = host_glBindRenderbuffer;
    table[58] = host_glBindSampler;
    table[59] = host_glBindTexture;
    table[60] = host_glBindTransformFeedback;
    table[61] = host_glBindVertexArray;
    table[62] = host_glBindVertexBuffer;
    table[63] = host_glBlendBarrier;
    table[64] = host_glBlendColor;
    table[65] = host_glBlendEquation;
    table[66] = host_glBlendEquationi;
    table[67] = host_glBlendEquationSeparate;
    table[68] = host_glBlendEquationSeparatei;
    table[69] = host_glBlendFunc;
    table[70] = host_glBlendFunci;
    table[71] = host_glBlendFuncSeparate;
    table[72] = host_glBlendFuncSeparatei;
    table[73] = host_glBlitFramebuffer;
    table[74] = host_glBufferData;
    table[75] = host_glBufferSubData;
    table[76] = host_glCheckFramebufferStatus;
    table[77] = host_glClear;
    table[78] = host_glClearBufferfi;
    table[79] = host_glClearBufferfv;
    table[80] = host_glClearBufferiv;
    table[81] = host_glClearBufferuiv;
    table[82] = host_glClearColor;
    table[83] = host_glClearDepthf;
    table[84] = host_glClearStencil;
    table[85] = host_glClientWaitSync;
    table[86] = host_glColorMask;
    table[87] = host_glColorMaski;
    table[88] = host_glCompileShader;
    table[89] = host_glCompressedTexImage2D;
    table[90] = host_glCompressedTexImage3D;
    table[91] = host_glCompressedTexSubImage2D;
    table[92] = host_glCompressedTexSubImage3D;
    table[93] = host_glCopyBufferSubData;
    table[94] = host_glCopyImageSubData;
    table[95] = host_glCopyTexImage2D;
    table[96] = host_glCopyTexSubImage2D;
    table[97] = host_glCopyTexSubImage3D;
    table[98] = host_glCreateProgram;
    table[99] = host_glCreateShader;
    table[100] = host_glCreateShaderProgramv;
    table[101] = host_glCullFace;
    table[102] = host_glDebugMessageCallback;
    table[103] = host_glDebugMessageControl;
    table[104] = host_glDebugMessageInsert;
    table[105] = host_glDeleteBuffers;
    table[106] = host_glDeleteFramebuffers;
    table[107] = host_glDeleteProgram;
    table[108] = host_glDeleteProgramPipelines;
    table[109] = host_glDeleteQueries;
    table[110] = host_glDeleteRenderbuffers;
    table[111] = host_glDeleteSamplers;
    table[112] = host_glDeleteShader;
    table[113] = host_glDeleteSync;
    table[114] = host_glDeleteTextures;
    table[115] = host_glDeleteTransformFeedbacks;
    table[116] = host_glDeleteVertexArrays;
    table[117] = host_glDepthFunc;
    table[118] = host_glDepthMask;
    table[119] = host_glDepthRangef;
    table[120] = host_glDetachShader;
    table[121] = host_glDisable;
    table[122] = host_glDisablei;
    table[123] = host_glDisableVertexAttribArray;
    table[124] = host_glDispatchCompute;
    table[125] = host_glDispatchComputeIndirect;
    table[126] = host_glDrawArrays;
    table[127] = host_glDrawArraysIndirect;
    table[128] = host_glDrawArraysInstanced;
    table[129] = host_glDrawBuffers;
    table[130] = host_glDrawElements;
    table[131] = host_glDrawElementsBaseVertex;
    table[132] = host_glDrawElementsIndirect;
    table[133] = host_glDrawElementsInstanced;
    table[134] = host_glDrawElementsInstancedBaseVertex;
    table[135] = host_glDrawRangeElements;
    table[136] = host_glDrawRangeElementsBaseVertex;
    table[137] = host_glEnable;
    table[138] = host_glEnablei;
    table[139] = host_glEnableVertexAttribArray;
    table[140] = host_glEndQuery;
    table[141] = host_glEndTransformFeedback;
    table[142] = host_glFenceSync;
    table[143] = host_glFinish;
    table[144] = host_glFlush;
    table[145] = host_glFlushMappedBufferRange;
    table[146] = host_glFramebufferParameteri;
    table[147] = host_glFramebufferRenderbuffer;
    table[148] = host_glFramebufferTexture;
    table[149] = host_glFramebufferTexture2D;
    table[150] = host_glFramebufferTextureLayer;
    table[151] = host_glFrontFace;
    table[152] = host_glGenBuffers;
    table[153] = host_glGenerateMipmap;
    table[154] = host_glGenFramebuffers;
    table[155] = host_glGenProgramPipelines;
    table[156] = host_glGenQueries;
    table[157] = host_glGenRenderbuffers;
    table[158] = host_glGenSamplers;
    table[159] = host_glGenTextures;
    table[160] = host_glGenTransformFeedbacks;
    table[161] = host_glGenVertexArrays;
    table[162] = host_glGetActiveAttrib;
    table[163] = host_glGetActiveUniform;
    table[164] = host_glGetActiveUniformBlockiv;
    table[165] = host_glGetActiveUniformBlockName;
    table[166] = host_glGetActiveUniformsiv;
    table[167] = host_glGetAttachedShaders;
    table[168] = host_glGetAttribLocation;
    table[169] = host_glGetBooleani_v;
    table[170] = host_glGetBooleanv;
    table[171] = host_glGetBufferParameteri64v;
    table[172] = host_glGetBufferParameteriv;
    table[173] = host_glGetBufferPointerv;
    table[174] = host_glGetDebugMessageLog;
    table[175] = host_glGetError;
    table[176] = host_glGetFloatv;
    table[177] = host_glGetFragDataLocation;
    table[178] = host_glGetFramebufferAttachmentParameteriv;
    table[179] = host_glGetFramebufferParameteriv;
    table[180] = host_glGetGraphicsResetStatus;
    table[181] = host_glGetInteger64i_v;
    table[182] = host_glGetInteger64v;
    table[183] = host_glGetIntegeri_v;
    table[184] = host_glGetIntegerv;
    table[185] = host_glGetInternalformativ;
    table[186] = host_glGetMultisamplefv;
    table[187] = host_glGetnUniformfv;
    table[188] = host_glGetnUniformiv;
    table[189] = host_glGetnUniformuiv;
    table[190] = host_glGetObjectLabel;
    table[191] = host_glGetObjectPtrLabel;
    table[192] = host_glGetPointerv;
    table[193] = host_glGetProgramBinary;
    table[194] = host_glGetProgramInfoLog;
    table[195] = host_glGetProgramInterfaceiv;
    table[196] = host_glGetProgramiv;
    table[197] = host_glGetProgramPipelineInfoLog;
    table[198] = host_glGetProgramPipelineiv;
    table[199] = host_glGetProgramResourceIndex;
    table[200] = host_glGetProgramResourceiv;
    table[201] = host_glGetProgramResourceLocation;
    table[202] = host_glGetProgramResourceName;
    table[203] = host_glGetQueryiv;
    table[204] = host_glGetQueryObjectuiv;
    table[205] = host_glGetRenderbufferParameteriv;
    table[206] = host_glGetSamplerParameterfv;
    table[207] = host_glGetSamplerParameterIiv;
    table[208] = host_glGetSamplerParameterIuiv;
    table[209] = host_glGetSamplerParameteriv;
    table[210] = host_glGetShaderInfoLog;
    table[211] = host_glGetShaderiv;
    table[212] = host_glGetShaderPrecisionFormat;
    table[213] = host_glGetShaderSource;
    table[214] = host_glGetString;
    table[215] = host_glGetStringi;
    table[216] = host_glGetSynciv;
    table[217] = host_glGetTexLevelParameterfv;
    table[218] = host_glGetTexLevelParameteriv;
    table[219] = host_glGetTexParameterfv;
    table[220] = host_glGetTexParameterIiv;
    table[221] = host_glGetTexParameterIuiv;
    table[222] = host_glGetTexParameteriv;
    table[223] = host_glGetTransformFeedbackVarying;
    table[224] = host_glGetUniformBlockIndex;
    table[225] = host_glGetUniformfv;
    table[226] = host_glGetUniformIndices;
    table[227] = host_glGetUniformiv;
    table[228] = host_glGetUniformLocation;
    table[229] = host_glGetUniformuiv;
    table[230] = host_glGetVertexAttribfv;
    table[231] = host_glGetVertexAttribIiv;
    table[232] = host_glGetVertexAttribIuiv;
    table[233] = host_glGetVertexAttribiv;
    table[234] = host_glHint;
    table[235] = host_glInvalidateFramebuffer;
    table[236] = host_glInvalidateSubFramebuffer;
    table[237] = host_glIsBuffer;
    table[238] = host_glIsEnabled;
    table[239] = host_glIsEnabledi;
    table[240] = host_glIsFramebuffer;
    table[241] = host_glIsProgram;
    table[242] = host_glIsProgramPipeline;
    table[243] = host_glIsQuery;
    table[244] = host_glIsRenderbuffer;
    table[245] = host_glIsSampler;
    table[246] = host_glIsShader;
    table[247] = host_glIsSync;
    table[248] = host_glIsTexture;
    table[249] = host_glIsTransformFeedback;
    table[250] = host_glIsVertexArray;
    table[251] = host_glLineWidth;
    table[252] = host_glLinkProgram;
    table[253] = host_glMapBufferRange;
    table[254] = host_glMemoryBarrier;
    table[255] = host_glMemoryBarrierByRegion;
    table[256] = host_glMinSampleShading;
    table[257] = host_glObjectLabel;
    table[258] = host_glObjectPtrLabel;
    table[259] = host_glPatchParameteri;
    table[260] = host_glPauseTransformFeedback;
    table[261] = host_glPixelStorei;
    table[262] = host_glPolygonOffset;
    table[263] = host_glPopDebugGroup;
    table[264] = host_glPrimitiveBoundingBox;
    table[265] = host_glProgramBinary;
    table[266] = host_glProgramParameteri;
    table[267] = host_glProgramUniform1f;
    table[268] = host_glProgramUniform1fv;
    table[269] = host_glProgramUniform1i;
    table[270] = host_glProgramUniform1iv;
    table[271] = host_glProgramUniform1ui;
    table[272] = host_glProgramUniform1uiv;
    table[273] = host_glProgramUniform2f;
    table[274] = host_glProgramUniform2fv;
    table[275] = host_glProgramUniform2i;
    table[276] = host_glProgramUniform2iv;
    table[277] = host_glProgramUniform2ui;
    table[278] = host_glProgramUniform2uiv;
    table[279] = host_glProgramUniform3f;
    table[280] = host_glProgramUniform3fv;
    table[281] = host_glProgramUniform3i;
    table[282] = host_glProgramUniform3iv;
    table[283] = host_glProgramUniform3ui;
    table[284] = host_glProgramUniform3uiv;
    table[285] = host_glProgramUniform4f;
    table[286] = host_glProgramUniform4fv;
    table[287] = host_glProgramUniform4i;
    table[288] = host_glProgramUniform4iv;
    table[289] = host_glProgramUniform4ui;
    table[290] = host_glProgramUniform4uiv;
    table[291] = host_glProgramUniformMatrix2fv;
    table[292] = host_glProgramUniformMatrix2x3fv;
    table[293] = host_glProgramUniformMatrix2x4fv;
    table[294] = host_glProgramUniformMatrix3fv;
    table[295] = host_glProgramUniformMatrix3x2fv;
    table[296] = host_glProgramUniformMatrix3x4fv;
    table[297] = host_glProgramUniformMatrix4fv;
    table[298] = host_glProgramUniformMatrix4x2fv;
    table[299] = host_glProgramUniformMatrix4x3fv;
    table[300] = host_glPushDebugGroup;
    table[301] = host_glReadBuffer;
    table[302] = host_glReadnPixels;
    table[303] = host_glReadPixels;
    table[304] = host_glReleaseShaderCompiler;
    table[305] = host_glRenderbufferStorage;
    table[306] = host_glRenderbufferStorageMultisample;
    table[307] = host_glResumeTransformFeedback;
    table[308] = host_glSampleCoverage;
    table[309] = host_glSampleMaski;
    table[310] = host_glSamplerParameterf;
    table[311] = host_glSamplerParameterfv;
    table[312] = host_glSamplerParameteri;
    table[313] = host_glSamplerParameterIiv;
    table[314] = host_glSamplerParameterIuiv;
    table[315] = host_glSamplerParameteriv;
    table[316] = host_glScissor;
    table[317] = host_glShaderBinary;
    table[318] = host_glShaderSource;
    table[319] = host_glStencilFunc;
    table[320] = host_glStencilFuncSeparate;
    table[321] = host_glStencilMask;
    table[322] = host_glStencilMaskSeparate;
    table[323] = host_glStencilOp;
    table[324] = host_glStencilOpSeparate;
    table[325] = host_glTexBuffer;
    table[326] = host_glTexBufferRange;
    table[327] = host_glTexImage2D;
    table[328] = host_glTexImage3D;
    table[329] = host_glTexParameterf;
    table[330] = host_glTexParameterfv;
    table[331] = host_glTexParameteri;
    table[332] = host_glTexParameterIiv;
    table[333] = host_glTexParameterIuiv;
    table[334] = host_glTexParameteriv;
    table[335] = host_glTexStorage2D;
    table[336] = host_glTexStorage2DMultisample;
    table[337] = host_glTexStorage3D;
    table[338] = host_glTexStorage3DMultisample;
    table[339] = host_glTexSubImage2D;
    table[340] = host_glTexSubImage3D;
    table[341] = host_glTransformFeedbackVaryings;
    table[342] = host_glUniform1f;
    table[343] = host_glUniform1fv;
    table[344] = host_glUniform1i;
    table[345] = host_glUniform1iv;
    table[346] = host_glUniform1ui;
    table[347] = host_glUniform1uiv;
    table[348] = host_glUniform2f;
    table[349] = host_glUniform2fv;
    table[350] = host_glUniform2i;
    table[351] = host_glUniform2iv;
    table[352] = host_glUniform2ui;
    table[353] = host_glUniform2uiv;
    table[354] = host_glUniform3f;
    table[355] = host_glUniform3fv;
    table[356] = host_glUniform3i;
    table[357] = host_glUniform3iv;
    table[358] = host_glUniform3ui;
    table[359] = host_glUniform3uiv;
    table[360] = host_glUniform4f;
    table[361] = host_glUniform4fv;
    table[362] = host_glUniform4i;
    table[363] = host_glUniform4iv;
    table[364] = host_glUniform4ui;
    table[365] = host_glUniform4uiv;
    table[366] = host_glUniformBlockBinding;
    table[367] = host_glUniformMatrix2fv;
    table[368] = host_glUniformMatrix2x3fv;
    table[369] = host_glUniformMatrix2x4fv;
    table[370] = host_glUniformMatrix3fv;
    table[371] = host_glUniformMatrix3x2fv;
    table[372] = host_glUniformMatrix3x4fv;
    table[373] = host_glUniformMatrix4fv;
    table[374] = host_glUniformMatrix4x2fv;
    table[375] = host_glUniformMatrix4x3fv;
    table[376] = host_glUnmapBuffer;
    table[377] = host_glUseProgram;
    table[378] = host_glUseProgramStages;
    table[379] = host_glValidateProgram;
    table[380] = host_glValidateProgramPipeline;
    table[381] = host_glVertexAttrib1f;
    table[382] = host_glVertexAttrib1fv;
    table[383] = host_glVertexAttrib2f;
    table[384] = host_glVertexAttrib2fv;
    table[385] = host_glVertexAttrib3f;
    table[386] = host_glVertexAttrib3fv;
    table[387] = host_glVertexAttrib4f;
    table[388] = host_glVertexAttrib4fv;
    table[389] = host_glVertexAttribBinding;
    table[390] = host_glVertexAttribDivisor;
    table[391] = host_glVertexAttribFormat;
    table[392] = host_glVertexAttribI4i;
    table[393] = host_glVertexAttribI4iv;
    table[394] = host_glVertexAttribI4ui;
    table[395] = host_glVertexAttribI4uiv;
    table[396] = host_glVertexAttribIFormat;
    table[397] = host_glVertexAttribIPointer;
    table[398] = host_glVertexAttribPointer;
    table[399] = host_glVertexBindingDivisor;
    table[400] = host_glViewport;
    table[401] = host_glWaitSync;
}


static int read_all(int fd, void *p, size_t n){ unsigned char *c=p; while(n){ ssize_t r=read(fd,c,n); if(r<=0) return -1; c+=r; n-=(size_t)r;} return 0; }
static int write_all(int fd, const void *p, size_t n){ const unsigned char *c=p; while(n){ ssize_t w=write(fd,c,n); if(w<=0) return -1; c+=w; n-=(size_t)w;} return 0; }
int main(void){
    setvbuf(stderr, NULL, _IONBF, 0);
    const char *path=getenv("MOI3_GL_SOCK");
    if(!path) path="/tmp/moi3-gl.sock";
    unlink(path);
    int srv=socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr; memset(&addr,0,sizeof addr); addr.sun_family=AF_UNIX; strncpy(addr.sun_path, path, sizeof addr.sun_path-1);
    if(bind(srv,(struct sockaddr*)&addr,sizeof addr) || listen(srv,1)){ perror("gl-host"); return 1; }
    fprintf(stderr, "gl-host: listening on %s\n", path);
    register_all();
    int fd=accept(srv, NULL, NULL);
    if(fd<0) return 1;
    fprintf(stderr, "gl-host: client connected\n");
    for(;;){
        uint32_t hdr[2];
        for(;;){
            fd_set rfds;
            int xfd, maxfd, ready;
            handle_x_events();
            FD_ZERO(&rfds);
            FD_SET(fd, &rfds);
            maxfd = fd;
            xfd = xdpy ? ConnectionNumber(xdpy) : -1;
            if(xfd >= 0){ FD_SET(xfd, &rfds); if(xfd > maxfd) maxfd = xfd; }
            ready = select(maxfd + 1, &rfds, NULL, NULL, NULL);
            if(ready < 0){ if(errno == EINTR) continue; return 1; }
            if(xfd >= 0 && FD_ISSET(xfd, &rfds)) handle_x_events();
            if(FD_ISSET(fd, &rfds)) break;
        }
        if(read_all(fd, hdr, 8)) break;
        Buf in, out; buf_init(&in); buf_init(&out);
        if(hdr[1]){ buf_need(&in, hdr[1]); in.len=hdr[1]; if(read_all(fd, in.data, hdr[1])) break; }
        uint32_t status=1;
        if(hdr[0]<512 && table[hdr[0]]){
            static unsigned op_logged;
            if(op_logged<60 || hdr[0]==252 || hdr[0]==318 || hdr[0]==265 || hdr[0]==99 || hdr[0]==317){
                fprintf(stderr, "gl-host: op %u\n", hdr[0]);
                if(op_logged<60) op_logged++;
            }
            table[hdr[0]](&in, &out); status=0;
        }
        else fprintf(stderr, "gl-host: unknown op %u\n", hdr[0]);
        uint32_t rh[2]={status, (uint32_t)out.len};
        if(write_all(fd, rh, 8) || write_all(fd, out.data, out.len)) break;
        buf_free(&in); buf_free(&out);
    }
    log_gl_counts();
    return 0;
}
