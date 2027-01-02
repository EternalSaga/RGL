module;

export module render_graph_compiler:attachment_spec;
import kdxfmt;

import render_graph_compiler;  // 本模块主接口（编译入口声明；同模块分区须显式 import）
import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vkerror;

// 图属 RT 规格（`RgAttachmentDesc::mipLevels` / `usage` / `descriptors`）的**声明合法性**校验
//（多 mip / 多描述符能力单元；EVSSM 矩图类图内化的图侧拒绝面）。
//
// ## 为什么是独立接口分区（而不是继续住 :impl）
//
// 拆的判据 = **职责边界，不是文件余量**：`:impl` 是「布局链推导主循环」（游标 / barrier /
// beginRendering 条目 / present），本分区是「一张图属 RT 的规格声明自不自洽」——输入只有
// `RgAttachmentDesc` 一条只读记录，不碰游标、不产计划、不认识任何 pass。失效形态也不同轴：
// 主循环错 = 全图 barrier 错；规格校验漏 = 坏规格被放行到执行器 / RT 缓存深处，症状是
// 运行期 `checkSpec` 报漂移或描述符指错子资源。触发点 = `:impl` 实测 483/500 代码行
//（现算），本刀至少再加一条校验链，按职责拆而不是压行数。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 本分区的导出项只被兄弟分区 `:impl` 消费，主接口 `render_graph` 不 `export import` 它
// ⟹ 外部模块 import 不到，公开面一个名字都没多（形态先例 = `render_graph:usage`）。
//
// ## 三条口径（每条只有一处定义）
//
//  1. **默认值 = 老行为**：`mipLevels == 1` + 空 `usage` + 空 `descriptors` 逐条早退，
//     既有图一个字节都不受影响。
//  2. **usage 是完整申报**：非空 usage 由 RT 缓存逐字使用（只有 `storageImage` 归一化会
//     再或上 STORAGE）。本分区只查「描述符 / depthOffscreen 必需的位在不在」，**不替调用方
//     补位**；转换器 `rtSpecFor` 也不补 ⟹ 声明面是唯一来源。
//     空 usage + 显式 STORAGE 描述符 = 拒（默认档没有 STORAGE 位，图会建不出来）。
//  3. **aspect 不在描述符里**：子资源范围的 aspect 由附件 kind 推导（`aspectOf`），
//     图属 RT 恒单层。描述符只声明 mip 段 / 类型 / 布局。

namespace Knodax {

namespace {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl 的 rgError 同形）。 */
Error specError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/**
 * 一条描述符的合法性：类型只准 sampled / storage、mip 段非空且在附件 mip 数内、
 * 布局与类型匹配（storage 必须 GENERAL；sampled 只准 SRO / GENERAL）、storage 不上深度档。
 * @param att   所属附件声明
 * @param index 描述符下标（错误归属）
 * @return 空 = 合法；Error = 违规（带附件名与下标）
 */
std::expected<void, Error> validateDescriptor(const RgAttachmentDesc& att, size_t index) {
	const auto& d = att.descriptors[index];
	if (d.type != vk::DescriptorType::eSampledImage && d.type != vk::DescriptorType::eStorageImage)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' descriptor {} has unsupported type {} (only "
			"SAMPLED_IMAGE / STORAGE_IMAGE back a render-target descriptor)",
			att.name, index, static_cast<int32_t>(d.type))));
	if (d.mipCount == 0)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' descriptor {} has mipCount 0 (a descriptor must cover "
			"at least one mip)",
			att.name, index)));
	// 先升位再比：mipLevel 是 uint32，mipLevel + mipCount 直接在 32 位里加会回绕。
	if (static_cast<uint64_t>(d.mipLevel) + d.mipCount > att.mipLevels)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' descriptor {} mip range [{}, +{}) exceeds mipLevels {}",
			att.name, index, d.mipLevel, d.mipCount, att.mipLevels)));
	if (d.type == vk::DescriptorType::eStorageImage) {
		if (att.kind == RgAttachmentKind::depthOffscreen)
			return std::unexpected(specError(fmt::format(
				"render graph: attachment '{}' descriptor {} is STORAGE_IMAGE on a depthOffscreen "
				"attachment (depth descriptors may only be sampled)",
				att.name, index)));
		if (d.layout != vk::ImageLayout::eGeneral)
			return std::unexpected(specError(fmt::format(
				"render graph: attachment '{}' descriptor {} STORAGE_IMAGE layout must be "
				"eGeneral (Vulkan requires GENERAL for storage images)",
				att.name, index)));
		return {};
	}
	if (d.layout != vk::ImageLayout::eShaderReadOnlyOptimal
		&& d.layout != vk::ImageLayout::eGeneral)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' descriptor {} sampled layout must be "
			"SHADER_READ_ONLY_OPTIMAL or GENERAL",
			att.name, index)));
	return {};
}

/**
 * usage 覆盖校验（口径 2）：usage 非空时，描述符 / depthOffscreen 必需的位必须在场；
 * usage 为空时唯一允许的形态是没有显式 STORAGE 描述符（默认档不含 STORAGE，其余位默认档自带）。
 * @param att         附件声明
 * @param sampledCount 显式 sampled 描述符数
 * @param storageCount 显式 storage 描述符数
 * @return 空 = 合法；Error = 缺位（点名缺哪个位）
 */
