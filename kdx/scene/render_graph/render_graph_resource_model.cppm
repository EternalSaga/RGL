export module render_graph_resource_model;

import kdxstd;
import kdxvk;
import render_graph;

// 图的**正交资源/访问/pass 声明**（Stage 1a，`docs/图编译器语义边界与训练扩展_plan.md`）。
//
// ## 为什么另起独立模块而不是继续胀 `RgAttachmentDesc` / `RgPassDesc`
//
// 旧类型是"所有资源域共用一个大 struct + 靠校验拦非法组合"：
//   · `RgAttachmentDesc` 同时装 image 的 format/extent/mip/usage/descriptors 与
//     buffer/AS 的 name/resident；buffer 拿 format 字段没有任何意义，只能靠拒绝面兜。
//   · `RgPassDesc` 同时装 render 的 state/drawSource/viewport 与 compute 的
//     workgroup/sizeFrom/groups；非法组合在构造期写得出来，到编译器才拒。
// 这里把两条轴拆开：
//   1. **资源域**：`RgImageResourceDesc` / `RgBufferResourceDesc` / `RgAsResourceDesc`
//      各有自己的字段，非法字段组合在类型上就不存在（buffer 没有 format 字段）。
//   2. **访问语义是资源 × pass 的关系**：`RgAccessPort` 是三个 typed port 的 variant，
//      按资源域携带合适的访问字段（image 颜色/深度写才带 loadOp/storeOp/clear）；
//      render / compute pass 也分开描述，公共层只留 name + 顺序边（由 pass 向量序表达）。
//
// ## 与旧模型的关系（Stage 1 的保行为适配器）
//
// 本模块**不改** `RgGraphDesc` / `visit*Fields` / 图哈希 / Lua prelude 的字节口径：
// `rgToLegacyGraphDesc` 把新声明校验后降级回旧 `RgGraphDesc`，编译器/执行器继续吃旧结构。
// 本模块独立于 `render_graph` 主接口（不被其 export import），避免给所有既有消费者增加
// 导入闭包；需要新形状的扩展/测试显式 `import render_graph_resource_model`。
//
// 🔴 枚举值不重编号：`RgUsage` / `RgLoadOp` / `RgStoreOp` / `RgPassKind` 仍来自 `render_graph`，
// Lua prelude 里嵌的整数与 `Scalar<RgUsage>` 绑定逐位不变。适配器只做字段搬运。

