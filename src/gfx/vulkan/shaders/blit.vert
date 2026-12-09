#version 450
// Full-target triangle sampling a rectangle of the EFB image (XFB presentation and EFB copies).

layout(push_constant) uniform Push {
  vec4 rect; // u0, v0, u1, v1 in the source image
  uint mode; // see blit.frag
  uint pad;
  vec2 zparams;
} pc;

layout(location = 0) out vec2 v_uv;

void main() {
  vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
  v_uv = mix(pc.rect.xy, pc.rect.zw, p);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
