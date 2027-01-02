module;
// This file is part of the Knodax math view declaration layer.
//
// graph_compiler_recipe:push —— 执行描述 push 写入的**纯值**校验/打包分区（零设备）：
// 校验反射字段表与规范帧常量契约一致（类型/尺寸/边界），按反射偏移把 width/height 与
// 帧常量写成对齐字节缓冲（先清零含 padding）。拆出的判据 = 职责边界（字节计划与写入 vs
// 图视图编译/描述符装配），也让通用节点体的构造期硬拒绝在无 GPU 单测里可跑。
module graph_compiler_recipe:push;

import kdxstd;
import graph_compiler_recipe;  // 执行描述类型（分区实现单元必须显式 import 主接口）

namespace Knodax {
namespace {

/** 类型档的期望字节数（Other/未知 = 0 → 非法）。 */
uint32_t pushFieldKindSize(ComputePushFieldKind kind) {
	switch (kind) {
	case ComputePushFieldKind::Int32:
	case ComputePushFieldKind::Uint32:
	case ComputePushFieldKind::Float:
	case ComputePushFieldKind::Bool:
		return 4u;
	case ComputePushFieldKind::Ivec2:
	case ComputePushFieldKind::Vec2:
		return 8u;
	case ComputePushFieldKind::Ivec3:
	case ComputePushFieldKind::Vec3:
		return 12u;
	case ComputePushFieldKind::Ivec4:
	case ComputePushFieldKind::Vec4:
		return 16u;
	case ComputePushFieldKind::Mat4:
		return 64u;
	case ComputePushFieldKind::Other:
		return 0u;
	}
	return 0u;
}

/** 单个字段的 push 缓冲边界校验。 */
bool fieldInPushBounds(const RgComputePushFieldSource& field, uint32_t pushSize) {
	return field.offset <= pushSize && field.size <= pushSize - field.offset;
}

/** 单个非 padding 字段的来源/类型/常量边界校验。 */
bool validatePushField(const RgComputePushFieldSource& field, uint32_t constantsBytesSize,
	std::string& error) {
	if (field.name.empty()) {
		error = "push field has empty name";
		return false;
	}
	switch (field.sourceKind) {
	case UpscalePushSourceKind::dispatchWidth:
	case UpscalePushSourceKind::dispatchHeight: {
		const std::string_view expected = field.sourceKind == UpscalePushSourceKind::dispatchWidth
			? std::string_view{"dispatch.width"} : std::string_view{"dispatch.height"};
		if (field.typeKind != ComputePushFieldKind::Uint32 || field.size != 4u
			|| field.sourceKey != expected) {
			error = "push field '" + field.name + "' dispatch source must be uint32/4B/'"
				+ std::string{expected} + "'";
			return false;
		}
		return true;
	}
	case UpscalePushSourceKind::frameConstant: {
		const uint32_t expectedSize = pushFieldKindSize(field.typeKind);
		if (expectedSize == 0u || expectedSize != field.size) {
			error = "push field '" + field.name + "' type/size does not match its push kind";
			return false;
		}
		if (field.sourceKey.empty()) {
			error = "push field '" + field.name + "' frameConstant sourceKey empty";
			return false;
		}
		if (field.frameOffset > constantsBytesSize
			|| field.size > constantsBytesSize - field.frameOffset) {
			error = "push field '" + field.name + "' frameOffset/size out of constant block";
			return false;
		}
		return true;
	}
	}
	error = "push field '" + field.name + "' has unknown source kind";
	return false;
}

}  // namespace

/**
 * 校验执行描述的 push 写入计划（纯值零设备；契约见主接口声明）。
 * @param desc 执行描述
 * @param constantsBytesSize 规范帧常量块字节数
 * @param error 失败原因（成功清空）
 * @return true = 计划可用
 */
bool validateRecipePushPlan(const RgComputeExecutionDesc& desc, uint32_t constantsBytesSize,
	std::string& error) {
	error.clear();
	if (desc.pushSize == 0u) {
		error = "recipe '" + desc.recipeId + "' pushSize == 0";
		return false;
	}
	for (const RgComputePushFieldSource& field : desc.pushFields) {
		if (!fieldInPushBounds(field, desc.pushSize)) {
			error = "push field '" + field.name + "' offset/size out of push buffer ("
				+ std::to_string(field.offset) + "+" + std::to_string(field.size) + " > "
				+ std::to_string(desc.pushSize) + ")";
			return false;
		}
		if (field.padding)
			continue;
		if (!validatePushField(field, constantsBytesSize, error))
			return false;
	}
	return true;
}

/**
 * 按反射字段表写 push 字节（契约见主接口声明）。
 * @param desc 执行描述
 * @param constantsBytes 规范帧常量块字节视图
 * @param width dispatch 宽
 * @param height dispatch 高
 * @param out 目标缓冲（尺寸必须 == desc.pushSize）
 * @param error 失败原因（成功清空）
 * @return true = 写入成功
 */
bool packRecipePushBytes(const RgComputeExecutionDesc& desc,
	std::span<const uint8_t> constantsBytes, uint32_t width, uint32_t height,
	std::span<uint8_t> out, std::string& error) {
	if (out.size() != desc.pushSize) {
		error = "push buffer size " + std::to_string(out.size()) + " != desc.pushSize "
			+ std::to_string(desc.pushSize);
		return false;
	}
	if (!validateRecipePushPlan(desc, static_cast<uint32_t>(constantsBytes.size()), error))
		return false;
	std::fill(out.begin(), out.end(), uint8_t{0});
	for (const RgComputePushFieldSource& field : desc.pushFields) {
		if (field.padding)
			continue;
		uint8_t* dst = out.data() + field.offset;
		if (field.sourceKind == UpscalePushSourceKind::dispatchWidth) {
			std::memcpy(dst, &width, sizeof(width));
			continue;
		}
		if (field.sourceKind == UpscalePushSourceKind::dispatchHeight) {
			std::memcpy(dst, &height, sizeof(height));
			continue;
		}
		std::memcpy(dst, constantsBytes.data() + field.frameOffset, field.size);
	}
	return true;
}

}  // namespace Knodax
