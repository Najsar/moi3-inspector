#!/usr/bin/env python3
"""Emit the aarch64 guest shim and the x86 Mesa host. Original code."""

import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def prototypes():
    src = """
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <GLES3/gl31.h>
#include <GLES3/gl32.h>
"""
    text = subprocess.check_output(["gcc", "-E", "-P", "-x", "c", "-"], input=src.encode()).decode()
    found = {}
    pattern = re.compile(r"^(.+?)\s+(egl[A-Z]\w+|gl[A-Z]\w+)\s*\((.*?)\)\s*;", re.M)
    for match in pattern.finditer(text):
        found[match.group(2)] = (match.group(1).strip(), match.group(3).strip())
    return found


def split_args(args):
    if args in ("", "void"):
        return []
    parts, depth, current = [], 0, []
    for ch in args:
        if ch == "," and depth == 0:
            parts.append("".join(current).strip())
            current = []
            continue
        depth += ch == "("
        depth -= ch == ")"
        current.append(ch)
    if current:
        parts.append("".join(current).strip())
    parsed = []
    for part in parts:
        part = re.sub(r"\s+", " ", part).strip()
        match = re.match(r"^(.*?)(\b[A-Za-z_]\w*)$", part)
        if not match:
            raise SystemExit("cannot parse " + part)
        parsed.append((match.group(1).strip(), match.group(2)))
    return parsed


def ptr(typ):
    return "*" in typ


def is_const_ptr(typ):
    return ptr(typ) and "const" in typ


def main():
    wanted = [line.strip() for line in Path("/tmp/jopengl-undef.txt").read_text().splitlines()
              if line.strip().startswith(("egl", "gl"))]
    found = prototypes()
    rows = []
    for index, name in enumerate(wanted):
        ret, args = found[name]
        rows.append((index + 1, name, ret, split_args(args)))

    guest = [GUEST_HEAD]
    host = [HOST_HEAD]
    for op, name, ret, args in rows:
        if name == "eglGetProcAddress":
            continue
        guest.append(emit_guest(op, name, ret, args))
        host.append(emit_host(op, name, ret, args))
    guest.append(emit_procaddr(rows))
    host.append(emit_register(rows))
    host.append(HOST_TAIL)
    (ROOT / "guest_shim.c").write_text("\n".join(guest))
    (ROOT / "gl_host.c").write_text("\n".join(host))
    print("generated", len(rows))


def signature(ret, name, args):
    inner = ", ".join(f"{typ} {n}" for typ, n in args) if args else "void"
    return f"{ret} {name}({inner})"


def zero(ret):
    if ret == "void":
        return ""
    if ptr(ret):
        return "NULL"
    return "0"


def emit_guest(op, name, ret, args):
    lines = [signature(ret, name, args) + " {", "    Buf in, out;", "    buf_init(&in); buf_init(&out);"]
    for typ, n in args:
        lines.append("    " + guest_pack(name, typ, n, args))
    fail = f"return {zero(ret)};" if ret != "void" else "return;"
    lines.append(f"    if (rpc({op}, &in, &out) != 0) {{ buf_free(&in); buf_free(&out); {fail} }}")
    if ret != "void":
        if name in ("eglQueryString", "glGetString", "glGetStringi"):
            lines.append("    const char *result = guest_keep_cstr(&out);")
        elif name == "glMapBufferRange":
            lines.append("    void *result = guest_keep_map(&out);")
        elif ptr(ret):
            lines.append("    void *result = (void *)(uintptr_t)buf_get_u64(&out);")
        else:
            lines.append(f"    {ret} result = ({ret})buf_get_u64(&out);")
    for typ, n in args:
        if ptr(typ) and not is_const_ptr(typ):
            lines.append("    " + guest_take_out(name, typ, n, args))
    lines.append("    buf_free(&in); buf_free(&out);")
    if ret != "void":
        lines.append("    return result;")
    lines.append("}")
    return "\n".join(lines) + "\n"


