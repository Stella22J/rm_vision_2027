#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/opencv.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "io/camera.hpp"
#include "io/gimbal/gimbal.hpp"
#include "tasks/auto_aim/planner/planner.hpp"
#include "tasks/auto_aim/solver.hpp"
#include "tasks/auto_aim/tracker.hpp"
#include "tasks/auto_aim/yolo.hpp"
#include "tools/exiter.hpp"
#include "tools/logger.hpp"
#include "tools/math_tools.hpp"
#include "wlr_dashboard.hpp"

const std::string keys =
  "{help h usage ? | | 输出命令行参数说明}"
  "{show | false | 显示装甲板检测窗口}"
  "{@config-path | configs/wlr.yaml | YAML 配置文件路径}";

int main(int argc, char * argv[])
{
  cv::CommandLineParser cli(argc, argv, keys);
  const auto config_path = cli.get<std::string>(0);
  if (cli.has("help") || config_path.empty()) {
    cli.printMessage();
    return 0;
  }
  const auto yaml = YAML::LoadFile(config_path);
  const bool enable_control = yaml["wlr_enable_control"].as<bool>();
  const bool enable_fire = yaml["wlr_enable_fire"].as<bool>();
  const bool enable_command_limit = yaml["wlr_enable_command_limit"].as<bool>();
  const bool show = cli.get<bool>("show") || yaml["wlr_show"].as<bool>();
  const bool web_enabled = yaml["wlr_web_enabled"] && yaml["wlr_web_enabled"].as<bool>();
  const auto image_width = yaml["image_width"].as<int>();
  const auto image_height = yaml["image_height"].as<int>();
  if (image_width <= 0 || image_height <= 0)
    throw std::invalid_argument("image_width and image_height must be positive");

  // 启用云台前，先确认配置了完整且有效的外参。
  if (enable_control) {
    for (const auto * key : {"R_gimbal2imubody", "R_camera2gimbal", "t_camera2gimbal"}) {
      if (!yaml[key])
        throw std::invalid_argument(std::string("wlr_enable_control requires ") + key);
    }
    for (const auto & field :
         {std::pair{"R_gimbal2imubody", 9}, {"R_camera2gimbal", 9}, {"t_camera2gimbal", 3}}) {
      const auto values = yaml[field.first].as<std::vector<double>>();
      if (
        values.size() != static_cast<size_t>(field.second) ||
        !std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); }))
        throw std::invalid_argument(std::string(field.first) + " has invalid dimensions or values");
    }
  }

  const auto limit_value = [&](const char * key, double fallback) {
    const auto value = yaml[key] ? yaml[key].as<double>() : fallback;
    if (!std::isfinite(value) || value <= 0)
      throw std::invalid_argument(std::string(key) + " must be positive and finite");
    return value;
  };
  const auto max_yaw_command_rate =
    enable_command_limit ? limit_value("max_yaw_command_rate", 0.5) : 0.0;
  const auto max_pitch_command_rate =
    enable_command_limit ? limit_value("max_pitch_command_rate", 0.3) : 0.0;
  const auto max_yaw_velocity_accel =
    enable_command_limit ? limit_value("max_yaw_velocity_accel", 1.5) : 0.0;
  const auto max_pitch_velocity_accel =
    enable_command_limit ? limit_value("max_pitch_velocity_accel", 1.0) : 0.0;

  std::filesystem::create_directories("logs");
  tools::logger();
  tools::Exiter exiter;
  std::unique_ptr<io::Gimbal> gimbal;
  std::unique_ptr<auto_aim::Solver> solver;
  std::unique_ptr<auto_aim::Tracker> tracker;
  std::unique_ptr<auto_aim::Planner> planner;
  std::unique_ptr<WlrDashboardPublisher> dashboard;
  if (web_enabled) {
    try {
      dashboard = std::make_unique<WlrDashboardPublisher>(
        yaml["wlr_web_dir"].as<std::string>(), yaml["wlr_web_fps"].as<double>(),
        yaml["wlr_web_width"].as<int>(), yaml["wlr_web_jpeg_quality"].as<int>());
    } catch (const std::exception & error) {
      tools::logger()->warn("[WLR] Web preview disabled: {}", error.what());
    }
  }
  // 默认仅识别；控制关闭时不打开串口，也不创建跟踪和规划模块。
  if (enable_control) {
    gimbal = std::make_unique<io::Gimbal>(config_path);
    solver = std::make_unique<auto_aim::Solver>(config_path);
    tracker = std::make_unique<auto_aim::Tracker>(config_path, *solver);
    planner = std::make_unique<auto_aim::Planner>(config_path);
  }
  io::Camera camera(config_path);
  auto_aim::YOLO yolo(config_path, show);

  double command_yaw = 0;
  double command_pitch = 0;
  double command_yaw_vel = 0;
  double command_pitch_vel = 0;
  bool was_controlling = false;
  auto last_send = std::chrono::steady_clock::now();
  auto last_report = last_send;
  double fps = 0;
  int frames = 0;
  int detections = 0;

  while (!exiter.exit()) {
    cv::Mat img;
    std::chrono::steady_clock::time_point t;
    camera.read(img, t);
    if (img.empty()) continue;
    // 标定内参只适用于配置中的原始图像尺寸。
    if (img.cols != image_width || img.rows != image_height)
      throw std::runtime_error("Camera image size does not match the wlr calibration");

    Eigen::Vector2d measured_yaw_pitch = Eigen::Vector2d::Zero();
    // 使用当前图像时间戳对应的云台姿态。
    if (gimbal) {
      solver->set_R_gimbal2world(gimbal->q(t));
      measured_yaw_pitch = tools::eulers(solver->R_gimbal2world(), 2, 1, 0).head<2>();
    }

    auto armors = yolo.detect(img);
    ++frames;
    detections += static_cast<int>(armors.size());
    // 跟踪器会筛除非目标颜色，网页保留本帧的原始检测结果。
    const bool publish_web = dashboard && dashboard->due(std::chrono::steady_clock::now());
    std::list<auto_aim::Armor> web_armors;
    if (publish_web) web_armors = armors;
    bool tracking = false;
    bool control_active = false;
    bool fire_requested = false;

    if (gimbal) {
      const auto targets = tracker->track(armors, t);
      std::optional<auto_aim::Target> target;
      if (!targets.empty()) target = targets.front();
      tracking = target.has_value();
      const auto plan = planner->plan(target, gimbal->state().bullet_speed);
      const auto send_time = std::chrono::steady_clock::now();
      const auto dt = std::clamp(tools::delta_time(send_time, last_send), 0.0, 0.05);
      last_send = send_time;
      const bool control = plan.control && std::isfinite(plan.yaw) && std::isfinite(plan.pitch);
      control_active = control;
      // 限幅启用时，刚进入控制状态就从实测角度开始渐进发送指令。
      if (control && !was_controlling && enable_command_limit) {
        command_yaw = measured_yaw_pitch.x();
        command_pitch = measured_yaw_pitch.y();
        command_yaw_vel = 0;
        command_pitch_vel = 0;
      }
      if (control) {
        const auto yaw_vel = std::isfinite(plan.yaw_vel) ? static_cast<double>(plan.yaw_vel) : 0.0;
        const auto pitch_vel =
          std::isfinite(plan.pitch_vel) ? static_cast<double>(plan.pitch_vel) : 0.0;
        if (enable_command_limit) {
          // 分别限制角度变化速度和角速度变化速度。
          const auto yaw_error = tools::limit_rad(plan.yaw - command_yaw);
          command_yaw = tools::limit_rad(
            command_yaw +
            std::clamp(yaw_error, -max_yaw_command_rate * dt, max_yaw_command_rate * dt));
          command_pitch += std::clamp(
            static_cast<double>(plan.pitch) - command_pitch, -max_pitch_command_rate * dt,
            max_pitch_command_rate * dt);
          command_yaw_vel += std::clamp(
            std::clamp(yaw_vel, -max_yaw_command_rate, max_yaw_command_rate) - command_yaw_vel,
            -max_yaw_velocity_accel * dt, max_yaw_velocity_accel * dt);
          command_pitch_vel += std::clamp(
            std::clamp(pitch_vel, -max_pitch_command_rate, max_pitch_command_rate) -
              command_pitch_vel,
            -max_pitch_velocity_accel * dt, max_pitch_velocity_accel * dt);
        } else {
          // 关闭限幅时直接使用规划器指令。
          command_yaw = plan.yaw;
          command_pitch = plan.pitch;
          command_yaw_vel = yaw_vel;
          command_pitch_vel = pitch_vel;
        }
      }
      was_controlling = control;
      const bool fire = enable_fire && control && plan.fire &&
                        std::abs(tools::limit_rad(plan.yaw - command_yaw)) < 1e-3 &&
                        std::abs(plan.pitch - command_pitch) < 1e-3;
      fire_requested = fire;
      gimbal->send(
        control, fire, command_yaw, command_yaw_vel, 0, command_pitch, command_pitch_vel, 0);
    }

    if (show && cv::waitKey(1) == 'q') break;
    const auto now = std::chrono::steady_clock::now();
    if (now - last_report >= std::chrono::seconds(1)) {
      fps = frames / tools::delta_time(now, last_report);
      tools::logger()->info(
        "[WLR] frames={} detections={} control={} command_limit={}", frames, detections,
        enable_control, enable_command_limit);
      last_report = now;
      frames = 0;
      detections = 0;
    }
    if (publish_web) {
      nlohmann::json status{
        {"fps", fps},
        {"camera_fps", fps},
        {"detections", web_armors.size()},
        {"tracking", tracking},
        {"control_enabled", enable_control},
        {"control_active", control_active},
        {"fire_enabled", enable_fire},
        {"fire_requested", fire_requested},
        {"command_limit", enable_command_limit}};
      if (gimbal) {
        status["gimbal_yaw_rad"] = measured_yaw_pitch.x();
        status["gimbal_pitch_rad"] = measured_yaw_pitch.y();
        if (control_active) {
          status["command_yaw_rad"] = command_yaw;
          status["command_pitch_rad"] = command_pitch;
        }
      }
      try {
        dashboard->publish(img, web_armors, std::move(status), now);
      } catch (const std::exception & error) {
        tools::logger()->warn("[WLR] Web preview: {}", error.what());
      }
    }
  }

  // 退出前撤销云台控制。
  if (gimbal) gimbal->send(false, false, 0, 0, 0, 0, 0, 0);
  return 0;
}
