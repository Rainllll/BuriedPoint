#include "report/buried_report.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "crypt/crypt.h"
#include "database/database.h"
#include "report/http_report.h"
#include "report/queue_lock.h"
#include "spdlog/spdlog.h"

namespace buried {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;
using Json = nlohmann::json;
constexpr size_t kMaxPending = 4096;
constexpr size_t kWriteBatch = 64;

struct Event {
  BuriedData data;
  WallClock::time_point created;
};

const std::string& CacheKey() {
  static const auto key = AESCrypt::GetKey("buried_salt", "buried_password");
  if (key.empty()) {
    throw std::runtime_error("Cannot initialize cache codec");
  }
  return key;
}

Json Metadata(const CommonService& service, BuriedDb& db) {
  return {{"user_id", service.user_id},
          {"app_version", service.app_version},
          {"app_name", service.app_name},
          {"custom_data", service.custom_data},
          {"system_version", service.system_version},
          {"device_name", service.device_name},
          {"device_id", db.GetOrCreateDeviceId(service.device_id)},
          {"buried_version", service.buried_version},
          {"lifecycle_id", service.lifecycle_id},
          {"process_time", CommonService::GetProcessTime()}};
}

}  // namespace

class BuriedReportImpl {
 public:
  BuriedReportImpl(std::shared_ptr<spdlog::logger> logger, const CommonService& service,
                   const std::filesystem::path& dir)
      : logger_(logger ? std::move(logger) : spdlog::default_logger()),
        http_(HttpTarget::Parse(service.host, service.port, service.topic)),
        directory_lock_(dir),
        db_(dir / "buried.db"),
        metadata_(Metadata(service, db_)) {}

  ~BuriedReportImpl() { Stop(); }

  void Start() {
    std::lock_guard lifecycle(lifecycle_mutex_);
    std::lock_guard lock(mutex_);
    if (running_ || stopping_) {
      return;
    }
    writer_ = std::thread([this] { WriteLoop(); });
    uploader_ = std::jthread([this](std::stop_token stop) { UploadLoop(stop); });
    running_ = true;
  }

  void Stop() {
    std::lock_guard lifecycle(lifecycle_mutex_);
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    writes_.notify_one();
    uploader_.request_stop();
    if (writer_.joinable()) {
      writer_.join();
    }
    if (uploader_.joinable()) {
      uploader_.join();
    }
  }

  bool InsertData(BuriedData data) {
    {
      std::lock_guard lock(mutex_);
      if (!running_ || stopping_ || failed_ || accepted_ - committed_ >= kMaxPending) {
        return false;
      }
      queue_.push_back({std::move(data), WallClock::now()});
      ++accepted_;
    }
    writes_.notify_one();
    return true;
  }

  bool Flush() {
    std::unique_lock lock(mutex_);
    if (!running_) {
      return false;
    }
    // Reports accepted after this snapshot do not extend the caller's wait.
    const auto target = accepted_;
    flushed_.wait(lock, [&] { return committed_ >= target || failed_; });
    return committed_ >= target;
  }

  bool SetUploadConfig(uint32_t batch_size, uint32_t interval_ms) {
    if (!BuriedReport::ValidConfig(batch_size, interval_ms)) {
      return false;
    }
    std::lock_guard lock(mutex_);
    if (batch_size) {
      batch_size_ = batch_size;
    }
    if (interval_ms && interval_.count() != interval_ms) {
      interval_ = std::chrono::milliseconds(interval_ms);
      schedule_.notify_one();
    }
    return true;
  }

  void GetUploadConfig(uint32_t* batch_size, uint32_t* interval_ms) {
    std::lock_guard lock(mutex_);
    if (batch_size) {
      *batch_size = batch_size_;
    }
    if (interval_ms) {
      *interval_ms = static_cast<uint32_t>(interval_.count());
    }
  }

