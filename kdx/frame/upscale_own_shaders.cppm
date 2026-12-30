module;
// GMF 归属判据：本分区只用 fmt::format 拼 shader 路径/构造期消息。
export module upscale_own:shaders;
import kdxfmt;

import :core;        // UpscaleOwnRuntime / buildBindingEntries / 表单源访问器
import kdxstd;
import kdxvk;
import shader;  // makeMappedCompute / HeapSlot

// upscale_own:shaders —— 自家上采样 16 个 shader object 的**构造期烘焙面**（kdxframe）。
//
// ## 为什么单独一条缝（判据 = 输入输出类型 + import 闭包，不是找空位）
//
// 逻辑绑定→槽的解析（吃生成物接口表 + 资源表）归 `:bindings`；本分区只把解析好的
// `(binding 名, 槽号)` 翻成 `HeapSlot` 调 `makeMappedCompute`。`shader` 模块会拖
// file_io/profiler/… 一整串 import，和 `:bindings` 混住时闭包 62 > 新单元预算 60；拆开后
// 两边各 ≤ 60，不登记基线。附着点 = `:setup` 构造期调 `buildAllShaders`。

namespace Knodax {

namespace {

/** shader 源文件名（`upscale_*.comp.slang`）→ 生成 SPV 路径。 */
std::string spvPathFor(std::string_view shaderFile) {
	constexpr std::string_view kSuffix = ".slang";
	if (shaderFile.size() <= kSuffix.size()
		|| shaderFile.substr(shaderFile.size() - kSuffix.size()) != kSuffix)
		throw std::runtime_error(fmt::format(
			"upscale_own: shader 文件名 '{}' 不以 .slang 结尾（接口表契约漂移）", shaderFile));
	return "generated_shaders/" + std::string{shaderFile.substr(0, shaderFile.size() - kSuffix.size())}
		+ ".spv";
}

/** 烘一条 pass 的 ping-pong 两套 shader object（绑定名→槽按生成物接口表顺序）。 */
void buildPassShaders(UpscaleOwnRuntime& rt, size_t p) {
	const std::string_view shaderFile = upscaleOwnPassShaderFile(p);
	if (shaderFile.empty())
		throw std::runtime_error(fmt::format("upscale_own: pass {} 没有 shader 文件名", p));
	const uint32_t descSize
		= static_cast<uint32_t>(rt.resources->getDescriptorHeap().getDescriptorSize());
	for (size_t parityIdx = 0; parityIdx < 2; ++parityIdx) {
		const auto entries = buildBindingEntries(rt, p, parityIdx == 1u);
		std::vector<std::pair<std::string_view, HeapSlot>> bindings;
		bindings.reserve(entries.size());
		for (const auto& entry : entries)
			bindings.emplace_back(entry.name, HeapSlot{entry.slot});
		// 采样器绑定（SamplerState → sampler heap 槽；无 sampler 行的 pass 为空表）。
		const auto samplerEntries = buildSamplerEntries(rt, p);
		std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings;
		samplerBindings.reserve(samplerEntries.size());
		for (const auto& entry : samplerEntries)
			samplerBindings.emplace_back(entry.name, HeapSamplerSlot{entry.slot});
		// 不挂 ComputeAccessLog（传 nullptr）：那本日志是**图外** compute 的 hazard 账本
		// （表 = `offgraph_sync_impl.cppm::kComputeHazardEdges`，覆盖的是模块手发的
		// OffGraphSync 边）。本 8 条 pass 全在**图内**、且 vendor 同构地把同一枚 storage
		// 附件交给多个 pass 顺序写/读写（spdAtomicCount、spdMips、intermediateFp16x1、
		// newLocks 等）——它们的 WR/WAR/RA 同步归图的 `RgPassPlan::barriers`（编译期计划 +
		// VVL 实跑验证），登记成图外边会变成第二条重复 barrier。名字→号/缺槽对账仍走
		// makeMappedCompute 的 resolveComputeBindings（不因 log=nullptr 跳过）。
		rt.shaders[p][parityIdx].emplace(makeMappedCompute(rt.device->getDevice(),
			spvPathFor(shaderFile), bindings, samplerBindings, descSize, rt.samplerDescriptorSize,
			nullptr));
	}
}

}  // namespace

/** 预热 16 个 shader object（8 pass × 奇偶相位；契约见 :core 声明）。 */
void buildAllShaders(UpscaleOwnRuntime& rt) {
	for (size_t p = 0; p < kUpscalePassCount; ++p)
		buildPassShaders(rt, p);
}

}  // namespace Knodax
