# BuriedPoint Rust SDK

同一套 Rust 源码构建原生 Rust 库、C 动态库和 C 静态库。每个运行中的实例有一个后台线程，负责批量写入 SQLite 和驱动异步 HTTP 请求。宿主程序无需启动 Tokio。

## 从源码构建

从仓库根目录运行。需要 Rust 1.84 或更高版本和本机 C 工具链。Windows 使用 MSVC，SQLite 源码随依赖编译。

```sh
cargo build --locked --release
cargo test --locked --workspace
cargo run --locked --release --example basic
```

示例向本机 `http://127.0.0.1:5678/events` 上报两条事件。没有服务端时，事件保存在 `./data/rust-example/buried/buried.db`。
仓库中的 `server/` 是独立的 Rust 调试服务，只打印请求并返回成功，不能用作持久化接收端。

## 在 Rust 项目中使用

将依赖指向本仓库的 `sdk` 目录。以下示例假设两个仓库同级。

```toml
[dependencies]
buried = { path = "../BuriedPoint/sdk" }
```

```rust
use buried::{Client, Config, Result};

fn main() -> Result<()> {
    let mut config = Config::new("https://example.com/events");
    config.app_name = "desktop".into();
    config.upload.batch_size = 20;
    let sdk = Client::open("./data", config)?;

    sdk.report("page_view", r#"{"page":"home"}"#, 1)?;
    sdk.set_upload_config(0, 2000)?;
    sdk.flush()?;

    // 实际应用可用 Arc<Client> 在多个线程之间共享，退出时再关闭。
    sdk.close()
}
```

## 在 C 和 C++ 项目中使用

启用 Rust 实现时，CMake 只编译 Rust SDK 和所选的测试、示例。原有 C++ 实现仍可通过 `-DBURIED_USE_RUST=OFF` 构建。

```sh
cmake -S . -B build/rust-sdk -DBURIED_USE_RUST=ON -DBUILD_BURIED_TEST=ON -DBUILD_BURIED_EXAMPLES=ON
cmake --build build/rust-sdk --config Release
ctest --test-dir build/rust-sdk -C Release --output-on-failure
```

使用 `add_subdirectory` 集成时，先设置 `BURIED_USE_RUST` 为 `ON`，然后将应用链接到 `Buried_shared` 或 `Buried_static`。
这两个目标会传递头文件目录和编译宏。在 Windows 上将 `buried.dll` 放在动态链接的可执行程序旁。

直接链接 Cargo 在 `target/release/` 生成的 Windows x64 库时，包含 `include/buried.h`。C++ 和 Rust 两种实现都提供 `Buried_Flush`。
动态链接使用 `buried.dll.lib` 和 `buried.dll`。静态链接使用 `buried.lib`，并定义 `BURIED_STATIC`。MSVC 静态库依赖的系统库见 `sdk/CMakeLists.txt`，使用 `/MD` 运行时。

```c
#include "buried.h"

int main(void) {
    BuriedConfig config = {0};
    config.host = "https://example.com";
    config.port = "443";
    config.topic = "/events";
    config.custom_data = "{}";

    Buried *sdk = Buried_Create("./data");
    if (!sdk) return 1;
    int rc = Buried_Start(sdk, &config);
    if (!rc) rc = Buried_Report(sdk, "checkout", "success", 5);
    if (!rc) rc = Buried_Flush(sdk);
    Buried_Destroy(sdk);
    return rc;
}
```

- 字符串使用 NUL 结尾的 UTF-8。SDK 在调用返回前复制参数。空的 `custom_data` 按 `{}` 处理，非法 JSON 会使启动失败。
- 兼容旧版裸主机名，默认使用 HTTP。使用 HTTPS 时在 `host` 中显式写上 `https://`，端口仍单独传递。SDK 不跟随重定向。
- 现有六个函数的签名和配置结构布局不变。C 调用方须将结构体清零，C++ 可以使用 `BuriedConfig config{};`。旧版调用方如果编译时没有最后两个上传字段，需要使用新头文件重新编译。
- 返回值 0 表示成功，1 表示无效的输入或句柄，2 表示启动、运行或队列错误，-1 表示捕获到异常。动态设置超出范围时沿用旧接口的返回值 2。每个句柄只能成功启动一次。

## 事件何时算成功

| 操作 | 成功表示 |
| --- | --- |
| `report` / `Buried_Report` | SDK 已接收事件。进程在提交前被强制终止仍可能丢失事件。 |
| `flush` / `Buried_Flush` | 前面已接收的事件已完成本地提交。不会强制发起网络请求。 |
| `close` / `Buried_Destroy` | 停止上传并等待已接收事件写入，未确认的记录下次启动续传。C 的销毁函数没有返回值，需要检测写入错误时请先调用 `Buried_Flush`。 |
| 服务端确认 | HTTP 返回 2xx，响应体为带整数 `code` 字段的 JSON 对象且其值为 0。SDK 只删除这一批对应的行。 |

每个实例的内存队列最多容纳 4096 条命令。队列满时 Rust 返回 `Error::QueueFull`，C 接口返回 2。根据业务需要限流或在后台线程等待一次 `flush` 后重试。示例 `examples/03_performance_test.cc` 展示了如何计入等待时间和失败次数。

## 上传和重试

- 默认一次 10 条、间隔 5000 毫秒。批量范围为 1 到 100，间隔范围为 100 到 60000 毫秒。动态设置时 0 表示保持原值。配置更新作为一对数值生效。
- 单实例同时最多一个在途请求。按优先级从高到低选取，同一优先级先入先出。请求体沿用旧版 JSON 字符串数组，每个字符串是包含 `report_id` 的事件 JSON。
- 连接超时为 3 秒，请求总超时为 10 秒。网络失败、业务失败或无法解析回执时保留数据，重试间隔从配置间隔与 1 秒中的较大值开始，逐次加倍，最多 60 秒。每次重查数据库，让新到的高优先级事件参与排序。
- 遇到 HTTP 413 或 422 时缩小批次。单条仍被拒绝或无法读取的记录保留在 `buried_data`，并在 `buried_rejected` 中标记，后续查询会跳过它们。
- 服务端可能已经接收事件，但客户端未收到回执。接收端应当按 `report_id` 去重，并在成功持久化后返回 `{"code":0}`。

## 迁移旧数据

先关闭旧实例，再用相同的工作目录启动 Rust SDK。SDK 复用 `buried/buried.db` 和 `buried_data` 表，补充排序索引及辅助表。当前 C++ 和 Rust 实现都锁定 `buried/uploader.lock`，同一工作目录只允许一个运行中的上传实例。不同服务或租户请分开使用目录。

为支持双向读取，事件内容继续使用旧版缓存编码和共享密钥。拿到 SDK 的人也能获得该密钥，敏感事件仍需额外的访问控制。设备标识优先读取旧版注册表或主目录配置，首次打开时将结果或新生成的标识保存到当前数据库。本仓库两种实现都跳过已隔离的记录。更早的 C++ 版本不认识隔离标记，回退到旧版本前应先处理被拒绝的记录。
