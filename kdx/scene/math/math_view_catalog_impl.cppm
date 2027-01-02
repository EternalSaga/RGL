module;
// This file is part of the Knodax math view declaration layer.
//
// math_view_catalog 的实现分区（`math_view_catalog:impl`）：G-buffer/upscale 的静态声明表
// + 外部子系统视图目录扩展注册表 + 按 viewName/门牌查表；接口 BMI（math_view_catalog.cppm）
// 只留纯值类型与声明。
//
// ## 名字单一来源
//
// 表数据里的物理附件名全部取 `render_graph` 契约常量（`kGBuffer*` / `kUpscale*Name` /
// `kUpscaleParamBufferName`），不抄字符串字面量——名字漂一处就是「目录说 A、图说 B」的
// 静默错。单视图行的 `viewName` 同样复用该常量；只有共享物理附件的多逻辑视图行才用
// 独立字符串键（见下）。
//
// ## 共享物理附件的多逻辑视图（依据）
//
//  · `upscale_spd_mips.shading` / `.luma`：同一张 8-mip `rg16_sfloat` 物理附件在 SPD
//    shading-change 金字塔里按「mip0 = (diff, sign(diff))」消费（
//    `upscale_shading_change_pyramid.comp.slang:185-190`），在 luma 金字塔里按
//    「(logLuma, luma) / 最深深度」消费且 mip5 写回（
//    `upscale_luma_pyramid.comp.slang:107-111,124-125`）。
//  · `upscale_intermediate_fp16x1.farthestDepth` / `.lumaInstability`：同一张
//    `r16_sfloat` 物理附件是帧内双角色别名（`upscale_tables.cppm:362-364` 把
//    `farthestDepth` 与 `lumaInstability` 两个逻辑绑定都解析到 `intermediateFp16x1`）。
//
// ## 扩展表（中性目录扩展）
//
// 内建表之外的逻辑视图由子系统经 `registerMathViewCatalogExtension` 显式登记；注册表是
// 进程级单例（函数内 static，无全局构造顺序问题），存 span（调用方保活），固定表序 =
// 注册序。查询/门牌/词表一律「内建表 → 注册扩展表」，门牌编号保持该声明序；
// `unregisterMathViewCatalogExtension` 移除扩展后门牌恢复为仅内建表。
//
// ## 契约
//
// 判据 = tests/test_math_view_catalog.cppm（每个 spec 过校验器 / viewName 全局唯一 /
// 与 `kGBufferAttachments` 及 `upscaleOwnAttachmentDescs()` 逐字段对账 / 多视图断言 /
// 扩展注册面正反锚）。

module math_view_catalog:impl;

import kdxstd;
import math_view;
import math_view_catalog;
import render_graph;  // kGBuffer* / kUpscale*Name / kUpscaleParamBufferName 契约名字

