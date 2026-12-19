#include <filesystem>
#include <memory>
#include <thread>

#include "gtest/gtest.h"
#include "include/buried.h"
#include "src/common/common_service.h"
#include "src/database/database.h"

namespace {

class BuriedBasicTest : public testing::Test {
 protected:
  void SetUp() override {
    config.host = "127.0.0.1";
    config.port = "1";
    config.upload_interval_ms = 60000;
    sdk.reset(Buried_Create(path.c_str()));
    ASSERT_NE(sdk, nullptr);
  }

  void TearDown() override {
    sdk.reset();
    std::filesystem::remove_all(path);
  }

  const std::string path = "sdk-test-" + buried::CommonService::GetRandomId();
  BuriedConfig config{};
  std::unique_ptr<Buried, decltype(&Buried_Destroy)> sdk{nullptr, Buried_Destroy};
};

TEST_F(BuriedBasicTest, ImmediateDestroyDrainsAllAcceptedEvents) {
  ASSERT_EQ(Buried_Start(sdk.get(), &config), 0);
  for (int i = 0; i < 100; ++i) {
    ASSERT_EQ(Buried_Report(sdk.get(), "event", "{}", i), 0);
  }
  sdk.reset();
  buried::BuriedDb db(std::filesystem::path(path) / "buried" / "buried.db");
  EXPECT_EQ(db.QueryData(101).size(), 100U);
}

TEST_F(BuriedBasicTest, RejectInvalidStartWithoutPoisoningHandle) {
  config.upload_batch_size = 101;
  EXPECT_EQ(Buried_Start(sdk.get(), &config), 1);
  config.upload_batch_size = 100;
  config.custom_data = "bad json";
  EXPECT_EQ(Buried_Start(sdk.get(), &config), 1);
  config.custom_data = "";
  EXPECT_EQ(Buried_Start(sdk.get(), &config), 0);
  EXPECT_EQ(Buried_Start(sdk.get(), &config), 2);
}

TEST_F(BuriedBasicTest, ConfigurationIsAnAtomicPair) {
  ASSERT_EQ(Buried_Start(sdk.get(), &config), 0);
  ASSERT_EQ(Buried_SetUploadConfig(sdk.get(), 1, 300), 0);
  std::thread writer([&] {
    for (int i = 0; i < 5000; ++i) {
      EXPECT_EQ(Buried_SetUploadConfig(sdk.get(), i % 2 ? 1 : 2, i % 2 ? 300 : 600), 0);
    }
  });
  for (int i = 0; i < 5000; ++i) {
    uint32_t batch = 0;
    uint32_t interval = 0;
    EXPECT_EQ(Buried_GetUploadConfig(sdk.get(), &batch, &interval), 0);
    EXPECT_EQ(interval, batch * 300);
  }
  writer.join();
}

}  // namespace

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
