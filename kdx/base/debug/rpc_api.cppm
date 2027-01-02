/**
 * rpc_api —— RPC 宿主（app 持久层）与动态库插件之间的**窄 ABI 契约**（kdxbase，纯值、零设备）。
 *
 * ## 这条缝的形状
 *
 * 契约模块只含 POD 值类型、版本常量和两张函数指针表；不 include httplib，也不含任何
 * 实现体。宿主（`kdxrpc_host`）按给定的 `extern "C"` 符号名 dlopen 插件，拿到插件函数表后
 * 只通过它交互；插件在编译期 `import rpc_api` 得到同一份类型布局（BMI 契约，沿 audio_api
 * 已验证的模块 × dlopen 路线）。
 *
 * ## 职责划分
 *
 * - 插件 = HTTP 传输：监听、路由注册（遍历 `rpc_schema_generated` 的生成表）、把一次
 *   请求原样交给宿主并写回宿主给的应答。它**不持有** registry / renderer / 资产表。
 * - 宿主 = 协议侧的全部状态：请求队列、promise 超时与停机结算、帧边界 `poll()`、
 *   applier（schema 校验 / applier / responder 语义）。
 *
 * ## 跨界红线
 *
 * - 只传 POD 与 `const char*`；std::string / std::vector / C++ 异常都不许过界；
 * - 所有函数指针 `noexcept`；插件入口为 `extern "C"`，避免名字修饰差异；
 * - 宿主与插件必须同编译器、同 `-std=c++23`、同模块构建选项（CMake 同一工具链保证）；
 * - `abiVersion` 与 `structSize` 是握手字段，宿主不匹配即拒绝加载；
 * - 请求回包的 body 指针在**该线程下一次 request 调用前**有效（宿主用 thread_local
 *   兜住；插件必须在下次调用前拷走，不得跨线程保存）。
 */
export module rpc_api;

import kdxstd;

namespace Knodax {

/** 契约 ABI 版本：布局或函数表语义变化时递增（宿主与插件都检查）。 */
export inline constexpr uint32_t kRpcApiVersion = 1u;

/** 插件入口符号名（`extern "C" const RpcPluginApi* kdx_rpc_plugin_v1(uint32_t)`）。 */
export inline constexpr std::string_view kRpcPluginEntryName = "kdx_rpc_plugin_v1";

/**
 * 插件回调的宿主函数表（插件静态持有指针，生命周期 = 插件句柄）。
 *
 * `request` 阻塞到帧边界兑现、超时或停机结算为止；返回 true 时
 * `*outStatus` / `*outBody` / `*outBodySize` 是本次应答（body 的存活期见上文红线）。
 * 返回 false = 参数非法（此时也可能写了错误体）。routeId = 生成表里的路由身份，
 * 宿主据此取该端点的超时档（插件注册闭包从 `kRpcRoutes` 带下来）。
 */
export struct RpcHostApi {
	uint32_t abiVersion = kRpcApiVersion;  ///< 必须等于宿主 kRpcApiVersion
	uint32_t structSize = 0;               ///< 宿主填 sizeof(RpcHostApi)，插件做大小握手

	/** 提交一次请求并等待应答（见结构体注释的指针有效期）。 */
	bool (*request)(void* host, const char* method, const char* path, const char* body,
		uint32_t routeId, int32_t* outStatus, const char** outBody,
		uint32_t* outBodySize) noexcept = nullptr;
};

/**
 * 插件导出的函数表（`extern "C"` 入口返回该结构体的非拥有指针）。
 *
 * `create` 成功 = HTTP 线程已在跑；`destroy` 停监听、join 线程并释放句柄（幂等）。
 * 失败时 `create` 返回 nullptr 并把可读原因写进 error 缓冲区，宿主据此降级关闭。
 */
export struct RpcPluginApi {
	uint32_t abiVersion = kRpcApiVersion;  ///< 必须等于宿主 kRpcApiVersion
	uint32_t structSize = 0;               ///< 插件填 sizeof(RpcPluginApi)，宿主做大小握手

	/** 起 HTTP 服务（绑定 + 监听线程）；失败返回 nullptr 并写 error。 */
	void* (*create)(const RpcHostApi* host, void* hostCtx, const char* bindHost, uint32_t port,
		char* error, uint32_t errorSize) noexcept = nullptr;
	/** 停监听并 join 线程（幂等；nullptr 安全）。 */
	void (*destroy)(void* plugin) noexcept = nullptr;
};

/** 插件入口函数类型（宿主 dlsym 后按此签名调用）。 */
export using RpcPluginEntry = const RpcPluginApi* (*)(uint32_t hostAbiVersion) noexcept;

}  // namespace Knodax
