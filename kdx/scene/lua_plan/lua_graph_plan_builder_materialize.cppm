/**
 * lua_graph_plan_builder:materialize —— 从 `math_view_catalog` 单源材料化图附件
 *（`materialize_image` / `materialize_adjoint_image` / `materialize_buffer`）与显式 typed
 * 附件构造（`add_image` / `add_depth` / `add_buffer`）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 * 主接口只做声明；`:session` 管 plan 会话排队/查询/句柄表；本分区只回答「一条强类型规格
 * （ExtentSpec / ImageFormat / DepthFormat / ViewSpecId）怎么变成 `RgAttachmentDesc`」。
 * 它是全模块唯一 import `math_view_catalog` 的地方（目录查表与 `formatNameFor` 单源都在这），
 * 因此主接口与 `:session` 的 import 闭包不把目录拖进来。
 */
module lua_graph_plan_builder:materialize;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import render_graph;            // RgAttachmentDesc / ImageFormat / DepthFormat / 格式名表
import render_graph_features;   // RgRefusalCode
import math_view;               // ExtentSpec / ViewSpecId / formatNameFor / isValid*
import math_view_catalog;       // 视图声明单源 + ViewSpecId 门牌
import lua.embed;

namespace Knodax {

namespace {

/** 把符号尺寸映射到 `RgAttachmentDesc`（scale==1 归一化成 0 = 跟随，与既有默认档同形）。 */
void applyExtentSpec(RgAttachmentDesc& desc, const ExtentSpec& extent) {
	switch (extent.kind) {
	case ExtentKind::render:
		desc.extentBase = RgAttachmentExtentBase::render;
		desc.extentScale = extent.scale == 1.0f ? 0.0f : extent.scale;
		break;
	case ExtentKind::swapchain:
		desc.extentBase = RgAttachmentExtentBase::swapchain;
		desc.extentScale = extent.scale == 1.0f ? 0.0f : extent.scale;
		break;
	case ExtentKind::fixed:
		desc.extent = {extent.width, extent.height};
		break;
	}
}

/** 由 Image 视图规格组装图属附件声明（format 由 encoding×通道数单源推导）。 */
[[nodiscard]] std::expected<RgAttachmentDesc, RgRefusal> imageDescFromSpec(
	const ImageViewSpec& spec, std::string_view name, bool storageImage, bool adjoint) {
	if (!isValidImageViewSpec(spec))
		return std::unexpected(RgRefusal{.code = RgRefusalCode::invalidEdit,
			.feature = "lua_graph_plan", .anchor = std::string{name},
			.message = "materialize: view spec '" + std::string{name} + "' is invalid"});
	const std::string_view format = formatNameFor(spec.encoding, spec.physicalChannels);
	if (format.empty())
		return std::unexpected(RgRefusal{.code = RgRefusalCode::invalidEdit,
			.feature = "lua_graph_plan", .anchor = std::string{name},
			.message = "materialize: view '" + std::string{name}
				+ "' has no format for its encoding/channels"});
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{format};
	applyExtentSpec(desc, spec.extent);
	desc.mipLevels = adjoint ? 1u : spec.mipLevels;
	desc.history = adjoint ? false : spec.history;
	desc.storageImage = storageImage;
	return desc;
}

}  // namespace

ImageId GraphPlan::add_image(std::string_view name, ImageFormat format, ExtentSpec extent,
	bool storage, bool history) {
	if (findAttachment(name) != nullptr) {
		refuseOnce(RgRefusalCode::nameCollision,
			"GraphPlan.add_image: attachment '" + std::string{name} + "' already exists");
		return ImageId{0};
	}
	if (!isValidExtentSpec(extent)) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.add_image: invalid ExtentSpec for '" + std::string{name} + "'");
		return ImageId{0};
	}
	const std::string_view formatName = rgImageFormatName(format);
	if (formatName.empty()) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.add_image: invalid ImageFormat for '" + std::string{name} + "'");
		return ImageId{0};
	}
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{formatName};
	applyExtentSpec(desc, extent);
	desc.storageImage = storage;
	desc.history = history;
	appendAttachmentDesc(std::move(desc));
	return internImage(name);
}

ImageId GraphPlan::add_depth(std::string_view name, DepthFormat format, ExtentSpec extent) {
	if (findAttachment(name) != nullptr) {
		refuseOnce(RgRefusalCode::nameCollision,
			"GraphPlan.add_depth: attachment '" + std::string{name} + "' already exists");
		return ImageId{0};
	}
	if (!isValidExtentSpec(extent) || extent.kind != ExtentKind::fixed) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.add_depth: depthOffscreen '" + std::string{name}
				+ "' requires a valid fixed ExtentSpec");
		return ImageId{0};
	}
	const std::string_view formatName = rgDepthFormatName(format);
	if (formatName.empty()) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.add_depth: invalid DepthFormat for '" + std::string{name} + "'");
		return ImageId{0};
	}
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::depthOffscreen;
	desc.format = std::string{formatName};
	desc.extent = {extent.width, extent.height};
	appendAttachmentDesc(std::move(desc));
	return internImage(name);
}

