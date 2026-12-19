# BuriedPoint

BuriedPoint 是一个异步埋点 SDK。**默认构建 C++ 实现**，也可以选择 Rust 实现。两套 SDK 共用 [C 接口](include/buried.h)、事件格式和 SQLite 缓存。已有 C++ 项目可以直接继续使用原来的构建命令，无需安装 Rust。

| 入口 | 用途 |
| --- | --- |
| [src/](src/) | C++20 实现，包含写库、调度和 HTTP 客户端 |
| [sdk/](sdk/README.md) | Rust 实现、原生 Rust API 和 C 接口 |
| [examples/](examples/) | C++ 调用、并发、压测、优先级和动态配置示例 |
| [server/](server/) | 本机调试服务，只打印请求并返回成功。请勿用于生产数据。 |

## 构建 C++ SDK

需要 CMake 3.20 及以上、C11 和支持 C++20 的编译器与标准库。Windows 推荐 Visual Studio 2022，默认使用系统的 WinHTTP。Linux 和 macOS 使用 libcurl 7.32 及以上的开发包，例如 Debian/Ubuntu 的 `libcurl4-openssl-dev`。仓库自带 SQLite、mbedTLS、spdlog 和所需的 Boost 头文件。

```sh
cmake -S . -B build/cpp -DCMAKE_BUILD_TYPE=Release -DBUILD_BURIED_TEST=ON -DBUILD_BURIED_EXAMPLES=ON
cmake --build build/cpp --config Release --parallel
ctest --test-dir build/cpp -C Release --output-on-failure
```

| CMake 选项 | 默认值 | 作用 |
| --- | --- | --- |
| `BURIED_USE_RUST` | OFF | 设为 ON 构建 Rust SDK |
| `BUILD_BURIED_STATIC_LIBS` | ON | 构建 `Buried_static` |
| `BUILD_BURIED_SHARED_LIBS` | ON | 构建 `Buried_shared` |
| `BUILD_BURIED_TEST` | OFF | 构建测试并注册到 CTest |
| `BUILD_BURIED_EXAMPLES` | OFF | 构建示例程序 |
| `BUILD_BURIED_FOR_MT` | OFF | C++ 实现使用 MSVC 静态运行时 |
| `BURIED_USE_CURL` | OFF | Windows 上的 C++ 实现改用 libcurl |

使用 CMake 集成时，保留至少一种库类型。链接目标会传递头文件目录和静态链接需要的编译宏。

```cmake
add_subdirectory(BuriedPoint)
target_link_libraries(my_app PRIVATE Buried_static)
```

在 Windows 上动态链接 C++ SDK 时使用 `Buried_shared.lib`，将 `Buried_shared.dll` 部署到程序旁。手工静态链接时定义 `BURIED_STATIC`，同时链接 [CMake 文件](src/CMakeLists.txt)中声明的依赖。

## 可选的 Rust 实现

使用独立构建目录切换实现。Rust 原生 API、依赖及手工链接方式见 [Rust 接入说明](sdk/README.md)。

```sh
cmake -S . -B build/rust-sdk -DBURIED_USE_RUST=ON -DBUILD_BURIED_TEST=ON
cmake --build build/rust-sdk --config Release
ctest --test-dir build/rust-sdk -C Release --output-on-failure
```

也可直接在仓库根目录运行 `cargo build --release --locked` 和 `cargo test --workspace --locked`。

## C 和 C++ 接入

```c
#include "buried.h"

int main(void) {
    BuriedConfig cfg = {0};
    cfg.host = "127.0.0.1";
    cfg.port = "5678";
    cfg.topic = "/events";
    cfg.app_name = "desktop";
    cfg.custom_data = "{\"channel\":\"test\"}";

    Buried *client = Buried_Create("./data");
    if (!client) return 1;
    int rc = Buried_Start(client, &cfg);
    if (!rc) rc = Buried_Report(client, "page_view", "{\"page\":\"home\"}", 5);
    if (!rc) rc = Buried_Flush(client);
    Buried_Destroy(client);
    return rc;
}
```

这个短程序演示本地写入。定时上传需要在应用运行期间保留句柄，退出时再销毁。

- 工作目录、配置和事件字符串都使用以 NUL 结尾的 UTF-8。SDK 在调用返回前复制输入。`custom_data` 为空时使用 `{}`，非法 JSON 会使启动失败。`data` 原样保留为字符串。
- 裸主机名走 HTTP。使用 HTTPS 时填 `cfg.host = "https://example.com"`，端口单独填 `"443"`，路径填在 `topic`。客户端不跟随重定向。
- 每个句柄可成功启动一次。C 调用方应使用 `BuriedConfig cfg = {0};`。C++ 可使用 `BuriedConfig cfg{};`。各接口签名及字段布局见 [buried.h](include/buried.h)。
- 已启动的实例允许多线程调用。销毁时不要在其他地方继续分发该句柄。关闭后再次调用会得到无效句柄错误，重复销毁安全。

### 返回值与持久化

| 操作 | 成功时的含义 |
| --- | --- |
| `Buried_Create` | 返回非空句柄并准备数据目录 |
| `Buried_Start` | 校验配置，打开本地队列并启动后台任务 |
| `Buried_Report` | 已接收事件。进程在写库前被强制终止仍可能丢失这部分数据 |
| `Buried_Flush` | 此前已接收的事件已完成本地提交，调用不会强制发起 HTTP 请求 |
| `Buried_Destroy` | 停止上传，等待已接收事件完成本地写入并释放资源。需要确认写入结果时先调用 `Buried_Flush` |