def guest_pack(fn, typ, name, args):
    argn = {n for _, n in args}
    if not ptr(typ):
        if typ in ("GLfloat", "GLclampf", "float"):
            return f"buf_f32(&in, {name});"
        return f"buf_u64(&in, (uint64_t)(uintptr_t){name});"
    if name == "attrib_list":
        return f"pack_attrib(&in, (const int *){name});"
    if "const*" in typ.replace(" ", "") or "const * *" in typ or typ.count("*") >= 2 and "const" in typ:
        count = "count" if "count" in argn else "uniformCount"
        return f"pack_strings(&in, {count}, (const char *const *){name});"
    if typ.strip() in ("const GLchar *", "const char *"):
        if fn in ("glObjectLabel", "glObjectPtrLabel", "glPushDebugGroup", "glDebugMessageInsert") and "length" in argn:
            return f"pack_maybe_len(&in, {name}, length);"
        return f"pack_cstr(&in, {name});"
    if name == "length" and "GLint" in typ:
        return f"pack_i32s(&in, count, {name});"
    if fn in OFFSET_PTR and name == OFFSET_PTR[fn]:
        return f"buf_u64(&in, (uint64_t)(uintptr_t){name});"
    if fn in ("glVertexAttribPointer", "glVertexAttribIPointer") and name == "pointer":
        return f"buf_u64(&in, {name} ? (uint64_t)(uintptr_t){name} : UINT64_MAX);"
    if (fn, name) in (("glDebugMessageCallback", "userParam"), ("glGetObjectPtrLabel", "ptr"), ("glObjectPtrLabel", "ptr")):
        return f"buf_u64(&in, {name} ? (uint64_t)(uintptr_t){name} : UINT64_MAX);"
    if is_const_ptr(typ):
        return f"pack_counted_in(&in, {name}, {guest_in_bytes(fn, name, argn)});"
    return f"buf_u64(&in, {name} ? 1 : 0);"


def guest_in_bytes(fn, name, argn):
    if fn in ("glBufferData", "glBufferSubData", "glProgramBinary"):
        return "size" if fn != "glProgramBinary" else "length"
    if fn == "glShaderBinary":
        return "length"
    if fn.startswith("glCompressedTex"):
        return "imageSize"
    if fn in ("glTexImage2D", "glTexSubImage2D"):
        return "pixel_bytes(width, height, 1, format, type)"
    if fn in ("glTexImage3D", "glTexSubImage3D"):
        return "pixel_bytes(width, height, depth, format, type)"
    if fn.startswith("glUniform") or fn.startswith("glProgramUniform"):
        return uniform_bytes(fn)
    if fn in ("glClearBufferfv",):
        return "16"
    if fn in ("glClearBufferiv", "glClearBufferuiv"):
        return "16"
    if fn.startswith("glVertexAttrib") and fn.endswith("fv"):
        n = fn[len("glVertexAttrib")]
        return str(int(n[0]) * 4)
    if fn.startswith("glVertexAttribI"):
        return "16"
    if fn in ("glDeleteBuffers", "glDeleteFramebuffers", "glDeleteProgramPipelines", "glDeleteQueries",
              "glDeleteRenderbuffers", "glDeleteTextures", "glDeleteTransformFeedbacks", "glDeleteVertexArrays"):
        return "n * 4"
    if fn == "glDeleteSamplers":
        return "count * 4"
    if fn in ("glDrawBuffers", "glInvalidateFramebuffer", "glInvalidateSubFramebuffer"):
        return ("n" if fn == "glDrawBuffers" else "numAttachments") + " * 4"
    if fn == "glGetActiveUniformsiv":
        return "uniformCount * 4"
    if fn == "glGetProgramResourceiv" and name == "props":
        return "propCount * 4"
    if fn == "glDebugMessageControl":
        return "count > 0 ? count * 4 : 0"
    if fn in ("glTexParameterfv", "glTexParameteriv", "glTexParameterIiv", "glTexParameterIuiv",
              "glSamplerParameterfv", "glSamplerParameteriv", "glSamplerParameterIiv", "glSamplerParameterIuiv"):
        return "16"
    return "0"


