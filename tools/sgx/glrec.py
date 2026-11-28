#!/usr/bin/env python3
"""Run the vendor EGL/GLES2 stack for the watch's SGX530 under Unicorn, against a
fake pvrsrvkm, and record the GPU memory and commands it produces.

Usage: glrec.py [--out DIR] [--shift N] SCENARIO...
Scenarios: see SCENARIOS below
See README.md.
"""

import argparse
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import armproc  # noqa: E402
import glenv  # noqa: E402
import pvrkm  # noqa: E402
from srvinit_emu import HEAPS  # noqa: E402

WORKTREE = os.path.normpath(os.path.join(HERE, "..", ".."))
SYSTEM = os.path.normpath(
    os.path.join(WORKTREE, "..", "minnow", "dump", "extracted_data", "system")
)
INIT_DIR = os.path.join(WORKTREE, "build", "sgx", "init")
EGL = "/system/lib/egl/libEGL_POWERVR_SGX530_125.so"
GLES = "/system/lib/egl/libGLESv2_POWERVR_SGX530_125.so"
NEEDED = ["libc.so", EGL, GLES, "libhardware.so", "libpvrANDROID_WSEGL.so"]

VS = "attribute vec2 p; attribute vec4 c; varying lowp vec4 v; void main(){ v=c; gl_Position=vec4(p,0.,1.); }"
FS = "varying lowp vec4 v; void main(){ gl_FragColor=v; }"
VS_TEX = "attribute vec2 p; attribute vec2 t; varying mediump vec2 u; void main(){ u=t; gl_Position=vec4(p,0.,1.); }"
FS_TEX = "uniform sampler2D s; varying mediump vec2 u; void main(){ gl_FragColor=texture2D(s,u); }"
FS_ALPHA = "uniform sampler2D s; uniform lowp float a; varying mediump vec2 u; void main(){ gl_FragColor=texture2D(s,u)*a; }"
VS_TEXC = (
    "attribute vec2 p; attribute vec2 t; attribute vec4 c; varying mediump vec2 u; varying lowp vec4 v; "
    "void main(){ u=t; v=c; gl_Position=vec4(p,0.,1.); }"
)
FS_TEXC = "uniform sampler2D s; varying mediump vec2 u; varying lowp vec4 v; void main(){ gl_FragColor=texture2D(s,u)*v; }"
FS_A8 = (
    "uniform sampler2D s; uniform lowp vec4 c; varying mediump vec2 u; "
    "void main(){ gl_FragColor=c*texture2D(s,u).a; }"
)


