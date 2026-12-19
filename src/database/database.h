#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace buried {

class BuriedDbImpl;
class BuriedDb {
 public:
  struct Data {
    int64_t id;
    int64_t priority;
    uint64_t timestamp;
    std::vector<char> content;
  };

  explicit BuriedDb(const std::filesystem::path& db_path);
  ~BuriedDb();

  void InsertData(const Data& data);
  void InsertDatas(std::span<const Data> rows);
  void DeleteData(const Data& data);
  void DeleteDatas(std::span<const Data> rows);
  void RejectData(int64_t id, const std::string& reason);
  std::vector<Data> QueryData(int32_t limit);
  std::string GetOrCreateDeviceId(const std::string& fallback);

 private:
  std::unique_ptr<BuriedDbImpl> impl_;
};

}  // namespace buried
