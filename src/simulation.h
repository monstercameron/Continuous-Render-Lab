#pragma once

#include "runtime_state.h"
#include "simd_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace continuous_render_lab {

struct Float3 {
    float x;
    float y;
    float z;
};

struct CameraBasis {
    Float3 position;
    Float3 right;
    Float3 up;
    Float3 forward;
    float tan_half_fov_y;
};

struct ManualCameraInput {
    float forward_axis;
    float right_axis;
    float vertical_axis;
    float yaw_axis;
    float pitch_axis;
    float mouse_delta_x_px;
    float mouse_delta_y_px;
    bool jump_pressed;
    bool crouch_held;
    bool sprint_held;
};

struct MotionTelemetry4D {
    float lead_dir_x;
    float lead_dir_y;
    float motion_speed;
    float decel_boost;
    float forward_foe_weight;
    float angular_speed_deg_s;
    std::int32_t active_direction_index;
    float blur_dir_x;
    float blur_dir_y;
    float blur_speed;
    float blur_foe_weight;
};

struct SceneSnapshot {
    std::int64_t frame_id;
    double scene_time_seconds;
    CameraBasis camera;
    CameraBasis previous_camera;
    Float3 ball_center;
    Float3 previous_ball_center;
    Float3 light0_position;
    Float3 previous_light0_position;
    MotionTelemetry4D motion_4d;
    bool discontinuity;
};

inline CameraBasis make_camera_basis(Float3 position, float yaw_radians, float pitch_radians, float vertical_fov_radians) {
    const float cos_yaw = std::cos(yaw_radians);
    const float sin_yaw = std::sin(yaw_radians);
    const float cos_pitch = std::cos(pitch_radians);
    const float sin_pitch = std::sin(pitch_radians);
    const Float3 forward{sin_yaw * cos_pitch, sin_pitch, cos_yaw * cos_pitch};
    const Float3 right{cos_yaw, 0.0f, -sin_yaw};
    const Float3 up{-sin_yaw * sin_pitch, cos_pitch, -cos_yaw * sin_pitch};
    return CameraBasis{position, right, up, forward, std::tan(vertical_fov_radians * 0.5f)};
}

inline Float3 evaluate_ball_center(double scene_time_seconds, DemoScenario scenario) {
    if (scenario == DemoScenario::dynamic_light) {
        return Float3{1.15f, 1.05f, 10.8f};
    }
    if (scenario == DemoScenario::slow_object) {
        const float x = static_cast<float>(2.15 * std::sin(scene_time_seconds * 0.55));
        const float y = static_cast<float>(1.45 + 0.35 * std::sin(scene_time_seconds * 0.85));
        return Float3{x, y, 10.6f};
    }
    const float x = static_cast<float>(1.65 * std::sin(scene_time_seconds * 0.75));
    return Float3{x, 1.35f, 11.4f};
}

inline Float3 evaluate_light0_position(double scene_time_seconds, DemoScenario scenario) {
    if (scenario == DemoScenario::slow_object) {
        return Float3{-2.2f, 2.55f, 9.2f};
    }
    if (scenario == DemoScenario::dynamic_light) {
        const float x = static_cast<float>(2.65 * std::sin(scene_time_seconds * 0.95));
        const float y = static_cast<float>(2.15 + 0.55 * std::cos(scene_time_seconds * 1.3));
        const float z = static_cast<float>(10.2 + 3.4 * std::cos(scene_time_seconds * 0.65));
        return Float3{x, y, z};
    }
    const float x = static_cast<float>(2.1 * std::sin(scene_time_seconds * 0.75));
    const float y = static_cast<float>(2.35 + 0.35 * std::cos(scene_time_seconds * 1.1));
    const float z = static_cast<float>(10.8 + 2.8 * std::cos(scene_time_seconds * 0.55));
    return Float3{x, y, z};
}

