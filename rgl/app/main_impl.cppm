module;
#include <fmt/format.h>
#ifdef RGL_AFTERMATH  // 编译期开关（rgl/CMakeLists.txt option）：NVIDIA GPU crash dump 诊断
#include "GFSDK_Aftermath_GpuCrashDump.h"
#include "GFSDK_Aftermath_GpuCrashDumpDecoding.h"
#endif

// 入口模块 main 的进程层分区实现单元（module main:impl;）：
// 长期存活的那一层——配置/窗口、Vulkan 实例/设备/交换链/Resources、编辑器外壳与 RPC 的
// 宿主对象、以及驱动「加载/卸载场景」外层循环的 runEngine。单个场景世界（registry + 全部
// 渲染对象）住 main:scene_world，换场状态机与命令来源住 main:scene_host。
// GMF 只放第三方头；STL 走 import rlstd。
module main:impl;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :scene_host;  // runSceneHost 定义（runEngine 调它）
import rlstd;
import vulkan_window;
import vk_instance;
import vk_device;
import vk_swapchain;
import vk_resources;
import gpu_profiler;   // GpuProfiler（持久层：场景重建不重建 query pool）
import profiler;      // profilerDump（最终退出收口）
import shutdown_ledger;  // ShutdownLedger（registerDiagnosticReporters 的形参）
import diagnostics;   // diagnostics()（设备构造期的 fault_poll 门）
import material_types_generated;  // DrawArgs（push data 容量契约检查）
import rllogger;
using namespace RGL;

#ifdef RGL_AFTERMATH  // 编译期开关：回调体在模块 purview（std::FILE/vector 经 import rlstd）
namespace {
// Aftermath GPU crash dump 回调：崩溃时驱动回调本函数，落盘 .bin + 解码 .json（供离线分析）。
// 须早于任何 device 创建启用（见 main 顶部 EnableGpuCrashDumps）。
void rglAftermathDumpCb(const void* data, uint32_t size, void*) {
	std::FILE* f = std::fopen("aftermath_crash.bin", "wb");
	if (f) { std::fwrite(data, 1, size, f); std::fclose(f); }
	std::cerr << "[aftermath] crash dump " << size << " bytes\n";
	GFSDK_AFTERMATH_GpuCrashDump_Decoder dec = nullptr;
	if (GFSDK_AFTERMATH_SUCCEED(GFSDK_AFTERMATH_GpuCrashDump_CreateDecoder(
		    GFSDK_AFTERMATH_Version_API, data, size, &dec))) {
		uint32_t jsonSize = 0;
		GFSDK_AFTERMATH_GpuCrashDump_GenerateJSON(dec, 0x3fff, 2,
			nullptr, nullptr, nullptr, nullptr, &jsonSize);
		if (jsonSize > 0) {
			std::vector<char> buf(jsonSize);
			GFSDK_AFTERMATH_GpuCrashDump_GetJSON(dec, jsonSize, buf.data());
			std::FILE* jf = std::fopen("aftermath_crash.json", "wb");
			if (jf) { std::fwrite(buf.data(), 1, jsonSize, jf); std::fclose(jf); }
		}
		GFSDK_AFTERMATH_GpuCrashDump_DestroyDecoder(dec);
	}
}
}  // namespace
#endif

