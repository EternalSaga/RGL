module;
// This file is part of the Knodax math view declaration layer.
//
// math_view 的实现分区（`math_view:impl`）：校验器本体 + 格式名推导表；
// 接口 BMI（math_view.cppm）只留纯值类型与声明。
module math_view:impl;

import kdxstd;
import math_view;

namespace Knodax {
namespace {

/** 定长枚举值域判定：底层 uint8 不得超过末位枚举值（拦越界脏值）。 */
template <typename E>
bool inEnumRange(E value, E last) {
	return static_cast<uint8_t>(value) <= static_cast<uint8_t>(last);
}

/** 是否属于强制 nonDiff 的通道语义（auxiliary / discreteId / unused）。 */
bool isNonDiffSemantic(ChannelSemantic semantic) {
	return semantic == ChannelSemantic::auxiliary
		|| semantic == ChannelSemantic::discreteId
		|| semantic == ChannelSemantic::unused;
}

/** 一条「编码 × 通道数 → 格式名」映射项。 */
struct FormatEntry {
	StorageEncoding encoding;  ///< 物理标量编码
	uint8_t channels;  ///< 物理通道数（1/2/4）
	std::string_view name;  ///< Vulkan 风格格式名
};

// 格式映射的唯一真相源（与 kdx/scene/render_graph/render_graph_formats.cppm 命名对齐；不支持的
// 组合不在表内 ⟹ formatNameFor 返回空串）。
constexpr std::array<FormatEntry, 21> kFormatEntries{{
	{StorageEncoding::f16, 1, "r16_sfloat"},
	{StorageEncoding::f16, 2, "rg16_sfloat"},
	{StorageEncoding::f16, 4, "rgba16_sfloat"},
	{StorageEncoding::f32, 1, "r32_sfloat"},
	{StorageEncoding::f32, 2, "rg32_sfloat"},
	{StorageEncoding::f32, 4, "rgba32_sfloat"},
	{StorageEncoding::unorm8, 1, "r8_unorm"},
	{StorageEncoding::unorm8, 2, "rg8_unorm"},
	{StorageEncoding::unorm8, 4, "rgba8_unorm"},
	{StorageEncoding::snorm16, 1, "r16_snorm"},
	{StorageEncoding::snorm16, 2, "rg16_snorm"},
	{StorageEncoding::snorm16, 4, "rgba16_snorm"},
	{StorageEncoding::unorm16, 1, "r16_unorm"},
	{StorageEncoding::unorm16, 2, "rg16_unorm"},
	{StorageEncoding::unorm16, 4, "rgba16_unorm"},
	{StorageEncoding::srgb8, 4, "rgba8_srgb"},
	{StorageEncoding::u32, 1, "r32_uint"},
	{StorageEncoding::u32, 2, "rg32_uint"},
	{StorageEncoding::u32, 4, "rgba32_uint"},
	{StorageEncoding::d32f, 1, "d32_sfloat"},
	{StorageEncoding::d16unorm, 1, "d16_unorm"},
}};

/** 通道切片布局判定：按偏移有序、无重叠、无空洞、空槽仅尾部、完整覆盖 [0, physicalChannels)。 */
bool validSliceLayout(const std::array<ChannelSlice, 4>& slices, uint8_t physicalChannels) {
	uint8_t expected = 0u;
	bool sawEmpty = false;
	for (const auto& slice : slices) {
		if (!isValidChannelSlice(slice, physicalChannels))
			return false;
		if (slice.laneCount == 0u) {
			sawEmpty = true;
			continue;
		}
		if (sawEmpty || slice.laneOffset != expected)
			return false;
		expected = static_cast<uint8_t>(expected + slice.laneCount);
	}
	return expected == physicalChannels;
}

/** 定点尺度规则：none 需 scale==0 且 anchor 空；staticScale 需 scale>0 有限且 anchor 空；
 *  perFrameDynamic 需 scale==0 且 anchor 非空。枚举越界值拒绝。 */
bool validFixedPoint(FixedPointMode mode, double scale, std::string_view anchor) {
	if (!inEnumRange(mode, FixedPointMode::perFrameDynamic))
		return false;
	switch (mode) {
	case FixedPointMode::none:
		return scale == 0.0 && anchor.empty();
	case FixedPointMode::staticScale:
		return std::isfinite(scale) && scale > 0.0 && anchor.empty();
	case FixedPointMode::perFrameDynamic:
		return scale == 0.0 && !anchor.empty();
	}
	return false;
}

/** 边清单判定：每条边合法。 */
bool validEdgeSpan(std::span<const MathEdgeRef> edges) {
	for (const auto& edge : edges)
		if (!isValidMathEdgeRef(edge))
			return false;
	return true;
}

/** 边界 op id 清单判定：每项非空（空清单合法）。 */
bool validBoundaryIds(std::span<const std::string_view> ids) {
	for (std::string_view id : ids)
		if (id.empty())
			return false;
	return true;
}

/**
 * diff 档与 adjointEntry 一致性：manualAdjoint / autoBwdThinWrapper ⇒ 非空，
 * autoBwd / nonDiff 档必须空；diff 值域合法（含 autoBwdThinWrapper=3）。
 */
bool validDiffEntry(DiffMode diff, std::string_view adjointEntry) {
	if (!inEnumRange(diff, DiffMode::autoBwdThinWrapper))
		return false;
	if (diff == DiffMode::manualAdjoint || diff == DiffMode::autoBwdThinWrapper)
		return !adjointEntry.empty();
	return adjointEntry.empty();
}

}  // namespace

bool isValidExtentSpec(const ExtentSpec& spec) {
	if (!inEnumRange(spec.kind, ExtentKind::fixed))
		return false;
	if (spec.kind == ExtentKind::fixed)
		return spec.width > 0u && spec.height > 0u && spec.scale == 1.0f;
	return spec.width == 0u && spec.height == 0u && std::isfinite(spec.scale)
		&& spec.scale > 0.0f;
}

bool isValidChannelSlice(const ChannelSlice& slice, uint8_t physicalChannels) {
	if (physicalChannels != 1u && physicalChannels != 2u && physicalChannels != 4u)
		return false;
	if (slice.laneOffset >= 4u || slice.laneCount > 4u)
		return false;
	if (!inEnumRange(slice.semantic, ChannelSemantic::unused))
		return false;
	if (isNonDiffSemantic(slice.semantic) && slice.differentiable)
		return false;
	if (slice.laneCount == 0u)
		return slice.semantic == ChannelSemantic::unused && !slice.differentiable;
	return static_cast<uint32_t>(slice.laneOffset) + static_cast<uint32_t>(slice.laneCount)
		<= static_cast<uint32_t>(physicalChannels);
}

bool isValidImageViewSpec(const ImageViewSpec& spec) {
	if (spec.name.empty())
		return false;
	if (spec.physicalChannels != 1u && spec.physicalChannels != 2u
		&& spec.physicalChannels != 4u)
		return false;
	if (!isValidExtentSpec(spec.extent))
		return false;
	if (spec.mipLevels < 1u)
		return false;
	if (formatNameFor(spec.encoding, spec.physicalChannels).empty())
		return false;
	if (!inEnumRange(spec.adjoint, AdjointPolicy::fixedPointBuffer))
		return false;
	return validSliceLayout(spec.slices, spec.physicalChannels);
}

bool isValidBufferViewSpec(const BufferViewSpec& spec) {
	if (spec.name.empty())
		return false;
	if (!inEnumRange(spec.kind, BufferViewKind::linearGrid))
		return false;
	if (!inEnumRange(spec.elementEncoding, StorageEncoding::s32))
		return false;
	if (!inEnumRange(spec.adjoint, AdjointPolicy::fixedPointBuffer))
		return false;
	if (!validFixedPoint(spec.fixedPoint, spec.fixedPointScale, spec.fixedPointAnchor))
		return false;
	if (spec.kind == BufferViewKind::reflectStruct)
		return !spec.reflectSchema.empty() && spec.fixedPoint == FixedPointMode::none;
	if (spec.kind == BufferViewKind::linearGrid)
		return isValidExtentSpec(spec.gridExtent);
	return true;
}

bool isValidMathEdgeRef(const MathEdgeRef& edge) {
	if (!inEnumRange(edge.kind, MathResourceKind::param))
		return false;
	if (edge.viewName.empty())
		return false;
	if (edge.kind == MathResourceKind::image && edge.sliceMask == 0u)
		return false;
	return true;
}

bool isValidBoundaryOpSpec(const BoundaryOpSpec& spec) {
	if (!inEnumRange(spec.kind, BoundaryOpKind::fixedOrderReduction))
		return false;
	return !spec.id.empty() && !spec.forwardBehavior.empty() && !spec.backwardProxy.empty()
		&& !spec.sourceFile.empty() && !spec.sourceAnchor.empty();
}

bool isValidMathOpSpec(const MathOpSpec& spec) {
	if (spec.name.empty() || spec.passState.empty() || spec.sourceModule.empty()
		|| spec.entry.empty() || spec.sourceAnchor.empty())
		return false;
	if (!validDiffEntry(spec.diff, spec.adjointEntry))
		return false;
	if (spec.inputs.empty() || spec.outputs.empty())
		return false;
	if (!validEdgeSpan(spec.inputs) || !validEdgeSpan(spec.outputs))
		return false;
	return validBoundaryIds(spec.boundaryOpIds);
}

std::string_view formatNameFor(StorageEncoding encoding, uint8_t physicalChannels) {
	for (const auto& entry : kFormatEntries)
		if (entry.encoding == encoding && entry.channels == physicalChannels)
			return entry.name;
	return {};
}

}  // namespace Knodax
