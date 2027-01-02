module;
// This file is part of the Knodax training subsystem.
//
// training_view_catalog —— 训练图 `upscale.train` 的逻辑视图声明表（19 张 Image +
// 6 个 Buffer 的静态表与 `temporal` 两态 span 函数）+ 视图目录扩展描述。
//
// ## 拆的判据（职责边界，不是文件余量）
//
// 训练图视图表是训练语义（对齐 `trainingImageAttachmentDescs(bool temporal)`：基础 14 图 /
// 3 buffer + temporal 追加 5 图 / 3 buffer，末尾追加不动既有槽号），必须随训练子系统
// 自持；编译器只提供中性视图目录扩展注册面（`math_view_catalog` 的
// `MathViewCatalogExtensionDesc`）。本模块经 `trainingViewCatalogExtension()` 把全量表
// 交给 `training_graph_extension:impl` 在扩展注册期登记，查询/门牌按注册序排在内建
// G-buffer/upscale 表之后（编号逐位不变）。
//
// 名字取自训练自持的 `training_graph_attachments` 的 `kTraining*Name` 常量（Stage 5 起）。
//
// ## 契约
//
// 判据 = tests/test_training_math_view_catalog.cppm（全表过校验器 / 与
// `trainingImageAttachmentDescs(false/true)` 逐字段对账 / Buffer 字段独立期望 /
// `fixedPointAnchor` 源码锚正例 / 注册-注销门牌恢复）。

export module training_view_catalog;

import kdxstd;
import math_view;
import math_view_catalog;
import training_graph_attachments;  // kTraining*Name 名字单源（Stage 5 自 contracts 迁入训练）

