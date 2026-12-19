#include "database/database.h"

#include <mutex>
#include <stdexcept>

#include "third_party/sqlite/sqlite3.h"

namespace buried {

class BuriedDbImpl {
 public:
  explicit BuriedDbImpl(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    sqlite3* raw = nullptr;
    const int result = sqlite3_open(std::string(utf8.begin(), utf8.end()).c_str(), &raw);
    db_.reset(raw);
    Check(result);
    Check(sqlite3_busy_timeout(raw, 3000));
    Exec(R"sql(
      PRAGMA journal_mode=WAL;
      PRAGMA synchronous=FULL;
      PRAGMA foreign_keys=ON;
      CREATE TABLE IF NOT EXISTS buried_data (
        id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL, priority INTEGER NOT NULL,
        timestamp INTEGER NOT NULL, content BLOB NOT NULL
      );
      CREATE INDEX IF NOT EXISTS buried_priority ON buried_data(priority DESC, id ASC);
      CREATE TABLE IF NOT EXISTS buried_rejected (
        event_id INTEGER PRIMARY KEY REFERENCES buried_data(id) ON DELETE CASCADE, reason TEXT NOT NULL
      );
      CREATE TABLE IF NOT EXISTS buried_metadata (name TEXT PRIMARY KEY, value TEXT NOT NULL);
    )sql");
    insert_ = Prepare("INSERT INTO buried_data(priority, timestamp, content) VALUES (?, ?, ?)");
  }

  void Insert(std::span<const BuriedDb::Data> rows) {
    if (rows.empty()) {
      return;
    }
    std::lock_guard lock(mutex_);
    Exec("BEGIN IMMEDIATE");
    auto* stmt = insert_.get();
    try {
      for (const auto& row : rows) {
        Check(sqlite3_bind_int64(stmt, 1, row.priority));
        Check(sqlite3_bind_int64(stmt, 2, static_cast<int64_t>(row.timestamp)));
        if (row.content.empty()) {
          Check(sqlite3_bind_zeroblob(stmt, 3, 0));
        } else {
          Check(sqlite3_bind_blob64(stmt, 3, row.content.data(), row.content.size(), SQLITE_STATIC));
        }
        Step(stmt);
        Check(sqlite3_reset(stmt));
      }
      Check(sqlite3_clear_bindings(stmt));
      Exec("COMMIT");
    } catch (...) {
      sqlite3_reset(stmt);
      sqlite3_clear_bindings(stmt);
      sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
      throw;
    }
  }

  std::vector<BuriedDb::Data> Query(int32_t limit) {
    std::lock_guard lock(mutex_);
    auto stmt = Prepare(
        "SELECT id, priority, timestamp, content FROM buried_data "
        "WHERE id NOT IN (SELECT event_id FROM buried_rejected) "
        "ORDER BY priority DESC, id ASC LIMIT ?");
    auto* query = stmt.get();
    Check(sqlite3_bind_int(query, 1, limit));
    std::vector<BuriedDb::Data> rows;
    while (Step(query)) {
      BuriedDb::Data row{sqlite3_column_int64(query, 0),
                         sqlite3_column_int64(query, 1),
                         static_cast<uint64_t>(sqlite3_column_int64(query, 2)),
                         {}};
      const auto* blob = static_cast<const char*>(sqlite3_column_blob(query, 3));
      const int length = sqlite3_column_bytes(query, 3);
      if (blob && length > 0) {
        row.content.assign(blob, blob + length);
      }
      rows.emplace_back(std::move(row));
    }
    return rows;
  }

  void Delete(std::span<const BuriedDb::Data> rows) {
    if (rows.empty()) {
      return;
    }
    std::lock_guard lock(mutex_);
    std::string sql = "DELETE FROM buried_data WHERE id IN (?";
    for (size_t i = 1; i < rows.size(); ++i) {
      sql += ",?";
    }
    sql += ')';
    auto stmt = Prepare(sql.c_str());
    int index = 1;
    for (const auto& row : rows) {
      Check(sqlite3_bind_int64(stmt.get(), index++, row.id));
    }
    Step(stmt.get());
  }

  void Reject(int64_t id, const std::string& reason) {
    std::lock_guard lock(mutex_);
    auto stmt = Prepare("INSERT OR IGNORE INTO buried_rejected(event_id, reason) VALUES (?, ?)");
    Check(sqlite3_bind_int64(stmt.get(), 1, id));
    Check(sqlite3_bind_text(stmt.get(), 2, reason.c_str(), -1, SQLITE_TRANSIENT));
    Step(stmt.get());
  }

  std::string DeviceId(const std::string& fallback) {
    std::lock_guard lock(mutex_);
    auto save = Prepare("INSERT OR IGNORE INTO buried_metadata(name, value) VALUES ('device_id', ?)");
    Check(sqlite3_bind_text(save.get(), 1, fallback.c_str(), -1, SQLITE_TRANSIENT));
    Step(save.get());
    auto query = Prepare("SELECT value FROM buried_metadata WHERE name='device_id'");
    if (Step(query.get())) {
      if (auto* value = sqlite3_column_text(query.get(), 0)) {
        return reinterpret_cast<const char*>(value);
      }
    }
    return fallback;
  }

 private:
  using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

  void Check(int code) const {
    if (code != SQLITE_OK) {
      throw std::runtime_error(sqlite3_errmsg(db_.get()));
    }
  }

  void Exec(const char* sql) { Check(sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr)); }

  Statement Prepare(const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    Check(sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr));
    return Statement(stmt, sqlite3_finalize);
  }

  bool Step(sqlite3_stmt* stmt) {
    const int result = sqlite3_step(stmt);
    if (result != SQLITE_ROW && result != SQLITE_DONE) {
      Check(result);
    }
    return result == SQLITE_ROW;
  }

  std::mutex mutex_;
  std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db_{nullptr, sqlite3_close_v2};
  Statement insert_{nullptr, sqlite3_finalize};
};

BuriedDb::BuriedDb(const std::filesystem::path& path) : impl_(std::make_unique<BuriedDbImpl>(path)) {}
BuriedDb::~BuriedDb() = default;

void BuriedDb::InsertData(const Data& data) { InsertDatas({&data, 1}); }
void BuriedDb::InsertDatas(std::span<const Data> rows) { impl_->Insert(rows); }
void BuriedDb::DeleteData(const Data& data) { DeleteDatas({&data, 1}); }
void BuriedDb::DeleteDatas(std::span<const Data> rows) { impl_->Delete(rows); }
void BuriedDb::RejectData(int64_t id, const std::string& reason) { impl_->Reject(id, reason); }
std::vector<BuriedDb::Data> BuriedDb::QueryData(int32_t limit) { return impl_->Query(limit); }
std::string BuriedDb::GetOrCreateDeviceId(const std::string& fallback) { return impl_->DeviceId(fallback); }

}  // namespace buried
