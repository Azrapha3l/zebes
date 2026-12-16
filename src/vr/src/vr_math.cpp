#include "mpt/vr/vr_math.hpp"

#include <algorithm>
#include <cmath>

namespace mpt::vr {

Quat quat_mul(const Quat& a, const Quat& b) noexcept {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat quat_conj(const Quat& q) noexcept {
  return {-q.x, -q.y, -q.z, q.w};
}

Vec3 quat_rotate(const Quat& q, const Vec3& v) noexcept {
  // v + 2w (u x v) + 2 u x (u x v), u = q.xyz
  const Vec3 u{q.x, q.y, q.z};
  const Vec3 t{2.0f * (u.y * v.z - u.z * v.y), 2.0f * (u.z * v.x - u.x * v.z), 2.0f * (u.x * v.y - u.y * v.x)};
  return {v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
          v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
}

Quat quat_from_yaw_pitch(float yaw, float pitch) noexcept {
  const Quat qy{0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f)};
  const Quat qp{std::sin(pitch * 0.5f), 0.0f, 0.0f, std::cos(pitch * 0.5f)};
  return quat_mul(qy, qp);
}

void yaw_pitch_of(const Quat& q, float& yaw, float& pitch) noexcept {
  const Vec3 f = quat_rotate(q, {0.0f, 0.0f, -1.0f});
  yaw = std::atan2(-f.x, -f.z);
  pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f));
}

std::array<float, 16> eye_view_matrix(const Pose& eye, const Vec3& head_position, float camera_yaw,
                                      float camera_pitch, float world_scale) noexcept {
  // The eye relative to the game camera: rotation R and offset p (game units). The matrix is the
  // inverse of [R | p]: [R^T | -R^T p].
  const Quat cam = quat_from_yaw_pitch(camera_yaw, camera_pitch);
  const Quat cam_inv = quat_conj(cam);
  const Quat r = quat_mul(cam_inv, eye.orientation);
  const Vec3 d{eye.position.x - head_position.x, eye.position.y - head_position.y, eye.position.z - head_position.z};
  Vec3 p = quat_rotate(cam_inv, d);
  p = {p.x * world_scale, p.y * world_scale, p.z * world_scale};
  // Columns of R: R applied to the unit axes. R^T's rows are those columns.
  const Vec3 cx = quat_rotate(r, {1.0f, 0.0f, 0.0f});
  const Vec3 cy = quat_rotate(r, {0.0f, 1.0f, 0.0f});
  const Vec3 cz = quat_rotate(r, {0.0f, 0.0f, 1.0f});
  // R^T (row i = column i of R), column-major storage.
  std::array<float, 16> m{};
  m[0] = cx.x;
  m[4] = cx.y;
  m[8] = cx.z;
  m[1] = cy.x;
  m[5] = cy.y;
  m[9] = cy.z;
  m[2] = cz.x;
  m[6] = cz.y;
  m[10] = cz.z;
  m[12] = -(cx.x * p.x + cx.y * p.y + cx.z * p.z);
  m[13] = -(cy.x * p.x + cy.y * p.y + cy.z * p.z);
  m[14] = -(cz.x * p.x + cz.y * p.y + cz.z * p.z);
  m[15] = 1.0f;
  return m;
}

bool aim_on_screen(const Pose& aim, float distance, float width, float height, float& u, float& v) noexcept {
  const Vec3 d = quat_rotate(aim.orientation, Vec3{0.0f, 0.0f, -1.0f});
  if (d.z > -1e-4f || width <= 0.0f || height <= 0.0f) {
    return false;
  }
  const float t = (-distance - aim.position.z) / d.z;
  if (t <= 0.0f) {
    return false;
  }
  u = (aim.position.x + d.x * t) / (width * 0.5f);
  v = (aim.position.y + d.y * t) / (height * 0.5f);
  return true;
}

bool aim_in_view(const Pose& aim, const Pose& head, const std::array<float, 4>& fov, float& u, float& v) noexcept {
  const Vec3 w = quat_rotate(aim.orientation, Vec3{0.0f, 0.0f, -1.0f});
  const Vec3 d = quat_rotate(quat_conj(head.orientation), w);
  if (d.z > -1e-4f || fov[1] <= fov[0] || fov[2] <= fov[3]) {
    return false;
  }
  const float tx = d.x / -d.z;
  const float ty = d.y / -d.z;
  u = (tx - (fov[0] + fov[1]) * 0.5f) / ((fov[1] - fov[0]) * 0.5f);
  v = (ty - (fov[2] + fov[3]) * 0.5f) / ((fov[2] - fov[3]) * 0.5f);
  return true;
}

} // namespace mpt::vr