inline void evaluate_scripted_pose(
    double scene_time_seconds,
    DemoScenario scenario,
    Float3& out_position,
    float& out_yaw,
    float& out_pitch) {
    switch (scenario) {
        case DemoScenario::slow_object: {
            out_position = Float3{0.0f, 1.50f, 1.8f};
            out_yaw = 0.0f;
            out_pitch = 0.0f;
            return;
        }
        case DemoScenario::full_motion_4d: {
            constexpr double segment_seconds = 2.0;
            constexpr double cycle_seconds = segment_seconds * 4.0;
            const double wrapped = std::fmod(std::max(scene_time_seconds, 0.0), cycle_seconds);
            const int segment = static_cast<int>(wrapped / segment_seconds) & 3;
            const double u = (wrapped - static_cast<double>(segment) * segment_seconds) / segment_seconds;
            const double smooth_u = 0.5 - 0.5 * std::cos(u * 3.14159265358979323846);
            float yaw = 0.0f;
            float pitch = 0.0f;
            float pos_x = 0.0f;
            float pos_y = 1.55f;
            if (segment == 0) {
                yaw = static_cast<float>(-0.55 + 1.10 * smooth_u);
                pos_x = static_cast<float>(-0.55 + 1.10 * smooth_u);
            } else if (segment == 1) {
                yaw = static_cast<float>(0.55 - 1.10 * smooth_u);
                pos_x = static_cast<float>(0.55 - 1.10 * smooth_u);
            } else if (segment == 2) {
                pitch = static_cast<float>(-0.32 + 0.64 * smooth_u);
                pos_y = static_cast<float>(1.20 + 0.70 * smooth_u);
            } else {
                pitch = static_cast<float>(0.32 - 0.64 * smooth_u);
                pos_y = static_cast<float>(1.90 - 0.70 * smooth_u);
            }
            out_position = Float3{pos_x, pos_y, 2.2f};
            out_yaw = yaw;
            out_pitch = pitch;
            return;
        }
        case DemoScenario::pan_right: {
            const double u = std::fmod(std::max(scene_time_seconds, 0.0) * 0.55, 1.0);
            const double ease = 0.5 - 0.5 * std::cos(u * 3.14159265358979323846);
            out_position = Float3{static_cast<float>(-0.8 + 1.6 * ease), 1.50f, 2.0f};
            out_yaw = static_cast<float>(-0.60 + 1.20 * ease);
            out_pitch = 0.0f;
            return;
        }
        case DemoScenario::pan_left: {
            const double u = std::fmod(std::max(scene_time_seconds, 0.0) * 0.55, 1.0);
            const double ease = 0.5 - 0.5 * std::cos(u * 3.14159265358979323846);
            out_position = Float3{static_cast<float>(0.8 - 1.6 * ease), 1.50f, 2.0f};
            out_yaw = static_cast<float>(0.60 - 1.20 * ease);
            out_pitch = 0.0f;
            return;
        }
        case DemoScenario::tilt_up: {
            const double u = std::fmod(std::max(scene_time_seconds, 0.0) * 0.55, 1.0);
            const double ease = 0.5 - 0.5 * std::cos(u * 3.14159265358979323846);
            out_position = Float3{0.0f, static_cast<float>(1.10 + 0.85 * ease), 2.0f};
            out_yaw = 0.0f;
            out_pitch = static_cast<float>(-0.34 + 0.68 * ease);
            return;
        }
        case DemoScenario::tilt_down: {
            const double u = std::fmod(std::max(scene_time_seconds, 0.0) * 0.55, 1.0);
            const double ease = 0.5 - 0.5 * std::cos(u * 3.14159265358979323846);
            out_position = Float3{0.0f, static_cast<float>(1.95 - 0.85 * ease), 2.0f};
            out_yaw = 0.0f;
            out_pitch = static_cast<float>(0.34 - 0.68 * ease);
            return;
        }
        case DemoScenario::forward_foe: {
            const double u = std::fmod(std::max(scene_time_seconds, 0.0) * 0.28, 1.0);
            out_position = Float3{0.0f, 1.50f, static_cast<float>(1.0 + 18.0 * u)};
            out_yaw = 0.0f;
            out_pitch = 0.0f;
            return;
        }
        case DemoScenario::dynamic_light: {
            out_position = Float3{0.0f, 1.65f, 2.2f};
            out_yaw = 0.0f;
            out_pitch = -0.06f;
            return;
        }
        case DemoScenario::manual:
        default: {
            out_position = Float3{0.0f, 1.50f, 1.8f};
            out_yaw = 0.0f;
            out_pitch = 0.0f;
            return;
        }
    }
}