def uniform_bytes(fn):
    # count * components * 4
    base = fn
    matrix = {
        "Matrix2fv": 4, "Matrix3fv": 9, "Matrix4fv": 16,
        "Matrix2x3fv": 6, "Matrix3x2fv": 6, "Matrix2x4fv": 8, "Matrix4x2fv": 8,
        "Matrix3x4fv": 12, "Matrix4x3fv": 12,
    }
    for key, n in matrix.items():
        if key in base:
            return f"count * {n} * 4"
    for n in "1234":
        if f"Uniform{n}" in base:
            return f"count * {n} * 4"
    return "count * 4"


def guest_take_out(fn, typ, name, args):
    if fn == "glMapBufferRange":
        return "(void)0;"
    nbytes = guest_out_bytes(fn, name)
    return f"take_out(&out, {name}, {nbytes});"


def guest_out_bytes(fn, name):
    if name in ("major", "minor", "num_config", "value", "length", "count"):
        return f"{name} ? sizeof(*{name}) : 0"
    if fn in ("glGenBuffers", "glGenFramebuffers", "glGenProgramPipelines", "glGenQueries",
              "glGenRenderbuffers", "glGenTextures", "glGenTransformFeedbacks", "glGenVertexArrays"):
        return "n * 4"
    if fn == "glGenSamplers":
        return "count * 4"
    if fn in ("glGetActiveAttrib", "glGetActiveUniform", "glGetActiveUniformBlockName", "glGetObjectLabel",
              "glGetProgramInfoLog", "glGetProgramPipelineInfoLog", "glGetProgramResourceName",
              "glGetShaderInfoLog", "glGetShaderSource", "glGetTransformFeedbackVarying"):
        return "bufSize"
    if fn == "glGetProgramBinary" and name == "binary":
        return "bufSize"
    if fn in ("glReadPixels", "glReadnPixels"):
        return "pixel_bytes(width, height, 1, format, type)"
    if fn == "glChooseConfig" and name == "configs":
        return "configs ? config_size * sizeof(EGLConfig) : 0"
    if fn == "glGetConfigs" or fn == "eglGetConfigs":
        return "configs ? config_size * sizeof(EGLConfig) : 0" if name == "configs" else "num_config ? sizeof(*num_config) : 0"
    if fn == "glGetShaderPrecisionFormat":
        return "8" if name == "range" else "4"
    if fn == "glGetDebugMessageLog":
        if name == "messageLog":
            return "bufSize"
        if name == "count":
            return "0"
        return "count * 4"
    if fn in ("glGetnUniformfv", "glGetnUniformiv", "glGetnUniformuiv"):
        return "bufSize"
    if fn == "glGetProgramResourceiv" and name == "params":
        return "bufSize * 4"
    if fn == "glGetActiveUniformsiv":
        return "uniformCount * 4"
    if fn == "glGetAttachedShaders" and name == "shaders":
        return "maxCount * 4"
    if fn == "glGetUniformIndices":
        return "uniformCount * 4"
    if fn == "glGetSynciv":
        return "count * 4"
    if fn == "glGetInternalformativ":
        return "count * 4"
    # single query results: copy whatever the host returned, bounded by a safe max the caller owns.
    # The host returns the exact byte count in the blob header; take_out copies that many.
    return "64"


OFFSET_PTR = {
    "glDrawElements": "indices",
    "glDrawElementsBaseVertex": "indices",
    "glDrawElementsIndirect": "indirect",
    "glDrawElementsInstanced": "indices",
    "glDrawElementsInstancedBaseVertex": "indices",
    "glDrawRangeElements": "indices",
    "glDrawRangeElementsBaseVertex": "indices",
    "glDrawArraysIndirect": "indirect",
}


