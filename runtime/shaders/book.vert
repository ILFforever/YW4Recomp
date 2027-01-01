#version 460
/* The Ark Book's sheets, covers and shades (book3d.c): points already placed in the window, w kept for the perspective. */
layout(location = 0) in vec4 pos;    /* clip space */
layout(location = 1) in vec4 uv;     /* across and down the sheet, 0..1; z: the light on it; w: how much it faces us, +1..-1 */
layout(location = 2) in vec4 tint;   /* a plain face's or a shade's colour (premultiplied) */
layout(location = 0) out vec4 v_uv;
layout(location = 1) out vec4 v_tint;
void main() {
    gl_Position = pos;
    v_uv = uv;
    v_tint = tint;
}