namespace Knodax {

/**
 * image 资源自己的种类（不包含 buffer / AS）。
 *
 * 为什么不用旧 `RgAttachmentKind`：那是旧声明大 struct 的 kind，包含 buffer/AS；新 image
 * desc 若直接吃它，"image 资源填了 buffer kind" 又能通过构造期类型检查。这里用独立枚举
 * + 单向映射，旧值仍由旧模型持有。
 */
export enum class RgImageResourceKind : uint8_t {
	swapchain = 0,
	depth,
	offscreen,
	depthOffscreen,
};

/** image 资源声明：只含 image 语义字段（无 resident —— 历史/驻留是别的域的事）。 */
export struct RgImageResourceDesc {
	std::string name;
	RgImageResourceKind kind = RgImageResourceKind::swapchain;
	std::string format = "inherit";
	std::array<uint32_t, 2> extent{0u, 0u};
	float extentScale = 0.0f;
	RgAttachmentExtentBase extentBase = RgAttachmentExtentBase::render;
	bool history = false;
	bool storageImage = false;
	bool reserved = false;
	uint32_t mipLevels = 1;
	vk::ImageUsageFlags usage{};
	std::vector<RgAttachmentDescriptorDesc> descriptors;
};

/** buffer 资源声明：无布局/格式/尺寸字段；字节数仍由 `render_graph:buffers` 注册表按名回答。 */
export struct RgBufferResourceDesc {
	std::string name;
	bool resident = false;
};

/** 加速结构资源声明：同 buffer 一样不进布局链；`resident` = 图外构建、图内只读。 */
export struct RgAsResourceDesc {
	std::string name;
	bool resident = false;
};

/** 资源声明 = 三个独立域的 variant（域由替代类型承载，不需要再加一个 kind 字段）。 */
export using RgResourceDesc =
	std::variant<RgImageResourceDesc, RgBufferResourceDesc, RgAsResourceDesc>;

/** 资源域（校验访问端口与资源声明匹配时用）。 */
export enum class RgResourceDomain : uint8_t { image, buffer, accelerationStructure };

/** pass 域：render（drawMesh/drawLight/graphics/blit）与 compute 分体描述。 */
export enum class RgPassDomain : uint8_t { render, compute };

/** 颜色/深度写的 load/store/clear 操作组；只挂在 image 访问端口上。 */
export struct RgAttachmentWriteState {
	RgLoadOp loadOp = RgLoadOp::clear;
	RgStoreOp storeOp = RgStoreOp::store;
	RgClearValue clear{};
};

/** image 访问端口：读写角色由所在 inputs/outputs 决定；写状态只有颜色/深度写才合法。 */
export struct RgImageAccessPort {
	std::string resource;
	RgUsage usage = RgUsage::sampleRead;
	std::optional<RgAttachmentWriteState> write;
};

/** buffer 访问端口：storage buffer 语义，无布局/写状态字段。 */
export struct RgBufferAccessPort {
	std::string resource;
	RgUsage usage = RgUsage::storageRead;
};

/** AS 访问端口：图内只允许 asRead（build/copy 归图外工作项声明）。 */
export struct RgAsAccessPort {
	std::string resource;
	RgUsage usage = RgUsage::asRead;
};

/** 一条 pass 访问端口：typed variant；同一向量保序（颜色索引/边序与旧 `RgPassAttachment` 同序）。 */
export using RgAccessPort = std::variant<RgImageAccessPort, RgBufferAccessPort, RgAsAccessPort>;

/** pass 公共头：名字 + 域；顺序边由 pass 向量序表达（同旧 `RgGraphDesc::passes`）。 */
export struct RgPassHeader {
	std::string name;
	RgPassDomain domain = RgPassDomain::render;
};

/** render pass 声明：渲染专属字段只住这里（compute 声明没有 viewport/drawSource）。 */
export struct RgRenderPassDesc {
	RgPassHeader header;
	RgPassKind kind = RgPassKind::drawMesh;
	std::string state;
	std::string entryState;
	std::string drawSource;
	std::array<uint32_t, 4> viewport{0u, 0u, 0u, 0u};
	std::vector<RgAccessPort> inputs;
	std::vector<RgAccessPort> outputs;
};

/** compute pass 声明：dispatch 专属字段只住这里（render 声明没有 compute 块）。 */
export struct RgComputePassDesc {
	RgPassHeader header;
	std::string state;
	RgComputeDesc compute;
	std::vector<RgAccessPort> inputs;
	std::vector<RgAccessPort> outputs;
};

/** 一条 pass 声明 = render/compute variant。 */
export using RgPassDecl = std::variant<RgRenderPassDesc, RgComputePassDesc>;

/** 整图声明（新模型）：资源向量 + pass 向量（下标/顺序语义与旧 `RgGraphDesc` 对齐）。 */
export struct RgGraphDecl {
	std::vector<RgResourceDesc> resources;
	std::vector<RgPassDecl> passes;
};

/**
 * image 资源种类 → 旧附件 kind（纯映射，不引入反向转换猜测）。
 * @param kind 新 image 资源种类
 * @return 旧附件 kind
 */
export inline constexpr RgAttachmentKind rgToLegacyAttachmentKind(RgImageResourceKind kind) {
	switch (kind) {
		case RgImageResourceKind::swapchain: return RgAttachmentKind::swapchain;
		case RgImageResourceKind::depth: return RgAttachmentKind::depth;
		case RgImageResourceKind::offscreen: return RgAttachmentKind::offscreen;
		case RgImageResourceKind::depthOffscreen: return RgAttachmentKind::depthOffscreen;
	}
	return RgAttachmentKind::swapchain;
}

/**
 * 旧附件 kind → image 资源种类；buffer/AS 返回 nullopt（它们不是 image 资源）。
 * @param kind 旧附件 kind
 * @return image 资源种类或 nullopt
 */
export inline constexpr std::optional<RgImageResourceKind> rgImageKindFromLegacy(
	RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return RgImageResourceKind::swapchain;
		case RgAttachmentKind::depth: return RgImageResourceKind::depth;
		case RgAttachmentKind::offscreen: return RgImageResourceKind::offscreen;
		case RgAttachmentKind::depthOffscreen: return RgImageResourceKind::depthOffscreen;
		case RgAttachmentKind::buffer:
		case RgAttachmentKind::accelerationStructure: return std::nullopt;
	}
	return std::nullopt;
}