class SceneSimulation {
public:
    SceneSimulation() {
        reset();
    }

    void reset() {
        scene_time_seconds_ = 0.0;
        has_previous_ = false;
        previous_speed_ = 0.0f;
        manual_position_ = clamp_to_range_bay_ ? Float3{0.0f, 1.42f, 1.2f} : Float3{0.0f, 1.50f, 1.8f};
        manual_yaw_ = 0.0f;
        manual_pitch_ = 0.0f;
        recoil_yaw_offset_ = 0.0f;
        recoil_pitch_offset_ = 0.0f;
        last_motion_4d_ = MotionTelemetry4D{};
    }

    void reset_for_tactical_range() {
        clamp_to_range_bay_ = true;
        vertical_fov_override_ = 1.15f;
        scenario_ = DemoScenario::manual;
        manual_min_ = Float3{-5.6f, 1.42f, -0.8f};
        manual_max_ = Float3{5.6f, 1.42f, 2.85f};
        manual_move_speed_ = 4.5f;
        reset();
    }

    void reset_for_dust2(Float3 spawn_pos, float spawn_yaw, Float3 world_min, Float3 world_max) {
        clamp_to_range_bay_ = false;
        vertical_fov_override_ = 1.15f;
        scenario_ = DemoScenario::manual;
        scene_time_seconds_ = 0.0;
        has_previous_ = false;
        previous_speed_ = 0.0f;
        manual_position_ = spawn_pos;
        manual_yaw_ = spawn_yaw;
        manual_pitch_ = 0.0f;
        recoil_yaw_offset_ = 0.0f;
        recoil_pitch_offset_ = 0.0f;
        manual_min_ = Float3{world_min.x - 8.0f, 0.5f, world_min.z - 8.0f};
        manual_max_ = Float3{world_max.x + 8.0f, world_max.y + 16.0f, world_max.z + 8.0f};
        manual_move_speed_ = 8.5f;
        last_motion_4d_ = MotionTelemetry4D{};
    }

    void set_range_camera_modifiers(float vertical_fov_rad, float recoil_pitch_rad, float recoil_yaw_rad, bool clamp_to_bay) {
        vertical_fov_override_ = vertical_fov_rad;
        recoil_pitch_offset_ = recoil_pitch_rad;
        recoil_yaw_offset_ = recoil_yaw_rad;
        clamp_to_range_bay_ = clamp_to_bay;
    }

    void set_external_position_control(bool enabled) {
        external_position_control_ = enabled;
    }

    void set_manual_camera_position(Float3 position) {
        manual_position_ = position;
    }

    void set_scripted_pose_override(bool enabled, Float3 pos = {}, float yaw = 0.0f, float pitch = 0.0f) {
        scripted_override_enabled_ = enabled;
        scripted_override_pos_ = pos;
        scripted_override_yaw_ = yaw;
        scripted_override_pitch_ = pitch;
    }

    Float3 manual_camera_position() const { return manual_position_; }
    float manual_yaw_radians() const { return manual_yaw_; }
    float manual_pitch_radians() const { return manual_pitch_; }

    void set_scenario(DemoScenario scenario) {
        if (scenario_ != scenario) {
            if (scenario == DemoScenario::manual) {
                sync_manual_pose_from_current();
            }
            scenario_ = scenario;
            has_previous_ = false;
            previous_speed_ = 0.0f;
        }
    }