namespace RGL {

/**
 * CellMap 模式判据（契约见 main.cppm 同名声明）。**唯一一份文件存在性检查**：
 * main:cell_map 的接线调这里，不另写 ifstream。旧 4×4 编辑器已删除，没有第二条路径。
 * 用 configDir() 而非 CWD 相对路径：qa/configs/mesh_cell 由 RGL_CONFIG_DIR 注入；
 * 没有 data/cell_map.lua 的配置目录 = 纯 scene.lua 场景。
 */
bool cellMapDocPresent(std::string_view relativePath) {
	std::ifstream marker(configDir() + "/" + std::string{relativePath});
	return static_cast<bool>(marker);
}

/** push data 容量契约检查（超限抛 std::runtime_error）。 */
void checkPushDataLimits(const DeviceContext& device) {
	// push data 契约（Phase 5）：shader object + descriptor heap 模式无 pipeline layout →
	// 无 VkPushConstantRange，per-draw push data（DrawArgs 4B——Phase 7b+ 仅 objectIndex，
	// vkCmdPushDataEXT，vkrenderer.cppm drawFrame）受设备硬限约束（双驱动实测 256B）：
	// ① maxPushDataSize（descriptor heap 模式专属 limit，VUID-VkPushDataInfoEXT-offset-11243：
	//    offset+size ≤ 本值）② maxPushConstantsSize（经典 VkPhysicalDeviceLimits，
	//    descriptor set 模式上限）。超限 = 设备不支持，启动期报错优于运行时布局错配
	//（shader 从 push constant 读垃圾非校验错误，是静默画面错）
	const auto [maxPushConstants, maxPushData] = device.getPushDataLimits();
	if (maxPushConstants < sizeof(DrawArgs) || maxPushData < sizeof(DrawArgs))
		throw std::runtime_error(fmt::format(
			"push data limit (maxPushConstantsSize={}, maxPushDataSize={}) < sizeof(DrawArgs) ({})",
			maxPushConstants, maxPushData, sizeof(DrawArgs)));
}

/**
 * 退出前的诊断收口（最终退出一次；场景切换**不调**它）。
 *
 * 顺序有理由：① profiler dump 与 ② gpu profiler 解绑必须在 `gpuProfiler` 这个持久层对象
 * 析构之前（Phase 9 / 9.2 既有契约）；③ 轮询账**成功退出也要打**——否则"跑完 600 帧一条
 * masked 都没抓到"（结论）与"根本没开门"（配置）在日志里长得一样。
 *
 * 🔴 **device fault 的抓取不在这里**（曾在这里，2026-10-20 实测挪走）：设备 lost 之后收尾的
 * `waitIdle` 会抛 vk::SystemError，异常展开时 `vkDevice` 已析构，本函数根本执行不到——
 * hang 那次的日志停在「错误: vk::raii::Device::waitIdle: ErrorDeviceLost」而 device_fault
 * 一行未出，就是证据。抓取点 = `ecs_impl` 的 `drawFrameChecked`（帧循环所有 device-lost
 * 来源汇流的最早一点，且此刻 device 还活着）。
 */
void exitDiagnostics() {
	RGL::profilerDump();       // Phase 9：trace/stats/摘要收口（profiler=0 = 静默 no-op）
	bindGpuProfiler(nullptr);  // Phase 9.2：gpuProfiler 析构前解绑（帧循环已结束）
	// 诊断账结算（注册表 = 唯一清单，登记点见 registerDiagnosticReporters）。
	// 🔴 device-lost 之路上也调同一条：见 `ShutdownLedger` 的类注释（为什么必须两处都调）。
	RGL::shutdownLedger().run();
}

}  // namespace RGL

#ifdef RGL_AFTERMATH
/** 崩溃转储挂钩（编译期开关须早于任何 device 创建 = 调用点仍在 runEngine 首行）。 */
void enableAftermath() {
	GFSDK_AFTERMATH_EnableGpuCrashDumps(GFSDK_AFTERMATH_Version_API,
		GFSDK_AFTERMATH_GpuCrashDumpWatchedApiFlags_Vulkan,
		GFSDK_AFTERMATH_GpuCrashDumpFeatureFlags_Default,
		rglAftermathDumpCb, nullptr, nullptr, nullptr, nullptr);
}
#endif

