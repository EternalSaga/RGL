/**
 * lua_graph_plan_builder:attachment —— `AttachmentBuilder` 的类型化属性方法体（实现分区单元）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 *
 * `lua_graph_plan_builder` 主接口负责「一次 plan 调用的图编辑会话」（GraphPlan 的 op 排队/
 * 查询视角、PassBuilder 的 pass 声明、AttachmentBuilder 的字段声明），本实现分区只装
 * 「一枚图属附件的规格怎么落地」：`RgAttachmentDesc` 的 setter 与多 mip storage 附件的
 * usage/描述符链成型（`storage_mip_chain`）。类声明留在主接口（导出的公开面零变化），方法体
 * 按职责搬出——严格照着 `lua_graph_plan` 主接口 + `lua_graph_plan_impl` 分区的既有形态。
 * 触发点 = 阶段 3A 给附件 builder 补 extent/extent_base/mip_levels/storage_mip_chain 后主接口
 * 越过 500 代码行护栏 ⟹ 按职责拆，不压行数、不登记新基线（分区不 import 回主接口以外的新模块，
 * 主接口 / 生成绑定的 import 闭包不涨）。
 */

module lua_graph_plan_builder:attachment;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;                    // vk::DescriptorType / ImageLayout / ImageUsageFlagBits
import render_graph;             // RgAttachmentDesc / RgAttachmentDescriptorDesc / 格式枚举
import render_graph_features;    // RgRefusalCode
import math_view;                // ExtentSpec / ExtentKind / isValidExtentSpec
import lua.embed;                // Borrowed

namespace Knodax {

AttachmentBuilder::AttachmentBuilder(GraphPlan& planOwner, std::string name,
	RgAttachmentKind kind)
	: owner(&planOwner) {
	desc.name = std::move(name);
	desc.kind = kind;
	desc.format = "inherit";
}

Borrowed<AttachmentBuilder> AttachmentBuilder::image_format(ImageFormat format) {
	if (!consumed) {
		const std::string_view name = rgImageFormatName(format);
		if (desc.kind != RgAttachmentKind::offscreen) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.image_format: attachment '" + desc.name
					+ "' is not offscreen");
		} else if (name.empty()) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.image_format: invalid ImageFormat for '" + desc.name
					+ "'");
		} else {
			desc.format = std::string{name};
		}
	}
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::depth_format(DepthFormat format) {
	if (!consumed) {
		const std::string_view name = rgDepthFormatName(format);
		if (desc.kind != RgAttachmentKind::depthOffscreen) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.depth_format: attachment '" + desc.name
					+ "' is not depthOffscreen");
		} else if (name.empty()) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.depth_format: invalid DepthFormat for '" + desc.name
					+ "'");
		} else {
			desc.format = std::string{name};
		}
	}
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::extent_spec(ExtentSpec extent) {
	if (!consumed) {
		if (desc.kind != RgAttachmentKind::offscreen
			&& desc.kind != RgAttachmentKind::depthOffscreen) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.extent_spec: attachment '" + desc.name
					+ "' is not an RT-backed kind");
			return Borrowed<AttachmentBuilder>{this};
		}
		if (!isValidExtentSpec(extent)) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"AttachmentBuilder.extent_spec: invalid ExtentSpec for '" + desc.name + "'");
			return Borrowed<AttachmentBuilder>{this};
		}
		if (extent.kind == ExtentKind::fixed) {
			desc.extent = {extent.width, extent.height};
		} else {
			desc.extentBase = extent.kind == ExtentKind::swapchain
				? RgAttachmentExtentBase::swapchain
				: RgAttachmentExtentBase::render;
			desc.extentScale = extent.scale == 1.0f ? 0.0f : extent.scale;
		}
	}
	return Borrowed<AttachmentBuilder>{this};
}

RgAttachmentDesc AttachmentBuilder::take() {
	consumed = true;
	if (storageMipChain) {
		desc.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
		if (transferDst)
			desc.usage |= vk::ImageUsageFlagBits::eTransferDst;
		desc.descriptors.clear();
		for (uint32_t mip = 0; mip < desc.mipLevels; ++mip)
			desc.descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = mip,
				.mipCount = 1u, .type = vk::DescriptorType::eStorageImage,
				.layout = vk::ImageLayout::eGeneral});
		desc.descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = 0,
			.mipCount = desc.mipLevels, .type = vk::DescriptorType::eSampledImage,
			.layout = vk::ImageLayout::eShaderReadOnlyOptimal});
	}
	return std::move(desc);
}

Borrowed<AttachmentBuilder> AttachmentBuilder::storage_image(bool on) {
	if (!consumed)
		desc.storageImage = on;
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::extent_scale(double scale) {
	if (!consumed)
		desc.extentScale = static_cast<float>(scale);
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::extent(int64_t width, int64_t height) {
	if (!consumed && width >= 0 && height >= 0)
		desc.extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::extent_base(RgAttachmentExtentBase base) {
	if (!consumed)
		desc.extentBase = base;
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::mip_levels(int64_t levels) {
	if (!consumed && levels >= 1)
		desc.mipLevels = static_cast<uint32_t>(levels);
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::storage_mip_chain(bool onTransferDst) {
	if (!consumed) {
		storageMipChain = true;
		transferDst = onTransferDst;
	}
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::history(bool on) {
	if (!consumed)
		desc.history = on;
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::reserved(bool on) {
	if (!consumed)
		desc.reserved = on;
	return Borrowed<AttachmentBuilder>{this};
}

Borrowed<AttachmentBuilder> AttachmentBuilder::resident(bool on) {
	if (!consumed)
		desc.resident = on;
	return Borrowed<AttachmentBuilder>{this};
}

}  // namespace Knodax