    void toggle_motion_demo() {
        if (scenario_ == DemoScenario::slow_object) {
            set_scenario(DemoScenario::full_motion_4d);
        } else {
            set_scenario(DemoScenario::slow_object);
        }
    }

    void trigger_camera_cut() {
        cut_index_ = (cut_index_ + 1) & 3;
        scenario_ = DemoScenario::manual;
        if (cut_index_ == 0) {
            manual_position_ = Float3{0.0f, 1.50f, 1.8f};
            manual_yaw_ = 0.0f;
            manual_pitch_ = 0.0f;
        } else if (cut_index_ == 1) {
            manual_position_ = Float3{-2.6f, 1.85f, 14.5f};
            manual_yaw_ = 0.92f;
            manual_pitch_ = -0.10f;
        } else if (cut_index_ == 2) {
            manual_position_ = Float3{2.4f, 1.35f, 19.5f};
            manual_yaw_ = -2.45f;
            manual_pitch_ = 0.04f;
        } else {
            manual_position_ = Float3{1.8f, 2.30f, 4.2f};
            manual_yaw_ = -0.45f;
            manual_pitch_ = -0.22f;
        }
        has_previous_ = false;
        previous_speed_ = 0.0f;
    }

    bool take_manual_control_if_needed(const ManualCameraInput& input) {
        const bool has_input = input.forward_axis != 0.0f
            || input.right_axis != 0.0f
            || input.vertical_axis != 0.0f
            || input.yaw_axis != 0.0f
            || input.pitch_axis != 0.0f
            || input.mouse_delta_x_px != 0.0f
            || input.mouse_delta_y_px != 0.0f
            || input.jump_pressed;
        if (!has_input || scenario_ == DemoScenario::manual) {
            return false;
        }
        sync_manual_pose_from_current();
        scenario_ = DemoScenario::manual;
        has_previous_ = false;
        return true;
    }

    DemoScenario scenario() const { return scenario_; }
    double time_seconds() const { return scene_time_seconds_; }
    MotionTelemetry4D last_motion_4d() const { return last_motion_4d_; }

    void advance(double delta_seconds, bool paused, const ManualCameraInput& input) {
        if (delta_seconds <= 0.0) return;
        last_dt_seconds_ = std::max(delta_seconds, 1e-4);
        if (!paused) {
            scene_time_seconds_ += delta_seconds;
        }
        if (scenario_ == DemoScenario::manual) {
            constexpr float mouse_sensitivity = 0.0032f;
            const float step = static_cast<float>(delta_seconds);
            const float active_fov = vertical_fov_override_ > 0.1f ? vertical_fov_override_ : 1.04719755f;
            const float fov_scale = vertical_fov_override_ > 0.1f ? (vertical_fov_override_ / 1.15f) : 1.0f;
            manual_yaw_ += input.yaw_axis * 1.4f * step + input.mouse_delta_x_px * mouse_sensitivity * fov_scale;
            manual_pitch_ = std::clamp(
                manual_pitch_ + input.pitch_axis * 1.1f * step - input.mouse_delta_y_px * mouse_sensitivity * fov_scale,
                -1.10f,
                1.10f);
            if (!external_position_control_) {
                const CameraBasis basis = make_camera_basis(manual_position_, manual_yaw_, manual_pitch_, active_fov);
                const float move_speed = manual_move_speed_ * step;
                if (clamp_to_range_bay_) {
                    simd::advance_clamped_position(
                        manual_position_.x,
                        manual_position_.y,
                        manual_position_.z,
                        (basis.forward.x * input.forward_axis + basis.right.x * input.right_axis) * move_speed,
                        0.0f,
                        (basis.forward.z * input.forward_axis + basis.right.z * input.right_axis) * move_speed,
                        -5.6f,
                        1.42f,
                        -0.8f,
                        5.6f,
                        1.42f,
                        2.85f);
                } else {
                    simd::advance_clamped_position(
                        manual_position_.x,
                        manual_position_.y,
                        manual_position_.z,
                        (basis.forward.x * input.forward_axis + basis.right.x * input.right_axis) * move_speed,
                        input.vertical_axis * move_speed,
                        (basis.forward.z * input.forward_axis + basis.right.z * input.right_axis) * move_speed,
                        manual_min_.x,
                        manual_min_.y,
                        manual_min_.z,
                        manual_max_.x,
                        manual_max_.y,
                        manual_max_.z);
                }
            }
        }
    }

