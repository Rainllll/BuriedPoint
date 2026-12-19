#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "common/common_service.h"

namespace spdlog {
class logger;
}

namespace buried {

struct BuriedData {
  std::string title;
  std::string data;
  uint32_t priority = 0;
};

class BuriedReportImpl;
class BuriedReport {
 public:
  BuriedReport(std::shared_ptr<spdlog::logger> logger, CommonService common_service,
               const std::filesystem::path& work_path);
  ~BuriedReport();

  void Start();
  bool InsertData(BuriedData data);
  bool Flush();
  void Stop();

  static bool ValidConfig(uint32_t batch_size, uint32_t interval_ms);
  bool SetUploadConfig(uint32_t batch_size, uint32_t interval_ms);
  void GetUploadConfig(uint32_t* batch_size, uint32_t* interval_ms);

 private:
  std::unique_ptr<BuriedReportImpl> impl_;
};

}  // namespace buried
