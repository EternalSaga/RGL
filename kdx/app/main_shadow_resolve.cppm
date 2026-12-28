module;
#include <fmt/format.h>
// S3d：启动期的 shadow 解析 → 装配事实设置。
//
// ## 为什么这是一条缝（拆的判据 = 生命周期阶段 + 输入输出类型，不是文件余量）
// 本单元吃一份 `RgCapability` 与 RuntimeConfig，吐一个进程级装配变体（写单例），**不碰图、
// 不碰 ShaderRegistry、不碰设备对象**；调用点只是在构造 ShaderRegistry 之前设一次。
// 它不属于 `main:graph`（那族吃 RgGraphDesc / 吐 CompiledGraphResult），也不属于帧循环骨架
// （`main:impl` 的 main() 已 142/120 代码行、认知 22/15 贴线）。失败即拒启动，没有 warn 档。
module main:shadow_resolve;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import runtime_config;
import shadow_config;
import render_graph_features;
import kdxlogger;

namespace Knodax {

/**
 * 把 `shadow.quality` 的解析结果写成装配事实（main 在 ShaderRegistry 之前调用一次）。
 * @param capability 启动期能力快照（与 compileGraphOrThrow 共用同一份）
 * @param runtime 已解析的 runtime 配置
 * @throw std::runtime_error：槽未解析 / 实现没声明 shadowMode（都不静默换档）
 */
void setResolvedShadowModeFromAssembly(const RgCapability& capability,
	const RuntimeConfig& runtime) {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgGraphState state = builtinIntent(runtime, shadowConfig());
	const RgResolutionReport report = resolve(state, catalog, capability);
	const auto* resolution = report.find("shadow.quality");
	if (!resolution || resolution->status != RgResolutionStatus::resolved) {
		const RgRefusal why = resolution ? resolution->refusal : RgRefusal{};
		throw std::runtime_error(fmt::format(
			"shadow.quality 解析失败：{}（{}，锚 {}）；不能静默换档",
			why.message.empty() ? "没有解析结果" : why.message,
			refusalCodeName(why.code), why.anchor));
	}
	const auto* impl = catalog.implementation(resolution->implementation);
	const auto mode = impl ? impl->shadowMode : std::nullopt;
	if (!mode)
		throw std::runtime_error(fmt::format(
			"shadow.quality 解析到 '{}'，但目录没有声明装配变体 shadowMode",
			resolution->implementation));
	setResolvedShadowMode(*mode);
	if (auto* logger = KDXLogger::getInstance())
		logger->info("shadow: 特性解析 -> mode={}（装配层读 activeShadowFormPlan）",
			shadowModeName(*mode));
}

}  // namespace Knodax