/**
 * 访问端口携带的资源域。
 * @param port 访问端口
 * @return 资源域
 */
export inline constexpr RgResourceDomain rgAccessPortDomain(const RgAccessPort& port) {
	if (std::holds_alternative<RgImageAccessPort>(port))
		return RgResourceDomain::image;
	if (std::holds_alternative<RgBufferAccessPort>(port))
		return RgResourceDomain::buffer;
	return RgResourceDomain::accelerationStructure;
}

/**
 * 访问端口引用的资源名。
 * @param port 访问端口
 * @return 资源名
 */
export inline constexpr const std::string& rgAccessPortResource(const RgAccessPort& port) {
	if (const auto* p = std::get_if<RgImageAccessPort>(&port))
		return p->resource;
	if (const auto* p = std::get_if<RgBufferAccessPort>(&port))
		return p->resource;
	return std::get<RgAsAccessPort>(port).resource;
}

/**
 * 访问端口的 usage。
 * @param port 访问端口
 * @return 访问语义
 */
export inline constexpr RgUsage rgAccessPortUsage(const RgAccessPort& port) {
	if (const auto* p = std::get_if<RgImageAccessPort>(&port))
		return p->usage;
	if (const auto* p = std::get_if<RgBufferAccessPort>(&port))
		return p->usage;
	return std::get<RgAsAccessPort>(port).usage;
}

/**
 * 域 → 可读名（报错归因用）。
 * @param domain 资源域
 * @return 可读名
 */
export inline constexpr std::string_view rgResourceDomainName(RgResourceDomain domain) {
	switch (domain) {
		case RgResourceDomain::image: return "image";
		case RgResourceDomain::buffer: return "buffer";
		case RgResourceDomain::accelerationStructure: return "accelerationStructure";
	}
	return "?";
}

/**
 * 资源声明当前域名。
 * @param resource 资源声明
 * @return 资源域
 */
export inline constexpr RgResourceDomain rgResourceDomainOf(const RgResourceDesc& resource) {
	if (std::holds_alternative<RgImageResourceDesc>(resource))
		return RgResourceDomain::image;
	if (std::holds_alternative<RgBufferResourceDesc>(resource))
		return RgResourceDomain::buffer;
	return RgResourceDomain::accelerationStructure;
}

/**
 * 资源声明名字。
 * @param resource 资源声明
 * @return 资源名
 */
export inline constexpr const std::string& rgResourceName(const RgResourceDesc& resource) {
	if (const auto* r = std::get_if<RgImageResourceDesc>(&resource))
		return r->name;
	if (const auto* r = std::get_if<RgBufferResourceDesc>(&resource))
		return r->name;
	return std::get<RgAsResourceDesc>(resource).name;
}

/**
 * 访问语义 → 合法资源域（资源 × pass 关系的一部分）。
 *
 * 编译器只回答"这个访问语义属于哪类资源"；交叉格（compute 读 image / render 读 buffer）
 * 由 usage 自身表达，不按 pass 域二次猜测。
 * @param usage 访问语义
 * @param domain 资源域
 * @return true = 允许组合
 */
