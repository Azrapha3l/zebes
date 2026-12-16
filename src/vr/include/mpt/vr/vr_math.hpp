#pragma once

// Pose maths for VR mode (docs/VR.md). OpenXR's conventions: right-handed, +X right, +Y up, -Z
// forward; the GX view space the game renders in uses the same axes. Matrices are column-major 4x4
// (element (row r, column c) at [c * 4 + r]), as gx.vert's projection.

#include <array>

namespace mpt::vr {

struct Vec3 {
  float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Quat {
  float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

struct Pose {
  Quat orientation;
  Vec3 position;
};

Quat quat_mul(const Quat& a, const Quat& b) noexcept;
Quat quat_conj(const Quat& q) noexcept;
Vec3 quat_rotate(const Quat& q, const Vec3& v) noexcept;

// The orientation of a camera turned by `yaw` about +Y (positive = left) and then pitched by
// `pitch` about its own +X (positive = up), with no roll.
Quat quat_from_yaw_pitch(float yaw, float pitch) noexcept;

// The yaw (positive = left) and pitch (positive = up) of the direction an orientation faces (-Z).
void yaw_pitch_of(const Quat& q, float& yaw, float& pitch) noexcept;

// The matrix taking points from the game camera's view space into an eye's view space. The game
// drew the frame from a camera at the head's position facing (camera_yaw, camera_pitch); the eye
// is at `eye` (both in the room's frame). `world_scale` is game units per metre (the eye offset).
std::array<float, 16> eye_view_matrix(const Pose& eye, const Vec3& head_position, float camera_yaw,
                                      float camera_pitch, float world_scale) noexcept;

// Where a controller's aim ray (from `aim`, along its -Z) meets a flat screen facing +Z, centred
// `distance` metres ahead (-Z) of the room's origin and `width` x `height` metres. Returns false if
// the ray points away from it; `u`, `v` are in [-1, 1] across the screen (positive = right / up)
// when it hits and run past that when it misses to the side.
bool aim_on_screen(const Pose& aim, float distance, float width, float height, float& u, float& v) noexcept;

// Where a controller points within the view the eyes see: the aim direction relative to `head`,
// as fractions of the view's tangents `fov` (left, right, up, down; left and down negative).
// Returns false if it points behind the head.
bool aim_in_view(const Pose& aim, const Pose& head, const std::array<float, 4>& fov, float& u, float& v) noexcept;

} // namespace mpt::vr