std::expected<void, Error> validateUsageCoverage(const RgAttachmentDesc& att, size_t sampledCount,
	size_t storageCount) {
	const bool hasUsage = att.usage != vk::ImageUsageFlags{};
	if (!hasUsage) {
		if (storageCount > 0)
			return std::unexpected(specError(fmt::format(
				"render graph: attachment '{}' declares a STORAGE_IMAGE descriptor but leaves "
				"usage empty (the default aspect usage has no STORAGE bit; declare usage "
				"explicitly)",
				att.name)));
		return {};
	}
	if (sampledCount > 0 && !(att.usage & vk::ImageUsageFlagBits::eSampled))
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' usage does not include SAMPLED (required by its "
			"sampled descriptor)",
			att.name)));
	if ((storageCount > 0 || att.storageImage) && !(att.usage & vk::ImageUsageFlagBits::eStorage))
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' usage does not include STORAGE (required by its "
			"storage descriptor / storageImage)",
			att.name)));
	if (att.kind == RgAttachmentKind::depthOffscreen
		&& !(att.usage & vk::ImageUsageFlagBits::eDepthStencilAttachment))
		return std::unexpected(specError(fmt::format(
			"render graph: depthOffscreen attachment '{}' usage must include "
			"DEPTH_STENCIL_ATTACHMENT (it is a depth render target)",
			att.name)));
	return {};
}

/**
 * 描述符链逐项校验 + 两类描述符计数（规则见 `validateAttachmentRtSpec`）。
 * @param att 附件声明
 * @return {sampled 数, storage 数}；Error = 某条描述符违规（已带下标）
 */
std::expected<std::pair<size_t, size_t>, Error> validateDescriptorList(const RgAttachmentDesc& att) {
	size_t sampledCount = 0;
	size_t storageCount = 0;
	for (size_t i = 0; i < att.descriptors.size(); ++i) {
		if (auto r = validateDescriptor(att, i); !r)
			return std::unexpected(std::move(r).error());
		if (att.descriptors[i].type == vk::DescriptorType::eSampledImage)
			++sampledCount;
		else
			++storageCount;
	}
	return std::pair{sampledCount, storageCount};
}

}  // namespace

/**
 * 图属 RT 规格的声明合法性（`registerAttachment` 的校验链一环）。
 *
 * 规则（顺序即报错优先级）：
 *  1. `mipLevels` / `usage` / `descriptors` 只准出现在 offscreen / depthOffscreen 上；
 *  2. `mipLevels >= 1`；
 *  3. 显式描述符要求显式格式（`format != "inherit"`）——描述符链的格式必须可归因，
 *     "inherit" 是后缓冲格式，是否支持 STORAGE / 深度采样随驱动而异；
 *  4. 逐条描述符（见 `validateDescriptor`，循环在 `validateDescriptorList`）；
 *  5. 至多一个 SAMPLED_IMAGE（`heapSlot(name)` 的语义前提，RT 缓存同一条不变式）；
 *  6. `storageImage=true` 与显式 STORAGE 描述符不得同时出现（同一枚 storage view 的双源）；
 *  7. usage 覆盖（见 `validateUsageCoverage`）。
 * @param att 附件声明
 * @return 空 = 合法；Error = 违规（带附件名，可归因）
 */
export std::expected<void, Error> validateAttachmentRtSpec(const RgAttachmentDesc& att) {
	const bool rtKind = att.kind == RgAttachmentKind::offscreen
		|| att.kind == RgAttachmentKind::depthOffscreen;
	if (!rtKind
		&& (att.mipLevels != 1 || att.usage != vk::ImageUsageFlags{} || !att.descriptors.empty()))
		return std::unexpected(specError(fmt::format(
			"render graph: mipLevels/usage/descriptors are only allowed on offscreen or "
			"depthOffscreen attachments, but '{}' is {}",
			att.name, kindName(att.kind))));
	if (att.mipLevels == 0)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' mipLevels must be >= 1", att.name)));
	if (!att.descriptors.empty() && att.format == "inherit")
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' declares descriptors but uses format 'inherit' "
			"(a descriptor chain needs an explicit format)",
			att.name)));
	const auto counts = validateDescriptorList(att);
	if (!counts)
		return std::unexpected(std::move(counts).error());
	const auto [sampledCount, storageCount] = *counts;
	if (sampledCount > 1)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' declares {} SAMPLED_IMAGE descriptors (at most one: "
			"heapSlot(name) cannot name the sample slot otherwise)",
			att.name, sampledCount)));
	if (att.storageImage && storageCount > 0)
		return std::unexpected(specError(fmt::format(
			"render graph: attachment '{}' sets storageImage=true and also declares an explicit "
			"STORAGE_IMAGE descriptor (double source for the storage view)",
			att.name)));
	return validateUsageCoverage(att, sampledCount, storageCount);
}

}  // namespace Knodax
