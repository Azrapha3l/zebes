#version 450
// XFB presentation and EFB -> texture copies. The copy conversion follows Dolphin's
// VideoCommon/TextureConverterShaderGen.cpp (GPL-2.0-or-later): the copy's texels are written as
// the texture decoder would read them back (intensity formats replicate a channel).

layout(set = 0, binding = 0) uniform sampler2D src;

layout(push_constant) uniform Push {
  vec4 rect;
  uint mode; // bit 0 intensity, bit 1 EFB copy, bits 4-7 copy format, bit 8 EFB has alpha, bit 9 depth,
             // bit 10 XFB to an sRGB target (VR)
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
  vec4 s = texture(src, v_uv);
  if ((pc.mode & 2u) == 0u) {
    vec3 c = s.rgb;
    if ((pc.mode & 0x400u) != 0u) {
      // VR eye target in an sRGB format: the EFB holds display (sRGB) values, so write them linear
      // for the hardware to encode back.
      c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
    }
    o_color = vec4(c, 1.0); // XFB
    return;
  }
  uvec4 c = uvec4(clamp(round(s * 255.0), 0.0, 255.0));
  if ((pc.mode & 0x200u) != 0u) {
    // Depth copy: the 24-bit GX depth split high/middle/low byte into R/G/B.
    uint z = uint(clamp(s.r * 16777215.0 + 0.5, 0.0, 16777215.0)); // depth = 24-bit screen z / (2^24 - 1)
    c = uvec4((z >> 16u) & 255u, (z >> 8u) & 255u, z & 255u, 255u);
  } else if ((pc.mode & 0x100u) == 0u) {
    c.a = 255u; // RGB8 / RGB565 EFB: no alpha channel
  }
  if ((pc.mode & 1u) != 0u) {
    // RGB -> YUV (BT.601, studio range), rounded as the hardware does.
    const vec4 y_const = vec4(66.0, 129.0, 25.0, 16.0);
    const vec4 u_const = vec4(-38.0, -74.0, 112.0, 128.0);
    const vec4 v_const = vec4(112.0, -94.0, -18.0, 128.0);
    vec4 rgb1 = vec4(vec3(c.rgb), 256.0);
    uvec3 yuv = uvec3(max(vec3(dot(y_const, rgb1), dot(u_const, rgb1), dot(v_const, rgb1)), 0.0));
    c.rgb = min((yuv >> 8u) + ((yuv >> 7u) & 1u), uvec3(255u));
  }
  uint fmt = (pc.mode >> 4u) & 0xFu;
  vec4 f = vec4(c) / 255.0;
  switch (fmt) {
  case 0u: { float r = float(c.r & 0xF0u) / 240.0; o_color = vec4(r); break; }   // R4 / I4
  case 1u: case 8u: o_color = f.rrrr; break;                                      // R8 / I8
  case 2u: { vec2 ra = vec2(c.ra & 0xF0u) / 240.0; o_color = ra.rrrg; break; }   // RA4 / IA4
  case 3u: o_color = f.rrra; break;                                               // RA8 / IA8
  case 4u: o_color = vec4(vec2(c.rb & 0xF8u) / 248.0, float(c.g & 0xFCu) / 252.0, 1.0).rbga; break; // RGB565
  case 5u: o_color = vec4(vec3(c.rgb & 0xF8u) / 248.0, float(c.a & 0xE0u) / 224.0); break;          // RGB5A3
  case 7u: o_color = f.aaaa; break;                                               // A8
  case 9u: o_color = f.gggg; break;                                               // G8
  case 10u: o_color = f.bbbb; break;                                              // B8
  case 11u: o_color = f.rrrg; break;                                              // RG8
  case 12u: o_color = f.gggb; break;                                              // GB8
  default: o_color = f; break;                                                    // RGBA8
  }
}