def emit_host(op, name, ret, args):
    lines = [f"static void host_{name}(Buf *in, Buf *out) {{"]
    for typ, n in args:
        if not ptr(typ):
            if typ in ("GLfloat", "GLclampf", "float"):
                lines.append(f"    {typ} {n} = buf_get_f32(in);")
            else:
                lines.append(f"    {typ} {n} = ({typ})buf_get_u64(in);")
        else:
            lines.append(f"    {typ} {n} = NULL;")
            lines.append("    " + host_load(name, typ, n, args))
    # allocate outputs
    for typ, n in args:
        if ptr(typ) and not is_const_ptr(typ):
            lines.append(f"    if ({n}_present) {n} = calloc(1, 65536);")
    call = ", ".join(n for _, n in args)
    if name in ("glDrawArrays", "glDrawElements"):
        lines.append("    if(!logged_first_draw_state){")
        lines.append("        logged_first_draw_state=1;")
        lines.append("        log_first_draw_state(\"before\");")
        lines.append("    }")
    lines.extend(host_call(name, ret, call, args))
    if name == "glClear":
        lines.append("    count_clear++;")
    elif name == "glDrawArrays":
        lines.append("    count_draw_arrays++;")
        lines.append("    if(!logged_draw_framebuffer){")
        lines.append("        GLint fb=0; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);")
        lines.append("        logged_draw_framebuffer=1;")
        lines.append("        fprintf(stderr, \"gl-host: framebuffer at first draw %d\\n\", fb);")
        lines.append("    }")
        lines.append("    if(logged_first_draw_state==1){")
        lines.append("        logged_first_draw_state=2;")
        lines.append("        fprintf(stderr, \"gl-host: first-draw state after error=0x%x\\n\", drain_gl_error());")
        lines.append("    }")
    elif name == "glDrawElements":
        lines.append("    count_draw_elements++;")
        lines.append("    if(logged_first_draw_state==1){")
        lines.append("        logged_first_draw_state=2;")
        lines.append("        fprintf(stderr, \"gl-host: first-draw state after error=0x%x\\n\", drain_gl_error());")
        lines.append("    }")
    elif name in ("glDrawArraysIndirect", "glDrawArraysInstanced", "glDrawElementsBaseVertex", "glDrawElementsIndirect", "glDrawElementsInstanced", "glDrawElementsInstancedBaseVertex", "glDrawRangeElements", "glDrawRangeElementsBaseVertex"):
        lines.append("    count_draw_other++;")
    elif name in ("glTexImage2D", "glTexImage3D", "glTexSubImage2D", "glTexSubImage3D", "glCompressedTexImage2D", "glCompressedTexImage3D", "glCompressedTexSubImage2D", "glCompressedTexSubImage3D"):
        lines.append("    count_tex_upload++;")
    if name == "glViewport":
        lines.append("    if(!logged_viewport){")
        lines.append("        logged_viewport=1;")
        lines.append("        fprintf(stderr, \"gl-host: first viewport %d %d %d %d\\n\", x, y, width, height);")
        lines.append("    } else {")
        lines.append("        fprintf(stderr, \"gl-host: viewport %d %d %d %d\\n\", x, y, width, height);")
        lines.append("    }")
    elif name == "glClearColor":
        lines.append("    if(!logged_clear_color){")
        lines.append("        logged_clear_color=1;")
        lines.append("        fprintf(stderr, \"gl-host: first clearColor %f %f %f %f\\n\", red, green, blue, alpha);")
        lines.append("    }")
    elif name == "glBindFramebuffer":
        lines.append("    if(!logged_framebuffer){")
        lines.append("        logged_framebuffer=1;")
        lines.append("        fprintf(stderr, \"gl-host: first bindFramebuffer target=0x%x framebuffer=%u\\n\", target, framebuffer);")
        lines.append("    }")
    for typ, n in args:
        if ptr(typ) and not is_const_ptr(typ):
            lines.append(f"    pack_bytes(out, {n}, {n} ? {host_out_bytes(name, n, args)} : 0);")
            lines.append(f"    free({n});")
        elif ptr(typ) and not ((fn in OFFSET_PTR and n == OFFSET_PTR[fn]) or (fn in ("glVertexAttribPointer", "glVertexAttribIPointer") and n == "pointer") or (fn, n) in (("glDebugMessageCallback", "userParam"), ("glGetObjectPtrLabel", "ptr"), ("glObjectPtrLabel", "ptr"))):
            lines.append(f"    free((void *){n});")
    lines.append("}")
    # The calloc size helper is inlined poorly above. Host functions are rewritten below if needed.
    return "\n".join(lines) + "\n"


