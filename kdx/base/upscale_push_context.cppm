module;
// This file is part of the Knodax upscaler contract (阶段 4 P4-B1).
#include <stddef.h>  // offsetof 宏（不经 import 传递）
// upscale_push_context —— push 字段的**规范帧常量上下文表**（kdxbase，零设备）。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// compute shader 的 push 字段按名字解析到唯一运行期上下文：
//   · `width` / `height` → dispatch 尺寸（编译器/运行期从图附件 extent 算组数时统一供给）；
//   · 其余字段名必须与 `UpscaleConstants`（= `UpscaleFrameParityState::constants`）的字段
//     **精确同名**，类型必须与反射 typeKind 一致。
// 不建每 pass 字段别名表：需要新常量就加进 `upscale_types.cppm` 的帧常量契约（单处），
// shader push 字段随之同名。本表把字段名/偏移/尺寸/类型档集中一处，offset 与 size 直接
// 走 `offsetof` / `decltype`（与 `UpscaleConstants` 编译期绑死，不手抄数字）。
//
// ## 机器面（Python checker `rules_math_view` 的 push 字段对账）
//
// `@recipe-data.begin pushContext/end` 之间是唯一机器面（只存字段名/kinds；offset/size 由
// C++ 的 offsetof/decltype 计算，checker 不重复算偏移）。
export module upscale_push_context;

import kdxstd;
import math_view;  // ComputePushFieldKind / UpscalePushSourceKind（声明层共享词表）
import upscale_types;

