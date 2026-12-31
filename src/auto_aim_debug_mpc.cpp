#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <nlohmann/json.hpp>
#include <opencv2/opencv.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "io/camera.hpp"
#include "io/gimbal/gimbal.hpp"
#include "tasks/auto_aim/planner/planner.hpp"
#include "tasks/auto_aim/solver.hpp"
#include "tasks/auto_aim/tracker.hpp"
#include "tasks/auto_aim/yolo.hpp"
#include "tools/exiter.hpp"
#include "tools/img_tools.hpp"
#include "tools/math_tools.hpp"
#include "tools/plotter.hpp"
#include "tools/thread_safe_queue.hpp"

using namespace std::chrono_literals;

const std::string keys =
  "{help h usage ? |                        | 输出命令行参数说明}"
  "{@config-path   | configs/sentry.yaml | 位置参数，yaml配置文件路径 }";

int main(int argc, char * argv[])
{
  tools::Exiter exiter;
  tools::Plotter plotter;

  cv::CommandLineParser cli(argc, argv, keys);
  auto config_path = cli.get<std::string>(0);
  if (cli.has("help") || config_path.empty()) {
    cli.printMessage();
    return 0;
  }

  io::Gimbal gimbal(config_path);
  io::Camera camera(config_path);

  auto_aim::YOLO yolo(config_path, true);
  auto_aim::Solver solver(config_path);
  auto_aim::Tracker tracker(config_path, solver);
  auto_aim::Planner planner(config_path);

  const auto yaml = YAML::LoadFile(config_path);
  const auto limit_value = [&](const char * key, double fallback) {
    const auto value = yaml[key] ? yaml[key].as<double>() : fallback;
    if (!std::isfinite(value) || value <= 0)
      throw std::invalid_argument(std::string(key) + " must be positive and finite");
    return value;
  };
  const auto max_yaw_command_rate = limit_value("max_yaw_command_rate", 0.5);
  const auto max_pitch_command_rate = limit_value("max_pitch_command_rate", 0.3);
  const auto max_yaw_velocity_accel = limit_value("max_yaw_velocity_accel", 1.5);
  const auto max_pitch_velocity_accel = limit_value("max_pitch_velocity_accel", 1.0);
  tools::ThreadSafeQueue<std::optional<auto_aim::Target>, true> target_queue(1);
  target_queue.push(std::nullopt);

  std::mutex orientation_mutex;
  Eigen::Vector2d measured_yaw_pitch = Eigen::Vector2d::Zero();
  bool orientation_ready = false;

  std::atomic<bool> quit = false;
  auto plan_thread = std::thread([&]() {
    auto t0 = std::chrono::steady_clock::now();
    auto last_send = t0;
    double command_yaw = 0;
    double command_pitch = 0;
    double command_yaw_vel = 0;
    double command_pitch_vel = 0;
    bool was_controlling = false;
    uint16_t last_bullet_count = 0;

    while (!quit) {
      auto target = target_queue.front();
      auto gs = gimbal.state();
      auto plan = planner.plan(target, gs.bullet_speed);
      const auto send_time = std::chrono::steady_clock::now();
      const auto dt = std::clamp(tools::delta_time(send_time, last_send), 0.0, 0.05);
      last_send = send_time;
      bool control = plan.control && std::isfinite(plan.yaw) && std::isfinite(plan.pitch);
      if (control && !was_controlling) {
        std::lock_guard<std::mutex> lock(orientation_mutex);
        if (orientation_ready) {
          command_yaw = measured_yaw_pitch.x();
          command_pitch = measured_yaw_pitch.y();
          command_yaw_vel = 0;
          command_pitch_vel = 0;
        } else {
          control = false;
        }
      }
      if (control) {
        const auto yaw_error = tools::limit_rad(plan.yaw - command_yaw);
        const auto pitch_error = static_cast<double>(plan.pitch) - command_pitch;
        command_yaw = tools::limit_rad(
          command_yaw +
          std::clamp(yaw_error, -max_yaw_command_rate * dt, max_yaw_command_rate * dt));
        command_pitch +=
          std::clamp(pitch_error, -max_pitch_command_rate * dt, max_pitch_command_rate * dt);
        const auto desired_yaw_vel = std::clamp(
          std::isfinite(plan.yaw_vel) ? static_cast<double>(plan.yaw_vel) : 0.0,
          -max_yaw_command_rate, max_yaw_command_rate);
        const auto desired_pitch_vel = std::clamp(
          std::isfinite(plan.pitch_vel) ? static_cast<double>(plan.pitch_vel) : 0.0,
          -max_pitch_command_rate, max_pitch_command_rate);
        command_yaw_vel += std::clamp(
          desired_yaw_vel - command_yaw_vel, -max_yaw_velocity_accel * dt,
          max_yaw_velocity_accel * dt);
        command_pitch_vel += std::clamp(
          desired_pitch_vel - command_pitch_vel, -max_pitch_velocity_accel * dt,
          max_pitch_velocity_accel * dt);
      }
      was_controlling = control;
      const bool fire = control && plan.fire &&
                        std::abs(tools::limit_rad(plan.yaw - command_yaw)) < 1e-3 &&
                        std::abs(plan.pitch - command_pitch) < 1e-3;
      gimbal.send(
        control, fire, command_yaw, command_yaw_vel, 0, command_pitch, command_pitch_vel, 0);

      auto fired = gs.bullet_count > last_bullet_count;
      last_bullet_count = gs.bullet_count;

      nlohmann::json data;
      data["t"] = tools::delta_time(std::chrono::steady_clock::now(), t0);

      data["gimbal_yaw"] = gs.yaw;
      data["gimbal_yaw_vel"] = gs.yaw_vel;

      data["gimbal_pitch"] = gs.pitch;
      data["gimbal_pitch_vel"] = gs.pitch_vel;

      data["target_yaw"] = plan.target_yaw;
      data["target_pitch"] = plan.target_pitch;

      data["plan_yaw"] = plan.yaw;
      data["plan_yaw_vel"] = plan.yaw_vel;
      data["plan_yaw_acc"] = plan.yaw_acc;

      data["plan_pitch"] = plan.pitch;
      data["plan_pitch_vel"] = plan.pitch_vel;
      data["plan_pitch_acc"] = plan.pitch_acc;
      data["sent_yaw"] = command_yaw;
      data["sent_pitch"] = command_pitch;
      data["sent_yaw_vel"] = command_yaw_vel;
      data["sent_pitch_vel"] = command_pitch_vel;

      data["fire"] = fire ? 1 : 0;
      data["fired"] = fired ? 1 : 0;

      if (target.has_value()) {
        data["target_z"] = target->ekf_x()[4];   //z
        data["target_vz"] = target->ekf_x()[5];  //vz
      }

      if (target.has_value()) {
        data["w"] = target->ekf_x()[7];
      } else {
        data["w"] = 0.0;
      }

      plotter.plot(data);

      std::this_thread::sleep_for(10ms);
    }
  });

  cv::Mat img;
  std::chrono::steady_clock::time_point t;

  while (!exiter.exit()) {
    camera.read(img, t);
    auto q = gimbal.q(t);

    solver.set_R_gimbal2world(q);
    const auto measured_ypr = tools::eulers(solver.R_gimbal2world(), 2, 1, 0);
    {
      std::lock_guard<std::mutex> lock(orientation_mutex);
      measured_yaw_pitch = measured_ypr.head<2>();
      orientation_ready = true;
    }
    auto armors = yolo.detect(img);
    auto targets = tracker.track(armors, t);
    if (!targets.empty())
      target_queue.push(targets.front());
    else
      target_queue.push(std::nullopt);

    if (!targets.empty()) {
      auto target = targets.front();

      // 当前帧target更新后
      std::vector<Eigen::Vector4d> armor_xyza_list = target.armor_xyza_list();
      for (const Eigen::Vector4d & xyza : armor_xyza_list) {
        auto image_points =
          solver.reproject_armor(xyza.head(3), xyza[3], target.armor_type, target.name);
        tools::draw_points(img, image_points, {0, 255, 0});
      }

      Eigen::Vector4d aim_xyza = planner.debug_xyza;
      auto image_points =
        solver.reproject_armor(aim_xyza.head(3), aim_xyza[3], target.armor_type, target.name);
      tools::draw_points(img, image_points, {0, 0, 255});
    }

    cv::resize(img, img, {}, 0.5, 0.5);  // 显示时缩小图片尺寸
    cv::imshow("reprojection", img);
    auto key = cv::waitKey(1);
    if (key == 'q') break;
  }

  quit = true;
  if (plan_thread.joinable()) plan_thread.join();
  gimbal.send(false, false, 0, 0, 0, 0, 0, 0);

  return 0;
}
