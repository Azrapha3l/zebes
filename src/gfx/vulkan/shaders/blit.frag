#version 450

layout(set = 0, binding = 0) uniform sampler2D src;

layout(push_constant) uniform Push {
  vec4 rect;
  uint mode;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
  vec3 c = texture(src, v_uv).rgb;
  if ((pc.mode & 1u) != 0u) {
    float l = dot(c, vec3(0.299, 0.587, 0.114));
    o_color = vec4(l, l, l, l);
  } else {
    o_color = vec4(c, 1.0);
  }
}