namespace Knodax {

/** 规范上下文中的一个 push 字段条目（offset/size 由 offsetof/decltype 实算）。 */
export struct UpscaleCanonicalPushField {
	std::string_view name;
	uint32_t offset;
	uint32_t size;
	ComputePushFieldKind typeKind;
};

namespace detail {

// @recipe-data.begin pushContext
/** 规范帧常量字段表（单一来源；字段名/类型档在此，偏移/尺寸由编译期计算）。 */
inline constexpr std::array<UpscaleCanonicalPushField, 23> kUpscaleCanonicalPushFields{{
	{.name = "renderSize", .offset = offsetof(UpscaleConstants, renderSize),
		.size = sizeof(decltype(UpscaleConstants{}.renderSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "previousFrameRenderSize",
		.offset = offsetof(UpscaleConstants, previousFrameRenderSize),
		.size = sizeof(decltype(UpscaleConstants{}.previousFrameRenderSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "upscaleSize", .offset = offsetof(UpscaleConstants, upscaleSize),
		.size = sizeof(decltype(UpscaleConstants{}.upscaleSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "previousFrameUpscaleSize",
		.offset = offsetof(UpscaleConstants, previousFrameUpscaleSize),
		.size = sizeof(decltype(UpscaleConstants{}.previousFrameUpscaleSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "maxRenderSize", .offset = offsetof(UpscaleConstants, maxRenderSize),
		.size = sizeof(decltype(UpscaleConstants{}.maxRenderSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "maxUpscaleSize", .offset = offsetof(UpscaleConstants, maxUpscaleSize),
		.size = sizeof(decltype(UpscaleConstants{}.maxUpscaleSize)),
		.typeKind = ComputePushFieldKind::Ivec2},
	{.name = "deviceToViewDepth", .offset = offsetof(UpscaleConstants, deviceToViewDepth),
		.size = sizeof(decltype(UpscaleConstants{}.deviceToViewDepth)),
		.typeKind = ComputePushFieldKind::Vec4},
	{.name = "jitterOffset", .offset = offsetof(UpscaleConstants, jitterOffset),
		.size = sizeof(decltype(UpscaleConstants{}.jitterOffset)),
		.typeKind = ComputePushFieldKind::Vec2},
	{.name = "previousFrameJitterOffset",
		.offset = offsetof(UpscaleConstants, previousFrameJitterOffset),
		.size = sizeof(decltype(UpscaleConstants{}.previousFrameJitterOffset)),
		.typeKind = ComputePushFieldKind::Vec2},
	{.name = "motionVectorScale", .offset = offsetof(UpscaleConstants, motionVectorScale),
		.size = sizeof(decltype(UpscaleConstants{}.motionVectorScale)),
		.typeKind = ComputePushFieldKind::Vec2},
	{.name = "downscaleFactor", .offset = offsetof(UpscaleConstants, downscaleFactor),
		.size = sizeof(decltype(UpscaleConstants{}.downscaleFactor)),
		.typeKind = ComputePushFieldKind::Vec2},
	{.name = "motionVectorJitterCancellation",
		.offset = offsetof(UpscaleConstants, motionVectorJitterCancellation),
		.size = sizeof(decltype(UpscaleConstants{}.motionVectorJitterCancellation)),
		.typeKind = ComputePushFieldKind::Vec2},
	{.name = "tanHalfFOV", .offset = offsetof(UpscaleConstants, tanHalfFOV),
		.size = sizeof(decltype(UpscaleConstants{}.tanHalfFOV)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "jitterPhaseCount", .offset = offsetof(UpscaleConstants, jitterPhaseCount),
		.size = sizeof(decltype(UpscaleConstants{}.jitterPhaseCount)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "deltaTime", .offset = offsetof(UpscaleConstants, deltaTime),
		.size = sizeof(decltype(UpscaleConstants{}.deltaTime)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "deltaPreExposure", .offset = offsetof(UpscaleConstants, deltaPreExposure),
		.size = sizeof(decltype(UpscaleConstants{}.deltaPreExposure)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "viewSpaceToMetersFactor",
		.offset = offsetof(UpscaleConstants, viewSpaceToMetersFactor),
		.size = sizeof(decltype(UpscaleConstants{}.viewSpaceToMetersFactor)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "frameIndex", .offset = offsetof(UpscaleConstants, frameIndex),
		.size = sizeof(decltype(UpscaleConstants{}.frameIndex)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "velocityFactor", .offset = offsetof(UpscaleConstants, velocityFactor),
		.size = sizeof(decltype(UpscaleConstants{}.velocityFactor)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "reactivenessScale", .offset = offsetof(UpscaleConstants, reactivenessScale),
		.size = sizeof(decltype(UpscaleConstants{}.reactivenessScale)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "shadingChangeScale", .offset = offsetof(UpscaleConstants, shadingChangeScale),
		.size = sizeof(decltype(UpscaleConstants{}.shadingChangeScale)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "accumulationAddedPerFrame",
		.offset = offsetof(UpscaleConstants, accumulationAddedPerFrame),
		.size = sizeof(decltype(UpscaleConstants{}.accumulationAddedPerFrame)),
		.typeKind = ComputePushFieldKind::Float},
	{.name = "minDisocclusionAccumulation",
		.offset = offsetof(UpscaleConstants, minDisocclusionAccumulation),
		.size = sizeof(decltype(UpscaleConstants{}.minDisocclusionAccumulation)),
		.typeKind = ComputePushFieldKind::Float},
}};
// @recipe-data.end pushContext

// 类型档与 UpscaleConstants 实际 C++ 类型绑死（字段换类型 = 编译不过，不手抄第二判据）。
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.renderSize[0])>, int32_t>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.previousFrameRenderSize[0])>, int32_t>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.upscaleSize[0])>, int32_t>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.previousFrameUpscaleSize[0])>, int32_t>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.maxRenderSize[0])>, int32_t>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.deviceToViewDepth[0])>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.jitterOffset[0])>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.previousFrameJitterOffset[0])>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.downscaleFactor[0])>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.deltaPreExposure)>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.frameIndex)>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.jitterPhaseCount)>, float>);
static_assert(std::is_same_v<std::remove_cvref_t<decltype(UpscaleConstants{}.viewSpaceToMetersFactor)>, float>);

}  // namespace detail

/** 规范帧常量字段表（顺序 = 声明序；只列字段名/类型档，偏移尺寸由编译期计算）。 */
export inline std::span<const UpscaleCanonicalPushField> upscaleCanonicalPushFields() {
	return detail::kUpscaleCanonicalPushFields;
}

/** 按名字查规范帧常量字段；未命中返回 nullptr。 */
export inline const UpscaleCanonicalPushField* findUpscaleCanonicalPushField(std::string_view name) {
	for (const auto& field : detail::kUpscaleCanonicalPushFields)
		if (field.name == name)
			return &field;
	return nullptr;
}

/**
 * 解析一条 push 字段的来源（唯一口径，不建别名表）：
 *   · width/height → dispatch 尺寸（类型必须 Uint32）；
 *   · 其余 → 规范帧常量字段同名 + 类型档一致。
 * @param fieldName 反射出的 push 字段名
 * @param fieldKind 反射出的字段类型档
 * @param outSource 命中来源档
 * @param outSourceKey 规范上下文键（"dispatch.width"/"dispatch.height" 或常量字段名）
 * @param outError 失败原因（成功为空串）
 * @return true = 解析成功
 */
export inline bool resolveUpscalePushFieldSource(std::string_view fieldName,
	ComputePushFieldKind fieldKind, UpscalePushSourceKind& outSource,
	std::string_view& outSourceKey, std::string_view& outError) {
	outError = {};
	if (fieldName == "width") {
		if (fieldKind != ComputePushFieldKind::Uint32) {
			outError = "push 字段 'width' 类型必须为 uint32";
			return false;
		}
		outSource = UpscalePushSourceKind::dispatchWidth;
		outSourceKey = "dispatch.width";
		return true;
	}
	if (fieldName == "height") {
		if (fieldKind != ComputePushFieldKind::Uint32) {
			outError = "push 字段 'height' 类型必须为 uint32";
			return false;
		}
		outSource = UpscalePushSourceKind::dispatchHeight;
		outSourceKey = "dispatch.height";
		return true;
	}
	const UpscaleCanonicalPushField* field = findUpscaleCanonicalPushField(fieldName);
	if (field == nullptr) {
		outError = "push 字段在规范帧常量上下文里找不到（不建每 pass 别名表）";
		return false;
	}
	if (field->typeKind != fieldKind) {
		outError = "push 字段类型与规范帧常量字段不符";
		return false;
	}
	outSource = UpscalePushSourceKind::frameConstant;
	outSourceKey = field->name;
	return true;
}

}  // namespace Knodax
