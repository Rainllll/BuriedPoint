#include "report/http_report.h"

#include <curl/curl.h>

#include <chrono>
#include <stdexcept>
#include <thread>

namespace buried {
namespace {

size_t AppendBody(char* bytes, size_t size, size_t count, void* context) noexcept {
  auto& body = *static_cast<std::string*>(context);
  if (!size || count > (HttpResponse::kMaxBytes - body.size()) / size) {
    return 0;
  }
  try {
    body.append(bytes, size * count);
    return size * count;
  } catch (...) {
    return 0;
  }
}

}  // namespace

class HttpReporter::Impl {
 public:
  explicit Impl(const HttpTarget& target) {
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) {
      throw std::runtime_error("Cannot initialize libcurl");
    }
    easy_.reset(curl_easy_init());
    multi_.reset(curl_multi_init());
    headers_.reset(curl_slist_append(nullptr, "Content-Type: application/json"));
    if (!easy_ || !multi_ || !headers_) {
      throw std::runtime_error("Cannot open libcurl session");
    }
    const auto url = (target.secure ? "https://" : "http://") + target.host + ":" +
                     std::to_string(target.port) + target.path;
    Set(CURLOPT_URL, url.c_str());
    Set(CURLOPT_NOSIGNAL, 1L);
    Set(CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    Set(CURLOPT_TIMEOUT_MS, 10000L);
    Set(CURLOPT_FOLLOWLOCATION, 0L);
    Set(CURLOPT_SSL_VERIFYPEER, 1L);
    Set(CURLOPT_SSL_VERIFYHOST, 2L);
    Set(CURLOPT_HTTPHEADER, headers_.get());
    Set(CURLOPT_WRITEFUNCTION, AppendBody);
  }

  HttpResponse Report(const std::string& body, std::stop_token stop) {
    HttpResponse response;
    Set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    Set(CURLOPT_POSTFIELDS, body.data());
    Set(CURLOPT_WRITEDATA, &response.body);
    if (curl_multi_add_handle(multi_.get(), easy_.get()) != CURLM_OK) {
      return {};
    }
    // Keep the connection pool across requests. Wake at least every 100 ms
    // while waiting for a socket so shutdown can cancel a stalled response.
    const bool complete = Perform(stop);
    curl_multi_remove_handle(multi_.get(), easy_.get());
    long status = 0;
    if (!complete || curl_easy_getinfo(easy_.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK) {
      return {};
    }
    response.status = static_cast<unsigned>(status);
    return response;
  }

 private:
  template <typename T>
  void Set(CURLoption option, T value) {
    if (curl_easy_setopt(easy_.get(), option, value) != CURLE_OK) {
      throw std::runtime_error("Cannot configure libcurl");
    }
  }

  bool Perform(std::stop_token stop) {
    using namespace std::chrono_literals;
    auto* multi = multi_.get();
    while (!stop.stop_requested()) {
      int running = 0;
      if (curl_multi_perform(multi, &running) != CURLM_OK) {
        break;
      }
      if (!running) {
        int remaining = 0;
        auto* message = curl_multi_info_read(multi, &remaining);
        return message && message->msg == CURLMSG_DONE && message->data.result == CURLE_OK;
      }
      int ready = 0;
#if LIBCURL_VERSION_NUM >= 0x074200
      if (curl_multi_poll(multi, nullptr, 0, 100, &ready) != CURLM_OK) {
        break;
      }
#else
      if (curl_multi_wait(multi, nullptr, 0, 100, &ready) != CURLM_OK) {
        break;
      }
      if (!ready) {
        // Older versions of curl_multi_wait return at once with no sockets.
        std::this_thread::sleep_for(10ms);
      }
#endif
    }
    return false;
  }

  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers_{nullptr, curl_slist_free_all};
  std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi_{nullptr, curl_multi_cleanup};
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy_{nullptr, curl_easy_cleanup};
};

HttpReporter::HttpReporter(HttpTarget target) : impl_(std::make_unique<Impl>(target)) {}
HttpReporter::~HttpReporter() = default;
HttpResponse HttpReporter::Report(std::string body, std::stop_token stop) {
  return impl_->Report(body, stop);
}

}  // namespace buried
