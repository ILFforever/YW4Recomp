#version 460
/* A sheet of the Ark Book: its front or its back (the back is seen mirrored), lit, with edges smoothed by how far the
 * pixel is from them instead of by multisampling (at 5120x2160 that would take hundreds of MB). */
layout(set = 0, binding = 0) uniform sampler2D front;
layout(set = 0, binding = 1) uniform sampler2D back;
layout(push_constant) uniform Push {
    float alpha;   /* the whole book's */
    int plain;     /* 1: no picture, tint alone; 2: a ring, uv is then from its middle and its half size, in units;
                    * 3: lying flat, the front alone */
    int feather;   /* smooth the sheet's edges: 1 all, 2 all but its left one, 3 all but its right one (the spine's side) */
} pc;
layout(location = 0) in vec4 v_uv;
layout(location = 1) in vec4 v_tint;
layout(location = 0) out vec4 color;
void main() {
    vec2 uv = v_uv.xy;
    vec4 c;
    /* both pictures are read with the same gradients, outside any branch: the choice changes inside a quad at a fold */
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    if (pc.plain == 2) {
        vec2 q = abs(uv) - v_uv.zw + 12.0;
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - 12.0, px = max(length(vec2(dx.x, dy.x)), 1e-6);
        c = v_tint * clamp((1.5 - abs(d)) / px + 0.5, 0.0, 1.0);
    } else if (pc.plain == 3) c = texture(front, uv);
    else if (pc.plain != 0) c = v_tint;
    else {
        vec4 a = textureGrad(front, uv, dx, dy);
        vec4 b = textureGrad(back, vec2(1.0 - uv.x, uv.y), vec2(-dx.x, dx.y), vec2(-dy.x, dy.y));
        c = v_uv.w >= 0.0 ? a : b;
        c.rgb *= v_uv.z;
    }
    float cover = 1.0;
    if (pc.feather != 0) {
        vec2 w = max(abs(dx) + abs(dy), vec2(1e-6));
        float side = pc.feather == 2 ? 1.0 - uv.x : pc.feather == 3 ? uv.x : min(uv.x, 1.0 - uv.x);
        vec2 d = vec2(side, min(uv.y, 1.0 - uv.y)) / w;
        cover = clamp(d.x + 0.5, 0.0, 1.0) * clamp(d.y + 0.5, 0.0, 1.0);
    }
    color = c * (cover * pc.alpha);
}
