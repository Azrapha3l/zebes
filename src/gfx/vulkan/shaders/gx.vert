#version 450
// GX geometry: view-space position (after the position matrix) times the batch's projection +
// viewport matrix; vertex color and the eight texgen outputs pass through.

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec4 in_tc01; // s0 t0 s1 t1
layout(location = 3) in vec4 in_tc23;
layout(location = 4) in vec4 in_tc45;
layout(location = 5) in vec4 in_tc67;
layout(location = 6) in vec4 in_color1;

layout(push_constant) uniform Push {
  mat4 mvp;
  uint tev;   // index into the TEV state buffer, 0xFFFFFFFF = none
  uint flags; // bit 0: map 0 has a texture (used without TEV state)
} pc;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_tc[4];
layout(location = 5) out vec4 v_color1;

void main() {
  gl_Position = pc.mvp * vec4(in_pos, 1.0);
  gl_PointSize = 2.0; // points draw at the EFB scale; ignored for other topologies
  v_color = in_color;
  v_color1 = in_color1;
  v_tc[0] = in_tc01;
  v_tc[1] = in_tc23;
  v_tc[2] = in_tc45;
  v_tc[3] = in_tc67;
}
