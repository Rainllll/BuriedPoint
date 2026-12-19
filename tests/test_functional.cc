/**
 * @file test_functional.cc
 * @brief BuriedPoint 功能集成测试
 *
 * 覆盖埋点 SDK 的核心功能场景，包含基本生命周期、优先级上报、
 * 动态配置、边界值、多线程安全及压力测试。
 */

#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include <chrono>
#include <filesystem>
#include <atomic>
#include <random>
#include <iostream>
#include <cstdlib>
#include "include/buried.h"

// ============================================================
// 测试夹具：每个用例创建独立临时目录，结束后自动清理
// ============================================================
class BuriedFunctionalTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        test_dir_ = "./buried_func_" + std::to_string(now);
        std::filesystem::create_directories(test_dir_);
    }

    void TearDown() override {
        // 删除目录时 spdlog 文件日志可能仍持有句柄，重试几次
        if (std::filesystem::exists(test_dir_)) {
            for (int i = 0; i < 10; ++i) {
                try {
                    std::filesystem::remove_all(test_dir_);
                    break;
                } catch (const std::filesystem::filesystem_error&) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        }
    }

    BuriedConfig MakeDefaultConfig() const {
        BuriedConfig cfg{};
        cfg.host = "localhost";
        cfg.port = "8080";
        cfg.topic = "func_test";
        cfg.user_id = "test_user_001";
        cfg.app_version = "1.0.0";
        cfg.app_name = "FunctionalTest";
        cfg.custom_data = R"({"env":"test","lang":"cpp"})";
        cfg.upload_batch_size = 0;
        cfg.upload_interval_ms = 0;
        return cfg;
    }

    Buried* CreateStartedBuried() {
        Buried* b = Buried_Create(test_dir_.c_str());
        if (!b) return nullptr;
        auto cfg = MakeDefaultConfig();
        if (Buried_Start(b, &cfg) != 0) {
            Buried_Destroy(b);
            return nullptr;
        }
        return b;
    }

    std::string test_dir_;
};

// ============================================================
// 1. 基本生命周期
// ============================================================
TEST_F(BuriedFunctionalTest, CreateDestroy) {
    Buried* b = Buried_Create(test_dir_.c_str());
    ASSERT_NE(b, nullptr);
    Buried_Destroy(b);
}

TEST_F(BuriedFunctionalTest, CreateStartReportDestroy) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    int32_t rc = Buried_Report(b, "test_event", R"({"key":"value"})", 1);
    EXPECT_EQ(rc, 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Buried_Destroy(b);
}

// ============================================================
// 2. 动态上传配置读写
// ============================================================
TEST_F(BuriedFunctionalTest, UploadConfigDefault) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    uint32_t batch = 0, interval = 0;
    int32_t rc = Buried_GetUploadConfig(b, &batch, &interval);
    EXPECT_EQ(rc, 0);
    EXPECT_EQ(batch, 10);
    EXPECT_EQ(interval, 5000);

    Buried_Destroy(b);
}

TEST_F(BuriedFunctionalTest, UploadConfigSetAndGet) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    int32_t rc = Buried_SetUploadConfig(b, 20, 3000);
    EXPECT_EQ(rc, 0);

    uint32_t batch = 0, interval = 0;
    Buried_GetUploadConfig(b, &batch, &interval);
    EXPECT_EQ(batch, 20);
    EXPECT_EQ(interval, 3000);

    // 单独修改 batch_size
    rc = Buried_SetUploadConfig(b, 5, 0);
    EXPECT_EQ(rc, 0);
    Buried_GetUploadConfig(b, &batch, &interval);
    EXPECT_EQ(batch, 5);
    EXPECT_EQ(interval, 3000);

    // 单独修改 interval_ms
    rc = Buried_SetUploadConfig(b, 0, 10000);
    EXPECT_EQ(rc, 0);
    Buried_GetUploadConfig(b, &batch, &interval);
    EXPECT_EQ(batch, 5);
    EXPECT_EQ(interval, 10000);

    Buried_Destroy(b);
}

// ============================================================
// 3. 边界值与参数校验
// ============================================================
TEST_F(BuriedFunctionalTest, InvalidUploadConfig) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    // 0 表示不修改，应返回 kBuriedOk (0)
    EXPECT_EQ(Buried_SetUploadConfig(b, 0, 0), 0);

    // 超出合法范围的参数，API 返回 kBuriedError (2)
    EXPECT_EQ(Buried_SetUploadConfig(b, 101, 0), 2);
    EXPECT_EQ(Buried_SetUploadConfig(b, 0, 60001), 2);
    EXPECT_EQ(Buried_SetUploadConfig(b, 0, 99), 2);
    EXPECT_EQ(Buried_SetUploadConfig(b, 200, 5000), 2);

    Buried_Destroy(b);
}

