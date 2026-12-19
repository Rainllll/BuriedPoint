#include "common/common_service.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <pwd.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/sysctl.h>
#endif
#endif

#include "buried_config.h"

namespace buried {

CommonService::CommonService() { Init(); }

// 跨平台的设备ID存储和读取
class DeviceIdStorage {
 public:
  static std::string GetStoragePath() {
#ifdef _WIN32
    // Windows: 使用注册表
    return "";  // 注册表不需要路径
#else
    // Unix-like系统: 使用配置文件
    const char* home = getenv("HOME");
    if (!home) {
      struct passwd* pw = getpwuid(getuid());
      home = pw ? pw->pw_dir : "/tmp";
    }
    return std::string(home) + "/.buried_config";
#endif
  }

  static void WriteDeviceId(const std::string& device_id) {
#ifdef _WIN32
    // Windows注册表实现
    HKEY h_key;
    LONG ret = ::RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Buried", 0, NULL, REG_OPTION_NON_VOLATILE,
                                 KEY_SET_VALUE, NULL, &h_key, NULL);
    if (ret != ERROR_SUCCESS) {
      return;
    }
    ret = ::RegSetValueExA(h_key, "device_id", 0, REG_SZ, reinterpret_cast<const BYTE*>(device_id.c_str()),
                           static_cast<DWORD>(device_id.size() + 1));
    ::RegCloseKey(h_key);
#else
    // Unix-like系统文件实现
    std::string config_path = GetStoragePath();
    std::ofstream file(config_path);
    if (file.is_open()) {
      file << "device_id=" << device_id << std::endl;
      file.close();
    }
#endif
  }

  static std::string ReadDeviceId() {
#ifdef _WIN32
    // Windows注册表实现
    HKEY h_key;
    LONG ret = ::RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Buried", 0, KEY_QUERY_VALUE, &h_key);
    if (ret != ERROR_SUCCESS) {
      return "";
    }
    char buf[1024] = {0};
    DWORD buf_size = sizeof(buf) - 1;
    ret = ::RegQueryValueExA(h_key, "device_id", NULL, NULL, reinterpret_cast<BYTE*>(buf), &buf_size);
    ::RegCloseKey(h_key);
    if (ret != ERROR_SUCCESS) {
      return "";
    }
    return buf;
#else
    // Unix-like系统文件实现
    std::string config_path = GetStoragePath();
    std::ifstream file(config_path);
    if (!file.is_open()) {
      return "";
    }

    std::string line;
    while (std::getline(file, line)) {
      if (line.find("device_id=") == 0) {
        return line.substr(10);  // 跳过"device_id="
      }
    }
    return "";
#endif
  }
};

/**
 * @brief 获取设备唯一标识符（跨平台实现）
 */
static std::string GetDeviceId() {
  static const std::string device_id = [] {
    auto id = DeviceIdStorage::ReadDeviceId();
    if (id.empty()) {
      id = CommonService::GetRandomId();
      DeviceIdStorage::WriteDeviceId(id);
    }
    return id;
  }();
  return device_id;
}

/**
 * @brief 获取生命周期 ID（跨平台实现）
 */
static std::string GetLifeCycleId() {
  static const std::string life_cycle_id = CommonService::GetRandomId();
  return life_cycle_id;
}

/**
 * @brief 获取当前操作系统的版本信息（跨平台实现）
 */
static std::string GetSystemVersion() {
#ifdef _WIN32
  // Windows实现
  OSVERSIONINFOEXA os_version_info;
  ZeroMemory(&os_version_info, sizeof(OSVERSIONINFOEXA));
  os_version_info.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEXA);
  ::GetVersionExA(reinterpret_cast<OSVERSIONINFOA*>(&os_version_info));

  return std::to_string(os_version_info.dwMajorVersion) + "." +
         std::to_string(os_version_info.dwMinorVersion) + "." + std::to_string(os_version_info.dwBuildNumber);
#elif defined(__APPLE__)
  // macOS实现
  char str[256];
  size_t size = sizeof(str);
  if (sysctlbyname("kern.osrelease", str, &size, NULL, 0) == 0) {
    return std::string(str);
  }
  return "Unknown";
