#include "context/context.h"

#include "boost/asio/executor_work_guard.hpp"

namespace buried {

void Context::Start() {
  std::call_once(started_, [this] {
    auto run = [](IOContext& io) {
      auto guard = boost::asio::make_work_guard(io);
      io.run();
    };
    main_thread_ = std::thread(run, std::ref(main_context_));
    try {
      report_thread_ = std::thread(run, std::ref(report_context_));
    } catch (...) {
      main_context_.stop();
      main_thread_.join();
      main_context_.restart();
      throw;
    }
  });
}

Context::~Context() {
  main_context_.stop();
  report_context_.stop();
  if (main_thread_.joinable()) {
    main_thread_.join();
  }
  if (report_thread_.joinable()) {
    report_thread_.join();
  }
}

}  // namespace buried
