#ifndef WLR_DASHBOARD_HPP
#define WLR_DASHBOARD_HPP

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <list>
#include <mutex>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <optional>
#include <thread>

#include "tasks/auto_aim/armor.hpp"

class WlrDashboardPublisher
{
public:
  WlrDashboardPublisher(
    std::filesystem::path directory, double fps, int max_width, int jpeg_quality);
  ~WlrDashboardPublisher();

  bool due(std::chrono::steady_clock::time_point now) const;
  void publish(
    const cv::Mat & image, const std::list<auto_aim::Armor> & armors, nlohmann::json status,
    std::chrono::steady_clock::time_point now);

private:
  struct Snapshot
  {
    cv::Mat image;
    std::list<auto_aim::Armor> armors;
    nlohmann::json status;
  };

  void run();
  void write_frame(const Snapshot & snapshot);

  std::filesystem::path directory_;
  std::chrono::steady_clock::duration interval_;
  std::chrono::steady_clock::time_point next_publish_{};
  int max_width_;
  int jpeg_quality_;
  std::mutex mutex_;
  std::condition_variable condition_;
  std::optional<Snapshot> pending_;
  std::thread worker_;
  bool stopping_ = false;
};

#endif  // WLR_DASHBOARD_HPP
