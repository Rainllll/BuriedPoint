#include "report/http_report.h"

#include <algorithm>
#include <charconv>
#include <stdexcept>

#include "third_party/nlohmann/json.hpp"

namespace buried {

HttpTarget HttpTarget::Parse(std::string host, const std::string& port, std::string topic) {
  const bool secure = host.starts_with("https://");
  if (secure || host.starts_with("http://")) {
    host.erase(0, secure ? 8 : 7);
  }
  uint16_t number = 0;
  auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), number);
  const auto control = [](unsigned char c) { return c <= 0x20 || c == 0x7f; };
  const bool ipv6 = host.starts_with('[') && host.ends_with(']') && host.size() > 2;
  if (error != std::errc{} || end != port.data() + port.size() || number == 0 || host.empty() ||
      host.find_first_of("/?#@\\") != std::string::npos ||
      (!ipv6 && host.find_first_of("[]:") != std::string::npos) ||
      std::any_of(host.begin(), host.end(), control) || std::any_of(topic.begin(), topic.end(), control) ||
      topic.find_first_of("#\\") != std::string::npos) {
    throw std::invalid_argument("Invalid HTTP endpoint");
  }
  topic.erase(0, topic.find_first_not_of('/'));
  topic.insert(topic.begin(), '/');
  return {std::move(host), number, std::move(topic), secure};
}

bool HttpResponse::Acknowledged() const {
  if (status < 200 || status >= 300 || body.size() > kMaxBytes || body.find('\0') != std::string::npos) {
    return false;
  }
  auto response = nlohmann::json::parse(body, nullptr, false);
  if (!response.is_object()) {
    return false;
  }
  auto code = response.find("code");
  return code != response.end() && code->is_number_integer() && *code == 0;
}

}  // namespace buried
