#include <vector>

#include "gtest/gtest.h"
#include "src/database/database.h"

using buried::BuriedDb;

TEST(DbTest, PriorityThenFifoWithFullUnsignedRange) {
  BuriedDb db(":memory:");
  const std::vector<BuriedDb::Data> records{
      {-1, 1, 123, {'a'}}, {-1, UINT32_MAX, 124, {'b'}}, {-1, UINT32_MAX, 125, {'c'}}, {-1, 0, 126, {'d'}}};
  db.InsertDatas(records);
  auto rows = db.QueryData(2);
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows[0].priority, UINT32_MAX);
  EXPECT_EQ(rows[0].content, records[1].content);
  EXPECT_EQ(rows[1].content, records[2].content);
  db.DeleteDatas(rows);
  rows = db.QueryData(10);
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows.front().priority, 1);
  db.DeleteData(rows.front());
  ASSERT_EQ(db.QueryData(10).size(), 1U);
  EXPECT_EQ(db.QueryData(10).front().priority, 0);
}

TEST(DbTest, RejectionExcludesOnlyOneRecord) {
  BuriedDb db(":memory:");
  db.InsertData({-1, 5, 0, {}});
  db.InsertData({-1, 1, 0, {'b'}});
  const auto rows = db.QueryData(10);
  ASSERT_EQ(rows.size(), 2U);
  db.RejectData(rows.front().id, "invalid cache record");
  const auto remaining = db.QueryData(10);
  ASSERT_EQ(remaining.size(), 1U);
  EXPECT_EQ(remaining.front().id, rows.back().id);
  db.DeleteDatas(rows);
  EXPECT_TRUE(db.QueryData(10).empty());
}