#elif defined(__linux__)
  // Linux实现
  std::ifstream file("/proc/version");
  if (file.is_open()) {
    std::string line;
    std::getline(file, line);
    file.close();

    // 提取版本号
    size_t start = line.find("version ");
    if (start != std::string::npos) {
      start += 8;  // 跳过"version "
      size_t end = line.find(" ", start);
      if (end != std::string::npos) {
        return line.substr(start, end - start);
      }
    }
  }
  return "Unknown";
#else
  return "Unknown";
#endif
}

/**
 * @brief 获取当前设备的名称（跨平台实现）
 */
static std::string GetDeviceName() {
#ifdef _WIN32
  // Windows实现
  wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
  DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
  if (!GetComputerNameW(name, &size)) {
    return "Unknown";
  }
  char utf8[sizeof(name) * 2]{};
  if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr)) {
    return "Unknown";
  }
  return utf8;
#else
  // Unix-like系统实现
  char hostname[1024]{};
  if (gethostname(hostname, sizeof(hostname) - 1) == 0) {
    return std::string(hostname);
  }
  return "Unknown";
#endif
}

/**
 * @brief 获取当前进程的创建时间（跨平台实现）
 */
static std::string ReadProcessTime() {
#ifdef _WIN32
  FILETIME created, exited, kernel, user, local;
  SYSTEMTIME time;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) ||
      !FileTimeToLocalFileTime(&created, &local) || !FileTimeToSystemTime(&local, &time)) {
    return {};
  }
  char buf[64]{};
  sprintf_s(buf, "%04d-%02d-%02d %02d:%02d:%02d.%03d", time.wYear, time.wMonth, time.wDay, time.wHour,
            time.wMinute, time.wSecond, time.wMilliseconds);
  return buf;
#elif defined(__APPLE__) || defined(__linux__)
  std::time_t started{};
#ifdef __APPLE__
  struct proc_bsdinfo proc {};
  if (proc_pidinfo(getpid(), PROC_PIDTBSDINFO, 0, &proc, sizeof(proc)) <= 0) {
    return {};
  }
  started = proc.pbi_start_tvsec;
#else
  std::ifstream process("/proc/self/stat");
  std::string line;
  std::getline(process, line);
  // The second field can contain spaces and parentheses.
  const auto end = line.rfind(')');
  if (end == std::string::npos) {
    return {};
  }
  std::istringstream fields(line.substr(end + 1));
  std::string ignored;
  for (int field = 3; field < 22; ++field) {
    fields >> ignored;
  }
  long long ticks = 0;
  const auto frequency = sysconf(_SC_CLK_TCK);
  if (!(fields >> ticks) || frequency <= 0) {
    return {};
  }
  std::ifstream system("/proc/stat");
  while (std::getline(system, line)) {
    if (line.starts_with("btime ")) {
      std::istringstream boot(line.substr(6));
      if (boot >> started) {
        started += ticks / frequency;
      }
      break;
    }
  }
#endif
  std::tm local{};
  char buf[64]{};
  if (started && localtime_r(&started, &local)) {
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S.000", &local);
  }
  return buf;
#else
  return {};
#endif
}

std::string CommonService::GetProcessTime() {
  static const auto time = ReadProcessTime();
  return time;
}

std::string CommonService::GetNowDate(std::time_t time) {
  char buf[32]{};
#ifdef _WIN32
  ctime_s(buf, sizeof(buf), &time);
#else
  ctime_r(&time, buf);
#endif
  return buf;
}

std::string CommonService::GetRandomId() {
  static constexpr char chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  thread_local std::mt19937_64 rng = [] {
    std::random_device source;
    std::seed_seq seed{source(), source(), source(), source()};
    return std::mt19937_64(seed);
  }();
  std::uniform_int_distribution<size_t> dist{0, sizeof(chars) - 2};
  std::string result(32, '\0');
  std::generate(result.begin(), result.end(), [&] { return chars[dist(rng)]; });
  return result;
}

void CommonService::Init() {
  system_version = GetSystemVersion();
  device_name = GetDeviceName();
  device_id = GetDeviceId();
  buried_version = PROJECT_VER;
  lifecycle_id = GetLifeCycleId();
}

}  // namespace buried
