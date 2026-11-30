#version 450
// The title screen's sides at shapes wider than 16:9 (runtime/src/gpu_post.c gpu_title_sides, decision 0033): the
// title's 16:9 picture zoomed to cover the whole width (its top and bottom fall outside), blurred and darkened,
// where the black bars were. `src` is the picture shrunk to a sixteenth; the 9 taps smooth its texels away. The
// alpha fades it into the picture's own edges. Drawn with dof.vert.

layout(set = 0, binding = 0) uniform sampler2D src;
// c[0]: the image's width and height, the picture's left edge and width (pixels); c[1].x: brightness, .y: the fade's
// width in pixels
layout(push_constant) uniform Push { vec4 c[8]; } pc;
layout(location = 0) out vec4 o_color;

void main() {
    vec2 size = pc.c[0].xy;
    float left = pc.c[0].z, inner = pc.c[0].w, fade = pc.c[1].y;
    // how far into the picture from its nearer edge (negative: in a side)
    float inside = min(gl_FragCoord.x - left, left + inner - gl_FragCoord.x);
    if (inside >= fade) discard;
    vec2 p = gl_FragCoord.xy / size;
    vec2 uv = vec2(p.x, 0.5 + (p.y - 0.5) * inner / size.x);  // the picture covering the width
    vec2 texel = 1.5 / vec2(textureSize(src, 0));
    vec3 sum = vec3(0.0);
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++)
            sum += texture(src, uv + vec2(x, y) * texel).rgb * float((2 - abs(x)) * (2 - abs(y)));
    o_color = vec4(sum / 16.0 * pc.c[1].x, 1.0 - smoothstep(0.0, fade, inside));
}