def host_out_bytes(fn, name, args):
    if name in ("major", "minor", "num_config", "value", "length", "count"):
        return f"sizeof(*{name})"
    if fn.startswith("glGen") and name in ("buffers", "framebuffers", "pipelines", "ids", "renderbuffers", "samplers", "textures", "arrays"):
        count = "count" if any(n == "count" for _, n in args) else "n"
        return f"(size_t){count} * 4"
    if name in ("name", "infoLog", "source", "label", "uniformBlockName", "binary", "messageLog"):
        return "bufSize"
    if fn in ("glReadPixels", "glReadnPixels") and name in ("pixels", "data"):
        return "65536"
    if name == "configs":
        return "(size_t)config_size * sizeof(EGLConfig)"
    if name == "range":
        return "8"
    if name == "precision":
        return "4"
    if name in ("params", "data", "val", "values", "shaders", "uniformIndices"):
        return "256"
    return "64"


def host_load(fn, typ, name, args):
    argn = {n for _, n in args}
    if name == "attrib_list":
        return f"{name} = unpack_attrib(in);"
    if typ.count("*") >= 2 and "const" in typ:
        return f"{name} = (void *)unpack_strings(in);"
    if typ.strip() in ("const GLchar *", "const char *"):
        return f"{name} = unpack_cstr(in);"
    if name == "length" and "const GLint" in typ:
        return f"{name} = unpack_i32s(in);"
    if fn in OFFSET_PTR and name == OFFSET_PTR[fn]:
        return f"{name} = guest_ptr(in);"
    if fn in ("glVertexAttribPointer", "glVertexAttribIPointer") and name == "pointer":
        return f"{name} = guest_ptr(in);"
    if (fn, name) in (("glDebugMessageCallback", "userParam"), ("glGetObjectPtrLabel", "ptr"), ("glObjectPtrLabel", "ptr")):
        return f"{name} = guest_ptr(in);"
    if is_const_ptr(typ):
        return f"{name} = unpack_blob(in);"
    return f"int {name}_present = buf_get_u64(in) != 0;"


def host_call(name, ret, call, args):
    if name == "eglGetDisplay":
        return [
            "    host_dpy = mesa_display();",
            "    buf_u64(out, (uint64_t)(uintptr_t)host_dpy);",
        ]
    if name == "eglGetPlatformDisplay":
        return [
            "    host_dpy = mesa_display();",
            "    buf_u64(out, (uint64_t)(uintptr_t)host_dpy);",
        ]
    if name == "eglCreateWindowSurface" or name == "eglCreatePlatformWindowSurface":
        return [
            "    ensure_window();",
            f"    EGLSurface result = eglCreateWindowSurface(dpy, config, (EGLNativeWindowType)xwin, (const EGLint *)attrib_list);",
            "    buf_u64(out, (uint64_t)(uintptr_t)result);",
        ]
    if name == "eglSwapBuffers":
        return [
            "    log_pre_swap_color(surface);",
            "    EGLBoolean result = eglSwapBuffers(dpy, surface);",
            "    write_ppm(surface);",
            "    count_swap++;",
            "    log_gl_counts();",
            "    buf_u64(out, (uint64_t)result);",
        ]
    lines = []
    if ret == "void":
        lines.append(f"    {name}({call});")
    elif name in ("eglQueryString", "glGetString", "glGetStringi"):
        lines.append(f"    const char *result = (const char *){name}({call});")
        lines.append("    pack_cstr(out, result);")
    elif name == "glMapBufferRange":
        lines.append(f"    void *mapped = {name}({call});")
        lines.append("    pack_bytes(out, mapped, mapped ? (size_t)length : 0);")
    elif ptr(ret):
        lines.append(f"    void *result = (void *){name}({call});")
        lines.append("    buf_u64(out, (uint64_t)(uintptr_t)result);")
    else:
        lines.append(f"    {ret} result = {name}({call});")
        lines.append("    buf_u64(out, (uint64_t)(uintptr_t)result);")
    return lines