    void current_camera_angles_degrees(float& out_yaw_deg, float& out_pitch_deg) const {
        constexpr float rad_to_deg = 57.2957795f;
        Float3 pos{};
        float yaw = 0.0f;
        float pitch = 0.0f;
        sample_pose(pos, yaw, pitch);
        out_yaw_deg = yaw * rad_to_deg;
        out_pitch_deg = pitch * rad_to_deg;
    }

    SceneSnapshot capture_snapshot(std::int64_t frame_id) {
        const float vertical_fov_radians = vertical_fov_override_ > 0.1f ? vertical_fov_override_ : 1.04719755f;
        Float3 current_pos{};
        float current_yaw = 0.0f;
        float current_pitch = 0.0f;
        sample_pose(current_pos, current_yaw, current_pitch);
        const float applied_yaw = current_yaw + recoil_yaw_offset_;
        const float applied_pitch = std::clamp(current_pitch + recoil_pitch_offset_, -1.25f, 1.25f);
        const CameraBasis current_camera = make_camera_basis(current_pos, applied_yaw, applied_pitch, vertical_fov_radians);
        const Float3 current_ball = evaluate_ball_center(scene_time_seconds_, scenario_);
        const Float3 current_light0 = evaluate_light0_position(scene_time_seconds_, scenario_);

        const float jump_dist_sq = has_previous_
            ? ((current_pos.x - previous_pos_.x) * (current_pos.x - previous_pos_.x)
                + (current_pos.y - previous_pos_.y) * (current_pos.y - previous_pos_.y)
                + (current_pos.z - previous_pos_.z) * (current_pos.z - previous_pos_.z))
            : 0.0f;
        const float jump_angle = has_previous_
            ? (std::abs(current_yaw - previous_yaw_) + std::abs(current_pitch - previous_pitch_))
            : 0.0f;
        const bool discontinuity = !has_previous_ || jump_dist_sq > 4.0f || jump_angle > 0.65f;

        const CameraBasis previous_camera = discontinuity ? current_camera : previous_camera_;
        const Float3 previous_ball = discontinuity ? current_ball : previous_ball_;
        const Float3 previous_light0 = discontinuity ? current_light0 : previous_light0_;

        MotionTelemetry4D motion{};
        if (!discontinuity) {
            const float inv_dt = static_cast<float>(1.0 / std::max(last_dt_seconds_, 1e-4));
            const float yaw_rate = (current_yaw - previous_yaw_) * inv_dt;
            const float pitch_rate = (current_pitch - previous_pitch_) * inv_dt;
            const float dx = (current_pos.x - previous_pos_.x) * inv_dt;
            const float dy = (current_pos.y - previous_pos_.y) * inv_dt;
            const float dz = (current_pos.z - previous_pos_.z) * inv_dt;
            const float lateral_x = dx * current_camera.right.x + dz * current_camera.right.z;
            const float lateral_y = dy;
            const float forward_speed = dx * current_camera.forward.x + dy * current_camera.forward.y + dz * current_camera.forward.z;

            const float lead_x = yaw_rate * 1.45f + lateral_x * 0.35f;
            const float lead_y = pitch_rate * 1.65f + lateral_y * 0.35f;
            const float lead_mag = std::sqrt(lead_x * lead_x + lead_y * lead_y);
            const float angular_rad_s = std::sqrt(yaw_rate * yaw_rate + pitch_rate * pitch_rate);
            const float forward_mag = std::max(forward_speed, 0.0f) * 0.25f;
            const float total_speed = std::clamp((lead_mag + forward_mag) * 0.72f, 0.0f, 1.5f);

            if (lead_mag > 0.03f) {
                motion.lead_dir_x = lead_x / lead_mag;
                motion.lead_dir_y = lead_y / lead_mag;
                if (std::abs(motion.lead_dir_x) >= std::abs(motion.lead_dir_y)) {
                    motion.active_direction_index = motion.lead_dir_x >= 0.0f ? 1 : 2;
                } else {
                    motion.active_direction_index = motion.lead_dir_y >= 0.0f ? 3 : 4;
                }
            } else if (forward_mag > 0.12f) {
                motion.active_direction_index = 5;
            }

            const float foe_strength = std::clamp((forward_mag - 0.10f) * 1.4f, 0.0f, 1.0f);
            const float rot_dominance = std::clamp(lead_mag / (lead_mag + forward_mag + 0.08f), 0.0f, 1.0f);
            motion.forward_foe_weight = foe_strength * (1.0f - rot_dominance);
            motion.motion_speed = std::clamp(total_speed, 0.0f, 1.0f);
            motion.angular_speed_deg_s = angular_rad_s * 57.2957795f;
            const float speed_delta = previous_speed_ - motion.motion_speed;
            motion.decel_boost = (motion.motion_speed > 0.06f && speed_delta > 0.0005f)
                ? std::clamp(speed_delta * 45.0f, 0.0f, 1.0f)
                : 0.0f;
            previous_speed_ = previous_speed_ * 0.75f + motion.motion_speed * 0.25f;

            // Temporally smoothed display-blur telemetry (fast attack, smooth ~110ms release)
            // so peripheral motion blur glides smoothly while deferred tiles resolve underneath.
            const float dt_f = static_cast<float>(std::clamp(last_dt_seconds_, 0.0005, 0.05));
            const float spd_tau = (motion.motion_speed > smoothed_blur_speed_) ? 0.038f : 0.115f;
            const float spd_alpha = 1.0f - std::exp(-dt_f / spd_tau);
            smoothed_blur_speed_ += (motion.motion_speed - smoothed_blur_speed_) * spd_alpha;
            if (smoothed_blur_speed_ < 0.004f) {
                smoothed_blur_speed_ = 0.0f;
            }

            const float dir_alpha = 1.0f - std::exp(-dt_f / 0.050f);
            if (lead_mag > 0.03f) {
                if (smoothed_blur_dir_x_ == 0.0f && smoothed_blur_dir_y_ == 0.0f) {
                    smoothed_blur_dir_x_ = motion.lead_dir_x;
                    smoothed_blur_dir_y_ = motion.lead_dir_y;
                } else {
                    smoothed_blur_dir_x_ += (motion.lead_dir_x - smoothed_blur_dir_x_) * dir_alpha;
                    smoothed_blur_dir_y_ += (motion.lead_dir_y - smoothed_blur_dir_y_) * dir_alpha;
                    const float dm = std::sqrt(smoothed_blur_dir_x_ * smoothed_blur_dir_x_ + smoothed_blur_dir_y_ * smoothed_blur_dir_y_);
                    if (dm > 1e-4f) {
                        smoothed_blur_dir_x_ /= dm;
                        smoothed_blur_dir_y_ /= dm;
                    }
                }
            }
            const float foe_alpha = 1.0f - std::exp(-dt_f / 0.075f);
            if (motion.motion_speed > 0.03f) {
                smoothed_blur_foe_ += (motion.forward_foe_weight - smoothed_blur_foe_) * foe_alpha;
            }
            motion.blur_dir_x = smoothed_blur_dir_x_;
            motion.blur_dir_y = smoothed_blur_dir_y_;
            motion.blur_speed = smoothed_blur_speed_;
            motion.blur_foe_weight = smoothed_blur_foe_;
        } else {
            previous_speed_ = 0.0f;
            smoothed_blur_speed_ = 0.0f;
            smoothed_blur_dir_x_ = 0.0f;
            smoothed_blur_dir_y_ = 0.0f;
            smoothed_blur_foe_ = 0.0f;
        }

        previous_camera_ = current_camera;
        previous_ball_ = current_ball;
        previous_light0_ = current_light0;
        previous_pos_ = current_pos;
        previous_yaw_ = current_yaw;
        previous_pitch_ = current_pitch;
        has_previous_ = true;
        last_motion_4d_ = motion;

        return SceneSnapshot{
            frame_id,
            scene_time_seconds_,
            current_camera,
            previous_camera,
            current_ball,
            previous_ball,
            current_light0,
            previous_light0,
            motion,
            discontinuity,
        };
    }

