#include "test_harness.hpp"

#include "mpt/vr/vr_math.hpp"

#include <array>
#include <cmath>

namespace {

using namespace mpt::vr;

Vec3 transform(const std::array<float, 16>& m, const Vec3& v) {
  return {m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12], m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13],
          m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14]};
}

} // namespace

MPT_TEST(vr_yaw_pitch_round_trip) {
  for (const float yaw : {-2.5f, -0.4f, 0.0f, 0.7f, 3.0f}) {
    for (const float pitch : {-1.2f, 0.0f, 0.5f}) {
      float y = 0.0f, p = 0.0f;
      yaw_pitch_of(quat_from_yaw_pitch(yaw, pitch), y, p);
      MPT_CHECK_NEAR(y, yaw, 1e-4f);
      MPT_CHECK_NEAR(p, pitch, 1e-4f);
    }
  }
  // Positive yaw turns left: forward (-Z) goes toward -X.
  const Vec3 f = quat_rotate(quat_from_yaw_pitch(0.5f, 0.0f), {0.0f, 0.0f, -1.0f});
  MPT_CHECK(f.x < 0.0f);
}

MPT_TEST(vr_eye_matrix_identity_when_eye_is_the_camera) {
  // The eye at the head, facing where the game camera faces: nothing changes.
  Pose eye;
  eye.orientation = quat_from_yaw_pitch(0.3f, -0.2f);
  eye.position = {0.1f, 1.6f, -0.2f};
  const auto m = eye_view_matrix(eye, eye.position, 0.3f, -0.2f, 1.0f);
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      MPT_CHECK_NEAR(m[c * 4 + r], c == r ? 1.0f : 0.0f, 1e-5f);
    }
  }
}

MPT_TEST(vr_eye_matrix_offsets_and_turns) {
  // The right eye 32 mm right of the head: a point straight ahead of the camera is seen 32 mm to
  // the eye's left (scaled by the world scale).
  Pose eye;
  eye.position = {0.032f, 0.0f, 0.0f};
  const auto m = eye_view_matrix(eye, {0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 2.0f);
  const Vec3 p = transform(m, {0.0f, 0.0f, -5.0f});
  MPT_CHECK_NEAR(p.x, -0.064f, 1e-5f);
  MPT_CHECK_NEAR(p.z, -5.0f, 1e-5f);

  // The head turned 0.2 rad further left than the camera the frame was drawn with: what was
  // straight ahead of the camera is now to the eye's right.
  Pose turned;
  turned.orientation = quat_from_yaw_pitch(0.7f, 0.0f);
  const auto t = eye_view_matrix(turned, {0.0f, 0.0f, 0.0f}, 0.5f, 0.0f, 1.0f);
  const Vec3 q = transform(t, {0.0f, 0.0f, -1.0f});
  MPT_CHECK_NEAR(q.x, std::sin(0.2f), 1e-5f);
  MPT_CHECK_NEAR(q.z, -std::cos(0.2f), 1e-5f);

  // The eye's own offset is in the camera's frame: turned with it.
  Pose side;
  side.orientation = quat_from_yaw_pitch(1.5707964f, 0.0f);
  side.position = {0.0f, 0.0f, -0.032f}; // the right eye of a head facing -X (yaw +90 degrees)
  const auto s = eye_view_matrix(side, {0.0f, 0.0f, 0.0f}, 1.5707964f, 0.0f, 1.0f);
  const Vec3 o = transform(s, {0.0f, 0.0f, 0.0f});
  MPT_CHECK_NEAR(o.x, -0.032f, 1e-5f);
  MPT_CHECK_NEAR(o.y, 0.0f, 1e-5f);
  MPT_CHECK_NEAR(o.z, 0.0f, 1e-5f);
}

MPT_TEST(vr_aim_on_screen_and_in_view) {
  // A controller at the origin pointing straight ahead hits the centre of a 3 x 2 m screen 2.5 m
  // ahead; held 0.5 m up and turned right by atan(0.6), it hits 1.5 m right, 0.5 m up: (1, 0.5).
  Pose aim;
  float u = 9.0f, v = 9.0f;
  MPT_CHECK(aim_on_screen(aim, 2.5f, 3.0f, 2.0f, u, v));
  MPT_CHECK_NEAR(u, 0.0f, 1e-5f);
  MPT_CHECK_NEAR(v, 0.0f, 1e-5f);
  aim.orientation = quat_from_yaw_pitch(-std::atan(0.6f), 0.0f); // turned right
  aim.position = {0.0f, 0.5f, 0.0f};
  MPT_CHECK(aim_on_screen(aim, 2.5f, 3.0f, 2.0f, u, v));
  MPT_CHECK_NEAR(u, 1.0f, 1e-4f);
  MPT_CHECK_NEAR(v, 0.5f, 1e-4f);
  // Pointing backwards misses.
  aim.orientation = quat_from_yaw_pitch(3.1415926f, 0.0f);
  MPT_CHECK(!aim_on_screen(aim, 2.5f, 3.0f, 2.0f, u, v));

  // In view: the head turned left 0.3 rad, the controller turned left 0.3 + atan(0.5): half way to
  // the left edge of a view with tangents of 1 each side.
  Pose head;
  head.orientation = quat_from_yaw_pitch(0.3f, 0.0f);
  Pose hand;
  hand.orientation = quat_from_yaw_pitch(0.3f + std::atan(0.5f), 0.0f);
  MPT_CHECK(aim_in_view(hand, head, {-1.0f, 1.0f, 1.0f, -1.0f}, u, v));
  MPT_CHECK_NEAR(u, -0.5f, 1e-4f);
  MPT_CHECK_NEAR(v, 0.0f, 1e-4f);
}
