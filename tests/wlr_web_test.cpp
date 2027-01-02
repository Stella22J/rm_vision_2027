#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <string>
#include <thread>
#include <vector>

#include "src/wlr_dashboard.hpp"
#include "tools/exiter.hpp"

namespace
{
constexpr int kWidth = 1280;
constexpr int kHeight = 720;

// 在测试目录发布模拟画面，不访问相机、串口或云台。
void publish_sample(WlrDashboardPublisher & dashboard, int frame_number, const std::string & run_id)
{
  cv::Mat image(kHeight, kWidth, CV_8UC3, cv::Scalar(30, 23, 16));
  for (int x = 0; x < kWidth; x += 80)
    cv::line(image, {x, 0}, {x, kHeight}, cv::Scalar(54, 45, 36), 1);
  for (int y = 0; y < kHeight; y += 80)
    cv::line(image, {0, y}, {kWidth, y}, cv::Scalar(54, 45, 36), 1);

  const int x = 440 + cvRound(180 * std::sin(frame_number * 0.08));
  const int y = 255 + cvRound(70 * std::cos(frame_number * 0.06));
  cv::rectangle(image, cv::Rect(x, y, 240, 120), cv::Scalar(45, 45, 70), cv::FILLED);
  cv::putText(
    image, "WEB TEST - SYNTHETIC DATA", {35, 55}, cv::FONT_HERSHEY_SIMPLEX, 1.1,
    cv::Scalar(170, 220, 255), 2, cv::LINE_AA);
  cv::putText(
    image, "frame " + std::to_string(frame_number), {35, 100}, cv::FONT_HERSHEY_SIMPLEX, 0.8,
    cv::Scalar(150, 190, 215), 2, cv::LINE_AA);

  std::list<auto_aim::Armor> armors;
  armors.emplace_back(
    4, 0.94f, cv::Rect(x, y, 240, 120),
    std::vector<cv::Point2f>{
      {static_cast<float>(x), static_cast<float>(y)},
      {static_cast<float>(x + 240), static_cast<float>(y)},
      {static_cast<float>(x + 240), static_cast<float>(y + 120)},
      {static_cast<float>(x), static_cast<float>(y + 120)}});

  const nlohmann::json status{{"source", "synthetic_test"},  {"test_run_id", run_id},
                              {"test_frame", frame_number},  {"fps", 5.0},
                              {"detections", armors.size()}, {"tracking", true},
                              {"control_enabled", true},     {"control_active", true},
                              {"fire_enabled", false},       {"fire_requested", false},
                              {"command_limit", true},       {"gimbal_yaw_rad", 0.15},
                              {"gimbal_pitch_rad", -0.08},   {"command_yaw_rad", 0.18},
                              {"command_pitch_rad", -0.06}};
  dashboard.publish(image, armors, status, std::chrono::steady_clock::now());
}

// 等待异步发布完成，并检查状态与图像确实属于本次运行。
bool verify_sample(const std::filesystem::path & directory, const std::string & run_id)
{
  for (int attempt = 0; attempt < 150; ++attempt) {
    try {
      std::ifstream input(directory / "status.json");
      if (input) {
        const auto status = nlohmann::json::parse(input);
        if (status.value("test_run_id", "") == run_id) {
          const auto frame = cv::imread((directory / "frame.jpg").string());
          return !frame.empty() && frame.cols == 960 && frame.rows == 540 &&
                 status.value("frame_width", 0) == frame.cols &&
                 status.value("frame_height", 0) == frame.rows &&
                 status.value("detections", 0) == 1 && status.at("armors").size() == 1;
        }
      }
    } catch (const std::exception &) {
      // 发布线程仍可能正在写入；到超时再报告失败。
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}
}  // namespace

int main(int argc, char * argv[])
{
  bool once = false;
  std::filesystem::path directory = "/dev/shm/wlr_dashboard_test";
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--once")
      once = true;
    else if (arg == "--data-dir" && i + 1 < argc)
      directory = argv[++i];
    else if (arg == "--help") {
      std::cout << "用法: wlr_web_test [--once] [--data-dir DIR]\n";
      return 0;
    } else {
      std::cerr << "未知参数: " << arg << '\n';
      return 2;
    }
  }

  try {
    WlrDashboardPublisher dashboard(directory, 5.0, 960, 75);
    const auto run_id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    publish_sample(dashboard, 0, run_id);
    if (once) {
      if (!verify_sample(directory, run_id)) {
        std::cerr << "网页预览数据自检失败: " << directory << '\n';
        return 1;
      }
      std::cout << "网页预览数据自检通过: " << directory << '\n';
      return 0;
    }

    tools::Exiter exiter;
    std::cout << "正在发布模拟网页数据: " << directory << "；按 Ctrl+C 退出\n";
    for (int frame_number = 1; !exiter.exit(); ++frame_number) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      publish_sample(dashboard, frame_number, run_id);
    }
  } catch (const std::exception & error) {
    std::cerr << "网页测试失败: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
