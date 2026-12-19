#pragma once  // 防止头文件重复包含

#include <stdint.h>  // 使用标准整型类型

// 跨平台导出宏定义
#if defined(BURIED_STATIC)
    #define BURIED_EXPORT
#elif defined(_WIN32)
    #ifdef BURIED_EXPORTS
        #define BURIED_EXPORT __declspec(dllexport)
    #else
        #define BURIED_EXPORT __declspec(dllimport)
    #endif
#elif defined(__GNUC__) || defined(__clang__)
    #define BURIED_EXPORT __attribute__((visibility("default")))
#else
    #define BURIED_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#define BURIED_INIT {}
#else
#define BURIED_INIT
#endif

// 前向声明埋点核心对象（不透明指针隐藏实现细节）
typedef struct Buried Buried;

// C 调用方请用 BuriedConfig config = {0} 初始化。字符串为以 NUL 结尾的 UTF-8。
typedef struct BuriedConfig {
  const char* host BURIED_INIT;        // 裸主机名使用 HTTP，HTTPS 请显式添加 https:// 前缀
  const char* port BURIED_INIT;        // 十进制端口号
  const char* topic BURIED_INIT;       // 请求路径
  const char* user_id BURIED_INIT;
  const char* app_version BURIED_INIT;
  const char* app_name BURIED_INIT;
  const char* custom_data BURIED_INIT; // JSON 格式
  uint32_t upload_batch_size BURIED_INIT;  // 0 表示默认 10 条
  uint32_t upload_interval_ms BURIED_INIT; // 0 表示默认 5000 ms
} BuriedConfig;
#undef BURIED_INIT

// 创建埋点实例，失败返回空指针。句柄只能传回同一 SDK，不能解引用。
// @param work_dir 数据存储目录路径
BURIED_EXPORT Buried* Buried_Create(const char* work_dir);

// 停止上传并等待已接收事件完成本地写入。需要检查写入结果时先调用 Buried_Flush。
// @param buried 由Buried_Create创建的对象指针
BURIED_EXPORT void Buried_Destroy(Buried* buried);

// 启动埋点服务。字符串在返回前复制，每个实例成功启动一次。
// @param buried 埋点对象指针
// @param config 配置参数指针
// @return 状态码（0表示成功）
BURIED_EXPORT int32_t Buried_Start(Buried* buried, BuriedConfig* config);

// 上报埋点数据（线程安全）
// @param buried 埋点对象指针
// @param title   事件标题
// @param data    事件数据内容
// @param priority 优先级（数值越大优先级越高）
// @return 0 已入队，1 参数无效，2 未启动、队列已满或后台写入失败
BURIED_EXPORT int32_t Buried_Report(Buried* buried, const char* title,
                                    const char* data, uint32_t priority);

// 等待先前入队的事件写入本地数据库，不强制发送网络请求。
// @param buried 已启动的埋点实例
// @return 0 表示成功，非零表示失败
BURIED_EXPORT int32_t Buried_Flush(Buried* buried);

// 动态配置上传参数（线程安全）
// @param buried 埋点对象指针
// @param batch_size 每次上传的数据条数（1-100，0表示不修改）
// @param interval_ms 上传间隔毫秒数（100-60000，0表示不修改）
// @return 0 表示成功，1 表示句柄无效，2 表示参数超出范围或未启动
BURIED_EXPORT int32_t Buried_SetUploadConfig(Buried* buried,
                                             uint32_t batch_size,
                                             uint32_t interval_ms);

// 获取当前上传配置（线程安全）
// @param buried 埋点对象指针
// @param batch_size 输出当前批量大小
// @param interval_ms 输出当前上传间隔
// @return 状态码（0表示成功）
BURIED_EXPORT int32_t Buried_GetUploadConfig(Buried* buried,
                                             uint32_t* batch_size,
                                             uint32_t* interval_ms);
#ifdef __cplusplus
}
#endif