 private:
  BuriedDb::Data Encode(Event& event) {
    auto& data = event.data;
    auto json = metadata_;
    json["title"] = std::move(data.title);
    json["data"] = std::move(data.data);
    json["priority"] = data.priority;
    json["timestamp"] = CommonService::GetNowDate(WallClock::to_time_t(event.created));
    json["report_id"] = CommonService::GetRandomId();
    const auto encrypted = encoder_.Encrypt(json.dump(-1, ' ', false, Json::error_handler_t::replace));
    if (encrypted.empty()) {
      throw std::runtime_error("Failed to encode cache record");
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(event.created.time_since_epoch());
    return {-1, data.priority, static_cast<uint64_t>(ms.count()), {encrypted.begin(), encrypted.end()}};
  }

  void WriteLoop() noexcept {
    try {
      std::vector<Event> events;
      std::vector<BuriedDb::Data> rows;
      events.reserve(kWriteBatch);
      rows.reserve(kWriteBatch);
      for (;;) {
        {
          std::unique_lock lock(mutex_);
          writes_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
          if (queue_.empty()) {
            return;
          }
          while (!queue_.empty() && events.size() < kWriteBatch) {
            events.push_back(std::move(queue_.front()));
            queue_.pop_front();
          }
        }
        for (auto& event : events) {
          rows.push_back(Encode(event));
        }
        db_.InsertDatas(rows);
        {
          std::lock_guard lock(mutex_);
          committed_ += rows.size();
        }
        flushed_.notify_all();
        events.clear();
        rows.clear();
      }
    } catch (...) {
      {
        std::lock_guard lock(mutex_);
        failed_ = true;
      }
      flushed_.notify_all();
      logger_->error("Local event commit failed. Further reports are disabled for this instance.");
    }
  }

  enum class Outcome { Complete, Retry, Split };

  Outcome Upload(uint32_t& limit, std::stop_token stop) {
    auto rows = db_.QueryData(static_cast<int32_t>(limit));
    Json payload = Json::array();
    std::erase_if(rows, [&](const auto& row) {
      auto text =
          row.content.empty() ? std::string{} : decoder_.Decrypt(row.content.data(), row.content.size());
      const auto first = text.find_first_not_of(" \r\n\t");
      if (first == std::string::npos || text[first] != '{' || !Json::accept(text)) {
        db_.RejectData(row.id, "invalid cache record");
        return true;
      }
      // The existing server expects an array of serialized JSON strings.
      payload.push_back(std::move(text));
      return false;
    });
    if (rows.empty() || stop.stop_requested()) {
      return Outcome::Complete;
    }

    const auto response = http_.Report(payload.dump(), stop);
    if (response.Acknowledged()) {
      db_.DeleteDatas(rows);
      return Outcome::Complete;
    }
    if (response.status == 413 || response.status == 422) {
      if (rows.size() == 1) {
        db_.RejectData(rows.front().id, "HTTP " + std::to_string(response.status));
        return Outcome::Complete;
      }
      limit = static_cast<uint32_t>(rows.size() / 2);
      return Outcome::Split;
    }
    if (!stop.stop_requested()) {
      logger_->warn("Upload not acknowledged (HTTP {}). Keeping {} events.", response.status, rows.size());
    }
    return Outcome::Retry;
  }

  void UploadLoop(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    auto interval = interval_;
    auto next = Clock::now() + interval;
    uint32_t limit = 0;
    unsigned retries = 0;
    while (!stop.stop_requested()) {
      if (schedule_.wait_until(lock, stop, next, [&] { return interval_ != interval; })) {
        interval = interval_;
        if (retries == 0) {
          next = Clock::now() + interval;
        }
        continue;
      }
      if (stop.stop_requested()) {
        return;
      }
      limit = limit ? (std::min)(batch_size_, limit) : batch_size_;
      lock.unlock();
      Outcome outcome = Outcome::Retry;
      try {
        outcome = Upload(limit, stop);
      } catch (const std::exception& e) {
        logger_->warn("Upload failed: {}", e.what());
      } catch (...) {
        logger_->warn("Upload failed");
      }
      lock.lock();
      interval = interval_;
      if (outcome == Outcome::Split) {
        next = Clock::now();
      } else if (outcome == Outcome::Retry) {
        const auto delay = (std::max)(interval, 1000ms) * (1u << retries);
        next = Clock::now() + (std::min)(delay, 60000ms);
        retries = (std::min)(retries + 1, 6u);
        limit = 0;
      } else {
        retries = 0;
        limit = 0;
        next = Clock::now() + interval;
      }
    }
  }

  std::shared_ptr<spdlog::logger> logger_;
  HttpReporter http_;
  QueueLock directory_lock_;
  BuriedDb db_;
  const Json metadata_;
  AESCrypt encoder_{CacheKey()};
  AESCrypt decoder_{CacheKey()};

  std::mutex lifecycle_mutex_;
  std::mutex mutex_;
  std::condition_variable writes_;
  std::condition_variable flushed_;
  std::condition_variable_any schedule_;
  std::deque<Event> queue_;
  uint64_t accepted_ = 0;
  uint64_t committed_ = 0;
  bool running_ = false;
  bool stopping_ = false;
  bool failed_ = false;
  uint32_t batch_size_ = 10;
  std::chrono::milliseconds interval_{5000};
  std::thread writer_;
  std::jthread uploader_;
};

BuriedReport::BuriedReport(std::shared_ptr<spdlog::logger> logger, CommonService service,
                           const std::filesystem::path& dir)
    : impl_(std::make_unique<BuriedReportImpl>(std::move(logger), service, dir)) {}
BuriedReport::~BuriedReport() = default;
void BuriedReport::Start() { impl_->Start(); }
bool BuriedReport::InsertData(BuriedData data) { return impl_->InsertData(std::move(data)); }
bool BuriedReport::Flush() { return impl_->Flush(); }
void BuriedReport::Stop() { impl_->Stop(); }

bool BuriedReport::ValidConfig(uint32_t batch_size, uint32_t interval_ms) {
  return batch_size <= 100 && (interval_ms == 0 || (interval_ms >= 100 && interval_ms <= 60000));
}

bool BuriedReport::SetUploadConfig(uint32_t batch_size, uint32_t interval_ms) {
  return impl_->SetUploadConfig(batch_size, interval_ms);
}

void BuriedReport::GetUploadConfig(uint32_t* batch_size, uint32_t* interval_ms) {
  impl_->GetUploadConfig(batch_size, interval_ms);
}

}  // namespace buried