/**
 * 引擎主函数 = **持久层** + 场景宿主循环（逐段契约见体内注释；全景对照 AGENTS.md
 * "main 启动流" 节 / docs/架构.md §main 启动流）。
 *
 * 持久层（本函数栈上，跨场景存活）：配置/窗口、Vulkan 实例、设备、交换链、Resources、
 * GPU profiler、编辑器协议/外壳链接口。单个场景世界的一切（registry、渲染器、资产、图、
 * 帧边界服务）由 `runSceneHost` 反复装配与析构（main:scene_world）；换场状态机与命令来源
 * 在 main:scene_host。
 *
 * @param options 启动方式（普通窗口 / wx 外壳包装视口）；空结构 = 出厂单场景路径
 * @return 0 = 正常结束（含 RPC `/quit` / 外壳停止 / 探针 quit）；-1 = 配置/设备/装配/渲染错误
 */
int RGL::runEngine(const RGL::EngineLaunchOptions& options) {
#ifdef RGL_AFTERMATH  // 编译期开关：须早于任何 device 创建（Aftermath 文档要求）
	enableAftermath();
#endif
	// 诊断账登记（🔴 第一件事：任何一条退出/崩溃路都要已经能结算，包括配置加载失败）
	RGL::registerDiagnosticReporters(RGL::shutdownLedger());
	// 配置先于窗口：建窗本身要吃配置（headless 决定建不建窗、win_size / show_after 决定尺寸与隐藏）
	auto configsOpt = loadAllConfigs(options.editorInput);
	if (!configsOpt)
		return -1;
	auto& configs = *configsOpt;
	// 自检 + 尺寸契约 + 建窗 + 派生量（契约细节见 prepareWindow 注释）
	auto preOpt = prepareWindow(configs, options);
	if (!preOpt)
		return -1;
	auto& pre = *preOpt;

	try {
		AppContext vkInstance(pre.window.get(), pre.headless, configs.runtime.headlessBackend);
		// 第二参 = diagnostics.fault_poll（masked fault 轮询门）。🔴 传的是**门**不是"驱动支持"：
		// 启用 deviceFaultReportMasked 后驱动可以内部恢复故障而不报 device lost，默认不开。
		// 第三参 = runtime.rtgi.enabled（RTGI 设备创建期门）。同样🔴 传的是**门**不是"驱动支持"：
		// 门不开时一个 RT 扩展都不启用、一个 RT 特性结构都不链接（出厂设备形态与"RT 代码不存在"
		// 逐位相同）；门开而能力不齐 = 整体不启用，判定与三种形态的日志见 features.cppm / vkdevice.cppm。
		DeviceContext vkDevice(vkInstance, diagnostics().faultPoll, configs.runtime.rtgiEnabled,
			configs.runtime.rtgiReference);
		checkPushDataLimits(vkDevice);
		// 末位 = 内部渲染分辨率倍率（批 14.3，默认 1.0 = 交付路径逐位不变）
		Swapchain vkSwapchain(vkDevice, pre.window.get(), pre.headless, pre.headlessW,
			pre.headlessH, configs.runtime.presentMode, configs.runtime.renderScale);
		// heap 容量为固定裕量（与场景内容解耦，批次 3 E1.3）：CPU 解析模型不再需要
		// 先于 Vulkan 初始化
		Resources vkResources(vkInstance, vkDevice, vkSwapchain);
		// Phase 9.2：GPU 时间戳会话 = 持久层（query pool 不越过 device 生命周期；场景重建
		// 不重建它。profiler=0 / 校准扩展缺位 = 内部不建 pool，钩子全早退）。
		GpuProfiler gpuProfiler(vkDevice);
		bindGpuProfiler(&gpuProfiler);
		const int exitCode = runSceneHost(vkInstance, vkDevice, vkSwapchain, vkResources, configs,
			pre, options);
		exitDiagnostics();
		return exitCode;
	} catch (const std::exception& e) {
		RGL::profilerDump();  // 异常路径也收口（RAII 已展开，帧内记录完整）
		auto* logger = RLLogger::getInstance();
		if (logger) logger->error("错误: {}", e.what());
		return -1;
	}
}
