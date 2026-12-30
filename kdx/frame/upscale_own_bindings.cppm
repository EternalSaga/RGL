module;
// GMF 归属判据：本分区只用 fmt::format 拼缺槽/接口表漂移消息。
module upscale_own:bindings;
import kdxfmt;

import upscale_own;  // 分区实现单元必须显式 import 主接口
import :core;        // UpscaleOwnRuntime / UpscaleBindingEntry
import kdxstd;
import upscale_types;              // UpscaleBinding / UpscalePass
import upscale_params;             // upscaleParitySlots
import upscale_tables;             // upscalePassSpecs / upscaleResolveBindingId
import compute_bindings_generated;  // computeBindings（binding 名/号/方向）

// upscale_own:bindings —— 自家上采样**逻辑绑定 → heap 槽**的解析面（kdxframe）。
//
// ## 为什么单独一条缝（判据 = 输入输出类型 + import 闭包，不是找空位）
//
// 它只吃槽表/生成物接口表/资源表，吐 `(binding 名, 槽号)` 纯值列表——不碰 shader object
// 工厂（`shader` 模块会拖 file_io/profiler/… 一整串）。`:shaders` 只负责把本分区的列表
// 翻成 `HeapSlot` 并调 `makeMappedCompute`。从 `:shaders` 拆出的直接触发 = `:shaders`
// 同时 import shader + 生成物 + 资源表时闭包 62 > 新单元预算 60；按职责（槽解析 vs shader
// 烘焙）拆开后两边各 ≤ 60，不登记基线。

namespace Knodax {

namespace {

/** 该逻辑绑定是否是 SPD mip 级/全图（`spdMipsLevel0..5` 或 `spdMips` 本身）。 */
bool isSpdBinding(UpscaleBinding logical) {
	return logical == UpscaleBinding::spdMips
		|| (static_cast<int32_t>(logical) >= static_cast<int32_t>(UpscaleBinding::spdMipsLevel0)
			&& static_cast<int32_t>(logical)
				<= static_cast<int32_t>(UpscaleBinding::spdMipsLevel5));
}

/** 一个逻辑绑定在当前相位下对应的 heap 槽（缺槽 = nullopt，由调用方点名 throw）。 */
std::optional<uint32_t> resolveSlotFor(const UpscaleOwnRuntime& rt, UpscaleBinding logical,
	bool isSrv, const UpscaleParitySlots& parity) {
	switch (logical) {
		case UpscaleBinding::inputColor: return rt.colorSlot;
		case UpscaleBinding::inputMotionVectors: return rt.velocitySlot;
		case UpscaleBinding::inputDepth: return rt.depthSlot;
		case UpscaleBinding::inputExposure: return rt.defaultExposureSlot;
		case UpscaleBinding::inputReactiveMask:
		case UpscaleBinding::inputTransparencyAndCompositionMask:
			return rt.defaultReactivitySlot;
		default: break;
	}
	if (isSpdBinding(logical)) {
		const int16_t idx
			= upscaleOwnBindingIndex(rt, static_cast<int32_t>(UpscaleBinding::spdMips));
		if (idx < 0)
			return std::nullopt;
		const auto& att = rt.attachments[static_cast<size_t>(idx)];
		if (isSrv)
			return att.sampled;
		const auto mip = static_cast<size_t>(static_cast<int32_t>(logical)
			- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0));
		return mip < att.spdMips.size() ? att.spdMips[mip] : std::nullopt;
	}
	const int32_t physical = upscaleResolveBindingId(logical, isSrv, parity);
	const int16_t idx = physical < 0 ? -1 : upscaleOwnBindingIndex(rt, physical);
	if (idx < 0)
		return std::nullopt;
	const auto& att = rt.attachments[static_cast<size_t>(idx)];
	return isSrv ? att.sampled : att.storage;
}

}  // namespace

/** 解析一条 pass / 一个相位下的全部 binding 槽（契约见 :core 声明）。 */
std::vector<UpscaleBindingEntry> buildBindingEntries(const UpscaleOwnRuntime& rt,
	size_t passIndex, bool oddFrame) {
	const auto specs = upscalePassSpecs();
	if (passIndex >= specs.size())
		throw std::runtime_error(fmt::format(
			"upscale_own: pass 下标 {} 越出 8 条 pass 表", passIndex));
	const UpscalePassSpec& ps = specs[passIndex];
	const std::string state{ps.stateName};
	const auto rows = computeBindings(ps.shaderFile);
	const size_t expected = ps.srv.size() + ps.uav.size();
	if (rows.size() != expected)
		throw std::runtime_error(fmt::format(
			"upscale_own: shader '{}'（{}）binding 数 {} ≠ 表 srv+uav {}", ps.shaderFile, state,
			rows.size(), expected));
	const UpscaleParitySlots parity = upscaleParitySlots(oddFrame);
	std::vector<UpscaleBindingEntry> out;
	out.reserve(rows.size());
	for (size_t j = 0; j < rows.size(); ++j) {
		if (rows[j].binding != static_cast<uint32_t>(j))
			throw std::runtime_error(fmt::format(
				"upscale_own: shader '{}' 第 {} 项 '{}' binding 号 {} ≠ 槽序 {}（接口表顺序漂移）",
				ps.shaderFile, j, rows[j].name, rows[j].binding, j));
		const bool isSrv = j < ps.srv.size();
		const UpscaleBinding logical = isSrv ? ps.srv[j] : ps.uav[j - ps.srv.size()];
		const auto slot = resolveSlotFor(rt, logical, isSrv, parity);
		if (!slot)
			throw std::runtime_error(fmt::format(
				"upscale_own: pass '{}' shader '{}' 的 binding '{}'（逻辑绑定 {} / {}）"
				"没有可绑的堆槽——图属附件缺槽或绑定表漂移",
				state, ps.shaderFile, rows[j].name, static_cast<int32_t>(logical),
				isSrv ? "SRV" : "UAV"));
		out.push_back(UpscaleBindingEntry{.name = rows[j].name, .slot = *slot});
	}
	return out;
}

/** @param passIndex 0..7 */
std::string_view upscaleOwnPassShaderFile(size_t passIndex) {
	const auto specs = upscalePassSpecs();
	return passIndex < specs.size() ? specs[passIndex].shaderFile : std::string_view{};
}

/** @param passIndex 0..7 */
std::string_view upscaleOwnPassStateName(size_t passIndex) {
	const auto specs = upscalePassSpecs();
	return passIndex < specs.size() ? specs[passIndex].stateName : std::string_view{};
}

}  // namespace Knodax