def f32(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


class Session:
    """One emulated process with the fake kernel, and helpers to call the GL stack."""

    def __init__(self, outdir, shift=0, verbose=False, fill=0, general_gap=0, transfer=False):
        self.outdir = outdir
        self.lay = armproc.Layout(shift)
        self.proc = armproc.Proc(
            SYSTEM, self.lay, logfn=(lambda t: print(t[:300], file=sys.stderr)) if verbose else None
        )
        self.kernel = pvrkm.FakeKernel(INIT_DIR, self.proc, shift, fill, general_gap)
        self.proc.add_device("/dev/pvrsrvkm", self.kernel)
        self.proc.start(NEEDED)
        self.arena = glenv.Arena(self.proc)
        self.hal = glenv.install_hardware(self.proc, self.arena, transfer)
        self.hal.kernel = self.kernel
        self.wsegl = glenv.install_wsegl(self.proc, self.arena, [1, 2, 0, 0, 0, 0, 0, 0, 0])
        self.kernel.snapshot_hook = self.snapshot
        self.snapdirs = []
        self.verbose = verbose
        self.gl_errors = []

    # --- snapshots
    def snapshot(self, tag, kernel, name=None):
        name = name or "kick%02d" % (len(kernel.kicks) - 1)
        d = os.path.join(self.outdir, "%s_%s" % (name, tag))
        os.makedirs(d, exist_ok=True)
        files = {}
        for a in kernel.live:
            name = "alloc_%03d.bin" % a.index
            with open(os.path.join(d, name), "wb") as f:
                f.write(kernel.read(a))
            files[a.index] = name
        return {"dir": os.path.basename(d), "files": files}

    # --- calling
    def e(self, name, *args):
        return self.proc.call(self.proc.sym(EGL, name), list(args))

    def g(self, name, *args):
        return self.proc.call(self.proc.sym(GLES, name), list(args))

    def put(self, data, align=16):
        a = self.arena.alloc(len(data), align)
        self.proc.write(a, data)
        return a

    def put_big(self, data):
        """Large host data (texture images) in a separate harness arena, made on first use so the
        small arena (and every guest address in the older scenarios) is unchanged."""
        if getattr(self, "big_arena", None) is None:
            self.big_arena = glenv.Arena(self.proc, 0x400000)
        a = self.big_arena.alloc(len(data), 16)
        self.proc.write(a, data)
        return a

    def cstr(self, s):
        return self.arena.cstr(s)

    def words(self, *w):
        return self.put(struct.pack("<%dI" % len(w), *w))

    def floats(self, *x):
        return self.put(struct.pack("<%df" % len(x), *x))

    def out32(self):
        return self.arena.alloc(4, 4)

    def u32(self, a):
        return self.proc.u32(a)


def setup_egl(s, width=320, height=320):
    info = {}
    d = s.e("eglGetDisplay", 0)
    assert s.e("eglInitialize", d, 0, 0) == 1, "eglInitialize failed"
    assert s.e("eglBindAPI", 0x30A0) == 1
    cfg, n = s.out32(), s.out32()
    attrs = s.words(0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3033, 1, 0x3040, 4, 0x3038)
    assert s.e("eglChooseConfig", d, attrs, cfg, 1, n) == 1 and s.u32(n) == 1, "eglChooseConfig"
    cfg = s.u32(cfg)
    q = s.out32()
    info["config"] = {}
    for nm, at in (
        ("EGL_BUFFER_SIZE", 0x3020),
        ("EGL_ALPHA_SIZE", 0x3021),
        ("EGL_BLUE_SIZE", 0x3022),
        ("EGL_GREEN_SIZE", 0x3023),
        ("EGL_RED_SIZE", 0x3024),
        ("EGL_DEPTH_SIZE", 0x3025),
        ("EGL_STENCIL_SIZE", 0x3026),
        ("EGL_SURFACE_TYPE", 0x3033),
        ("EGL_RENDERABLE_TYPE", 0x3040),
        ("EGL_CONFIG_ID", 0x3028),
    ):
        s.e("eglGetConfigAttrib", d, cfg, at, q)
        info["config"][nm] = s.u32(q)
    surf = s.e("eglCreatePbufferSurface", d, cfg, s.words(0x3057, width, 0x3056, height, 0x3038))
    assert surf, "eglCreatePbufferSurface: error 0x%x" % s.e("eglGetError")
    ctx = s.e("eglCreateContext", d, cfg, 0, s.words(0x3098, 2, 0x3038))
    assert ctx, "eglCreateContext: error 0x%x" % s.e("eglGetError")
    assert s.e("eglMakeCurrent", d, surf, surf, ctx) == 1, "eglMakeCurrent: error 0x%x" % s.e(
        "eglGetError"
    )
    info.update(display=d, surface=surf, context=ctx)
    s.egl_info = {"config": info["config"], "pbuffer": [width, height]}
    return info


def build_program(s, vs, fs, attribs):
    prog = s.g("glCreateProgram")
    for kind, src in ((0x8B31, vs), (0x8B30, fs)):
        sh = s.g("glCreateShader", kind)
        s.g("glShaderSource", sh, 1, s.words(s.cstr(src)), 0)
        s.g("glCompileShader", sh)
        ok = s.out32()
        s.g("glGetShaderiv", sh, 0x8B81, ok)
        if s.u32(ok) != 1:
            buf, ln = s.arena.alloc(1024, 4), s.out32()
            s.g("glGetShaderInfoLog", sh, 1024, ln, buf)
            raise RuntimeError(
                "shader compile failed: %r (glGetError 0x%x)"
                % (s.proc.read(buf, s.u32(ln)), s.g("glGetError"))
            )
        s.g("glAttachShader", prog, sh)
    for i, nm in enumerate(attribs):
        s.g("glBindAttribLocation", prog, i, s.cstr(nm))
    s.g("glLinkProgram", prog)
    ok = s.out32()
    s.g("glGetProgramiv", prog, 0x8B82, ok)
    assert s.u32(ok) == 1, "program link failed"
    s.g("glUseProgram", prog)
    return prog


TRI_VERTS = [
    (-0.8, -0.8, 1.0, 0.0, 0.0, 1.0),
    (0.8, -0.8, 0.0, 1.0, 0.0, 1.0),
    (0.0, 0.8, 0.0, 0.0, 1.0, 1.0),
]
TRI_TWO = TRI_VERTS + [
    (-0.8, 0.8, 1.0, 1.0, 0.0, 1.0),
    (-0.4, 0.8, 1.0, 1.0, 0.0, 1.0),
    (-0.8, 0.4, 1.0, 1.0, 0.0, 1.0),
]
TRI_MOVED = [
    (-0.6, -0.8, 1.0, 0.0, 0.0, 1.0),
    (0.8, -0.6, 0.0, 1.0, 0.0, 1.0),
    (0.2, 0.8, 0.0, 0.0, 1.0, 1.0),
]


def tri_scene(
    s,
    verts=TRI_VERTS,
    clear=(0.25, 0.5, 0.75, 1.0),
    blend=False,
    indexed=False,
    frames=1,
    swap=False,
    readback=False,
    read_each=False,
):
    egl = setup_egl(s)
    build_program(s, VS, FS, ["p", "c"])
    vbo = s.out32()
    s.g("glGenBuffers", 1, vbo)
    s.g("glBindBuffer", 0x8892, s.u32(vbo))
    flat = [x for v in verts for x in v]
    s.g("glBufferData", 0x8892, 4 * len(flat), s.floats(*flat), 0x88E4)
    if indexed:
        ibo = s.out32()
        s.g("glGenBuffers", 1, ibo)
        s.g("glBindBuffer", 0x8893, s.u32(ibo))
        s.g("glBufferData", 0x8893, 6, s.put(struct.pack("<3H", 0, 1, 2)), 0x88E4)
    s.g("glEnableVertexAttribArray", 0)
    s.g("glEnableVertexAttribArray", 1)
    s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 24, 0)
    s.g("glVertexAttribPointer", 1, 4, 0x1406, 0, 24, 8)
    s.g("glViewport", 0, 0, 320, 320)
    if blend:
        s.g("glEnable", 0x0BE2)
        s.g("glBlendFunc", 1, 0x0303)
    for _ in range(frames):
        s.g("glClearColor", *[f32(c) for c in clear])
        s.g("glClear", 0x4000)
        if indexed:
            s.g("glDrawElements", 4, 3, 0x1403, 0)
        else:
            s.g("glDrawArrays", 4, 0, len(verts))
        s.g("glFinish")
        if read_each:
            s.g("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, s.arena.alloc(16, 4))
    if readback:
        s.g("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, s.arena.alloc(16, 4))
    if swap:
        r = s.e("eglSwapBuffers", egl["display"], egl["surface"])
        assert r == 1, "eglSwapBuffers failed: error 0x%x" % s.e("eglGetError")


QUAD_VERTS = [
    (-0.8, -0.8, 0.0, 0.0),
    (0.8, -0.8, 1.0, 0.0),
    (-0.8, 0.8, 0.0, 1.0),
    (-0.8, 0.8, 0.0, 1.0),
    (0.8, -0.8, 1.0, 0.0),
    (0.8, 0.8, 1.0, 1.0),
]
GL_RGBA, GL_ALPHA = 0x1908, 0x1906


def tex_pixels(size, fmt, variant=0):
    """Texture contents: a gradient with a coarse checker in alpha.  `variant` changes every pixel.
    `size` is N or (width, height)."""
    w, h = size if isinstance(size, tuple) else (size, size)
    if fmt == GL_ALPHA:
        return bytes(((x * 7 + y * 3 + variant * 90) & 255) for y in range(h) for x in range(w))
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            row += bytes(
                [
                    (x * 8 + variant * 64) & 255,
                    (y * 8) & 255,
                    ((x + y) * 4) & 255,
                    255 if (x // 4 + y // 4) % 2 else 128,
                ]
            )
        rows.append(bytes(row))
    return b"".join(rows)


def quad_scene(
    s, size=32, fmt=GL_RGBA, fs=FS_TEX, filt=0x2600, uniforms=(), moved=None, readback=False
):
    """Textured quad (two triangles) on the cleared 320x320 pbuffer.  `uniforms` is a list of
    (name, floats) set with glUniform1f / glUniform4f.  `moved` draws the quad a second time with other
    texture contents: "reupload" uploads them into the same texture object (glTexImage2D again),
    "object" into a second texture object that is bound for the second draw, "none" draws again without
    changing anything."""
    setup_egl(s)
    prog = build_program(s, VS_TEX, fs, ["p", "t"])
    vbo = s.out32()
    s.g("glGenBuffers", 1, vbo)
    s.g("glBindBuffer", 0x8892, s.u32(vbo))
    flat = [x for v in QUAD_VERTS for x in v]
    s.g("glBufferData", 0x8892, 4 * len(flat), s.floats(*flat), 0x88E4)
    s.g("glEnableVertexAttribArray", 0)
    s.g("glEnableVertexAttribArray", 1)
    s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 16, 0)
    s.g("glVertexAttribPointer", 1, 2, 0x1406, 0, 16, 8)
    s.g("glPixelStorei", 0x0CF5, 1)
    s.g("glActiveTexture", 0x84C0)

    def upload(variant, new_object):
        if new_object:
            tex = s.out32()
            s.g("glGenTextures", 1, tex)
            s.g("glBindTexture", 0x0DE1, s.u32(tex))
        w, h = size if isinstance(size, tuple) else (size, size)
        s.g(
            "glTexImage2D",
            0x0DE1,
            0,
            fmt,
            w,
            h,
            0,
            fmt,
            0x1401,
            s.put_big(tex_pixels(size, fmt, variant)),
        )
        if new_object:
            s.g("glTexParameteri", 0x0DE1, 0x2801, filt)
            s.g("glTexParameteri", 0x0DE1, 0x2800, filt)
            s.g("glTexParameteri", 0x0DE1, 0x2802, 0x812F)
            s.g("glTexParameteri", 0x0DE1, 0x2803, 0x812F)

    upload(0, True)
    s.g("glUniform1i", s.g("glGetUniformLocation", prog, s.cstr("s")), 0)
    for name, vals in uniforms:
        loc = s.g("glGetUniformLocation", prog, s.cstr(name))
        if len(vals) == 1:
            s.g("glUniform1f", loc, f32(vals[0]))
        else:
            s.g("glUniform4f", loc, *[f32(v) for v in vals])
    s.g("glViewport", 0, 0, 320, 320)
    s.g("glEnable", 0x0BE2)
    s.g("glBlendFunc", 1, 0x0303)
    s.g("glClearColor", f32(0.25), f32(0.5), f32(0.75), f32(1.0))
    s.g("glClear", 0x4000)
    s.g("glDrawArrays", 4, 0, 6)
    if moved:
        if moved != "none":
            upload(1, moved == "object")
        s.g("glDrawArrays", 4, 0, 6)
    s.g("glFinish")
    if readback:
        s.g("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, s.arena.alloc(16, 4))


# --- firmware-shaped scenes: many triangles, several draws per frame (mesh_*, mix_*)
def mesh_vertices(ntri=172):
    """The background: ntri flat-coloured triangles on a jittered grid, 3 vertices each {x, y, r, g, b, a}."""
    seed = [12345]

    def rnd():
        seed[0] = (seed[0] * 1103515245 + 12345) & 0x7FFFFFFF
        return (seed[0] >> 8) / float(1 << 23)  # 0 .. 1

    cols, rows = 10, 9
    pts = [
        [
            (
                -1.0 + 2.0 * (i + 0.5 * (rnd() - 0.5) * (0 < i < cols)) / cols,
                -1.0 + 2.0 * (j + 0.5 * (rnd() - 0.5) * (0 < j < rows)) / rows,
            )
            for i in range(cols + 1)
        ]
        for j in range(rows + 1)
    ]
    tris = []
    for j in range(rows):
        for i in range(cols):
            a, b, c, d = pts[j][i], pts[j][i + 1], pts[j + 1][i], pts[j + 1][i + 1]
            tris += [(a, b, c), (b, d, c)]
    out = []
    for t in tris[:ntri]:
        col = (
            round(rnd() * 255) / 255.0,
            round(rnd() * 255) / 255.0,
            round(rnd() * 255) / 255.0,
            1.0,
        )
        out += [(x, y) + col for x, y in t]
    return out


def px_clip(x, y):
    return (-1.0 + 2.0 * x / 320.0, 1.0 - 2.0 * y / 320.0)


def band_quad(y0, y1):
    """Textured quad covering rows y0..y1 of the 320x320 target, sampling the same rows of a layer texture."""

    def v(x, y):
        return px_clip(x, y) + (x / 320.0, y / 320.0)

    a, b, c, d = v(0, y0), v(320, y0), v(0, y1), v(320, y1)
    return [a, b, c, c, b, d]


def round_panel(segments=64, cx=160.0, cy=160.0, r=150.0):
    """A triangle fan as a triangle list: segments x (centre, edge i, edge i+1)."""
    import math

    def v(x, y):
        return px_clip(x, y) + (x / 320.0, y / 320.0)

    out = []
    for i in range(segments):
        a0, a1 = 2 * math.pi * i / segments, 2 * math.pi * (i + 1) / segments
        out += [
            v(cx, cy),
            v(cx + r * math.cos(a0), cy + r * math.sin(a0)),
            v(cx + r * math.cos(a1), cy + r * math.sin(a1)),
        ]
    return out


def mesh_scene(s, ntri=172, draw_tri=None, extra_buffer=False, readback=True):
    """The background alone: one draw of `draw_tri` (default all) of `ntri` flat triangles from one VBO."""
    setup_egl(s)
    build_program(s, VS, FS, ["p", "c"])
    if extra_buffer:
        eb = s.out32()
        s.g("glGenBuffers", 1, eb)
        s.g("glBindBuffer", 0x8892, s.u32(eb))
        s.g(
            "glBufferData",
            0x8892,
            65536,
            s.put_big(bytes((i * 7) & 255 for i in range(65536))),
            0x88E4,
        )
    vbo = s.out32()
    s.g("glGenBuffers", 1, vbo)
    s.g("glBindBuffer", 0x8892, s.u32(vbo))
    verts = mesh_vertices(ntri)
    flat = [x for v in verts for x in v]
    s.g(
        "glBufferData",
        0x8892,
        4 * len(flat),
        s.put_big(struct.pack("<%df" % len(flat), *flat)),
        0x88E4,
    )
    s.g("glEnableVertexAttribArray", 0)
    s.g("glEnableVertexAttribArray", 1)
    s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 24, 0)
    s.g("glVertexAttribPointer", 1, 4, 0x1406, 0, 24, 8)
    s.g("glViewport", 0, 0, 320, 320)
    s.g("glClearColor", f32(0.25), f32(0.5), f32(0.75), f32(1.0))
    s.g("glClear", 0x4000)
    s.g("glDrawArrays", 4, 0, 3 * (draw_tri if draw_tri is not None else ntri))
    s.g("glFinish")
    if readback:
        s.g("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, s.arena.alloc(16, 4))


def colour_quad(y0, y1, cols):
    """band_quad with a colour per vertex: {x, y, u, v, r, g, b, a}, cols the four corners' colours."""
    q = band_quad(y0, y1)
    a, b, c, d = cols
    return [q[0] + a, q[1] + b, q[2] + c, q[3] + c, q[4] + b, q[5] + d]


COLOURS = {
    "C": ((1.0, 0.5, 0.25, 1.0),) * 4,
    "C2": ((0.25, 0.5, 1.0, 0.5),) * 4,
    "C3": ((1.0, 0.0, 0.0, 1.0), (0.0, 1.0, 0.0, 1.0), (0.0, 0.0, 1.0, 1.0), (1.0, 1.0, 1.0, 0.5)),
}


def mix_scene(
    s,
    draws=("mesh", "A", "B", "P"),
    alpha_b=0.5,
    tex_b="TB",
    tex_b2=None,
    frames=1,
    reuse_uniform=False,
    colour=False,
    colours=COLOURS,
):
    """The firmware's frame: the mesh (flat program, blending off), then textured draws with the alpha
    program and premultiplied blending: A = band 0..80 with texture TA, alpha 1.0; B = band 80..160 with tex_b,
    alpha_b; B2 = band 160..240 like B; P = 64-segment round panel with TA, alpha 0.75.  Every variant creates
    the same objects (three textures, one VBO each for the mesh and for all textured geometry) so only the
    draws differ.  Each frame ends with glFinish + glReadPixels (a whole scene)."""
    setup_egl(s)
    flat = build_program(s, VS, FS, ["p", "c"])
    tex = build_program(s, VS_TEX, FS_ALPHA, ["p", "t"])
    s.g("glUniform1i", s.g("glGetUniformLocation", tex, s.cstr("s")), 0)
    loc_a = s.g("glGetUniformLocation", tex, s.cstr("a"))
    if colour:
        texc = build_program(s, VS_TEXC, FS_TEXC, ["p", "t", "c"])
        s.g("glUseProgram", texc)
        s.g("glUniform1i", s.g("glGetUniformLocation", texc, s.cstr("s")), 0)
        s.g("glUseProgram", tex)
    mv = [x for v in mesh_vertices(172) for x in v]
    mbo = s.out32()
    s.g("glGenBuffers", 1, mbo)
    s.g("glBindBuffer", 0x8892, s.u32(mbo))
    s.g("glBufferData", 0x8892, 4 * len(mv), s.put_big(struct.pack("<%df" % len(mv), *mv)), 0x88E4)
    geoms = {
        "A": band_quad(0, 80),
        "B": band_quad(80, 160),
        "B2": band_quad(160, 240),
        "P": round_panel(),
    }
    first, tv = {}, []
    for k in ("A", "B", "B2", "P"):
        first[k] = (len(tv), len(geoms[k]))
        tv += geoms[k]
    tf = [x for v in tv for x in v]
    if colour:
        # in the same buffer, after the textured vertices, so that no allocation moves
        cgeoms = {
            "C": colour_quad(240, 320, colours["C"]),
            "C2": colour_quad(0, 80, colours["C2"]),
            "C3": colour_quad(160, 240, colours["C3"]),
        }
        cbase = 4 * len(tf)
        cv = []
        for k in ("C", "C2", "C3"):
            first[k] = (len(cv), len(cgeoms[k]))
            cv += cgeoms[k]
        tf += [x for v in cv for x in v]
    qbo = s.out32()
    s.g("glGenBuffers", 1, qbo)
    s.g("glBindBuffer", 0x8892, s.u32(qbo))
    s.g("glBufferData", 0x8892, 4 * len(tf), s.put_big(struct.pack("<%df" % len(tf), *tf)), 0x88E4)
    s.g("glEnableVertexAttribArray", 0)
    s.g("glEnableVertexAttribArray", 1)
    s.g("glPixelStorei", 0x0CF5, 1)
    s.g("glActiveTexture", 0x84C0)
    texs = {}
    for k, variant in (("TA", 0), ("TB", 1), ("TC", 2)):
        t = s.out32()
        s.g("glGenTextures", 1, t)
        s.g("glBindTexture", 0x0DE1, s.u32(t))
        s.g(
            "glTexImage2D",
            0x0DE1,
            0,
            GL_RGBA,
            320,
            320,
            0,
            GL_RGBA,
            0x1401,
            s.put_big(tex_pixels(320, GL_RGBA, variant)),
        )
        s.g("glTexParameteri", 0x0DE1, 0x2801, 0x2600)
        s.g("glTexParameteri", 0x0DE1, 0x2800, 0x2600)
        s.g("glTexParameteri", 0x0DE1, 0x2802, 0x812F)
        s.g("glTexParameteri", 0x0DE1, 0x2803, 0x812F)
        texs[k] = s.u32(t)
    s.g("glViewport", 0, 0, 320, 320)
    s.g("glBlendFunc", 1, 0x0303)
    cur = [None]

    def use(kind):
        if cur[0] == kind:
            return
        cur[0] = kind
        if kind == "flat":
            if colour:
                s.g("glDisableVertexAttribArray", 2)
            s.g("glDisable", 0x0BE2)
            s.g("glUseProgram", flat)
            s.g("glBindBuffer", 0x8892, s.u32(mbo))
            s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 24, 0)
            s.g("glVertexAttribPointer", 1, 4, 0x1406, 0, 24, 8)
        elif kind == "texc":
            s.g("glEnable", 0x0BE2)
            s.g("glUseProgram", texc)
            s.g("glBindBuffer", 0x8892, s.u32(qbo))
            s.g("glEnableVertexAttribArray", 2)
            s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 32, cbase)
            s.g("glVertexAttribPointer", 1, 2, 0x1406, 0, 32, cbase + 8)
            s.g("glVertexAttribPointer", 2, 4, 0x1406, 0, 32, cbase + 16)
        else:
            s.g("glEnable", 0x0BE2)
            s.g("glUseProgram", tex)
            s.g("glBindBuffer", 0x8892, s.u32(qbo))
            if colour:
                s.g("glDisableVertexAttribArray", 2)
            s.g("glVertexAttribPointer", 0, 2, 0x1406, 0, 16, 0)
            s.g("glVertexAttribPointer", 1, 2, 0x1406, 0, 16, 8)

    bound = [None]

    last_alpha = [None]

    def textured(name, texname, alpha):
        use("tex")
        if bound[0] != texname:
            s.g("glBindTexture", 0x0DE1, texs[texname])
            bound[0] = texname
        if not (
            reuse_uniform and last_alpha[0] == alpha
        ):  # reuse_uniform: no glUniform1f when the value is unchanged
            s.g("glUniform1f", loc_a, f32(alpha))
            last_alpha[0] = alpha
        f, n = first[name]
        s.g("glDrawArrays", 4, f, n)

    for _ in range(frames):
        s.g("glClearColor", f32(0.25), f32(0.5), f32(0.75), f32(1.0))
        s.g("glClear", 0x4000)
        for d in draws:
            if d == "mesh":
                use("flat")
                s.g("glDrawArrays", 4, 0, 516)
            elif d == "M2":
                use("flat")
                s.g("glDrawArrays", 4, 0, 180)
            elif d == "A":
                textured("A", "TA", 1.0)
            elif d == "B":
                textured("B", tex_b, alpha_b)
            elif d == "B2":
                textured("B2", tex_b2 or tex_b, alpha_b)
            elif d == "P":
                textured("P", "TA", 0.75)
            elif d in ("C", "C2", "C3"):
                use("texc")
                tn = "TB" if d == "C2" and tex_b2 else "TA"
                if bound[0] != tn:
                    s.g("glBindTexture", 0x0DE1, texs[tn])
                    bound[0] = tn
                f, n = first[d]
                s.g("glDrawArrays", 4, f, n)
        s.g("glFinish")
        s.g("glReadPixels", 0, 0, 1, 1, 0x1908, 0x1401, s.arena.alloc(16, 4))


SCENARIOS = {
    "tri": lambda s: tri_scene(s),
    "tri2": lambda s: tri_scene(s, frames=2),
    "tri_moved": lambda s: tri_scene(s, verts=TRI_MOVED),
    "tri_color": lambda s: tri_scene(s, clear=(0.75, 0.25, 0.5, 1.0)),
    "tri_blend": lambda s: tri_scene(s, blend=True),
    "tri_indexed": lambda s: tri_scene(s, indexed=True),
    "tri_swap": lambda s: tri_scene(s, swap=True),
    "tri_read": lambda s: tri_scene(s, readback=True),
    "tri_read2": lambda s: tri_scene(s, frames=2, read_each=True),
    "tri_two": lambda s: tri_scene(s, verts=TRI_TWO, readback=True),
    "quad_tex": lambda s: quad_scene(s),
    "quad_tex_read": lambda s: quad_scene(s, readback=True),
    "quad_tex100": lambda s: quad_scene(s, 100),
    "quad_tex320": lambda s: quad_scene(s, 320),
    "quad_tex320_read": lambda s: quad_scene(s, 320, readback=True),
    "quad_tex_moved": lambda s: quad_scene(s, 320, moved="reupload"),
    "quad_tex_obj": lambda s: quad_scene(s, 320, moved="object"),
    "quad_tex_draw2": lambda s: quad_scene(s, 320, moved="none"),
    "quad_alpha": lambda s: quad_scene(s, 320, fs=FS_ALPHA, uniforms=[("a", (0.5,))]),
    "quad_alpha2": lambda s: quad_scene(s, 320, fs=FS_ALPHA, uniforms=[("a", (0.25,))]),
    "quad_a8": lambda s: quad_scene(
        s, 32, GL_ALPHA, FS_A8, uniforms=[("c", (0.25, 0.5, 0.75, 1.0))]
    ),
    "quad_a8_x": lambda s: quad_scene(
        s, 32, GL_ALPHA, FS_A8, uniforms=[("c", (0.75, 0.5, 0.25, 1.0))]
    ),
    "quad_a8_y": lambda s: quad_scene(
        s, 32, GL_ALPHA, FS_A8, uniforms=[("c", (0.25, 0.5, 0.75, 0.5))]
    ),
    "quad_a8_z": lambda s: quad_scene(
        s, 32, GL_ALPHA, FS_A8, uniforms=[("c", (1.0, 1.0, 1.0, 1.0))]
    ),
    "quad_linear": lambda s: quad_scene(s, 320, filt=0x2601),
}
SCENARIOS.update(
    {
        "mesh": lambda s: mesh_scene(s),
        "mesh_vbo2": lambda s: mesh_scene(s, extra_buffer=True),
        "mesh_n": lambda s: mesh_scene(s, draw_tri=100),
        "mix": lambda s: mix_scene(s),
        "mix_minus": lambda s: mix_scene(s, draws=("mesh", "A", "P")),
        "mix_plus": lambda s: mix_scene(s, draws=("mesh", "A", "B", "B2", "P")),
        "mix_swap": lambda s: mix_scene(s, draws=("mesh", "B", "A", "P")),
        "mix_alpha": lambda s: mix_scene(s, alpha_b=0.25),
        "mix_tex": lambda s: mix_scene(s, tex_b="TC"),
        "mix_tex3": lambda s: mix_scene(s, draws=("mesh", "A", "B", "B2", "P"), tex_b2="TC"),
        "mix_same": lambda s: mix_scene(s, draws=("mesh", "A", "B", "B2", "P"), reuse_uniform=True),
        "mix_back": lambda s: mix_scene(s, draws=("mesh", "A", "M2", "B", "P")),
        "mix2": lambda s: mix_scene(s, frames=2),
        # the colour-per-vertex program (VS_TEXC, FS_TEXC) compiled third
        "mixc_none": lambda s: mix_scene(s, colour=True),
        "mixc": lambda s: mix_scene(s, draws=("mesh", "A", "C", "B", "P"), colour=True),
        "mixc_end": lambda s: mix_scene(s, draws=("mesh", "A", "B", "P", "C"), colour=True),
        "mixc_two": lambda s: mix_scene(s, draws=("mesh", "A", "C", "C2", "B", "P"), colour=True),
        "mixc_tex": lambda s: mix_scene(
            s, draws=("mesh", "A", "C", "C2", "B", "P"), colour=True, tex_b2="TB"
        ),
        "mixc_col": lambda s: mix_scene(
            s,
            draws=("mesh", "A", "C", "B", "P"),
            colour=True,
            colours=dict(COLOURS, C=((0.5, 0.25, 1.0, 0.75),) * 4),
        ),
        "mixc_grad": lambda s: mix_scene(s, draws=("mesh", "A", "C3", "B", "P"), colour=True),
        "mixc_back": lambda s: mix_scene(s, draws=("mesh", "C", "M2", "C2", "P"), colour=True),
        "mixc_only": lambda s: mix_scene(s, draws=("mesh", "C", "C2"), colour=True),
    }
)
SCENARIOS["tri_tq"] = lambda s: tri_scene(
    s
)  # `tri` with the gralloc transfer context created: the baseline for quad_*
# The tri scenes under the same conditions: they have the addresses of the mix scenes (the native scene's).
for _name in ("tri_read", "tri_color", "tri_moved", "tri_blend", "tri_two", "tri_read2"):
    SCENARIOS[_name + "_tq"] = SCENARIOS[_name]
TRANSFER_SCENARIOS = {
    n for n in SCENARIOS if n.startswith(("quad_", "mesh", "mix")) or n.endswith("_tq")
}


def sha256(path):
    import hashlib

    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


FAKES = [
    "Kernel: pvrsrvkm is a Python model (pvrkm.py). Bridge structures follow the vendor kernel headers; "
    "allocation placement follows srvinit_emu.place_allocation continued from the init recording.",
    "Hardware: nothing executes on the GPU. complete_kick applies, after the pre-kick snapshot, the writes "
    "the microkernel/3D core make on completion: every TA/3D status pair is stored at its address, every "
    "sync object's complete counters are set to its pending counters, the render-details and sync-list "
    "access resources are cleared on the last kick of a scene, and the TA CCB read offset is set to the "
    "write offset. Other state the microkernel and hardware would update (HWRTDATA flags, PB list heads, "
    "dataset pending counter, region headers, tail pointers, rendered pixels) is left as written by user space.",
    "The HW render context's page-directory word is a fake physical address (0x8F100000 >> 12).",
    "Time is a counter that advances 50 us per read; getpid/gettid return 1000.",
    "Window system: libpvrANDROID_WSEGL.so is loaded, but WSEGL_GetFunctionTablePointer is intercepted and "
    "returns a harness table (pbuffer-only; capability list copied from the vendor library; one configuration).",
    'gralloc: hw_get_module is intercepted and returns a harness module; open("gpu0") returns a device whose '
    "other entry points abort; the transfer-context query returns a zeroed block.",
    "Unicorn 2.1.4 crashes on 64-bit D-register VSHL/VQADD/VQSUB; those instructions are executed in Python "
    "(armproc.NeonFix).",
]
TRANSFER_FAKES = [
    "gralloc (transfer scenarios): the transfer-context query at +0x10c does what the vendor module does when "
    "it is loaded, with libsrv_um's own functions: PVRSRVConnect (second connection), enumerate/acquire, "
    "PVRSRVCreateDeviceMemContext, SGXGetClientInfo, PVRSRVGetMiscInfo (global event object) and "
    "SGXCreateTransferContext(devdata, 0x20000, {memctx, event}, &ctx); the pointer it returns is stored. "
    "The module's other work (PVR2D device context, display/framebuffer device) is not done.",
    "Memory context: the kernel gives a process one memory context (BM_CreateContext finds the process's "
    "existing one), so the second connection's CreateDeviceMemContext returns the same context and heaps; the "
    "transfer context's allocations share the lab's single address space with the GL context's. The page-"
    "directory word patched into the HW transfer context is the same fake as the render context's.",
    "Transfers: SUBMITTRANSFER is modelled as SGXSubmitTransferKM writes the shared header (sync snapshots, "
    "counts), snapshots pre/post (xferNN_pre/post), then completes: the status values the library put in the "
    "command are stored, every sync object's complete counters are set to its pending counters. The blit is "
    "not executed (no pixels are written into the destination surface), the transfer CCB read offset is not "
    "advanced (its location is in the HW transfer context, whose layout the kernel does not define).",
]


def never_written(outdir, filldir, kicks):
    """Byte ranges of each allocation that differ between a run whose fresh device memory is
    zero and one filled with 0xA5, in the pre-kick image of the last kick: user space never wrote
    them (their real content is whatever the kernel's page allocator returned)."""
    from srvinit_emu import diff_ranges

    res = {}
    last = "kick%02d_pre" % (kicks - 1)
    for f in sorted(os.listdir(os.path.join(outdir, last))):
        a = open(os.path.join(outdir, last, f), "rb").read()
        b = open(os.path.join(filldir, last, f), "rb").read()
        if a != b:
            r = diff_ranges(a, b)
            res[int(f[6:9])] = {
                "count": len(r),
                "bytes": sum(n for _, n in r),
                "first_ranges": r[:32],
            }
    return res


SHADER_ROLES = {
    (
        5,
        32768,
    ): "vertex USSE code chunk: compiled vertex shader with the generated attribute-unpack prologue/epilogue",
    (
        4,
        32768,
    ): "fragment USSE code chunk: compiled fragment shader with the generated output/blend epilogue",
    (6, 32768): "pixel PDS code chunk: pixel PDS program(s) (code + data)",
    (4, 1024): "surface USSE_FRAG buffer (CBUF8): end-of-tile / tile-store USSE program",
    (5, 16): "terminate vertex USSE block",
    (
        7,
        51200,
    ): "PDS vertex ring (CBUF3) or MTE-copy ring: vertex PDS program + data, MTE/ISP state",
    (6, 102400): "PDS fragment ring: pixel-event and pixel PDS programs + data",
    (7, 128): "terminate PDS block",
    (7, 64): "terminate PDS block",
    (7, 72): "PDS block",
}


def nonzero_regions(data, gap=64):
    out, i, n = [], 0, len(data)
    while i < n:
        if data[i : i + 4] != b"\0\0\0\0":
            last = k = i
            while k < n:
                if data[k : k + 4] != b"\0\0\0\0":
                    last = k + 4
                elif k - last >= gap:
                    break
                k += 4
            out.append((i, last - i))
            i = last
        else:
            i += 4
    return out


def extract_shaders(outdir, allocs, kicks):
    """Write the contents of the shader and PDS code areas as placed in GPU memory after the last
    kick: runs of non-zero data in the USSE and PDS heaps.  Roles are INFERRED from heap and size."""
    d = os.path.join(outdir, "shaders")
    os.makedirs(d, exist_ok=True)
    index = []
    for a in allocs:
        if a["heap_id"] not in (4, 5, 6, 7) or a["freed_at_bridge_call"] is not None:
            continue
        data = open(os.path.join(outdir, "kick%02d_post" % (kicks - 1), a["file"]), "rb").read()[
            : a["size"]
        ]
        regs = nonzero_regions(data)
        if len(regs) > 16:
            regs = [(regs[0][0], regs[-1][0] + regs[-1][1] - regs[0][0])]
        for off, n in regs:
            fn = "alloc%03d_off%05x_size%05x.bin" % (a["index"], off, n)
            with open(os.path.join(d, fn), "wb") as f:
                f.write(data[off : off + n])
            index.append(
                {
                    "alloc": a["index"],
                    "heap": a["heap_name"],
                    "alloc_devva": a["devva"],
                    "offset": off,
                    "size": n,
                    "gpu_va": a["devva"] + off,
                    "file": fn,
                    "role_inferred": SHADER_ROLES.get((a["heap_id"], a["size"]), "code/data area"),
                }
            )
    with open(os.path.join(d, "index.json"), "w") as f:
        json.dump(index, f, indent=1)
        f.write("\n")
    return index


def finish(s, name, outdir, unwritten=None):
    k = s.kernel
    transfer = name in TRANSFER_SCENARIOS
    gl_err = s.g("glGetError")
    egl_err = s.e("eglGetError")
    lib_hashes = {}
    for lib in (
        "lib/libsrv_um.so",
        "lib/libIMGegl.so",
        "lib/egl/libEGL_POWERVR_SGX530_125.so",
        "lib/egl/libGLESv2_POWERVR_SGX530_125.so",
        "lib/libglslcompiler.so",
        "lib/libusc.so",
        "lib/libpvrANDROID_WSEGL.so",
        "lib/libc.so",
        "lib/libm.so",
        "lib/libhardware.so",
        "bin/linker",
    ):
        lib_hashes[lib] = sha256(os.path.join(SYSTEM, lib))
    allocs = []
    for a in k.allocs:
        if a.index < 0:
            continue
        allocs.append(
            {
                "index": a.index,
                "heap_id": HEAPS[a.heap][0],
                "heap_name": HEAPS[a.heap][1],
                "size": a.size,
                "alignment": a.align,
                "request_attribs": a.flags,
                "returned_flags": a.client_meminfo_flags or a.flags,
                "devva": a.devva,
                "allocator": "kernel" if a.kernel else a.owner,
                "bridge_call": a.call,
                "tag": a.tag,
                "sync_alloc": a.sync.index if a.sync else None,
                "freed_at_bridge_call": a.freed_at,
                "file": "alloc_%03d.bin" % a.index,
                "never_written_by_user_space_at_last_kick": (unwritten or {}).get(a.index),
            }
        )
        if a.group:
            allocs[-1]["group"] = a.group
    manifest = {
        "scenario": name,
        "result": {"returned_from_glFinish": True, "glGetError": gl_err, "eglGetError": egl_err},
        "egl": s.egl_info,
        "vendor_files_sha256": lib_hashes,
        "init_recording": {
            "dir": "../../init",
            "allocations": len(k.init["allocations"]),
            "note": "init allocations are not copied into the snapshots; kernel allocations "
            "here continue each heap after the last init allocation",
        },
        "heap_table": k.init["heap_table"],
        "asInitDevData": k.init_dev_data,
        "allocation_policy": __import__("srvinit_emu").place_allocation.__doc__.strip(),
        "allocations": allocs,
        "bridge_calls": k.bridge_log,
        "kicks": k.kicks,
        "faked": FAKES + (TRANSFER_FAKES if transfer else []),
    }
    if transfer:
        manifest["transfers"] = k.transfers
        manifest["hw_transfer_contexts"] = [a.index for a in k.hw_transfer_ctx]
    manifest["shader_artifacts"] = "shaders/index.json (%d regions)" % len(
        extract_shaders(outdir, allocs, len(k.kicks))
    )
    with open(os.path.join(outdir, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=1)
        f.write("\n")
    with open(os.path.join(outdir, "calls.txt"), "w") as f:
        f.write("\n".join(s.proc.calls) + "\n")
    for fd, data in s.proc.log_sink:
        with open(os.path.join(outdir, "log_output.txt"), "ab") as f:
            f.write(b"fd%d: " % fd + data + b"\n")
    return manifest


def run(name, outdir, shift=0, verbose=False, general_gap=0):
    import shutil

    shutil.rmtree(outdir, ignore_errors=True)
    os.makedirs(outdir, exist_ok=True)
    s = Session(
        outdir, shift, verbose, general_gap=general_gap, transfer=name in TRANSFER_SCENARIOS
    )
    SCENARIOS[name](s)
    import tempfile

    filldir = tempfile.mkdtemp(prefix="sgxfill")
    try:
        sf = Session(
            filldir,
            shift,
            False,
            fill=0xA5,
            general_gap=general_gap,
            transfer=name in TRANSFER_SCENARIOS,
        )
        SCENARIOS[name](sf)
        unwritten = never_written(outdir, filldir, len(s.kernel.kicks))
    finally:
        shutil.rmtree(filldir, ignore_errors=True)
    s.manifest = finish(s, name, outdir, unwritten)
    return s


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scenarios", nargs="+")
    ap.add_argument("--out", default=os.path.join(WORKTREE, "build", "sgx", "draw"))
    ap.add_argument("--shift", type=int, default=0)
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument(
        "--general-gap",
        type=lambda x: int(x, 0),
        default=0,
        help="start the General heap this many bytes later (moves the render target); output NAME_gap",
    )
    a = ap.parse_args()
    for name in a.scenarios:
        if name.startswith("mixq_") and name not in SCENARIOS:
            # mixq_<draw>_<draw>...: a mix scene with the colour program and these draws; "tb" makes C2 use
            # TB, "x2" draws two frames
            parts = name.split("_")[1:]
            draws = tuple(p for p in parts if p not in ("tb", "x2"))
            tb = "TB" if "tb" in parts else None
            frames = 2 if "x2" in parts else 1
            SCENARIOS[name] = lambda s, d=draws, b=tb, f=frames: mix_scene(
                s, draws=d, colour=True, tex_b2=b, frames=f
            )
            TRANSFER_SCENARIOS.add(name)
        out = os.path.join(a.out, name + ("_gap" if a.general_gap else ""))
        s = run(name, out, a.shift, a.verbose, a.general_gap)
        print(name, "done:", len(s.kernel.allocs), "allocations,", len(s.kernel.kicks), "kicks")


if __name__ == "__main__":
    main()
