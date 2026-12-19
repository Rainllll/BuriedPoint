#pragma once

#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>

namespace buried {

struct HttpTarget {
  std::string host;
  uint16_t port;
  std::string path;
  bool secure;

  static HttpTarget Parse(std::string host, const std::string& port, std::string topic);
};

struct HttpResponse {
  static constexpr size_t kMaxBytes = 64 * 1024;
  unsigned status = 0;
  std::string body;

  bool Acknowledged() const;
};

// A session is reused by one upload worker. Cancellation never discards the batch.
class HttpReporter {
 public:
  explicit HttpReporter(HttpTarget target);
  ~HttpReporter();

  HttpResponse Report(std::string body, std::stop_token stop);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace buried
