/* Frames drawn by the V3D: triangles of one colour each and textured rectangles, into a linear
 * XRGB8888 target whose rows are its width apart (pitch_bytes = width * 4, 16-byte aligned),
 * cleared to black. Positions are given as soft.c takes them, so the two draw the same frame.
 * A call that cannot be drawn, or a target or texture the V3D cannot take, refuses the frame:
 * vc4_draw_end then returns false without drawing and the caller draws it some other way. */
#ifndef GPU_VC4_DRAW_H
#define GPU_VC4_DRAW_H
#include <stdbool.h>
#include <stdint.h>
#include "gpu/draw.h"

/* Puts the shaders where the V3D runs them from. Once is enough: GPU_BASE keeps them. */
void vc4_draw_init(void);
void vc4_draw_begin(const struct gpu_target *target);
/* Triangles as soft_draw_triangles takes them: stride_floats floats a vertex, clip-space x and
 * y first (y up), the premultiplied colour (r, g, b, a) at float 4, each triangle the colour
 * of its first vertex; blend draws them over what is there. */
bool vc4_draw_triangles(const float *vbo, unsigned stride_floats, unsigned nverts, bool blend);
/* The given rectangles (in texels, clipped to the texture) of a texture of premultiplied
 * texels (bytes R, G, B, A, rows tex_w * 4 bytes apart, at a 4 KiB aligned physical address)
 * with its top-left corner at pixel (dst_x, dst_y), faded by alpha, opaque or blended over what
 * is there, all of it turned clockwise about the target's centre by the angle with cosine
 * turn_c and sine turn_s. */
bool vc4_draw_quads(uint32_t tex_pa, uint32_t tex_w, uint32_t tex_h, int dst_x, int dst_y,
		    float alpha, bool blend, const struct gpu_rect *parts, unsigned nparts,
		    float turn_c, float turn_s);
/* Whether the frame was refused, by a call that could not be drawn or by its target. */
bool vc4_draw_is_refused(void);
/* Runs the frame and waits for it. False if it was refused or the V3D failed. */
bool vc4_draw_end(void);
/* Draws an opaque and a blended triangle and a faded texture into scratch and reads them
 * back. */
bool vc4_draw_selftest(void);
#endif
