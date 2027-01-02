/**
 * lua_graph_plan_builder:pass —— `PassBuilder` 的类型化 setter 方法体（实现分区单元）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 * 主接口 `lua_graph_plan_builder` 负责「一次 plan 调用的图编辑会话」（GraphPlan 的 op 排队/
 * 查询视角）与三类 builder 的声明；本分区只装「一条 pass 声明怎么填」（state/draw/输出输入
 * 边/clear/viewport/compute 档字段）。与 `:attachment` 的附件规格成型同族，按职责搬出后主接口
 * 留余量；分区不 import 主接口以外的新模块，公开面零变化。
 */
module lua_graph_plan_builder:pass;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import render_graph;           // RgPassDesc / RgPassAttachment / RgUsage / RgLoadOp / RgStoreOp
import lua.embed;              // Borrowed

namespace Knodax {

PassBuilder::PassBuilder(GraphPlan& planOwner, std::string name, RgPassKind kind)
	: owner(&planOwner) {
	desc.name = std::move(name);
	desc.kind = kind;
}

RgPassDesc PassBuilder::take() {
	consumed = true;
	return std::move(desc);
}

Borrowed<PassBuilder> PassBuilder::state(std::string_view name) {
	if (!consumed)
		desc.state = std::string{name};
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::entry_state(std::string_view name) {
	if (!consumed)
		desc.entryState = std::string{name};
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::draw_source(std::string_view name) {
	if (!consumed)
		desc.drawSource = std::string{name};
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::workgroup(int64_t x, int64_t y, int64_t z) {
	if (!consumed) {
		if (desc.kind != RgPassKind::compute) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.workgroup: pass '" + desc.name + "' is not compute");
		} else if (x < 1 || y < 1 || z < 1) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.workgroup: axes must be >= 1");
		} else {
			desc.compute.workgroup = {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
				static_cast<uint32_t>(z)};
		}
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::size_from(std::string_view attachment) {
	if (!consumed) {
		if (desc.kind != RgPassKind::compute)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from: pass '" + desc.name + "' is not compute");
		else if (attachment.empty())
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from: attachment name must be non-empty");
		else {
			desc.compute.dispatch = RgComputeDispatch::imageExtent;
			desc.compute.sizeFrom = std::string{attachment};
		}
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::size_from_image(ImageId image) {
	if (!consumed) {
		std::string_view name;
		if (!owner->lookupImageName(image, name))
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from_image: unknown ImageId");
		else if (desc.kind != RgPassKind::compute)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.size_from_image: pass '" + desc.name + "' is not compute");
		else {
			desc.compute.dispatch = RgComputeDispatch::imageExtent;
			desc.compute.sizeFrom = std::string{name};
		}
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::body_owned() {
	if (!consumed) {
		if (desc.kind != RgPassKind::compute) {
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.body_owned: pass '" + desc.name + "' is not compute");
		} else {
			// 档位是唯一读点（render_graph:compute 的判据）：显式置 bodyOwned 并清掉
			// sizeFrom，setter 次序无关（last setter wins），预检仍会拒「bodyOwned 带 groups」。
			desc.compute.dispatch = RgComputeDispatch::bodyOwned;
			desc.compute.sizeFrom.clear();
		}
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::input(std::string_view attachment, RgUsage usage) {
	// 读边的 load/store 编译器不消费，但图摘要含这两格：显式写 load/store
	// （与内建图的手写读边同一约定），别让默认值 clear/store 变成假差异。
	return input_ops(attachment, usage, RgLoadOp::load, RgStoreOp::store);
}

Borrowed<PassBuilder> PassBuilder::input_ops(std::string_view attachment, RgUsage usage,
	RgLoadOp load, RgStoreOp store) {
	if (!consumed) {
		if (owner->findAttachment(attachment) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder read edge: attachment '" + std::string{attachment}
					+ "' is not in the base graph or created by this plan");
		else
			desc.inputs.push_back(RgPassAttachment{.attachment = std::string{attachment},
				.usage = usage, .loadOp = load, .storeOp = store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::output(std::string_view attachment, RgUsage usage,
	RgLoadOp load, RgStoreOp store) {
	if (!consumed) {
		if (owner->findAttachment(attachment) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.output: attachment '" + std::string{attachment}
					+ "' is not in the base graph or created by this plan");
		else
			desc.outputs.push_back(RgPassAttachment{.attachment = std::string{attachment},
				.usage = usage, .loadOp = load, .storeOp = store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::input_image(ImageId image, RgUsage usage) {
	return input_image_ops(image, usage, RgLoadOp::load, RgStoreOp::store);
}

Borrowed<PassBuilder> PassBuilder::input_image_ops(ImageId image, RgUsage usage,
	RgLoadOp load, RgStoreOp store) {
	if (!consumed) {
		std::string_view name;
		if (!owner->lookupImageName(image, name))
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.input_image_ops: unknown ImageId");
		else if (owner->findAttachment(name) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.input_image_ops: attachment '" + std::string{name}
					+ "' is not in the base graph or created by this plan");
		else
			desc.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = usage, .loadOp = load, .storeOp = store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::sample_read(ImageId image) {
	return input_image(image, RgUsage::sampleRead);
}

Borrowed<PassBuilder> PassBuilder::output_image(ImageId image, RgUsage usage,
	RgLoadOp load, RgStoreOp store) {
	if (!consumed) {
		std::string_view name;
		if (!owner->lookupImageName(image, name))
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.output_image: unknown ImageId");
		else if (owner->findAttachment(name) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.output_image: attachment '" + std::string{name}
					+ "' is not in the base graph or created by this plan");
		else
			desc.outputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = usage, .loadOp = load, .storeOp = store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::storage_image_write(ImageId image, RgLoadOp load,
	RgStoreOp store) {
	return output_image(image, RgUsage::storageImageWrite, load, store);
}

Borrowed<PassBuilder> PassBuilder::storage_image_rw(ImageId image, RgLoadOp load,
	RgStoreOp store) {
	return output_image(image, RgUsage::storageImageReadWrite, load, store);
}

Borrowed<PassBuilder> PassBuilder::storage_read(BufferId buffer) {
	if (!consumed) {
		std::string_view name;
		if (!owner->lookupBufferName(buffer, name))
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.storage_read: unknown BufferId");
		else if (owner->findAttachment(name) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.storage_read: attachment '" + std::string{name}
					+ "' is not in the base graph or created by this plan");
		else
			desc.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = RgUsage::storageRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::storage_write(BufferId buffer) {
	if (!consumed) {
		std::string_view name;
		if (!owner->lookupBufferName(buffer, name))
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.storage_write: unknown BufferId");
		else if (owner->findAttachment(name) == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.storage_write: attachment '" + std::string{name}
					+ "' is not in the base graph or created by this plan");
		else
			desc.outputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = RgUsage::storageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store});
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::viewport(int64_t x, int64_t y, int64_t w, int64_t h) {
	if (!consumed) {
		if (x < 0 || y < 0 || w < 0 || h < 0)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.viewport: negative values are invalid");
		else
			desc.viewport = {static_cast<uint32_t>(x), static_cast<uint32_t>(y),
				static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
	}
	return Borrowed<PassBuilder>{this};
}

/** 唯一一条同名 output 边的定位（clear 两枚 setter 共用；无匹配 = nullptr）。 */
RgPassAttachment* findOutputEdge(RgPassDesc& desc, std::string_view attachment) {
	for (RgPassAttachment& out : desc.outputs)
		if (out.attachment == attachment)
			return &out;
	return nullptr;
}

Borrowed<PassBuilder> PassBuilder::clear_color(std::string_view attachment, double r,
	double g, double b, double a) {
	if (!consumed) {
		RgPassAttachment* out = findOutputEdge(desc, attachment);
		if (out == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.clear_color: pass '" + desc.name + "' has no output edge '"
					+ std::string{attachment} + "'");
		else
			out->clear.color = {static_cast<float>(r), static_cast<float>(g),
				static_cast<float>(b), static_cast<float>(a)};
	}
	return Borrowed<PassBuilder>{this};
}

Borrowed<PassBuilder> PassBuilder::clear_depth(std::string_view attachment, double depth) {
	if (!consumed) {
		RgPassAttachment* out = findOutputEdge(desc, attachment);
		if (out == nullptr)
			owner->refuseOnce(RgRefusalCode::invalidEdit,
				"PassBuilder.clear_depth: pass '" + desc.name + "' has no output edge '"
					+ std::string{attachment} + "'");
		else
			out->clear.depth = static_cast<float>(depth);
	}
	return Borrowed<PassBuilder>{this};
}


}  // namespace Knodax
