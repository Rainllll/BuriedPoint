#include "buried.h"

#include <atomic>
#include <barrier>
#include <cstdlib>
#include <thread>
#include <type_traits>
#include <vector>

static_assert(std::is_standard_layout_v<BuriedConfig>);
static_assert(std::is_trivially_copyable_v<BuriedConfig>);

int main(int argc, char** argv) {
  if (argc != 2) {
    return EXIT_FAILURE;
  }
  BuriedConfig config;
  config.host = "localhost";
  config.port = "5678";
  config.topic = "events";
  config.upload_interval_ms = 60000;
  constexpr int workers = 8;
  for (int round = 0; round < 10; ++round) {
    Buried* sdk = Buried_Create(argv[1]);
    if (!sdk || Buried_Start(sdk, &config) != 0) {
      return EXIT_FAILURE;
    }
    std::atomic<bool> failed{false};
    std::barrier gate(workers + 1);
    std::vector<std::thread> pool;
    for (int index = 0; index < workers; ++index) {
      pool.emplace_back([&, index]() {
        if (Buried_Report(sdk, "before", "{}", index) != 0) {
          failed = true;
        }
        gate.arrive_and_wait();
        for (int n = 0; n < 100; ++n) {
          // Calls overlapping destruction either acquire the handle or find it closed.
          auto rc = Buried_Report(sdk, "during", "{}", index);
          if (rc != 0 && rc != 1) {
            failed = true;
          }
        }
      });
    }
    gate.arrive_and_wait();
    Buried_Destroy(sdk);
    for (auto& thread : pool) {
      thread.join();
    }
    if (failed || Buried_Flush(sdk) != 1) {
      return EXIT_FAILURE;
    }
  }
  return EXIT_SUCCESS;
}
