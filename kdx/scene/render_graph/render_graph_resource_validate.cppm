module render_graph_resource_model:validate;

import kdxstd;
import kdxvk;
import render_graph_resource_model;

namespace Knodax {
namespace {

/** 写错误串并返回 false。 @param error 出错输出 @param message 错误消息 @return 恒 false */
inline bool rgFail(std::string* error, std::string message) {
	if (error != nullptr)
		*error = std::move(message);
	return false;
}

/**
 * 校验 image 资源名字与非图属 RT 的固定格式。
 * @param r image 资源声明
 * @param offscreenLike 是否图属 RT（offscreen/depthOffscreen）
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateImageIdentity(const RgImageResourceDesc& r, bool offscreenLike,
	std::string* error) {
	if (r.name.empty())
		return rgFail(error, "render_graph: image resource name is empty");
	if (!offscreenLike && r.format != "inherit")
		return rgFail(error, "render_graph: image '" + r.name
			+ "' only offscreen/depthOffscreen may declare a named format");
	return true;
}

/**
 * 校验 image 的自定义 extent / 缩放 / 跟随基准。
 * @param r image 资源声明
 * @param offscreenLike 是否图属 RT
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateImageExtent(const RgImageResourceDesc& r, bool offscreenLike,
	std::string* error) {
	if (!offscreenLike && (r.extent[0] != 0u || r.extent[1] != 0u))
		return rgFail(error, "render_graph: image '" + r.name
			+ "' only offscreen/depthOffscreen may declare a custom extent");
	if (r.kind != RgImageResourceKind::offscreen && r.extentScale != 0.0f)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' extentScale is only allowed on offscreen images");
	if (r.extentScale < 0.0f || r.extentScale > 1.0f)
		return rgFail(error,
			"render_graph: image '" + r.name + "' extentScale must be in [0, 1]");
	if (r.kind != RgImageResourceKind::offscreen
		&& r.extentBase != RgAttachmentExtentBase::render)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' extentBase is only allowed on offscreen images");
	return true;
}

/**
 * 校验 image 的 history/storageImage/reserved 仅允许 offscreen。
 * @param r image 资源声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateImageFlags(const RgImageResourceDesc& r, std::string* error) {
	if (r.history && r.kind != RgImageResourceKind::offscreen)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' history is only allowed on offscreen images");
	if (r.storageImage && r.kind != RgImageResourceKind::offscreen)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' storageImage is only allowed on offscreen images");
	if (r.reserved && r.kind != RgImageResourceKind::offscreen)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' reserved is only allowed on offscreen images");
	return true;
}

/**
 * 校验 image 的 mip/usage/descriptors 仅允许图属 RT。
 * @param r image 资源声明
 * @param offscreenLike 是否图属 RT
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateImageRtSpec(const RgImageResourceDesc& r, bool offscreenLike,
	std::string* error) {
	if (r.mipLevels == 0u)
		return rgFail(error, "render_graph: image '" + r.name + "' mipLevels must be >= 1");
	if (!offscreenLike && r.mipLevels != 1u)
		return rgFail(error, "render_graph: image '" + r.name
			+ "' mipLevels > 1 is only allowed on offscreen/depthOffscreen images");
	if (!offscreenLike && r.usage != vk::ImageUsageFlags{})
		return rgFail(error, "render_graph: image '" + r.name
			+ "' custom usage is only allowed on offscreen/depthOffscreen images");
	if (!offscreenLike && !r.descriptors.empty())
		return rgFail(error, "render_graph: image '" + r.name
			+ "' descriptors are only allowed on offscreen/depthOffscreen images");
	return true;
}

/**
 * 校验单条 image 资源声明。
 * @param r image 资源声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateImageResource(const RgImageResourceDesc& r, std::string* error) {
	const bool offscreenLike = r.kind == RgImageResourceKind::offscreen
		|| r.kind == RgImageResourceKind::depthOffscreen;
	return rgValidateImageIdentity(r, offscreenLike, error)
		&& rgValidateImageExtent(r, offscreenLike, error)
		&& rgValidateImageFlags(r, error)
		&& rgValidateImageRtSpec(r, offscreenLike, error);
}

/**
 * 校验访问端口的域/角色/AS 规则。
 * @param port 访问端口
 * @param output 是否 outputs 侧
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateAccessRole(const RgAccessPort& port, bool output, std::string* error) {
	const RgResourceDomain domain = rgAccessPortDomain(port);
	const std::string& resource = rgAccessPortResource(port);
	const RgUsage usage = rgAccessPortUsage(port);
	const std::string side = output ? "output" : "input";
	if (resource.empty())
		return rgFail(error, "render_graph: pass " + side + " has empty resource name");
	if (!rgUsageAllowedForDomain(usage, domain))
		return rgFail(error, "render_graph: pass " + side + " '" + resource + "' uses "
			+ std::string{rgUsageName(usage)} + " on a "
			+ std::string{rgResourceDomainName(domain)} + " resource");
	if (domain == RgResourceDomain::accelerationStructure && usage != RgUsage::asRead)
		return rgFail(error, "render_graph: AS resource '" + resource + "' uses "
			+ std::string{rgUsageName(usage)}
			+ " in-graph, but only asRead is allowed (build/copy is off-graph work)");
	if (output && !isWriteUsage(usage))
		return rgFail(error, "render_graph: pass output '" + resource + "' has read-only usage "
			+ std::string{rgUsageName(usage)});
	if (!output && !isReadUsage(usage))
		return rgFail(error, "render_graph: pass input '" + resource + "' has write-only usage "
			+ std::string{rgUsageName(usage)});
	return true;
}

/**
 * 校验 image 端口的 load/store/clear 写状态只出现在合法写端口。
 * @param port 访问端口
 * @param output 是否 outputs 侧
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateAccessWriteState(const RgAccessPort& port, bool output,
	std::string* error) {
	const auto* image = std::get_if<RgImageAccessPort>(&port);
	if (image == nullptr || !image->write.has_value())
		return true;
	const std::string& resource = image->resource;
	if (!output)
		return rgFail(error, "render_graph: image input '" + resource
			+ "' must not carry load/store/clear write state");
	if (image->usage != RgUsage::colorWrite && image->usage != RgUsage::depthWrite)
		return rgFail(error, "render_graph: image output '" + resource
			+ "' only colorWrite/depthWrite may carry load/store/clear state");
	return true;
}

/**
 * 校验单条访问端口（域/角色 + 写状态）。
 * @param port 访问端口
 * @param output 是否 outputs 侧
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateAccessPort(const RgAccessPort& port, bool output, std::string* error) {
	return rgValidateAccessRole(port, output, error)
		&& rgValidateAccessWriteState(port, output, error);
}

/**
 * 校验一组输入/输出端口在 pass 域内合法且无同资源读写冲突。
 * @param domain pass 域
 * @param renderKind render pass kind
 * @param inputs 输入端口
 * @param outputs 输出端口
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidatePassPorts(RgPassDomain domain, RgPassKind renderKind,
	const std::vector<RgAccessPort>& inputs, const std::vector<RgAccessPort>& outputs,
	std::string* error) {
	const auto check = [&](const RgAccessPort& port, bool output) -> bool {
		if (!rgValidateAccessPort(port, output, error))
			return false;
		if (rgUsageAllowedForPass(rgAccessPortUsage(port), domain, renderKind, output))
			return true;
		const std::string passDomain = domain == RgPassDomain::compute ? "compute" : "render";
		return rgFail(error, "render_graph: pass "
			+ std::string{output ? "output" : "input"} + " "
			+ std::string{rgUsageName(rgAccessPortUsage(port))} + " is not allowed in this "
			+ passDomain + " pass");
	};
	for (const auto& port : inputs)
		if (!check(port, false))
			return false;
	for (const auto& port : outputs)
		if (!check(port, true))
			return false;
	for (const auto& input : inputs)
		for (const auto& output : outputs)
			if (rgAccessPortResource(input) == rgAccessPortResource(output))
				return rgFail(error, "render_graph: pass references resource '"
					+ rgAccessPortResource(input) + "' as both input and output");
	return true;
}

/**
 * 校验 pass 是否引用了已声明的资源且端口域与资源域一致。
 * @param port 访问端口
 * @param graph 整图声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateResourceRef(const RgAccessPort& port, const RgGraphDecl& graph,
	std::string* error) {
	const std::string& name = rgAccessPortResource(port);
	const RgResourceDomain domain = rgAccessPortDomain(port);
	for (const auto& resource : graph.resources) {
		if (rgResourceName(resource) != name)
			continue;
		const RgResourceDomain actual = rgResourceDomainOf(resource);
		if (actual != domain)
			return rgFail(error, "render_graph: resource '" + name + "' is a "
				+ std::string{rgResourceDomainName(actual)} + " but pass references it as a "
				+ std::string{rgResourceDomainName(domain)});
		return true;
	}
	return rgFail(error, "render_graph: pass references unknown resource '" + name + "'");
}

/**
 * 校验整图所有访问端口的资源引用。
 * @param graph 整图声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateGlobalResourceRefs(const RgGraphDecl& graph, std::string* error) {
	const auto check = [&](const std::vector<RgAccessPort>& ports) {
		for (const auto& port : ports)
			if (!rgValidateResourceRef(port, graph, error))
				return false;
		return true;
	};
	for (const auto& pass : graph.passes) {
		if (const auto* render = std::get_if<RgRenderPassDesc>(&pass)) {
			if (!check(render->inputs) || !check(render->outputs))
				return false;
			continue;
		}
		const auto& compute = std::get<RgComputePassDesc>(pass);
		if (!check(compute.inputs) || !check(compute.outputs))
			return false;
	}
	return true;
}

/**
 * 校验单条资源声明（名字非空、无重名、域字段合法）。
 * @param resource 资源声明
 * @param index 在资源向量中的下标（报错用）
 * @param graph 整图声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidateResource(const RgResourceDesc& resource, size_t index,
	const RgGraphDecl& graph, std::string* error) {
	const std::string& name = rgResourceName(resource);
	if (name.empty())
		return rgFail(error,
			"render_graph: resource #" + std::to_string(index) + " has empty name");
	for (size_t j = 0; j < index; ++j)
		if (rgResourceName(graph.resources[j]) == name)
			return rgFail(error, "render_graph: duplicate resource name '" + name + "'");
	if (const auto* image = std::get_if<RgImageResourceDesc>(&resource))
		return rgValidateImageResource(*image, error);
	return true;
}

/**
 * 校验单条 pass 声明的 header/域/端口。
 * @param pass pass 声明
 * @param error 出错输出
 * @return true = 通过
 */
inline bool rgValidatePass(const RgPassDecl& pass, std::string* error) {
	if (const auto* render = std::get_if<RgRenderPassDesc>(&pass)) {
		if (render->header.name.empty())
			return rgFail(error, "render_graph: render pass has empty name");
		if (render->header.domain != RgPassDomain::render)
			return rgFail(error, "render_graph: render pass '" + render->header.name
				+ "' must have header.domain=render");
		if (render->kind == RgPassKind::compute)
			return rgFail(error, "render_graph: render pass '" + render->header.name
				+ "' cannot use RgPassKind::compute");
		return rgValidatePassPorts(RgPassDomain::render, render->kind, render->inputs,
			render->outputs, error);
	}
	const auto& compute = std::get<RgComputePassDesc>(pass);
	if (compute.header.name.empty())
		return rgFail(error, "render_graph: compute pass has empty name");
	if (compute.header.domain != RgPassDomain::compute)
		return rgFail(error, "render_graph: compute pass '" + compute.header.name
			+ "' must have header.domain=compute");
	return rgValidatePassPorts(RgPassDomain::compute, RgPassKind::compute, compute.inputs,
		compute.outputs, error);
}

}  // namespace

/** 适配/校验入口（声明与文档见模块主接口）。 */
std::string rgValidateGraphDecl(const RgGraphDecl& graph) {
	std::string error;
	for (size_t i = 0; i < graph.resources.size(); ++i)
		if (!rgValidateResource(graph.resources[i], i, graph, &error))
			return error;
	for (const auto& pass : graph.passes)
		if (!rgValidatePass(pass, &error))
			return error;
	if (!rgValidateGlobalResourceRefs(graph, &error))
		return error;
	return {};
}

}  // namespace Knodax