TEST_F(BuriedFunctionalTest, NullAndEmptyParams) {
    // null work_dir 不应崩溃
    Buried* b1 = Buried_Create(nullptr);
    if (b1) Buried_Destroy(b1);

    // 正常创建并启动（确保 Report 内部指针有效）
    Buried* b2 = Buried_Create(test_dir_.c_str());
    ASSERT_NE(b2, nullptr);
    {
        BuriedConfig cfg = MakeDefaultConfig();
        Buried_Start(b2, &cfg);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // null buried 对象调用 Report 不应崩溃
    Buried_Report(nullptr, "t", "d", 1);

    EXPECT_EQ(Buried_Report(b2, nullptr, "data", 1), 1);
    EXPECT_EQ(Buried_Report(b2, "title", nullptr, 1), 1);

    // 空字符串
    Buried_Report(b2, "", "", 1);

    // GetUploadConfig null 输出指针
    Buried_GetUploadConfig(b2, nullptr, nullptr);

    Buried_Destroy(b2);
}

// ============================================================
// 4. 优先级上报
// ============================================================
TEST_F(BuriedFunctionalTest, PriorityReporting) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    EXPECT_EQ(Buried_Report(b, "low_priority",    "low",    1), 0);
    EXPECT_EQ(Buried_Report(b, "medium_priority", "medium", 5), 0);
    EXPECT_EQ(Buried_Report(b, "high_priority",   "high",   10), 0);
    EXPECT_EQ(Buried_Report(b, "urgent",          "urgent", 100), 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Buried_Destroy(b);
}

// ============================================================
// 5. 多线程安全
// ============================================================
TEST_F(BuriedFunctionalTest, MultiThreadReport) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    constexpr int kThreads = 8;
    constexpr int kReportsEach = 200;
    std::atomic<int> ok_count{0};
    std::atomic<int> err_count{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([b, t, &ok_count, &err_count]() {
            for (int i = 0; i < kReportsEach; ++i) {
                std::string data = R"({"thread":)" + std::to_string(t) +
                                   R"(,"seq":)" + std::to_string(i) + "}";
                int32_t rc = Buried_Report(b, "multi_thread", data.c_str(), 1);
                if (rc == 0) ok_count++;
                else err_count++;
            }
        });
    }
    for (auto& th : threads) th.join();

    EXPECT_EQ(ok_count.load(), kThreads * kReportsEach);
    EXPECT_EQ(err_count.load(), 0);

    std::this_thread::sleep_for(std::chrono::seconds(1));
    Buried_Destroy(b);
}

// ============================================================
// 6. 短时间大量上报（轻量压力测试）
// ============================================================
TEST_F(BuriedFunctionalTest, BurstReporting) {
    Buried* b = Buried_Create(test_dir_.c_str());
    ASSERT_NE(b, nullptr);

    BuriedConfig cfg = MakeDefaultConfig();
    cfg.upload_interval_ms = 100;
    EXPECT_EQ(Buried_Start(b, &cfg), 0);

    constexpr int kBurstCount = 500;
    auto start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < kBurstCount; ++i) {
        std::string data = R"({"idx":)" + std::to_string(i) + "}";
        EXPECT_EQ(Buried_Report(b, "burst", data.c_str(), i % 10), 0);
    }

    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::high_resolution_clock::now() - start);

    std::cout << "[INFO] Burst " << kBurstCount << " reports in "
              << elapsed.count() << " ms (avg "
              << (double)elapsed.count() / kBurstCount << " ms/op)"
              << std::endl;

    // 500 次上报总耗时不应超过 1000ms
    EXPECT_LT(elapsed.count(), 1000);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    Buried_Destroy(b);
}

// ============================================================
// 7. 混合操作并发（上报 + 配置变更交替进行）
// ============================================================
TEST_F(BuriedFunctionalTest, ConcurrentReportAndConfigChange) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    std::atomic<bool> stop{false};
    std::atomic<int> report_cnt{0};
    std::atomic<int> config_err{0};

    std::thread reporter([b, &stop, &report_cnt]() {
        while (!stop) {
            if (Buried_Report(b, "concurrent", R"({"ts":1})", 1) == 0) {
                report_cnt++;
            } else if (Buried_Flush(b) != 0) {
                ADD_FAILURE() << "Failed to commit accepted events";
                break;
            }
        }
    });

    std::thread configurator([b, &stop, &config_err]() {
        std::mt19937 rng{std::random_device{}()};
        std::uniform_int_distribution<uint32_t> batch_dist(1, 50);
        std::uniform_int_distribution<uint32_t> interval_dist(100, 5000);
        while (!stop) {
            uint32_t bs = batch_dist(rng);
            uint32_t iv = interval_dist(rng);
            int32_t rc = Buried_SetUploadConfig(b, bs, iv);
            if (rc != 0) config_err++;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));
    stop = true;
    reporter.join();
    configurator.join();

    EXPECT_EQ(config_err.load(), 0);
    EXPECT_GT(report_cnt.load(), 0);

    Buried_Destroy(b);
}

// ============================================================
// 8. 大块数据上报
// ============================================================
TEST_F(BuriedFunctionalTest, LargePayload) {
    Buried* b = CreateStartedBuried();
    ASSERT_NE(b, nullptr);

    std::string large_str(4096, 'X');
    std::string data = R"({"payload":")" + large_str + R"("})";

    EXPECT_EQ(Buried_Report(b, "large_event", data.c_str(), 1), 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Buried_Destroy(b);
}

// ============================================================
// 主入口
// ============================================================
int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    std::cout << "[==========] BuriedPoint 功能集成测试开始" << std::endl;
    int ret = RUN_ALL_TESTS();
    std::cout << "[==========] BuriedPoint 功能集成测试结束" << std::endl;
    return ret;
}
