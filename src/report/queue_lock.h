#pragma once

#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace buried {

// Use the same OS file lock as the Rust SDK. A leftover file is harmless.
class QueueLock {
 public:
  explicit QueueLock(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    const auto path = directory / "uploader.lock";
#ifdef _WIN32
    file_ = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
      throw std::system_error(GetLastError(), std::system_category(), "Open uploader lock");
    }
    OVERLAPPED offset{};
    if (!LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD,
                    &offset)) {
      const auto code = GetLastError();
      CloseHandle(file_);
      throw std::system_error(code, std::system_category(), "Lock upload queue");
    }
#else
    file_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (file_ == -1) {
      throw std::system_error(errno, std::generic_category(), "Open uploader lock");
    }
    if (flock(file_, LOCK_EX | LOCK_NB) != 0) {
      const int code = errno;
      close(file_);
      throw std::system_error(code, std::generic_category(), "Lock upload queue");
    }
#endif
  }

  ~QueueLock() {
#ifdef _WIN32
    OVERLAPPED offset{};
    UnlockFileEx(file_, 0, MAXDWORD, MAXDWORD, &offset);
    CloseHandle(file_);
#else
    close(file_);
#endif
  }

  QueueLock(const QueueLock&) = delete;
  QueueLock& operator=(const QueueLock&) = delete;

 private:
#ifdef _WIN32
  HANDLE file_;
#else
  int file_;
#endif
};

}  // namespace buried
