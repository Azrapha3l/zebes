#version 450
// A GPU EFB copy read as a C4/C8 texture: its stored value (the copy's channel, as the texture
// decoder would read it) indexes the palette, as Dolphin applies TLUTs to EFB copies on the GPU
// (VideoCommon/TextureConversionShader.cpp, GPL-2.0-or-later).

layout(set = 0, binding = 0) uniform sampler2D tex[8]; // [0] the copy, [1] the palette (N x 1)

layout(push_constant) uniform Push {
  vec4 rect;
  uint mode; // index bits: 4 or 8
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
  const float v = texelFetch(tex[0], ivec2(gl_FragCoord.xy), 0).r;
  const int idx = pc.mode == 4u ? int(round(v * 15.0)) : int(round(v * 255.0));
  o_color = texelFetch(tex[1], ivec2(idx, 0), 0);
}
