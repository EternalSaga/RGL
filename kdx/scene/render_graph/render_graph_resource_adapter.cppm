module render_graph_resource_model:adapter;

import kdxstd;
import kdxvk;
import render_graph_resource_model;

namespace Knodax {
namespace {

/** image 资源 → 旧附件声明（仅搬运 image 字段）。 @param r image 资源 @return 旧附件声明 */
inline RgAttachmentDesc legacyAttachmentFromImage(const RgImageResourceDesc& r) {
	RgAttachmentDesc out{};
	out.name = r.name;
	out.kind = rgToLegacyAttachmentKind(r.kind);
	out.format = r.format;
	out.extent = r.extent;
	out.extentScale = r.extentScale;
	out.extentBase = r.extentBase;
	out.history = r.history;
	out.storageImage = r.storageImage;
	out.reserved = r.reserved;
	out.mipLevels = r.mipLevels;
	out.usage = r.usage;
	out.descriptors = r.descriptors;
	return out;
}

/** buffer 资源 → 旧附件声明。 @param r buffer 资源 @return 旧附件声明 */
inline RgAttachmentDesc legacyAttachmentFromBuffer(const RgBufferResourceDesc& r) {
	RgAttachmentDesc out{};
	out.name = r.name;
	out.kind = RgAttachmentKind::buffer;
	out.resident = r.resident;
	return out;
}

/** AS 资源 → 旧附件声明。 @param r AS 资源 @return 旧附件声明 */
inline RgAttachmentDesc legacyAttachmentFromAs(const RgAsResourceDesc& r) {
	RgAttachmentDesc out{};
	out.name = r.name;
	out.kind = RgAttachmentKind::accelerationStructure;
	out.resident = r.resident;
	return out;
}

/** 新访问端口 → 旧 pass 附件引用（保序由调用方保证）。 @param port 访问端口 @return 旧引用 */
inline RgPassAttachment legacyPassAttachment(const RgAccessPort& port) {
	RgPassAttachment out{};
	out.attachment = rgAccessPortResource(port);
	out.usage = rgAccessPortUsage(port);
	if (const auto* image = std::get_if<RgImageAccessPort>(&port);
		image != nullptr && image->write.has_value()) {
		out.loadOp = image->write->loadOp;
		out.storeOp = image->write->storeOp;
		out.clear = image->write->clear;
	}
	return out;
}

/** 新端口向量 → 旧附件引用向量（逐项保序）。 @param ports 访问端口 @return 旧附件引用向量 */
inline std::vector<RgPassAttachment> legacyPassAttachments(const std::vector<RgAccessPort>& ports) {
	std::vector<RgPassAttachment> out;
	out.reserve(ports.size());
	for (const auto& port : ports)
		out.push_back(legacyPassAttachment(port));
	return out;
}

/** 新 render pass → 旧 pass 声明。 @param p render pass @return 旧 pass 声明 */
inline RgPassDesc legacyPass(const RgRenderPassDesc& p) {
	RgPassDesc out{};
	out.name = p.header.name;
	out.kind = p.kind;
	out.state = p.state;
	out.entryState = p.entryState;
	out.drawSource = p.drawSource;
	out.viewport = p.viewport;
	out.outputs = legacyPassAttachments(p.outputs);
	out.inputs = legacyPassAttachments(p.inputs);
	return out;
}

/** 新 compute pass → 旧 pass 声明。 @param p compute pass @return 旧 pass 声明 */
inline RgPassDesc legacyPass(const RgComputePassDesc& p) {
	RgPassDesc out{};
	out.name = p.header.name;
	out.kind = RgPassKind::compute;
	out.state = p.state;
	out.compute = p.compute;
	out.outputs = legacyPassAttachments(p.outputs);
	out.inputs = legacyPassAttachments(p.inputs);
	return out;
}

}  // namespace

/** 适配/校验入口（声明与文档见模块主接口）。 */
std::optional<RgGraphDesc> rgToLegacyGraphDesc(const RgGraphDecl& graph, std::string* error) {
	const std::string validationError = rgValidateGraphDecl(graph);
	if (!validationError.empty()) {
		if (error != nullptr)
			*error = validationError;
		return std::nullopt;
	}
	RgGraphDesc out{};
	out.attachments.reserve(graph.resources.size());
	for (const auto& resource : graph.resources)
		out.attachments.push_back(std::visit(
			[](const auto& r) -> RgAttachmentDesc {
				using T = std::decay_t<decltype(r)>;
				if constexpr (std::is_same_v<T, RgImageResourceDesc>)
					return legacyAttachmentFromImage(r);
				else if constexpr (std::is_same_v<T, RgBufferResourceDesc>)
					return legacyAttachmentFromBuffer(r);
				else
					return legacyAttachmentFromAs(r);
			},
			resource));
	out.passes.reserve(graph.passes.size());
	for (const auto& pass : graph.passes)
		out.passes.push_back(std::visit(
			[](const auto& p) -> RgPassDesc {
				using T = std::decay_t<decltype(p)>;
				if constexpr (std::is_same_v<T, RgRenderPassDesc>)
					return legacyPass(p);
				else
					return legacyPass(p);
			},
			pass));
	if (error != nullptr)
		error->clear();
	return out;
}

/** 适配/校验入口（声明与文档见模块主接口）。 */
RgResourceDesc rgResourceFromLegacy(const RgAttachmentDesc& att) {
	if (const auto imageKind = rgImageKindFromLegacy(att.kind))
		return RgImageResourceDesc{
			.name = att.name,
			.kind = *imageKind,
			.format = att.format,
			.extent = att.extent,
			.extentScale = att.extentScale,
			.extentBase = att.extentBase,
			.history = att.history,
			.storageImage = att.storageImage,
			.reserved = att.reserved,
			.mipLevels = att.mipLevels,
			.usage = att.usage,
			.descriptors = att.descriptors,
		};
	if (att.kind == RgAttachmentKind::buffer)
		return RgBufferResourceDesc{.name = att.name, .resident = att.resident};
	return RgAsResourceDesc{.name = att.name, .resident = att.resident};
}

/** 适配/校验入口（声明与文档见模块主接口）。 */
RgGraphDecl rgGraphDeclFromLegacy(const RgGraphDesc& desc) {
	const auto portFromLegacy = [&](const RgPassAttachment& a, bool output) -> RgAccessPort {
		RgAttachmentKind kind = RgAttachmentKind::offscreen;
		for (const auto& att : desc.attachments)
			if (att.name == a.attachment) {
				kind = att.kind;
				break;
			}
		if (kind == RgAttachmentKind::buffer)
			return RgBufferAccessPort{.resource = a.attachment, .usage = a.usage};
		if (kind == RgAttachmentKind::accelerationStructure)
			return RgAsAccessPort{.resource = a.attachment, .usage = a.usage};
		RgImageAccessPort image{.resource = a.attachment, .usage = a.usage};
		if (output && (a.usage == RgUsage::colorWrite || a.usage == RgUsage::depthWrite))
			image.write = RgAttachmentWriteState{
				.loadOp = a.loadOp, .storeOp = a.storeOp, .clear = a.clear};
		return image;
	};
	const auto passFromLegacy = [&](const RgPassDesc& p) -> RgPassDecl {
		if (p.kind == RgPassKind::compute) {
			RgComputePassDesc compute{};
			compute.header.name = p.name;
			compute.header.domain = RgPassDomain::compute;
			compute.state = p.state;
			compute.compute = p.compute;
			compute.inputs.reserve(p.inputs.size());
			for (const auto& a : p.inputs)
				compute.inputs.push_back(portFromLegacy(a, false));
			compute.outputs.reserve(p.outputs.size());
			for (const auto& a : p.outputs)
				compute.outputs.push_back(portFromLegacy(a, true));
			return compute;
		}
		RgRenderPassDesc render{};
		render.header.name = p.name;
		render.header.domain = RgPassDomain::render;
		render.kind = p.kind;
		render.state = p.state;
		render.entryState = p.entryState;
		render.drawSource = p.drawSource;
		render.viewport = p.viewport;
		render.inputs.reserve(p.inputs.size());
		for (const auto& a : p.inputs)
			render.inputs.push_back(portFromLegacy(a, false));
		render.outputs.reserve(p.outputs.size());
		for (const auto& a : p.outputs)
			render.outputs.push_back(portFromLegacy(a, true));
		return render;
	};
	RgGraphDecl out{};
	out.resources.reserve(desc.attachments.size());
	for (const auto& att : desc.attachments)
		out.resources.push_back(rgResourceFromLegacy(att));
	out.passes.reserve(desc.passes.size());
	for (const auto& pass : desc.passes)
		out.passes.push_back(passFromLegacy(pass));
	return out;
}

}  // namespace Knodax
