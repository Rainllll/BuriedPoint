#include "include/buried.h"

#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>

#include "boost/locale/utf.hpp"
#include "buried_core.h"

namespace {

// An opaque handle is never dereferenced. A caller must acquire a live instance
// before use, so a concurrent Destroy can retire the handle and wait for callers.
struct Entry {
  explicit Entry(const char* dir) : client(std::in_place, dir) {}
  std::shared_mutex mutex;
  std::optional<Buried> client;
};

struct Registry {
  std::mutex mutex;
  uintptr_t next = 1;
  std::unordered_map<Buried*, std::shared_ptr<Entry>> entries;
};

Registry& Handles() {
  static Registry handles;
  return handles;
}

bool IsUtf8(std::string_view value) {
  namespace utf = boost::locale::utf;
  auto it = value.begin();
  while (it != value.end()) {
    if (utf::utf_traits<char>::decode(it, value.end()) >= utf::incomplete) {
      return false;
    }
  }
  return true;
}

template <typename Lock = std::shared_lock<std::shared_mutex>, typename Func>
int32_t WithClient(Buried* token, Func fn) noexcept {
  try {
    std::shared_ptr<Entry> entry;
    {
      auto& handles = Handles();
      std::lock_guard lock(handles.mutex);
      auto it = handles.entries.find(token);
      if (it == handles.entries.end()) {
        return kBuriedInvalidParam;
      }
      entry = it->second;
    }
    Lock lock(entry->mutex);
    return entry->client ? fn(*entry->client) : kBuriedInvalidParam;
  } catch (const std::exception&) {
    return kBuriedError;
  } catch (...) {
    return kBuriedUnknown;
  }
}

}  // namespace

extern "C" {

Buried* Buried_Create(const char* work_dir) {
  try {
    if (!work_dir || !*work_dir || !IsUtf8(work_dir)) {
      return nullptr;
    }
    auto entry = std::make_shared<Entry>(work_dir);
    auto& handles = Handles();
    std::lock_guard lock(handles.mutex);
    if (handles.next == 0) {
      return nullptr;
    }
    auto* token = reinterpret_cast<Buried*>(handles.next++);
    handles.entries.emplace(token, std::move(entry));
    return token;
  } catch (...) {
    return nullptr;
  }
}

void Buried_Destroy(Buried* token) {
  try {
    std::shared_ptr<Entry> entry;
    {
      auto& handles = Handles();
      std::lock_guard lock(handles.mutex);
      auto removed = handles.entries.extract(token);
      if (removed.empty()) {
        return;
      }
      entry = std::move(removed.mapped());
    }
    // Other instances stay usable while this instance drains its writes.
    std::unique_lock lock(entry->mutex);
    entry->client.reset();
  } catch (...) {
    // No exception may escape the C interface.
  }
}

int32_t Buried_Start(Buried* token, BuriedConfig* config) {
  return WithClient<std::unique_lock<std::shared_mutex>>(token, [config](Buried& client) {
    if (!config || !config->host || !config->port) {
      return kBuriedInvalidParam;
    }
    auto optional = [](const char* text) { return text ? text : ""; };
    Buried::Config params{config->host,
                          config->port,
                          optional(config->topic),
                          optional(config->user_id),
                          optional(config->app_version),
                          optional(config->app_name),
                          optional(config->custom_data),
                          config->upload_batch_size,
                          config->upload_interval_ms};
    if (!IsUtf8(params.host) || !IsUtf8(params.topic) || !IsUtf8(params.user_id) ||
        !IsUtf8(params.app_version) || !IsUtf8(params.app_name) || !IsUtf8(params.custom_data)) {
      return kBuriedInvalidParam;
    }
    return client.Start(params);
  });
}

int32_t Buried_Report(Buried* token, const char* title, const char* data, uint32_t priority) {
  return WithClient(token, [=](Buried& client) {
    if (!title || !data || !IsUtf8(title) || !IsUtf8(data)) {
      return kBuriedInvalidParam;
    }
    return client.Report(title, data, priority);
  });
}

int32_t Buried_Flush(Buried* token) {
  return WithClient(token, [](Buried& client) { return client.Flush(); });
}

int32_t Buried_SetUploadConfig(Buried* token, uint32_t batch_size, uint32_t interval_ms) {
  return WithClient(token, [=](Buried& client) { return client.SetUploadConfig(batch_size, interval_ms); });
}

int32_t Buried_GetUploadConfig(Buried* token, uint32_t* batch_size, uint32_t* interval_ms) {
  return WithClient(token, [=](Buried& client) { return client.GetUploadConfig(batch_size, interval_ms); });
}

}  // extern "C"
