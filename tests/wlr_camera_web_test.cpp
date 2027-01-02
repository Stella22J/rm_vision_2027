#include <libusb-1.0/libusb.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "io/camera.hpp"
#include "src/wlr_dashboard.hpp"
#include "tasks/auto_aim/yolo.hpp"
#include "tools/exiter.hpp"

namespace
{
// 先确认 USB 相机可由当前用户打开，避免无权限时阻塞在 Camera::read()。
void check_camera_access(const std::string & vid_pid)
{
  const auto separator = vid_pid.find(':');
  if (separator == std::string::npos) throw std::invalid_argument("vid_pid 应为 16 进制的 VID:PID");
  const auto vid = std::stoul(vid_pid.substr(0, separator), nullptr, 16);
  const auto pid = std::stoul(vid_pid.substr(separator + 1), nullptr, 16);
  if (vid > 0xffff || pid > 0xffff) throw std::invalid_argument("vid_pid 超出 USB 设备号范围");

  libusb_context * context = nullptr;
  const auto init_result = libusb_init(&context);
  if (init_result != LIBUSB_SUCCESS)
    throw std::runtime_error(std::string("libusb 初始化失败: ") + libusb_error_name(init_result));

  libusb_device ** devices = nullptr;
  const auto count = libusb_get_device_list(context, &devices);
  if (count < 0) {
    libusb_exit(context);
    throw std::runtime_error(std::string("USB 枚举失败: ") + libusb_error_name(count));
  }

  bool found = false;
  int open_result = LIBUSB_ERROR_NO_DEVICE;
  for (ssize_t i = 0; i < count; ++i) {
    libusb_device_descriptor descriptor{};
    if (libusb_get_device_descriptor(devices[i], &descriptor) != LIBUSB_SUCCESS) continue;
    if (descriptor.idVendor != vid || descriptor.idProduct != pid) continue;
    found = true;
    libusb_device_handle * handle = nullptr;
    open_result = libusb_open(devices[i], &handle);
    if (handle) libusb_close(handle);
    break;
  }
  libusb_free_device_list(devices, 1);
  libusb_exit(context);
  if (!found) throw std::runtime_error("未找到相机，请检查 lsusb -d " + vid_pid);
  if (open_result != LIBUSB_SUCCESS)
    throw std::runtime_error(
      std::string("无法打开相机 USB 设备: ") + libusb_error_name(open_result) +
      "；请检查 /dev/bus/usb 权限");
}

class WebServer
{
public:
  WebServer(const std::filesystem::path & directory, int port)
  {
    const auto script = std::filesystem::path("run/web_dashboard/server.py");
    if (!std::filesystem::is_regular_file(script))
      throw std::runtime_error("请从仓库根目录运行，找不到 " + script.string());
    const auto port_arg = std::to_string(port);
    const auto directory_arg = directory.string();
    pid_ = fork();
    if (pid_ < 0) throw std::runtime_error("无法启动网页服务子进程");
    if (pid_ == 0) {
      execlp(
        "python3", "python3", script.c_str(), "--host", "0.0.0.0", "--port", port_arg.c_str(),
        "--data-dir", directory_arg.c_str(), nullptr);
      _exit(127);
    }
    // Python 启动或端口绑定失败时，及时向用户报告。
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int status = 0;
    if (waitpid(pid_, &status, WNOHANG) == pid_) {
      pid_ = -1;
      throw std::runtime_error("网页服务启动失败，请检查 python3 和端口占用情况");
    }
  }

  ~WebServer()
  {
    if (pid_ <= 0) return;
    int status = 0;
    if (waitpid(pid_, &status, WNOHANG) == 0) kill(pid_, SIGTERM);
    waitpid(pid_, &status, 0);
  }