BufferId GraphPlan::add_buffer(std::string_view name, bool resident) {
	if (findAttachment(name) != nullptr) {
		refuseOnce(RgRefusalCode::nameCollision,
			"GraphPlan.add_buffer: attachment '" + std::string{name} + "' already exists");
		return BufferId{0};
	}
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::buffer;
	desc.format = "inherit";
	desc.resident = resident;
	appendAttachmentDesc(std::move(desc));
	return internBuffer(name);
}

ImageId GraphPlan::materialize_image(ViewSpecId spec) {
	const ImageViewDecl* decl = imageViewDeclById(spec);
	if (decl == nullptr) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_image: unknown or non-image ViewSpecId");
		return ImageId{0};
	}
	const std::string_view name = decl->spec.name;
	if (const RgAttachmentDesc* existing = findAttachment(name); existing != nullptr) {
		if (existing->kind == RgAttachmentKind::buffer
			|| existing->kind == RgAttachmentKind::accelerationStructure) {
			refuseOnce(RgRefusalCode::nameCollision,
				"GraphPlan.materialize_image: name '" + std::string{name}
					+ "' is already a non-image attachment");
			return ImageId{0};
		}
		return internImage(name);
	}
	const auto desc = imageDescFromSpec(decl->spec, name, /*storageImage=*/false, /*adjoint=*/false);
	if (!desc) {
		refuseOnce(desc.error().code, desc.error().message);
		return ImageId{0};
	}
	appendAttachmentDesc(*desc);
	return internImage(name);
}

ImageId GraphPlan::materialize_adjoint_image(ViewSpecId primalSpec) {
	const ImageViewDecl* decl = imageViewDeclById(primalSpec);
	if (decl == nullptr) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_adjoint_image: unknown or non-image ViewSpecId");
		return ImageId{0};
	}
	const ImageViewSpec& primal = decl->spec;
	if (primal.adjoint == AdjointPolicy::nonDiff) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_adjoint_image: view '" + std::string{primal.name}
				+ "' is non-differentiable (no adjoint)");
		return ImageId{0};
	}
	if (primal.adjoint == AdjointPolicy::fixedPointBuffer) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_adjoint_image: view '" + std::string{primal.name}
				+ "' has a fixedPointBuffer adjoint (not an image)");
		return ImageId{0};
	}
	// 伴随物理名 = primal 物理名 + "_adjoint"（同 primal 尺寸；promoteF32 升格 f32，其余同编码）。
	const std::string adjointName = std::string{primal.name} + "_adjoint";
	if (const RgAttachmentDesc* existing = findAttachment(adjointName); existing != nullptr) {
		if (existing->kind == RgAttachmentKind::buffer
			|| existing->kind == RgAttachmentKind::accelerationStructure) {
			refuseOnce(RgRefusalCode::nameCollision,
				"GraphPlan.materialize_adjoint_image: name '" + adjointName
					+ "' is already a non-image attachment");
			return ImageId{0};
		}
		return internImage(adjointName);
	}
	ImageViewSpec adjoint = primal;
	adjoint.name = adjointName;
	adjoint.mipLevels = 1u;
	adjoint.history = false;
	if (primal.adjoint == AdjointPolicy::promoteF32)
		adjoint.encoding = StorageEncoding::f32;
	const auto desc = imageDescFromSpec(adjoint, adjointName, /*storageImage=*/true,
		/*adjoint=*/true);
	if (!desc) {
		refuseOnce(desc.error().code, desc.error().message);
		return ImageId{0};
	}
	appendAttachmentDesc(*desc);
	return internImage(adjointName);
}

BufferId GraphPlan::materialize_buffer(ViewSpecId spec) {
	const BufferViewDecl* decl = bufferViewDeclById(spec);
	if (decl == nullptr) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_buffer: unknown or non-buffer ViewSpecId");
		return BufferId{0};
	}
	const std::string_view name = decl->spec.name;
	if (const RgAttachmentDesc* existing = findAttachment(name); existing != nullptr) {
		if (existing->kind != RgAttachmentKind::buffer) {
			refuseOnce(RgRefusalCode::nameCollision,
				"GraphPlan.materialize_buffer: name '" + std::string{name}
					+ "' is already a non-buffer attachment");
			return BufferId{0};
		}
		return internBuffer(name);
	}
	if (!isValidBufferViewSpec(decl->spec)) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_buffer: view spec '" + std::string{name} + "' is invalid");
		return BufferId{0};
	}
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::buffer;
	desc.format = "inherit";
	desc.resident = decl->spec.resident;
	appendAttachmentDesc(std::move(desc));
	return internBuffer(name);
}

/** `graphPlanImageViewSpecIds` 定义（接口注释见 lua_graph_plan_builder.cppm）。 */
std::vector<NamedViewSpecId> graphPlanImageViewSpecIds() {
	std::vector<NamedViewSpecId> out;
	for (const auto& [name, id] : imageViewSpecVocabulary())
		out.push_back(NamedViewSpecId{.name = name, .id = id});
	return out;
}

/** `graphPlanBufferViewSpecIds` 定义（接口注释见 lua_graph_plan_builder.cppm）。 */
std::vector<NamedViewSpecId> graphPlanBufferViewSpecIds() {
	std::vector<NamedViewSpecId> out;
	for (const auto& [name, id] : bufferViewSpecVocabulary())
		out.push_back(NamedViewSpecId{.name = name, .id = id});
	return out;
}

}  // namespace Knodax
