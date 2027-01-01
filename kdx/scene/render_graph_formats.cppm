module render_graph:formats;

import render_graph;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;

// 附件格式词表分区（2026-10-03 自 render_graph_impl 拆出，解该文件 500 代码行红线）：
// 颜色 / 深度两张**分立**词表 + 成员判定 + 物化。三个导出函数的**语义**权威注释在
// render_graph.cppm 接口（含"两表分立"的理由：合并会让 kind=offscreen 声明出深度格式
// → RT 缓存按颜色建深度图 = invalid usage，只有 VVL 抓得到）。
//
// 阶段 3 P2（docs/数学视图_plan.md）：格式名/vk::Format 的单源 = 下面两张表
// （`ImageFormat` / `DepthFormat` 枚举在接口 `render_graph.cppm`，枚举值 ↔ 名字 ↔
// vk::Format 的对应关系只在本文件写一次；`rgImageFormatName/parseRgImageFormat/
// resolveRgImageFormat/...` 全部从表派生，Lua `rg.image_format.*` / `rg.depth_format.*`
// 与数据档 lint 也由 tools/lua_graph_api.py 解析这两张表生成/核对，不抄第二份字面量）。
//
// 为什么表体住实现分区而不是接口：`vk::Format::eXxx` 枚举常量在模块接口分区里**不可见**
// （kdxvk 的 GMF 头是"可达但名字不可见"），写出来直接编译报错。