namespace Knodax {
namespace {

/** 构造一条通道切片（字段序：laneOffset, laneCount, semantic, differentiable）。 */
constexpr ChannelSlice slice(uint8_t offset, uint8_t count, ChannelSemantic semantic,
	bool differentiable) {
	return ChannelSlice{offset, count, semantic, differentiable};
}

/** 全渲染分辨率（render, scale=1）。 */
constexpr ExtentSpec renderExtent() {
	return ExtentSpec{.scale = 1.0f, .kind = ExtentKind::render};
}

/** 合法 fixed 档 extent（宽高 >0、scale 恒 1）。 */
constexpr ExtentSpec fixedExtent(uint32_t width, uint32_t height) {
	return ExtentSpec{.width = width, .height = height, .kind = ExtentKind::fixed};
}

/** 上屏分辨率（swapchain, scale=1）。 */
constexpr ExtentSpec swapchainExtent() {
	return ExtentSpec{.scale = 1.0f, .kind = ExtentKind::swapchain};
}

/** 组装一条 Image 视图声明（字段序固定，避免位置初始化的错位风险）。 */
constexpr ImageViewSpec imageSpec(std::string_view name, StorageEncoding encoding,
	uint8_t channels, ExtentSpec extent, uint8_t mipLevels, bool history,
	std::array<ChannelSlice, 4> slices, AdjointPolicy adjoint) {
	ImageViewSpec spec{};
	spec.name = name;
	spec.extent = extent;
	spec.mipLevels = mipLevels;
	spec.history = history;
	spec.encoding = encoding;
	spec.physicalChannels = channels;
	spec.slices = slices;
	spec.adjoint = adjoint;
	return spec;
}

/** 基础图（temporal=false）的 Image 槽位数（与 `trainingImageAttachmentDescs(false)` 一致）。 */
constexpr size_t kTrainingImageBaseCount = 14u;

/** 基础图（temporal=false）的 Buffer 槽位数。 */
constexpr size_t kTrainingBufferBaseCount = 3u;

// 表：训练图 19 张 Image（前 14 = 基础图，后 5 = temporal 追加；顺序 = 图附件工厂顺序）。
// 梯度侧资源通道语义连续但 differentiable=false、adjoint=nonDiff——自身即终端伴随/读数。
constexpr std::array<ImageViewDecl, 19> kTrainingImageDecls{{
	{.viewName = kTrainingGtName,
		.spec = imageSpec(kTrainingGtName, StorageEncoding::f32, 4u, swapchainExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingDlossName,
		.spec = imageSpec(kTrainingDlossName, StorageEncoding::f32, 4u, swapchainExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingLossPartialName,
		.spec = imageSpec(kTrainingLossPartialName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::auxiliary, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingLossReadoutName,
		.spec = imageSpec(kTrainingLossReadoutName, StorageEncoding::f32, 4u,
			fixedExtent(1u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingRcasDinputName,
		.spec = imageSpec(kTrainingRcasDinputName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingDparamsPartialName,
		.spec = imageSpec(kTrainingDparamsPartialName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingDparamsReadoutName,
		.spec = imageSpec(kTrainingDparamsReadoutName, StorageEncoding::f32, 4u,
			fixedExtent(3u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingAccumPartialName,
		.spec = imageSpec(kTrainingAccumPartialName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false),
				slice(1u, 3u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingAccumDmaskLocalName,
		.spec = imageSpec(kTrainingAccumDmaskLocalName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingAccumDlumaLocalName,
		.spec = imageSpec(kTrainingAccumDlumaLocalName, StorageEncoding::f32, 1u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingAccumDmaskName,
		.spec = imageSpec(kTrainingAccumDmaskName, StorageEncoding::f32, 4u, renderExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingAccumDlumaName,
		.spec = imageSpec(kTrainingAccumDlumaName, StorageEncoding::f32, 1u, renderExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingReactivityPartialName,
		.spec = imageSpec(kTrainingReactivityPartialName, StorageEncoding::f32, 4u,
			renderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingInstabilityDmaskName,
		.spec = imageSpec(kTrainingInstabilityDmaskName, StorageEncoding::f32, 4u,
			renderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	// ── temporal 追加（index 14..18；不移动基础 0..13）────────────────────────────
	{.viewName = kTrainingPrevOutName,
		.spec = imageSpec(kTrainingPrevOutName, StorageEncoding::f16, 4u, swapchainExtent(),
			1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingPrevGtName,
		.spec = imageSpec(kTrainingPrevGtName, StorageEncoding::f32, 4u, swapchainExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingVelocityName,
		.spec = imageSpec(kTrainingVelocityName, StorageEncoding::f32, 4u, renderExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 2u, ChannelSemantic::velocity2d, false),
				slice(2u, 1u, ChannelSemantic::discreteId, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingTemporalDiffName,
		.spec = imageSpec(kTrainingTemporalDiffName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kTrainingPrevOutDgradName,
		.spec = imageSpec(kTrainingPrevOutDgradName, StorageEncoding::f32, 4u,
			swapchainExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
}};

// 表：训练图 6 个 Buffer（前 3 = 基础图，后 3 = temporal 追加）。
constexpr std::array<BufferViewDecl, 6> kTrainingBufferDecls{{
	{.viewName = kTrainingGtBufferName,
		.spec = BufferViewSpec{.name = kTrainingGtBufferName,
			.kind = BufferViewKind::linearGrid,
			.reflectSchema = "TrainingPixel",
			.elementEncoding = StorageEncoding::f32,
			.gridExtent = swapchainExtent(),
			.resident = true,
			.adjoint = AdjointPolicy::nonDiff}},
	{.viewName = kTrainingLossScalarBufferName,
		.spec = BufferViewSpec{.name = kTrainingLossScalarBufferName,
			.kind = BufferViewKind::scalar,
			.reflectSchema = "TrainingScalar",
			.elementEncoding = StorageEncoding::f32,
			.adjoint = AdjointPolicy::nonDiff}},
	{.viewName = kTrainingDparamsBufferName,
		.spec = BufferViewSpec{.name = kTrainingDparamsBufferName,
			.kind = BufferViewKind::reflectStruct,
			.reflectSchema = "UpscaleTrainableParamGrads",
			.adjoint = AdjointPolicy::nonDiff}},
	// ── temporal 追加（index 3..5；不移动基础 0..2）──────────────────────────────
	{.viewName = kTrainingPrevGtBufferName,
		.spec = BufferViewSpec{.name = kTrainingPrevGtBufferName,
			.kind = BufferViewKind::linearGrid,
			.reflectSchema = "TrainingPixel",
			.elementEncoding = StorageEncoding::f32,
			.gridExtent = swapchainExtent(),
			.resident = true,
			.adjoint = AdjointPolicy::nonDiff}},
	{.viewName = kTrainingVelocityBufferName,
		.spec = BufferViewSpec{.name = kTrainingVelocityBufferName,
			.kind = BufferViewKind::linearGrid,
			.reflectSchema = "TrainingPixel",
			.elementEncoding = StorageEncoding::f32,
			.gridExtent = renderExtent(),
			.resident = true,
			.adjoint = AdjointPolicy::nonDiff}},
	{.viewName = kTrainingPrevOutDgradAccumName,
		.spec = BufferViewSpec{.name = kTrainingPrevOutDgradAccumName,
			.kind = BufferViewKind::linearGrid,
			.reflectSchema = "TrainingAccumCell",
			.elementEncoding = StorageEncoding::s32,
			.gridExtent = swapchainExtent(),
			.fixedPoint = FixedPointMode::perFrameDynamic,
			.fixedPointScale = 0.0,
			.fixedPointAnchor = "float temporalAccumScale(uint n, uint splitBase)",
			.resident = false,
			.adjoint = AdjointPolicy::fixedPointBuffer}},
}};

}  // namespace

/**
 * 训练图 Image 声明表（基础 14 张；`temporal=true` 返回全量 19 张）。
 * @param temporal false = 基础 14 图；true = 基础 + temporal 追加项（19 图）
 * @return training Image 视图声明 span（每项 viewName == spec.name）
 */
export std::span<const ImageViewDecl> trainingImageViewDecls(bool temporal) {
	const size_t count = temporal ? kTrainingImageDecls.size() : kTrainingImageBaseCount;
	return std::span<const ImageViewDecl>{kTrainingImageDecls.data(), count};
}

/**
 * 训练图 Buffer 声明表（基础 3 枚；`temporal=true` 返回全量 6 枚）。
 * @param temporal false = 基础 3 buffer；true = 基础 + temporal 追加项（6 buffer）
 * @return training Buffer 视图声明 span（每项 viewName == spec.name）
 */
export std::span<const BufferViewDecl> trainingBufferViewDecls(bool temporal) {
	const size_t count = temporal ? kTrainingBufferDecls.size() : kTrainingBufferBaseCount;
	return std::span<const BufferViewDecl>{kTrainingBufferDecls.data(), count};
}

/**
 * 训练视图目录扩展描述（供启动期登记进 `math_view_catalog`）。
 * @return 扩展描述（id="training"，Image/Buffer 均为全量表）
 */
export MathViewCatalogExtensionDesc trainingViewCatalogExtension() {
	return MathViewCatalogExtensionDesc{.id = "training",
		.imageDecls = trainingImageViewDecls(true),
		.bufferDecls = trainingBufferViewDecls(true)};
}

}  // namespace Knodax