def emit_procaddr(rows):
    lines = [
        "__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *procname) {",
        "    if (!procname) return 0;",
    ]
    for _, name, _, _ in rows:
        lines.append(f'    if (strcmp(procname, "{name}") == 0) return (__eglMustCastToProperFunctionPointerType){name};')
    lines += ["    return 0;", "}"]
    return "\n".join(lines) + "\n"


def emit_register(rows):
    lines = ["static void register_all(void) {"]
    for op, name, _, _ in rows:
        if name == "eglGetProcAddress":
            continue
        lines.append(f"    table[{op}] = host_{name};")
    lines.append("}")
    return "\n".join(lines) + "\n"


GUEST_HEAD = r'''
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
'''

HOST_HEAD = r'''
#define GL_GLEXT_PROTOTYPES
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <X11/Xlib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
typedef struct { unsigned char *data; size_t len, cap, off; } Buf;
static Display *xdpy; static Window xwin; static EGLDisplay host_dpy; static int window_ready;
static unsigned long count_clear, count_draw_arrays, count_draw_elements, count_draw_other, count_tex_upload, count_swap;
static int logged_viewport, logged_clear_color, logged_framebuffer, logged_draw_framebuffer;
static int logged_pre_swap_color;
static int logged_first_draw_state;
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
    xwin=XCreateSimpleWindow(xdpy, RootWindow(xdpy,screen), 0, 0, 1280, 640, 0, BlackPixel(xdpy,screen), BlackPixel(xdpy,screen));
    XStoreName(xdpy, xwin, "moi3-hmi-gl");
    XMapWindow(xdpy, xwin); XFlush(xdpy); window_ready=1;
    fprintf(stderr,"gl-host: mapped X window 1280x640\n");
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
'''

HOST_TAIL = r'''
static int read_all(int fd, void *p, size_t n){ unsigned char *c=p; while(n){ ssize_t r=read(fd,c,n); if(r<=0) return -1; c+=r; n-=(size_t)r;} return 0; }
static int write_all(int fd, const void *p, size_t n){ const unsigned char *c=p; while(n){ ssize_t w=write(fd,c,n); if(w<=0) return -1; c+=w; n-=(size_t)w;} return 0; }
int main(void){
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
        if(read_all(fd, hdr, 8)) break;
        Buf in, out; buf_init(&in); buf_init(&out);
        if(hdr[1]){ buf_need(&in, hdr[1]); in.len=hdr[1]; if(read_all(fd, in.data, hdr[1])) break; }
        uint32_t status=1;
        if(hdr[0]<512 && table[hdr[0]]){ table[hdr[0]](&in, &out); status=0; }
        else fprintf(stderr, "gl-host: unknown op %u\n", hdr[0]);
        uint32_t rh[2]={status, (uint32_t)out.len};
        if(write_all(fd, rh, 8) || write_all(fd, out.data, out.len)) break;
        buf_free(&in); buf_free(&out);
    }
    log_gl_counts();
    return 0;
}
'''


if __name__ == "__main__":
    main()
