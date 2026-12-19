#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "src/context/context.h"

TEST(BuriedExecutorTest, ConcurrentStartAndReuseAfterIdle) {
  auto& context = buried::Context::GetGlobalContext();
  std::vector<std::thread> callers;
  for (int i = 0; i < 8; ++i) {
    callers.emplace_back([&] { context.Start(); });
  }
  for (auto& t : callers) {
    t.join();
  }
  for (int i = 0; i < 3; ++i) {
    auto main = std::make_shared<std::promise<std::thread::id>>();
    auto report = std::make_shared<std::promise<std::thread::id>>();
    auto first = main->get_future();
    auto second = report->get_future();
    context.GetMainStrand().post([main] { main->set_value(std::this_thread::get_id()); });
    context.GetReportStrand().post([report] { report->set_value(std::this_thread::get_id()); });
    ASSERT_EQ(first.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(second.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_NE(first.get(), second.get());
  }
}
