#include <chrono>
#include <thread>

#include "../include/buried.h"

int main() {
  // 程序入口 ==============================================
  // 创建埋点实例，指定数据存储路径为./data/basic
  Buried* buried = Buried_Create("./data/basic");
  if (!buried) {  // 对象创建失败检查
    return -1;
  }

  // SDK配置初始化 =========================================
  BuriedConfig config;
  config.host = "localhost";                   // 埋点服务器地址
  config.port = "5678";                        // 服务器端口号
  config.topic = "test_topic";                 // 数据主题/分类
  config.user_id = "test_user";                // 用户唯一标识
  config.app_version = "1.0.0";                // 应用程序版本
  config.app_name = "test_app";                // 应用程序名称
  config.custom_data = "{\"test\":\"test\"}";  // 自定义元数据（JSON格式）

  // 启动埋点服务（建立网络连接等）
  if (Buried_Start(buried, &config) != 0) {
    Buried_Destroy(buried);
    return -1;
  }

  // 多线程上报测试 ========================================
  // 创建第一个上报线程（模拟500ms间隔的持续上报）
  std::thread t1([&]() {
    for (int i = 0; i < 100; ++i) {
      Buried_Report(buried, "test_title", "test_data", i);  // 上报测试数据
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  });

  // 创建第二个上报线程（不同标题和数据内容）
  std::thread t2([&]() {
    for (int i = 0; i < 100; ++i) {
      Buried_Report(buried, "test_2title", "test_2data", i);
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  });

  // 等待线程结束 ==========================================
  t1.join();
  t2.join();

  const auto result = Buried_Flush(buried);

  // 清理资源 ==============================================
  Buried_Destroy(buried);
  return result;
}