    CameraBasis current_camera_basis() const {
        const float fov = vertical_fov_override_ > 0.1f ? vertical_fov_override_ : 1.04719755f;
        Float3 pos{};
        float yaw = 0.0f;
        float pitch = 0.0f;
        sample_pose(pos, yaw, pitch);
        return make_camera_basis(pos, yaw + recoil_yaw_offset_, std::clamp(pitch + recoil_pitch_offset_, -1.25f, 1.25f), fov);
    }

private:
    void sample_pose(Float3& out_pos, float& out_yaw, float& out_pitch) const {
        if (scenario_ == DemoScenario::manual) {
            out_pos = manual_position_;
            out_yaw = manual_yaw_;
            out_pitch = manual_pitch_;
            return;
        }
        if (scripted_override_enabled_) {
            out_pos = scripted_override_pos_;
            out_yaw = scripted_override_yaw_;
            out_pitch = scripted_override_pitch_;
            return;
        }
        evaluate_scripted_pose(scene_time_seconds_, scenario_, out_pos, out_yaw, out_pitch);
        if (clamp_to_range_bay_) {
            out_pos.x = std::clamp(out_pos.x, -4.5f, 4.5f);
            out_pos.y = 1.42f;
            out_pos.z = std::clamp(out_pos.z, 0.2f, 2.5f);
        }
    }

