#include "wlr_dashboard.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tools/logger.hpp"

namespace
{
void write_atomic(const std::filesystem::path & path, const char * data, size_t size)
{
  const auto temporary = path.string() + ".tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if (!output.write(data, static_cast<std::streamsize>(size)))
    throw std::runtime_error("Failed to write dashboard data: " + temporary);
  output.close();
  if (!output) throw std::runtime_error("Failed to close dashboard data: " + temporary);
  std::filesystem::rename(temporary, path);
}
}  // namespace

WlrDashboardPublisher::WlrDashboardPublisher(
  std::filesystem::path directory, double fps, int max_width, int jpeg_quality)
: directory_(std::move(directory)), max_width_(max_width), jpeg_quality_(jpeg_quality)
{
  if (!std::isfinite(fps) || fps <= 0 || fps > 60)
    throw std::invalid_argument("wlr_web_fps must be in (0, 60]");
  if (max_width_ <= 0 || jpeg_quality_ < 1 || jpeg_quality_ > 100)
    throw std::invalid_argument("Invalid wlr dashboard image settings");
  interval_ = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
    std::chrono::duration<double>(1.0 / fps));
  std::filesystem::create_directories(directory_);
  worker_ = std::thread(&WlrDashboardPublisher::run, this);
}

WlrDashboardPublisher::~WlrDashboardPublisher()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  condition_.notify_one();
  if (worker_.joinable()) worker_.join();
}

bool WlrDashboardPublisher::due(std::chrono::steady_clock::time_point now) const
{
  return now >= next_publish_;
}

void WlrDashboardPublisher::publish(
  const cv::Mat & image, const std::list<auto_aim::Armor> & armors, nlohmann::json status,
  std::chrono::steady_clock::time_point now)
{
  next_publish_ = now + interval_;
  Snapshot snapshot{image.clone(), armors, std::move(status)};
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = std::move(snapshot);
  }
  condition_.notify_one();
}

void WlrDashboardPublisher::run()
{
  auto last_error = std::chrono::steady_clock::time_point{};
  while (true) {
    Snapshot snapshot;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      condition_.wait(lock, [&]() { return stopping_ || pending_.has_value(); });
      if (stopping_) return;
      snapshot = std::move(*pending_);
      pending_.reset();
    }
    try {
      write_frame(snapshot);
    } catch (const std::exception & error) {
      const auto now = std::chrono::steady_clock::now();
      if (now - last_error > std::chrono::seconds(5)) {
        tools::logger()->warn("[WLR] Web preview: {}", error.what());
        last_error = now;
      }
    }
  }
}

void WlrDashboardPublisher::write_frame(const Snapshot & snapshot)
{
  const auto & image = snapshot.image;
  const auto & armors = snapshot.armors;
  auto status = snapshot.status;
  const double scale = std::min(1.0, static_cast<double>(max_width_) / image.cols);
  cv::Mat preview;
  if (scale < 1.0)
    cv::resize(image, preview, {}, scale, scale, cv::INTER_AREA);
  else
    preview = image.clone();

  status["armors"] = nlohmann::json::array();
  for (const auto & armor : armors) {
    const auto color =
      armor.color == auto_aim::red ? cv::Scalar(70, 80, 255) : cv::Scalar(255, 180, 60);
    std::vector<cv::Point> points;
    for (const auto & point : armor.points)
      points.emplace_back(cvRound(point.x * scale), cvRound(point.y * scale));
    if (points.size() >= 4) cv::polylines(preview, points, true, color, 2, cv::LINE_AA);

    const auto & name = auto_aim::ARMOR_NAMES.at(armor.name);
    const auto & color_name = auto_aim::COLORS.at(armor.color);
    const auto label = cv::format("%s %s %.2f", color_name.c_str(), name.c_str(), armor.confidence);
    const auto label_point = cv::Point(
      std::clamp(cvRound(armor.center.x * scale), 0, preview.cols - 1),
      std::clamp(cvRound(armor.center.y * scale) - 12, 0, preview.rows - 1));
    cv::putText(preview, label, label_point, cv::FONT_HERSHEY_SIMPLEX, 0.55, color, 2, cv::LINE_AA);
    status["armors"].push_back(
      {{"name", name}, {"color", color_name}, {"confidence", armor.confidence}});
  }

  std::vector<uint8_t> jpeg;
  if (!cv::imencode(".jpg", preview, jpeg, {cv::IMWRITE_JPEG_QUALITY, jpeg_quality_}))
    throw std::runtime_error("Failed to encode dashboard frame");
  status["time_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
  status["frame_width"] = preview.cols;
  status["frame_height"] = preview.rows;

  write_atomic(directory_ / "frame.jpg", reinterpret_cast<const char *>(jpeg.data()), jpeg.size());
  const auto json = status.dump();
  write_atomic(directory_ / "status.json", json.data(), json.size());
}