export inline bool rgUsageAllowedForDomain(RgUsage usage, RgResourceDomain domain) {
	const bool imageUsage = usage == RgUsage::colorWrite || usage == RgUsage::depthWrite
		|| usage == RgUsage::sampleRead || usage == RgUsage::transferRead
		|| usage == RgUsage::transferWrite || usage == RgUsage::storageImageRead
		|| usage == RgUsage::storageImageWrite || usage == RgUsage::storageImageReadWrite;
	const bool bufferUsage = usage == RgUsage::storageRead || usage == RgUsage::storageWrite;
	const bool asUsage = usage == RgUsage::asRead || usage == RgUsage::asBuildWrite
		|| usage == RgUsage::asCopyWrite;
	switch (domain) {
		case RgResourceDomain::image: return imageUsage;
		case RgResourceDomain::buffer: return bufferUsage;
		case RgResourceDomain::accelerationStructure: return asUsage;
	}
	return false;
}

/**
 * 访问语义 → 该 pass 域/kind 的读写白名单（与旧编译器 precheck 同口径）。
 * @param usage 访问语义
 * @param domain pass 域
 * @param renderKind render pass kind（compute 域忽略）
 * @param output true = outputs 侧
 * @return true = 允许组合
 */
export inline constexpr bool rgUsageAllowedForPass(RgUsage usage, RgPassDomain domain,
	RgPassKind renderKind, bool output) {
	if (domain == RgPassDomain::compute) {
		if (output)
			return usage == RgUsage::storageWrite || usage == RgUsage::storageImageWrite
				|| usage == RgUsage::storageImageReadWrite;
		return usage == RgUsage::sampleRead || usage == RgUsage::storageRead
			|| usage == RgUsage::storageImageRead || usage == RgUsage::asRead;
	}
	if (output) {
		switch (renderKind) {
			case RgPassKind::blit: return usage == RgUsage::transferWrite;
			case RgPassKind::drawMesh:
				return usage == RgUsage::colorWrite || usage == RgUsage::depthWrite
					|| usage == RgUsage::storageWrite;
			case RgPassKind::drawLight:
				return usage == RgUsage::colorWrite || usage == RgUsage::storageWrite;
			case RgPassKind::graphics:
				return usage == RgUsage::colorWrite || usage == RgUsage::depthWrite
					|| usage == RgUsage::storageWrite || usage == RgUsage::storageImageWrite
					|| usage == RgUsage::storageImageReadWrite;
			case RgPassKind::compute: return false;
		}
		return false;
	}
	switch (renderKind) {
		case RgPassKind::blit: return usage == RgUsage::transferRead;
		case RgPassKind::drawMesh:
		case RgPassKind::drawLight:
			return usage == RgUsage::sampleRead || usage == RgUsage::storageRead;
		case RgPassKind::graphics:
			return usage == RgUsage::sampleRead || usage == RgUsage::storageRead
				|| usage == RgUsage::storageImageRead;
		case RgPassKind::compute: return false;
	}
	return false;
}

/**
 * 校验一张新模型图（仅做域/字段/引用级第一道闸；旧编译器仍保留完整第二道闸）。
 * @param graph 新模型图声明
 * @return 空串 = 通过；否则首条可读错误
 */
export std::string rgValidateGraphDecl(const RgGraphDecl& graph);

/**
 * 新模型 → 旧 `RgGraphDesc`（校验通过才转换；失败返回 nullopt 并写 error）。
 *
 * 适配器保序：资源向量下标 = 旧 attachments slot；pass 向量序 = 旧 passes 序；每条
 * access port 的输入/输出顺序原样保留，因此图哈希/摘要与旧模型逐位一致。
 * @param graph 新模型图声明
 * @param error 可选出错信息
 * @return 旧图声明或 nullopt
 */
export std::optional<RgGraphDesc> rgToLegacyGraphDesc(const RgGraphDecl& graph,
	std::string* error = nullptr);

/**
 * 旧 `RgAttachmentDesc` → 新资源声明（迁移/测试对拍用；buffer/AS 只保留 name+resident）。
 * @param att 旧附件声明
 * @return 新资源声明
 */
export RgResourceDesc rgResourceFromLegacy(const RgAttachmentDesc& att);

/**
 * 旧 `RgGraphDesc` → 新声明（辅助迁移/对拍；资源域由旧 kind 决定）。
 * @param desc 旧图声明
 * @return 新图声明
 */
export RgGraphDecl rgGraphDeclFromLegacy(const RgGraphDesc& desc);

}  // namespace Knodax