    void sync_manual_pose_from_current() {
        sample_pose(manual_position_, manual_yaw_, manual_pitch_);
    }

    DemoScenario scenario_ = DemoScenario::slow_object;
    double scene_time_seconds_ = 0.0;
    double last_dt_seconds_ = 1.0 / 120.0;
    CameraBasis previous_camera_{};
    Float3 previous_ball_{};
    Float3 previous_light0_{};
    Float3 previous_pos_{0.0f, 1.50f, 1.8f};
    float previous_yaw_ = 0.0f;
    float previous_pitch_ = 0.0f;
    float previous_speed_ = 0.0f;
    float smoothed_blur_speed_ = 0.0f;
    float smoothed_blur_dir_x_ = 0.0f;
    float smoothed_blur_dir_y_ = 0.0f;
    float smoothed_blur_foe_ = 0.0f;
    bool has_previous_ = false;
    Float3 manual_position_{0.0f, 1.50f, 1.8f};
    float manual_yaw_ = 0.0f;
    float manual_pitch_ = 0.0f;
    float vertical_fov_override_ = 0.0f;
    float recoil_yaw_offset_ = 0.0f;
    float recoil_pitch_offset_ = 0.0f;
    Float3 manual_min_{-3.5f, 0.45f, 0.4f};
    Float3 manual_max_{3.5f, 3.15f, 24.5f};
    float manual_move_speed_ = 4.5f;
    bool clamp_to_range_bay_ = false;
    bool external_position_control_ = false;
    bool scripted_override_enabled_ = false;
    Float3 scripted_override_pos_{0.0f, 1.50f, 1.8f};
    float scripted_override_yaw_ = 0.0f;
    float scripted_override_pitch_ = 0.0f;
    int cut_index_ = 0;
    MotionTelemetry4D last_motion_4d_{};
};

}
