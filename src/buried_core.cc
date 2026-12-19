#include "buried_core.h"

#include <filesystem>

#include "common/common_service.h"
#include "report/buried_report.h"
#include "spdlog/sinks/rotating_file_sink.h"
#include "spdlog/spdlog.h"
#include "third_party/nlohmann/json.hpp"

void Buried::InitWorkPath_(const std::string& work_dir) {
  work_path_ = std::filesystem::absolute(std::u8string(work_dir.begin(), work_dir.end())) / "buried";
  std::filesystem::create_directories(work_path_);
}

void Buried::InitLogger_() {
  const auto file = work_path_ / "buried.log";
#ifdef SPDLOG_WCHAR_FILENAMES
  const auto& name = file.native();
#else
  const auto name = file.string();
#endif
  auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(name, 2 * 1024 * 1024, 3);
  logger_ = std::make_shared<spdlog::logger>("buried", std::move(sink));
  logger_->set_level(spdlog::level::warn);
  logger_->flush_on(spdlog::level::err);
}

std::shared_ptr<spdlog::logger> Buried::Logger() { return logger_; }

Buried::Buried(const std::string& work_dir) {
  InitWorkPath_(work_dir);
  InitLogger_();
}

Buried::~Buried() = default;

BuriedResult Buried::Start(const Config& config) {
  if (buried_report_) {
    return kBuriedError;
  }
  if (!buried::BuriedReport::ValidConfig(config.upload_batch_size, config.upload_interval_ms)) {
    return kBuriedInvalidParam;
  }
  auto custom = config.custom_data.empty() ? nlohmann::json::object()
                                           : nlohmann::json::parse(config.custom_data, nullptr, false);
  if (custom.is_discarded()) {
    return kBuriedInvalidParam;
  }

  buried::CommonService service;
  service.host = config.host;
  service.port = config.port;
  service.topic = config.topic;
  service.user_id = config.user_id;
  service.app_version = config.app_version;
  service.app_name = config.app_name;
  service.custom_data = std::move(custom);

  try {
    auto reporter = std::make_unique<buried::BuriedReport>(logger_, std::move(service), work_path_);
    reporter->SetUploadConfig(config.upload_batch_size, config.upload_interval_ms);
    reporter->Start();
    buried_report_ = std::move(reporter);
    return kBuriedOk;
  } catch (const std::invalid_argument&) {
    return kBuriedInvalidParam;
  } catch (const std::exception& e) {
    logger_->error("Failed to start reporter: {}", e.what());
    return kBuriedError;
  }
}

BuriedResult Buried::Report(std::string title, std::string data, uint32_t priority) {
  if (!buried_report_ || !buried_report_->InsertData({std::move(title), std::move(data), priority})) {
    return kBuriedError;
  }
  return kBuriedOk;
}

BuriedResult Buried::Flush() { return buried_report_ && buried_report_->Flush() ? kBuriedOk : kBuriedError; }

BuriedResult Buried::SetUploadConfig(uint32_t batch_size, uint32_t interval_ms) {
  return buried_report_ && buried_report_->SetUploadConfig(batch_size, interval_ms) ? kBuriedOk
                                                                                    : kBuriedError;
}

BuriedResult Buried::GetUploadConfig(uint32_t* batch_size, uint32_t* interval_ms) {
  if (!buried_report_) {
    return kBuriedError;
  }
  buried_report_->GetUploadConfig(batch_size, interval_ms);
  return kBuriedOk;
}