namespace Knodax {
namespace {

/** 构造一条通道切片（字段序：laneOffset, laneCount, semantic, differentiable）。 */
constexpr ChannelSlice slice(uint8_t offset, uint8_t count, ChannelSemantic semantic,
	bool differentiable) {
	return ChannelSlice{offset, count, semantic, differentiable};
}

/** 合法 render 档 extent（宽高 0、可调 scale）。 */
constexpr ExtentSpec renderExtent(float scale) {
	return ExtentSpec{.scale = scale, .kind = ExtentKind::render};
}

/** 合法 fixed 档 extent（宽高 >0、scale 恒 1）。 */
constexpr ExtentSpec fixedExtent(uint32_t width, uint32_t height) {
	return ExtentSpec{.width = width, .height = height, .kind = ExtentKind::fixed};
}

/** 全渲染分辨率（render, scale=1）。 */
constexpr ExtentSpec maxRenderExtent() { return renderExtent(1.0f); }

/** 半渲染分辨率（render, scale=0.5）。 */
constexpr ExtentSpec maxRenderHalfExtent() { return renderExtent(0.5f); }

/** 上屏分辨率（swapchain, scale=1）。 */
constexpr ExtentSpec maxUpscaleExtent() {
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

// ── 表 1：G-buffer 5 张（viewName == spec.name，extent 全 render scale 1）─────────────
constexpr std::array<ImageViewDecl, 5> kGBufferImageDecls{{
	{.viewName = kGBufferAlbedoName,
		.spec = imageSpec(kGBufferAlbedoName, StorageEncoding::srgb8, 4u, maxRenderExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::albedo, true),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kGBufferNormalName,
		.spec = imageSpec(kGBufferNormalName, StorageEncoding::snorm16, 2u, maxRenderExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 2u, ChannelSemantic::normalOct2d, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kGBufferPositionName,
		.spec = imageSpec(kGBufferPositionName, StorageEncoding::f32, 4u, maxRenderExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::position3d, true),
				slice(3u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::same)},
	{.viewName = kGBufferMetalRoughName,
		.spec = imageSpec(kGBufferMetalRoughName, StorageEncoding::unorm8, 4u, maxRenderExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true),
				slice(1u, 1u, ChannelSemantic::scalarUnit, true),
				slice(2u, 1u, ChannelSemantic::unused, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kGBufferEmissiveName,
		.spec = imageSpec(kGBufferEmissiveName, StorageEncoding::f16, 4u, maxRenderExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, true),
				slice(3u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::promoteF32)},
}};

// ── 表 2：Upscale Image 25 个逻辑视图（23 物理附件 + 2 拆分；名字全取契约常量）────────
constexpr std::array<ImageViewDecl, 25> kUpscaleImageDecls{{
	{.viewName = kUpscaleNewLocksName,
		.spec = imageSpec(kUpscaleNewLocksName, StorageEncoding::unorm8, 1u, maxUpscaleExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleLanczosLutName,
		.spec = imageSpec(kUpscaleLanczosLutName, StorageEncoding::snorm16, 1u,
			fixedExtent(128u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleSpdAtomicName,
		.spec = imageSpec(kUpscaleSpdAtomicName, StorageEncoding::u32, 1u,
			fixedExtent(1u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleAccumulation1Name,
		.spec = imageSpec(kUpscaleAccumulation1Name, StorageEncoding::unorm8, 1u,
			maxRenderExtent(), 1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleAccumulation2Name,
		.spec = imageSpec(kUpscaleAccumulation2Name, StorageEncoding::unorm8, 1u,
			maxRenderExtent(), 1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleInternalUpscaled1Name,
		.spec = imageSpec(kUpscaleInternalUpscaled1Name, StorageEncoding::f16, 4u,
			maxUpscaleExtent(), 1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, true),
				slice(3u, 1u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleInternalUpscaled2Name,
		.spec = imageSpec(kUpscaleInternalUpscaled2Name, StorageEncoding::f16, 4u,
			maxUpscaleExtent(), 1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, true),
				slice(3u, 1u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleDefaultReactivityMaskName,
		.spec = imageSpec(kUpscaleDefaultReactivityMaskName, StorageEncoding::unorm8, 1u,
			fixedExtent(1u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleDilatedReactiveMasksName,
		.spec = imageSpec(kUpscaleDilatedReactiveMasksName, StorageEncoding::unorm8, 4u,
			maxRenderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true),
				slice(1u, 1u, ChannelSemantic::scalarUnit, true),
				slice(2u, 1u, ChannelSemantic::scalarUnit, true),
				slice(3u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	// 多逻辑视图 1/2：同一张 8-mip rg16_sfloat 的 shading-change 消费面（mip0: diff + sign）。
	{.viewName = "upscale_spd_mips.shading",
		.spec = imageSpec(kUpscaleSpdMipsName, StorageEncoding::f16, 2u, maxRenderHalfExtent(),
			8u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true),
				slice(1u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::promoteF32)},
	// 多逻辑视图 2/2：同一张 8-mip rg16_sfloat 的 luma 金字塔消费面（logLuma, luma）→ 不可微。
	{.viewName = "upscale_spd_mips.luma",
		.spec = imageSpec(kUpscaleSpdMipsName, StorageEncoding::f16, 2u, maxRenderHalfExtent(),
			8u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false),
				slice(1u, 1u, ChannelSemantic::scalarUnit, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleDefaultExposureName,
		.spec = imageSpec(kUpscaleDefaultExposureName, StorageEncoding::f32, 2u,
			fixedExtent(1u, 1u), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false),
				slice(1u, 1u, ChannelSemantic::auxiliary, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleFrameInfoName,
		.spec = imageSpec(kUpscaleFrameInfoName, StorageEncoding::f32, 4u, fixedExtent(1u, 1u),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::auxiliary, false),
				slice(1u, 1u, ChannelSemantic::auxiliary, false),
				slice(2u, 1u, ChannelSemantic::auxiliary, false),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleLumaHistory1Name,
		.spec = imageSpec(kUpscaleLumaHistory1Name, StorageEncoding::f16, 4u, maxRenderExtent(),
			1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleLumaHistory2Name,
		.spec = imageSpec(kUpscaleLumaHistory2Name, StorageEncoding::f16, 4u, maxRenderExtent(),
			1u, true,
			std::array<ChannelSlice, 4>{{slice(0u, 4u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleLuma1Name,
		.spec = imageSpec(kUpscaleLuma1Name, StorageEncoding::f16, 1u, maxRenderExtent(), 1u,
			true,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleLuma2Name,
		.spec = imageSpec(kUpscaleLuma2Name, StorageEncoding::f16, 1u, maxRenderExtent(), 1u,
			true,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleShadingChangeName,
		.spec = imageSpec(kUpscaleShadingChangeName, StorageEncoding::unorm8, 1u,
			maxRenderHalfExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleFarthestDepthMip1Name,
		.spec = imageSpec(kUpscaleFarthestDepthMip1Name, StorageEncoding::f16, 1u,
			maxRenderHalfExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::depth, true)}},
			AdjointPolicy::promoteF32)},
	// 多逻辑视图 1/2：intermediate_fp16x1 的 farthestDepth 角色（帧内双角色之一）。
	{.viewName = "upscale_intermediate_fp16x1.farthestDepth",
		.spec = imageSpec(kUpscaleIntermediateFp16x1Name, StorageEncoding::f16, 1u,
			maxRenderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::depth, true)}},
			AdjointPolicy::promoteF32)},
	// 多逻辑视图 2/2：intermediate_fp16x1 的 lumaInstability 角色。
	{.viewName = "upscale_intermediate_fp16x1.lumaInstability",
		.spec = imageSpec(kUpscaleIntermediateFp16x1Name, StorageEncoding::f16, 1u,
			maxRenderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::scalarUnit, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleDilatedDepthName,
		.spec = imageSpec(kUpscaleDilatedDepthName, StorageEncoding::f32, 1u, maxRenderExtent(),
			1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::depth, true)}},
			AdjointPolicy::same)},
	{.viewName = kUpscaleDilatedMotionVectorsName,
		.spec = imageSpec(kUpscaleDilatedMotionVectorsName, StorageEncoding::f16, 2u,
			maxRenderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 2u, ChannelSemantic::velocity2d, true)}},
			AdjointPolicy::promoteF32)},
	{.viewName = kUpscaleReconstructedPrevNearestDepthName,
		.spec = imageSpec(kUpscaleReconstructedPrevNearestDepthName, StorageEncoding::u32, 1u,
			maxRenderExtent(), 1u, false,
			std::array<ChannelSlice, 4>{{slice(0u, 1u, ChannelSemantic::discreteId, false)}},
			AdjointPolicy::nonDiff)},
	{.viewName = kUpscaleOutName,
		.spec = imageSpec(kUpscaleOutName, StorageEncoding::f16, 4u, maxUpscaleExtent(), 1u,
			false,
			std::array<ChannelSlice, 4>{{slice(0u, 3u, ChannelSemantic::radianceRgb, true),
				slice(3u, 1u, ChannelSemantic::unused, false)}},
			AdjointPolicy::promoteF32)},
}};

// ── 表 3：Upscale Buffer 1 个 ──────────────────────────────────────────────────────
constexpr std::array<BufferViewDecl, 1> kUpscaleBufferDecls{{
	{.viewName = kUpscaleParamBufferName,
		.spec = BufferViewSpec{.name = kUpscaleParamBufferName,
			.kind = BufferViewKind::reflectStruct,
			.reflectSchema = "UpscaleTrainableParams",
			.resident = true,
			.adjoint = AdjointPolicy::same}},
}};

}  // namespace

namespace {

/** 一条已登记视图目录扩展（存 span；表数据由调用方保活）。 */
struct ViewCatalogExtensionEntry {
	std::string_view id;
	std::span<const ImageViewDecl> imageDecls;
	std::span<const BufferViewDecl> bufferDecls;
};

/** 视图目录扩展注册表本体（函数内 static = 无全局构造顺序问题）。 */
struct ViewCatalogExtensionRegistry {
	std::vector<ViewCatalogExtensionEntry> entries;
};

/** 进程级扩展注册表单例（启动期单线程写、之后只读；固定表序 = 注册序）。 */
ViewCatalogExtensionRegistry& extensionRegistry() {
	static ViewCatalogExtensionRegistry instance;
	return instance;
}

/** Image 门牌（0-based，内建 gbuffer/upscale 后接扩展注册序）寻址。 */
const ImageViewDecl* imageDeclAt(uint32_t index) {
	const auto gbuffer = gbufferImageViewDecls();
	if (index < gbuffer.size())
		return &gbuffer[index];
	index -= static_cast<uint32_t>(gbuffer.size());
	const auto upscale = upscaleImageViewDecls();
	if (index < upscale.size())
		return &upscale[index];
	index -= static_cast<uint32_t>(upscale.size());
	for (const auto& entry : extensionRegistry().entries) {
		if (index < entry.imageDecls.size())
			return &entry.imageDecls[index];
		index -= static_cast<uint32_t>(entry.imageDecls.size());
	}
	return nullptr;
}

/** Buffer 门牌（0-based，内建 upscale 后接扩展注册序）寻址。 */
const BufferViewDecl* bufferDeclAt(uint32_t index) {
	const auto upscale = upscaleBufferViewDecls();
	if (index < upscale.size())
		return &upscale[index];
	index -= static_cast<uint32_t>(upscale.size());
	for (const auto& entry : extensionRegistry().entries) {
		if (index < entry.bufferDecls.size())
			return &entry.bufferDecls[index];
		index -= static_cast<uint32_t>(entry.bufferDecls.size());
	}
	return nullptr;
}

}  // namespace

std::span<const ImageViewDecl> gbufferImageViewDecls() {
	return kGBufferImageDecls;
}

std::span<const ImageViewDecl> upscaleImageViewDecls() {
	return kUpscaleImageDecls;
}

std::span<const BufferViewDecl> upscaleBufferViewDecls() {
	return kUpscaleBufferDecls;
}

void registerMathViewCatalogExtension(MathViewCatalogExtensionDesc desc) {
	if (desc.id.empty())
		throw std::runtime_error("math_view_catalog: view catalog extension id is empty");
	auto& entries = extensionRegistry().entries;
	for (const auto& entry : entries)
		if (entry.id == desc.id)
			throw std::runtime_error("math_view_catalog: duplicate view catalog extension '"
				+ std::string{desc.id} + "'");
	entries.push_back(ViewCatalogExtensionEntry{.id = desc.id,
		.imageDecls = desc.imageDecls, .bufferDecls = desc.bufferDecls});
}

void unregisterMathViewCatalogExtension(std::string_view id) {
	auto& entries = extensionRegistry().entries;
	const auto it = std::ranges::find_if(entries,
		[&](const ViewCatalogExtensionEntry& entry) { return entry.id == id; });
	if (it != entries.end())
		entries.erase(it);
}

const ImageViewDecl* findImageViewDecl(std::string_view viewName) {
	for (const auto& decl : kGBufferImageDecls)
		if (decl.viewName == viewName)
			return &decl;
	for (const auto& decl : kUpscaleImageDecls)
		if (decl.viewName == viewName)
			return &decl;
	for (const auto& entry : extensionRegistry().entries)
		for (const auto& decl : entry.imageDecls)
			if (decl.viewName == viewName)
				return &decl;
	return nullptr;
}

const BufferViewDecl* findBufferViewDecl(std::string_view viewName) {
	for (const auto& decl : kUpscaleBufferDecls)
		if (decl.viewName == viewName)
			return &decl;
	for (const auto& entry : extensionRegistry().entries)
		for (const auto& decl : entry.bufferDecls)
			if (decl.viewName == viewName)
				return &decl;
	return nullptr;
}

const ImageViewDecl* imageViewDeclById(ViewSpecId id) {
	const uint32_t raw = static_cast<uint32_t>(id);
	if (raw == 0u)
		return nullptr;
	return imageDeclAt(raw - 1u);
}

const BufferViewDecl* bufferViewDeclById(ViewSpecId id) {
	const uint32_t raw = static_cast<uint32_t>(id);
	if (raw <= kViewSpecIdBufferBase)
		return nullptr;
	return bufferDeclAt(raw - kViewSpecIdBufferBase - 1u);
}

std::vector<std::pair<std::string_view, ViewSpecId>> imageViewSpecVocabulary() {
	std::vector<std::pair<std::string_view, ViewSpecId>> out;
	auto append = [&](std::span<const ImageViewDecl> decls) {
		for (const auto& decl : decls)
			out.emplace_back(decl.viewName,
				static_cast<ViewSpecId>(static_cast<uint32_t>(out.size()) + 1u));
	};
	append(gbufferImageViewDecls());
	append(upscaleImageViewDecls());
	for (const auto& entry : extensionRegistry().entries)
		append(entry.imageDecls);
	return out;
}

std::vector<std::pair<std::string_view, ViewSpecId>> bufferViewSpecVocabulary() {
	std::vector<std::pair<std::string_view, ViewSpecId>> out;
	auto append = [&](std::span<const BufferViewDecl> decls) {
		for (const auto& decl : decls)
			out.emplace_back(decl.viewName,
				static_cast<ViewSpecId>(kViewSpecIdBufferBase
					+ static_cast<uint32_t>(out.size()) + 1u));
	};
	append(upscaleBufferViewDecls());
	for (const auto& entry : extensionRegistry().entries)
		append(entry.bufferDecls);
	return out;
}

}  // namespace Knodax
