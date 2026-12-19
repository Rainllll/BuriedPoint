/**
 * @file 03_performance_test.cc
 * @brief BuriedPoint 性能测试示例
 * 
 * 测试 BuriedPoint 在高并发场景下的性能表现
 */

#include <iostream>
#include <chrono>
#include <thread>
#include <vector>
#include <atomic>
#include <iomanip>
#include <ctime>
#include "../include/buried.h"

// 性能统计结构
struct PerformanceStats {
    std::atomic<int> total_events{0};
    std::atomic<int> accepted{0};
    std::atomic<int> retried{0};
    std::chrono::steady_clock::time_point start_time;
};

void submit_event(Buried* buried, const char* title, const std::string& data, PerformanceStats* stats) {
    stats->total_events++;
    int32_t rc = Buried_Report(buried, title, data.c_str(), 1);
    // 压测线程遇到队列已满时，等待一次本地提交再重试。等待时间计入吞吐量。
    if (rc == 2 && Buried_Flush(buried) == 0) {
        stats->retried++;
        rc = Buried_Report(buried, title, data.c_str(), 1);
    }
    if (rc == 0) {
        stats->accepted++;
    }
}

// 高频上报线程函数
void high_frequency_reporter(Buried* buried, int thread_id, int event_count, PerformanceStats* stats) {
    for (int i = 0; i < event_count; ++i) {
        // 构造事件数据
        std::string event_data = R"({"thread_id":)" + std::to_string(thread_id) + 
                               R"(,"event_index":)" + std::to_string(i) + 
                               R"(,"timestamp":)" + std::to_string(std::time(nullptr)) + "}";
        
        submit_event(buried, "performance_test", event_data, stats);
    }
}

// 批量上报测试
void batch_reporter(Buried* buried, int batch_size, PerformanceStats* stats) {
    for (int i = 0; i < batch_size; ++i) {
        std::string event_data = R"({"batch_index":)" + std::to_string(i) + 
                               R"(,"data_size":1024,"timestamp":)" + 
                               std::to_string(std::time(nullptr)) + "}";
        
        submit_event(buried, "batch_test", event_data, stats);
    }
}

bool print_performance_results(Buried* buried, const PerformanceStats& stats) {
    using Seconds = std::chrono::duration<double>;
    const auto submitted = std::chrono::steady_clock::now();
    const int accepted = stats.accepted.load();
    const auto rc = Buried_Flush(buried);
    const double elapsed = Seconds(std::chrono::steady_clock::now() - stats.start_time).count();
    std::cout << std::fixed << std::setprecision(2)
              << "重试 " << stats.retried.load() << " 次，已入队 " << accepted
              << " 条，未入队 " << stats.total_events.load() - accepted
              << " 条，提交用时 " << Seconds(submitted - stats.start_time).count() * 1000 << " ms\n";
    if (rc != 0) {
        std::cerr << "本地写入失败，错误码 " << rc << '\n';
        return false;
    }
    if (elapsed > 0) {
        std::cout << "含写盘用时 " << elapsed * 1000 << " ms，本地写入吞吐量 "
                  << accepted / elapsed << " 条/秒\n";
    }
    return accepted == stats.total_events.load();
}

int main() {
    std::cout << "=== BuriedPoint 性能测试 ===" << std::endl;
    
    // 1. 创建埋点实例
    std::cout << "1. 创建埋点实例..." << std::endl;
    Buried* buried = Buried_Create("./data/performance_test");
    if (!buried) {
        std::cerr << "错误: 无法创建埋点实例" << std::endl;
        return -1;
    }
    std::cout << "   ✅ 实例创建成功" << std::endl;

    // 2. 配置埋点服务
    std::cout << "2. 配置埋点服务..." << std::endl;
    BuriedConfig config{};
    config.host = "localhost";
    config.port = "8080";
    config.topic = "performance_analytics";
    config.user_id = "perf_test";
    config.app_version = "1.0.0";
    config.app_name = "PerformanceTestApp";
    config.custom_data = R"({"test_type":"performance","mode":"high_concurrency"})";
    
    config.upload_interval_ms = 60000;
    if (Buried_Start(buried, &config) != 0) {
        Buried_Destroy(buried);
        return -1;
    }
    std::cout << "   ✅ 服务启动成功" << std::endl;

    // 3. 高并发测试
    std::cout << "\n3. 开始高并发测试..." << std::endl;
    PerformanceStats stats1;
    const int concurrent_threads = 10;
    const int events_per_thread = 1000;
    
    std::vector<std::thread> threads;
    stats1.start_time = std::chrono::steady_clock::now();
    
    for (int i = 0; i < concurrent_threads; ++i) {
        threads.emplace_back(high_frequency_reporter, buried, i, events_per_thread, &stats1);
    }
    
    std::cout << "   🚀 已启动 " << concurrent_threads << " 个线程，每个线程上报 " 
              << events_per_thread << " 个事件" << std::endl;
    
    for (auto& thread : threads) {
        thread.join();
    }
    
    if (!print_performance_results(buried, stats1)) {
        Buried_Destroy(buried);
        return -1;
    }

    // 4. 批量上报测试
    std::cout << "\n4. 开始批量上报测试..." << std::endl;
    PerformanceStats stats2;
    const int batch_size = 5000;
    
    stats2.start_time = std::chrono::steady_clock::now();
    batch_reporter(buried, batch_size, &stats2);
    const bool ok = print_performance_results(buried, stats2);


    std::cout << "5. 清理资源..." << std::endl;
    Buried_Destroy(buried);
    std::cout << "   ✅ 资源清理完成" << std::endl;
    
    std::cout << "\n=== 性能测试完成 ===" << std::endl;
    return ok ? 0 : -1;
}
