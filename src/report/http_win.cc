#include "report/http_report.h"

#include <windows.h>
#include <winhttp.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace buried {
namespace {

using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
using Clock = std::chrono::steady_clock;

std::wstring Wide(const std::string& utf8) {
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), -1, nullptr, 0);
  if (!count) {
    throw std::invalid_argument("Invalid UTF-8 in endpoint");
  }
  std::wstring result(count, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), -1, result.data(), count);
  result.pop_back();
  return result;
}

// Only the upload worker issues WinHTTP operations. The callback signals their
// completion and never touches the SDK, the database, or another request.
class Request {
 public:
  Request(HINTERNET connection, const std::wstring& path, bool secure)
      : request_(WinHttpOpenRequest(connection, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0),
                 WinHttpCloseHandle) {}

  ~Request() {
    // WinHttpCloseHandle cancels outstanding operations asynchronously. Keep
    // this context and both I/O buffers alive until the final notification.
    request_.reset();
    if (attached_) {
      std::unique_lock lock(mutex_);
      ready_.wait(lock, [&] { return closed_; });
    }
  }

  HttpResponse Post(std::string& body, std::stop_token stop) {
    auto* handle = request_.get();
    if (!handle || stop.stop_requested() || body.size() > MAXDWORD) {
      return {};
    }
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
    if (!WinHttpSetOption(handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) ||
        !WinHttpSetOption(handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        WinHttpSetStatusCallback(handle, Notify,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      return {};
    }
    attached_ = true;

    const auto length = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(handle, L"Content-Type: application/json\r\n", -1L, body.data(), length, length,
                            context) ||
        !Wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, stop) ||
        !WinHttpReceiveResponse(handle, nullptr) || !Wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, stop)) {
      return {};
    }

    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
      return {};
    }
    HttpResponse response{static_cast<unsigned>(status), {}};
    if (status < 200 || status >= 300) {
      return response;
    }
    for (;;) {
      if (!WinHttpReadData(handle, buffer_.data(), static_cast<DWORD>(buffer_.size()), nullptr) ||
          !Wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, stop)) {
        return {};
      }
      if (bytes_ == 0) {
        return response;
      }
      if (bytes_ > HttpResponse::kMaxBytes - response.body.size()) {
        return {};
      }
      response.body.append(buffer_.data(), bytes_);
    }
  }

 private:
  static void CALLBACK Notify(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD length) {
    if (!context || status == WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) {
      return;
    }
    auto& self = *reinterpret_cast<Request*>(context);
    std::lock_guard lock(self.mutex_);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
      self.closed_ = true;
    } else {
      self.status_ = status;
      self.bytes_ = length;
    }
    self.ready_.notify_one();
  }

  bool Wait(DWORD expected, std::stop_token stop) {
    std::unique_lock lock(mutex_);
    const bool signalled = ready_.wait_until(lock, stop, deadline_, [&] { return status_ != 0; });
    return signalled && std::exchange(status_, 0) == expected && !stop.stop_requested() &&
           Clock::now() < deadline_;
  }

  Handle request_;
  const Clock::time_point deadline_ = Clock::now() + std::chrono::seconds(10);
  std::mutex mutex_;
  std::condition_variable_any ready_;
  bool attached_ = false;
  bool closed_ = false;
  DWORD status_ = 0;
  DWORD bytes_ = 0;
  std::array<char, 8192> buffer_{};
};

}  // namespace

class HttpReporter::Impl {
 public:
  explicit Impl(const HttpTarget& target)
      : path_(Wide(target.path)),
        secure_(target.secure),
        session_(WinHttpOpen(L"BuriedPoint", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC),
                 WinHttpCloseHandle),
        connection_(nullptr, WinHttpCloseHandle) {
    if (!session_ || !WinHttpSetTimeouts(session_.get(), 3000, 3000, 10000, 10000)) {
      throw std::runtime_error("Cannot open WinHTTP session");
    }
    connection_.reset(WinHttpConnect(session_.get(), Wide(target.host).c_str(), target.port, 0));
    if (!connection_) {
      throw std::runtime_error("Cannot create WinHTTP connection");
    }
  }

  HttpResponse Report(std::string& body, std::stop_token stop) {
    Request request(connection_.get(), path_, secure_);
    return request.Post(body, stop);
  }

 private:
  std::wstring path_;
  bool secure_;
  Handle session_;
  Handle connection_;
};

HttpReporter::HttpReporter(HttpTarget target) : impl_(std::make_unique<Impl>(target)) {}
HttpReporter::~HttpReporter() = default;
HttpResponse HttpReporter::Report(std::string body, std::stop_token stop) {
  return impl_->Report(body, stop);
}

}  // namespace buried