返回整数的函数用 `0` 表示成功，`1` 表示输入或句柄无效，`2` 表示运行失败、队列已满或动态配置越界，`-1` 表示未分类异常。每个实例的内存队列上限为 4096 条。遇到队列满可以在后台等待 `Buried_Flush` 成功后重试，调用方需要检查重试结果。

C++ 实例在 `Start` 后使用独立的写库和上传线程。写库线程每次最多提交 64 条，空闲时休眠。HTTP 请求不持有数据库锁。写入失败时 `Flush` 会报错，请排查磁盘空间、目录权限和数据库占用，再重新创建实例。

### 动态配置

| 参数 | 默认值 | 有效范围 |
| --- | --- | --- |
| `upload_batch_size` | 10 条 | 1 到 100 |
| `upload_interval_ms` | 5000 毫秒 | 100 到 60000 |

启动时填 `0` 使用默认值。运行中 `Buried_SetUploadConfig(client, 20, 1000)` 同时更新两个配置项，填 `0` 的项保持不变。`Buried_GetUploadConfig` 可以读取当前值，任一输出指针都允许为空。配置按一对数值更新，越界时保留原配置。

### 上传和重试

每次从数据库按 `priority DESC, id ASC` 选取事件。同一优先级先入先出。单实例同时最多一个在途请求。POST 请求体沿用 **JSON 字符串数组**，每个字符串是一条序列化的事件，包含 `title`、`data`、`priority`、`report_id` 和公共字段。

- 服务端确认需同时满足 HTTP 2xx 和 JSON 对象中的整数 `code` 为 `0`。回执上限 64 KiB。确认后只删除对应批次的记录。
- 连接超时 3 秒，请求总超时 10 秒。网络失败、业务码非零、空回执和无效回执都会保留记录。首次重试等待上传间隔与 1 秒中的较大值，随后逐次加倍，最多 60 秒。每次重试重新按优先级查询。
- HTTP 413 或 422 会触发拆批。单条仍被拒收或本地缓存无法解析时，原记录保留在 `buried_data`，原因保存在 `buried_rejected`。后续上传会跳过这些记录。
- 服务器已处理、客户端未收到确认时可能重复上报。接收端应按 `report_id` 去重，并在完成持久化后返回 `{"code":0}`。

### 工作目录和迁移

数据库位于 `<work_dir>/buried/buried.db`。切换实现前先关闭旧实例，再使用相同工作目录启动新实例。两种实现共用 `uploader.lock` 文件锁、优先级索引和隔离表。一个工作目录同时允许一个运行中的上传实例。不同服务地址或租户应使用不同目录。

为兼容历史缓存，两套实现沿用原有的缓存编码和共享密钥。请限制目录访问权限，避免写入不必要的敏感信息。离线数据和被隔离的记录会占用磁盘空间，部署时需要监控目录大小。C++ 日志默认只记录警告和错误，单文件 2 MiB，保留 3 个轮转文件。

## 验证与性能测试

启用测试和动态库，且本机有 Python 3.8 及以上时，CTest 会自动运行 [本地 HTTP 和 SQLite 测试](tests/test_delivery.py)。测试使用回环地址和临时数据库，覆盖拒收、重试、关闭、写入失败和恢复。还可以同时传入两个动态库来验证切换。

```sh
python tests/test_delivery.py build/cpp/src/Release/Buried_shared.dll target/release/buried.dll
python tests/test_delivery.py target/release/buried.dll build/cpp/src/Release/Buried_shared.dll
```

[性能示例](examples/03_performance_test.cc) 分别统计提交时间、重试次数、已接收条数和含 `Buried_Flush` 的本地写入吞吐量。测量结果受硬件、磁盘和构建类型影响，网络送达速度需单独测量。

其他示例包括[基础上报](examples/01_basic_usage.cc)、[多线程](examples/02_multithreaded_usage.cc)、[错误处理](examples/04_error_handling.cc)、[优先级](examples/05_priority_demo.cc)和[动态配置](examples/06_dynamic_config_demo.cc)。

## 🤝 贡献指南

我们欢迎所有形式的贡献！请查看 [CONTRIBUTING.md](CONTRIBUTING.md) 了解详细信息。

### 开发环境设置

```bash
# 克隆项目
git clone https://github.com/Rainllll/BuriedPoint.git
cd BuriedPoint

# 安装开发依赖
python3 scripts/build_cross_platform.py --check-deps

# 构建开发版本
python3 scripts/build_cross_platform.py --config Debug --test --example
```

### 代码规范

- 遵循 Google C++ Style Guide
- 使用 clang-format 格式化代码
- 添加充分的单元测试
- 更新相关文档

## 📈 版本历史

### v1.1.1 (当前版本)
- ✅ 跨平台支持 (Windows/macOS/Linux)
- ✅ 重构构建系统
- ✅ 优化性能和内存使用
- ✅ 增强错误处理

### v1.0.0
- ✅ 基础埋点功能
- ✅ SQLite 数据持久化
- ✅ HTTP 数据上报
- ✅ 多线程支持

## 🗺️ 发展路线图

### v1.2.0 (计划中)
- 🔄 实时数据流处理
- 🔄 更多数据格式支持 (Protobuf, Avro)
- 🔄 集群部署支持
- 🔄 性能监控面板

### v1.3.0 (规划中)
- 🔄 机器学习数据分析
- 🔄 自动异常检测
- 🔄 云原生部署支持
- 🔄 GraphQL API

## 📄 许可证

本项目采用 [MIT 许可证](LICENSE)。

[反馈问题](https://github.com/Rainllll/BuriedPoint/issues)
