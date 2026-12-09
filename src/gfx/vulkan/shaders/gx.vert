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
  uint fog[5];
  uint dst_alpha;
  vec4 clip_z; // projection row giving GX clip z
} pc;

out float gl_ClipDistance[2];

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_tc[4];
layout(location = 5) out vec4 v_color1;

void main() {
  gl_Position = pc.mvp * vec4(in_pos, 1.0);
  // GX clips to -w <= z <= 0 and clamps screen depth to 24 bits; the depth buffer value comes from
  // the viewport depth range (efb_mvp) and is clamped by depth clamping, so clip here.
  // Based on Dolphin Source/Core/VideoCommon/VertexShaderGen.cpp (GPL-2.0-or-later).
  float clip_depth = dot(pc.clip_z, vec4(in_pos, 1.0)) * (1.0 - 1e-7);
  gl_ClipDistance[0] = clip_depth + gl_Position.w; // near
  gl_ClipDistance[1] = -clip_depth;                // far
  gl_PointSize = 2.0; // points draw at the EFB scale; ignored for other topologies
  v_color = in_color;
  v_color1 = in_color1;
  v_tc[0] = in_tc01;
  v_tc[1] = in_tc23;
  v_tc[2] = in_tc45;
  v_tc[3] = in_tc67;
}