  WebServer(const WebServer &) = delete;
  WebServer & operator=(const WebServer &) = delete;

private:
  pid_t pid_ = -1;
};

bool verify_preview(const std::filesystem::path & directory, const std::string & run_id)
{
  for (int attempt = 0; attempt < 150; ++attempt) {
    try {
      std::ifstream input(directory / "status.json");
      if (input) {
        const auto status = nlohmann::json::parse(input);
        if (status.value("test_run_id", "") == run_id) {
          const auto image = cv::imread((directory / "frame.jpg").string());
          return !image.empty() && status.value("frame_width", 0) == image.cols &&
                 status.value("frame_height", 0) == image.rows;
        }
      }
    } catch (const std::exception &) {
      // 发布线程尚未完成时继续等待。
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}
}  // namespace

int main(int argc, char * argv[])
{
  std::string config_path = "configs/wlr.yaml";
  // 按用户隔离预览目录，避免先前用 sudo 运行后留下 root 所有的目录。
  std::filesystem::path directory = "/dev/shm/wlr_camera_web_test_" + std::to_string(getuid());
  int port = 8080;
  bool no_detect = false;
  bool once = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc)
      config_path = argv[++i];
    else if (arg == "--data-dir" && i + 1 < argc)
      directory = argv[++i];
    else if (arg == "--port" && i + 1 < argc) {
      try {
        port = std::stoi(argv[++i]);
      } catch (const std::exception &) {
        std::cerr << "端口必须是整数\n";
        return 2;
      }
    } else if (arg == "--no-detect")
      no_detect = true;
    else if (arg == "--once")
      once = true;
    else if (arg == "--help") {
      std::cout << "用法: wlr_camera_web_test [--config YAML] [--data-dir DIR] "
                   "[--port PORT] [--no-detect] [--once]\n";
      return 0;
    } else {
      std::cerr << "未知参数: " << arg << '\n';
      return 2;
    }
  }

  try {
    if (port < 1 || port > 65535) throw std::invalid_argument("端口必须在 1 到 65535 之间");
    const auto yaml = YAML::LoadFile(config_path);
    if (yaml["camera_name"].as<std::string>() != "hikrobot")
      throw std::invalid_argument("此测试入口使用海康工业相机，请将 camera_name 设为 hikrobot");
    check_camera_access(yaml["vid_pid"].as<std::string>());

    WlrDashboardPublisher dashboard(
      directory, yaml["wlr_web_fps"].as<double>(), yaml["wlr_web_width"].as<int>(),
      yaml["wlr_web_jpeg_quality"].as<int>());
    WebServer server(directory, port);
    io::Camera camera(config_path);
    std::unique_ptr<auto_aim::YOLO> yolo;
    if (!no_detect) yolo = std::make_unique<auto_aim::YOLO>(config_path, false);
    tools::Exiter exiter;

    const auto run_id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    auto last_report = std::chrono::steady_clock::now();
    int camera_frames = 0;
    int processed_frames = 0;
    double camera_fps = 0;
    double processing_fps = 0;
    std::cout << "真实相机网页测试: http://127.0.0.1:" << port
              << "；局域网请使用实机 IP；按 Ctrl+C 退出" << std::endl;
    while (!exiter.exit()) {
      cv::Mat image;
      std::chrono::steady_clock::time_point capture_time;
      camera.read(image, capture_time);
      if (image.empty()) continue;
      const auto now = std::chrono::steady_clock::now();
      // 每次成功取帧都计数，网页发布频率不影响相机取帧率。
      ++camera_frames;
      const auto elapsed = std::chrono::duration<double>(now - last_report).count();
      if (elapsed >= 1.0) {
        camera_fps = camera_frames / elapsed;
        processing_fps = processed_frames / elapsed;
        camera_frames = 0;
        processed_frames = 0;
        last_report = now;
      }
      if (!dashboard.due(now)) continue;
      std::list<auto_aim::Armor> armors;
      if (yolo) armors = yolo->detect(image);
      ++processed_frames;
      nlohmann::json status{
        {"source", "camera_test"},  {"test_run_id", run_id},       {"camera_fps", camera_fps},
        {"fps", processing_fps},    {"detections", armors.size()}, {"tracking", false},
        {"control_enabled", false}, {"control_active", false},     {"fire_enabled", false},
        {"fire_requested", false},  {"command_limit", false}};
      dashboard.publish(image, armors, std::move(status), now);
      if (once) {
        if (!verify_preview(directory, run_id))
          throw std::runtime_error("未能写出真实相机的网页预览数据");
        std::cout << "真实相机预览自检通过: " << directory << '\n';
        break;
      }
    }
  } catch (const std::exception & error) {
    std::cerr << "真实相机网页测试失败: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