namespace Knodax {

namespace {

/** 颜色格式表单行：枚举值 / 小写下划线名 / 物化 vk::Format（唯一真相源）。 */
struct ImageFormatEntry {
	ImageFormat format;
	std::string_view name;
	vk::Format vk;
};

constexpr std::array<ImageFormatEntry, 18> kImageFormatTable{{
	{ImageFormat::rgba8Srgb, "rgba8_srgb", vk::Format::eR8G8B8A8Srgb},
	{ImageFormat::rgba8Unorm, "rgba8_unorm", vk::Format::eR8G8B8A8Unorm},
	{ImageFormat::b8g8r8a8Srgb, "b8g8r8a8_srgb", vk::Format::eB8G8R8A8Srgb},
	{ImageFormat::rgb8Srgb, "rgb8_srgb", vk::Format::eR8G8B8Srgb},
	{ImageFormat::rg16Snorm, "rg16_snorm", vk::Format::eR16G16Snorm},
	{ImageFormat::rg16Unorm, "rg16_unorm", vk::Format::eR16G16Unorm},
	{ImageFormat::rg16Sfloat, "rg16_sfloat", vk::Format::eR16G16Sfloat},
	// 阶段 3 自家上采样（`upscale.fsr_own`）：单通道 16-bit 内部图
	// （r16_sfloat = luma/farthest/intermediate；r16_snorm = 128×1 lanczos LUT 保留附件）。
	{ImageFormat::r16Snorm, "r16_snorm", vk::Format::eR16Snorm},
	{ImageFormat::r16Sfloat, "r16_sfloat", vk::Format::eR16Sfloat},
	{ImageFormat::rgba16Sfloat, "rgba16_sfloat", vk::Format::eR16G16B16A16Sfloat},
	{ImageFormat::rgb16Sfloat, "rgb16_sfloat", vk::Format::eR16G16B16Sfloat},
	{ImageFormat::r32g32b32Sfloat, "r32g32b32_sfloat", vk::Format::eR32G32B32Sfloat},
	{ImageFormat::rgba32Sfloat, "rgba32_sfloat", vk::Format::eR32G32B32A32Sfloat},
	// ReSTIR DI 的 reservoir 位打包（Stage 4c-2）：**整数图**，blit 逐位拷贝是格式契约
	// （浮点图的 blit 不承诺 NaN/负零/denormal 位保持）。语义 → `kRtgiDiReservoirFormat`。
	{ImageFormat::rgba32Uint, "rgba32_uint", vk::Format::eR32G32B32A32Uint},
	{ImageFormat::r32Sfloat, "r32_sfloat", vk::Format::eR32Sfloat},
	{ImageFormat::rg32Sfloat, "rg32_sfloat", vk::Format::eR32G32Sfloat},
	// Phase 10 批 10.5：object-id attachment（picking pass 写 objectIndex+1）
	{ImageFormat::r32Uint, "r32_uint", vk::Format::eR32Uint},
	// Phase 11 批 11.4：SSAO 遮蔽量（ao pass 写、tonemap 采；单通道 8bit 足够——
	// 强度曲线已在 shader 端 pow(·,2) 压过，8bit 量化误差 <0.4%）
	{ImageFormat::r8Unorm, "r8_unorm", vk::Format::eR8Unorm},
}};

/** 深度格式表单行（与颜色表同形；两表分立见接口注释）。 */
struct DepthFormatEntry {
	DepthFormat format;
	std::string_view name;
	vk::Format vk;
};

constexpr std::array<DepthFormatEntry, 2> kDepthFormatTable{{
	// 主用档 = 与主深度图同格式（D32_SFLOAT 是 Vulkan 保证存在的深度格式；
	// **没有 D32_UNORM 这个格式**——写错时 clang 的"did you mean eD16Unorm"极易误导，
	// 2026-09-29 实测踩过）。精度对单级 1024² cascade 足够。
	{DepthFormat::d32Sfloat, "d32_sfloat", vk::Format::eD32Sfloat},
	// 省带宽档（多级 cascade 的省内存选择）
	{DepthFormat::d16Unorm, "d16_unorm", vk::Format::eD16Unorm},
}};

}  // namespace

/** `rgImageFormatName` 定义（接口注释见 render_graph.cppm）。 */
std::string_view rgImageFormatName(ImageFormat format) {
	for (const auto& entry : kImageFormatTable)
		if (entry.format == format)
			return entry.name;
	return {};
}

/** `rgDepthFormatName` 定义（接口注释见 render_graph.cppm）。 */
std::string_view rgDepthFormatName(DepthFormat format) {
	for (const auto& entry : kDepthFormatTable)
		if (entry.format == format)
			return entry.name;
	return {};
}

/** `parseRgImageFormat` 定义（接口注释见 render_graph.cppm）。 */
bool parseRgImageFormat(std::string_view name, ImageFormat& out) {
	for (const auto& entry : kImageFormatTable)
		if (entry.name == name) {
			out = entry.format;
			return true;
		}
	return false;
}

/** `parseRgDepthFormat` 定义（接口注释见 render_graph.cppm）。 */
bool parseRgDepthFormat(std::string_view name, DepthFormat& out) {
	for (const auto& entry : kDepthFormatTable)
		if (entry.name == name) {
			out = entry.format;
			return true;
		}
	return false;
}

/** `resolveRgImageFormat` 定义（接口注释见 render_graph.cppm）。 */
vk::Format resolveRgImageFormat(ImageFormat format) {
	for (const auto& entry : kImageFormatTable)
		if (entry.format == format)
			return entry.vk;
	return vk::Format::eUndefined;
}

/** `resolveRgDepthFormat` 定义（接口注释见 render_graph.cppm）。 */
vk::Format resolveRgDepthFormat(DepthFormat format) {
	for (const auto& entry : kDepthFormatTable)
		if (entry.format == format)
			return entry.vk;
	return vk::Format::eUndefined;
}

/** `rgImageFormatValues` 定义（接口注释见 render_graph.cppm）。 */
std::span<const ImageFormat> rgImageFormatValues() {
	static const std::array<ImageFormat, 18> values = [] {
		std::array<ImageFormat, 18> out{};
		for (size_t i = 0; i < kImageFormatTable.size(); ++i)
			out[i] = kImageFormatTable[i].format;
		return out;
	}();
	return values;
}

/** `rgDepthFormatValues` 定义（接口注释见 render_graph.cppm）。 */
std::span<const DepthFormat> rgDepthFormatValues() {
	static const std::array<DepthFormat, 2> values = [] {
		std::array<DepthFormat, 2> out{};
		for (size_t i = 0; i < kDepthFormatTable.size(); ++i)
			out[i] = kDepthFormatTable[i].format;
		return out;
	}();
	return values;
}

/** isKnownRgFormat 定义（接口注释见 render_graph.cppm）："inherit" 短路 + 颜色表 any_of。 */
bool isKnownRgFormat(const std::string& name) {
	if (name == "inherit")
		return true;
	return std::ranges::any_of(kImageFormatTable,
		[&](const auto& entry) { return entry.name == name; });
}

/** isKnownDepthRgFormat 定义（接口注释见 render_graph.cppm）：深度表 any_of（"inherit" 不算）。 */
bool isKnownDepthRgFormat(const std::string& name) {
	return std::ranges::any_of(kDepthFormatTable,
		[&](const auto& entry) { return entry.name == name; });
}

/** resolveRgFormat 定义（接口注释见 render_graph.cppm）："inherit"→fallback，具名先查颜色
 *  表再查深度表，漏网 eUndefined（调用方保证已 isKnown*）。 */
vk::Format resolveRgFormat(const std::string& name, vk::Format inheritFallback) {
	if (name == "inherit")
		return inheritFallback;
	for (const auto& entry : kImageFormatTable)
		if (entry.name == name)
			return entry.vk;
	for (const auto& entry : kDepthFormatTable)
		if (entry.name == name)
			return entry.vk;
	return vk::Format::eUndefined;  // 不可达（调用方保证已 isKnown*Format）
}

}  // namespace Knodax
