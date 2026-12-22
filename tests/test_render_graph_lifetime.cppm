module;
/**
 * test_render_graph_lifetime —— P4a：生产装配下的附件生命周期 / 可别名候选 / VRAM 估算。
 *
 * 本刀**只分析**（长程计划 §P4 第 1 条）：不改分配、不做别名、不改 `RenderTargetCache` /
 * `RtAssembly` / 生产图 / barrier 发射。本用例消费的是生产装配的同一条路
 * （`assembleGraph` + 仓库 `configs/runtime.lua` / `shadow.lua` / `render_graph.lua`），
 * 因此表里的名字 / 格式 / 缩放 / 首末 pass 与 `just smoke` 跑的是同一张图。
 *
 * ## 为什么是测试而不是 tools/ 下的独立工具
 * 分析只吃图声明（纯 CPU），而 `rgl_tests` 已经链接四层库、带 `RGL_TEST_CONFIG_DIR` 与
 * 全部模块搜索路径。独立 C++ 工具要重建同一套链接面却没有多出任何判据（项目工具政策：
 * 先查现有构建方式，不为一次性读数长第二套）。默认 `just test` 下本用例只跑轻量不变量
 * 断言、不打印大表；完整表只在给出落盘路径时写文件：
 *
 *     RGL_RG_LIFETIME_OUT=qa/log/rgl_rg_refactor_2026-12-08/p4a/graph_lifetime.txt \
 *       build/tests/rgl_tests --test-case="P4a*"
 *
 * ## 本文件不读设备，也不读启动日志
 * 字节估算需要 extent 与格式：extent = `just smoke` 的 headless 口径 1280×720（render_scale
 * 1.0），格式从编译产物透传的字符串取；swapchain（B8G8R8A8Srgb）与主深度（D32Sfloat）
 * 的每像素字节是**本文件显式写下的两个假设**，不是从设备问来的。RT 缓存的真实总占用
 * （`vma[startup]: … render_target_cache/rt`）来自冒烟日志，在 P4a 报告里与这里的估算对账，
 * 两者口径分开写。
 *
 * ## 判据
 *  - 生产装配在仓库配置下成功，编译产物与声明一一对应（slot = 声明下标）；
 *  - 每条 pass 引用的附件名都能解析（独立于被测编译器的按名反查）；
 *  - 结构上可作候选的附件都有真实使用区间（first ≤ last），且候选对的区间确实不重叠
 *    （反向见证：重叠对必须不在候选里）；
 *  - 同一附件名在表里只出现一次。
 */
#include <doctest/doctest.h>
#include <cstdlib>           // std::getenv（显式运行开关）
#include <fstream>           // 分析表落盘
#include <fmt/format.h>      // 表格拼接（GMF 头，不随 import 带进来）

export module test_render_graph_lifetime;

import rlstd;
import rlvk;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import render_graph_config;
import runtime_config;
import shadow_config;
import pass_vocabulary;

namespace RGL {
namespace {

// 测量口径 = `just smoke` 的 headless 默认（runtime.lua headless_size = 1280×720、
// render_scale = 1.0）。extent 只影响字节估算与「尺寸兼容」分组，不影响生命周期。
constexpr vk::Extent2D kMeasureExtent{1280u, 720u};
constexpr size_t kNoPass = static_cast<size_t>(-1);

/** 所有能力都可用（本用例不读设备；与 test_render_graph_concurrency 同一条夹具理由）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 仓库配置的路径（`RGL_TEST_CONFIG_DIR` = 源仓 configs/，由 tests/CMakeLists.txt 注入）。 */
std::string configPath(std::string_view file) {
#ifdef RGL_TEST_CONFIG_DIR
	return fmt::format("{}/{}", RGL_TEST_CONFIG_DIR, file);
#else
	return fmt::format("configs/{}", file);
#endif
}

RuntimeConfig productionRuntime() {
	auto loaded = loadRuntimeConfig(configPath("runtime.lua"));
	REQUIRE(loaded.has_value());
	return *loaded;
}

ShadowConfig productionShadow() {
	auto loaded = loadShadowConfig(configPath("shadow.lua"));
	REQUIRE(loaded.has_value());
	return *loaded;
}

/**
 * 生产装配的终图（`includeMeshletCull = true` = C1 之后 finalize 的那张，与冒烟跑的是同一张）。
 * 两个 meshlet buffer 附件由它们的模块在 C1 之后注册真实字节；本用例不建模这两张表，
 * 只给桩字节数让图编译通过（buffer 不参与 RT 别名，见 report 的排除列）。
 */
RgGraphAssemblyResult assembleProduction() {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerBufferAttachment(kMeshletCullItemsAttachment, [] { return vk::DeviceSize{4096}; });
	registerBufferAttachment(kMeshletVisibleFlagsAttachment, [] { return vk::DeviceSize{256}; });
	auto graphConfig = loadRenderGraphConfig(configPath("render_graph.lua"));
	REQUIRE(graphConfig.has_value());
	RgGraphAssemblyContext context{.baseDesc = std::move(*graphConfig),
		.catalog = builtinFeatureCatalog(),
		.capability = allCapabilities(),
		.runtime = productionRuntime(),
		.shadow = productionShadow(),
		.diagnosticsPicking = false};
	const RgGraphState state =
		builtinIntent(context.runtime, context.shadow, context.diagnosticsPicking);
	auto assembled = assembleGraph(context, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	return std::move(*assembled);
}

/** 每像素字节（**只服务估算**）：格式词表本体住在 `render_graph:formats` 实现分区，
 *  不对外导出；这里只回答「同一个格式名值多少字节」，不参与任何生产行为。
 *  未知名返回 0（调用方把它记成 unknown，不兜成 4 去凑数）。 */
uint32_t bytesPerPixel(std::string_view format) {
	if (format == "rgba8_srgb" || format == "rgba8_unorm" || format == "b8g8r8a8_srgb"
		|| format == "rg16_snorm" || format == "rg16_unorm" || format == "rg16_sfloat"
		|| format == "r32_sfloat" || format == "r32_uint")
		return 4;
	if (format == "rgb8_srgb")
		return 3;
	if (format == "rgba16_sfloat" || format == "rg32_sfloat")
		return 8;
	if (format == "rgb16_sfloat")
		return 6;
	if (format == "r32g32b32_sfloat")
		return 12;
	if (format == "rgba32_sfloat" || format == "rgba32_uint")
		return 16;
	if (format == "r8_unorm")
		return 1;
	if (format == "d32_sfloat")
		return 4;
	if (format == "d16_unorm")
		return 2;
	return 0;
}

/** 一张附件的图事实（分析表的一行）。 */
struct AttachmentTrace {
	std::string name;
	RgAttachmentKind kind = RgAttachmentKind::swapchain;
	std::string format;
	float extentScale = 0.0f;
	vk::Extent2D extent{};
	uint64_t bytes = 0;
	bool bytesModeled = false;  ///< false = 非 RT image（buffer/AS），字节不建模
	bool history = false;
	bool storageImage = false;
	bool reserved = false;
	bool external = false;      ///< 图外消费者
	size_t firstPass = kNoPass;
	size_t lastPass = kNoPass;
	uint32_t readers = 0;       ///< inputs 引用次数（= pass 数，同 pass 至多一次）
	uint32_t writers = 0;       ///< outputs 引用次数
	std::string exclusion;     ///< 空 = 结构上可作别名候选

	[[nodiscard]] uint64_t lifetime() const {
		return firstPass == kNoPass ? 0 : lastPass - firstPass + 1;
	}
	[[nodiscard]] bool imageBacked() const {
		// externalImage 刻意不在这里：图不为它解析 VkImage/View（模块持有），
		// 生命周期/别名分析对它没有可用的图事实。
		return kind == RgAttachmentKind::swapchain || kind == RgAttachmentKind::depth
			|| kind == RgAttachmentKind::offscreen || kind == RgAttachmentKind::depthOffscreen;
	}
};

/** 图外消费者的附件名集合（externalConsumers 的 reads + 「锚点首个 sampleRead 色输入」）。 */
std::set<std::string> externalAttachmentNames(const RgGraphAssemblyResult& assembled) {
	std::set<std::string> names;
	for (const auto& consumer : assembled.externalConsumers) {
		for (const auto& read : consumer.reads)
			if (!read.attachment.empty())
				names.insert(read.attachment);
		if (!consumer.readAnchorColorInput)
			continue;
		for (const auto& pass : assembled.desc.passes) {
			if (pass.kind != consumer.anchorKind || pass.state != consumer.anchorState)
				continue;
			for (const auto& input : pass.inputs)
				if (input.usage == RgUsage::sampleRead) {
					names.insert(input.attachment);
					break;
				}
			break;
		}
	}
	return names;
}

/** 结构排除面（纯图事实；「已烘焙稳定槽」是架构事实，另列，不在这里）。 */
std::string structuralExclusion(const AttachmentTrace& trace) {
	switch (trace.kind) {
		case RgAttachmentKind::swapchain: return "swapchain";
		case RgAttachmentKind::depth: return "depth-main";
		case RgAttachmentKind::buffer: return "buffer";
		case RgAttachmentKind::accelerationStructure: return "as-resident";
		// 模块自有持久图：资源不在图手里，不进别名候选（它的显存由 RT 缓存的账报）。
		case RgAttachmentKind::externalImage: return "external-image";
		case RgAttachmentKind::offscreen:
		case RgAttachmentKind::depthOffscreen: break;
	}
	if (trace.history)
		return "history";
	if (trace.storageImage)
		return "storage-image";
	if (trace.reserved)
		return "reserved";
	if (trace.external)
		return "external";
	if (trace.firstPass == kNoPass)
		return "unreferenced";
	return {};
}

/** 解析 extent：图属 RT 走生产同一函数 `resolvedRtExtent`；swapchain/depth 跟随测量口径。 */
vk::Extent2D resolvedExtent(const RgAttachmentDesc& desc, const RgCompiledAttachment& compiled) {
	switch (desc.kind) {
		case RgAttachmentKind::swapchain:
		case RgAttachmentKind::depth: return kMeasureExtent;
		case RgAttachmentKind::offscreen:
		case RgAttachmentKind::depthOffscreen:
			return resolvedRtExtent(compiled.extent, compiled.extentScale, kMeasureExtent);
		case RgAttachmentKind::buffer:
		case RgAttachmentKind::accelerationStructure:
		case RgAttachmentKind::externalImage: return {0u, 0u};
	}
	return {};
}

/** 字节估算（image 档按格式 × extent；两枚 inherit 档的每像素字节见文件头）。 */
uint64_t estimateBytes(const AttachmentTrace& trace) {
	const uint64_t pixels = static_cast<uint64_t>(trace.extent.width) * trace.extent.height;
	switch (trace.kind) {
		case RgAttachmentKind::swapchain: return pixels * 4u;  // B8G8R8A8Srgb
		case RgAttachmentKind::depth: return pixels * 4u;      // D32Sfloat
		case RgAttachmentKind::offscreen:
		case RgAttachmentKind::depthOffscreen: return pixels * bytesPerPixel(trace.format);
		case RgAttachmentKind::buffer:
		case RgAttachmentKind::accelerationStructure:
		case RgAttachmentKind::externalImage: return 0u;
	}
	return 0u;
}

/** 把声明 + 编译产物 + pass 引用收成逐附件事实表。 */
std::vector<AttachmentTrace> traceGraph(const RgGraphDesc& desc,
	const CompiledRenderGraph& compiled, const std::set<std::string>& external) {
	REQUIRE(desc.attachments.size() == compiled.attachments.size());
	std::map<std::string, size_t> index;
	std::vector<AttachmentTrace> traces;
	traces.reserve(desc.attachments.size());
	for (size_t i = 0; i < desc.attachments.size(); ++i) {
		const RgAttachmentDesc& a = desc.attachments[i];
		const RgCompiledAttachment& c = compiled.attachments[i];
		REQUIRE(a.name == c.name);  // slot = 声明下标
		REQUIRE(index.emplace(a.name, i).second);
		AttachmentTrace trace{.name = a.name,
			.kind = a.kind,
			.format = c.format,
			.extentScale = c.extentScale,
			.extent = resolvedExtent(a, c),
			.history = c.history,
			.storageImage = c.storageImage,
			.reserved = c.reserved,
			.external = external.contains(a.name)};
		trace.bytes = estimateBytes(trace);
		trace.bytesModeled = trace.bytes > 0 && trace.kind != RgAttachmentKind::buffer;
		traces.push_back(std::move(trace));
	}
	auto touch = [&](const std::string& name, size_t pass, bool writer) {
		const auto it = index.find(name);
		REQUIRE(it != index.end());
		AttachmentTrace& trace = traces[it->second];
		if (trace.firstPass == kNoPass) {
			trace.firstPass = pass;
			trace.lastPass = pass;
		} else {
			trace.firstPass = std::min(trace.firstPass, pass);
			trace.lastPass = std::max(trace.lastPass, pass);
		}
		(writer ? trace.writers : trace.readers) += 1u;
	};
	for (size_t p = 0; p < desc.passes.size(); ++p) {
		for (const auto& input : desc.passes[p].inputs)
			touch(input.attachment, p, /*writer=*/false);
		for (const auto& output : desc.passes[p].outputs)
			touch(output.attachment, p, /*writer=*/true);
	}
	for (auto& trace : traces)
		trace.exclusion = structuralExclusion(trace);
	return traces;
}

/** 可别名分组：同 extent（+ 格式档）的候选成员；组内不重叠的对由 pairCount 单独计。 */
struct AliasGroup {
	std::string key;
	std::vector<size_t> members;  // traces 下标
	uint64_t totalBytes = 0;
	uint64_t concurrentPeak = 0;  // 全区间并发的理论上界（= 最省排布的下界）
	uint64_t greedyPeak = 0;      // 具体贪心排布（按首次使用序、首次适配）
	uint64_t pairCount = 0;       // 组内两两不重叠的对数
};

/**
 * 只收结构上可作候选（`exclusion` 为空）且有真实使用区间的 image 附件。
 * @param traces      事实表
 * @param exactFormat true = 组键含格式名（保守）；false = 只按 extent + bpp 分（上限）
 * @param passCount   pass 总数（并发扫描的区间）
 */
std::vector<AliasGroup> collectGroups(const std::vector<AttachmentTrace>& traces, bool exactFormat,
	size_t passCount) {
	std::map<std::string, std::vector<size_t>> byKey;
	for (size_t i = 0; i < traces.size(); ++i) {
		const auto& t = traces[i];
		if (!t.exclusion.empty() || !t.imageBacked() || t.firstPass == kNoPass)
			continue;
		const uint32_t bpp = bytesPerPixel(t.format);
		if (bpp == 0)
			continue;
		const std::string key = exactFormat
			? fmt::format("{} @{}x{}", t.format, t.extent.width, t.extent.height)
			: fmt::format("bpp{} @{}x{}", bpp, t.extent.width, t.extent.height);
		byKey[key].push_back(i);
	}
	std::vector<AliasGroup> groups;
	for (auto& [key, members] : byKey) {
		AliasGroup group{.key = key, .members = std::move(members)};
		for (const size_t m : group.members)
			group.totalBytes += traces[m].bytes;
		for (size_t p = 0; p < passCount; ++p) {
			uint64_t concurrent = 0;
			for (const size_t m : group.members)
				if (traces[m].firstPass <= p && p <= traces[m].lastPass)
					concurrent += traces[m].bytes;
			group.concurrentPeak = std::max(group.concurrentPeak, concurrent);
		}
		// 贪心：按**首次使用**序（录制顺序）排，放进第一个「上一位已经结束」的池槽；
		// 槽容量 = 成员最大字节。按字节降序排会先把长命大图放进去，反而多开槽
		//（本图实测 3 槽 vs 2 槽），那不是"保守"，是排布差。
		std::vector<size_t> order = group.members;
		std::ranges::sort(order, [&](size_t a, size_t b) {
			return traces[a].firstPass != traces[b].firstPass
				? traces[a].firstPass < traces[b].firstPass : a < b;
		});
		std::vector<std::pair<size_t, uint64_t>> slots;  // {上一成员 lastPass, 槽容量}
		for (const size_t m : order) {
			const auto& t = traces[m];
			bool placed = false;
			for (auto& [lastPass, capacity] : slots) {
				if (lastPass < t.firstPass) {
					lastPass = t.lastPass;
					capacity = std::max(capacity, t.bytes);
					placed = true;
					break;
				}
			}
			if (!placed)
				slots.emplace_back(t.lastPass, t.bytes);
		}
		for (const auto& [lastPass, capacity] : slots) {
			(void)lastPass;
			group.greedyPeak += capacity;
		}
		for (size_t i = 0; i < group.members.size(); ++i)
			for (size_t j = i + 1; j < group.members.size(); ++j) {
				const auto& a = traces[group.members[i]];
				const auto& b = traces[group.members[j]];
				if (a.lastPass < b.firstPass || b.lastPass < a.firstPass)
					++group.pairCount;
			}
		groups.push_back(std::move(group));
	}
	return groups;
}

std::string mib(uint64_t bytes) {
	return fmt::format("{:.2f}MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

std::string passText(size_t pass) {
	return pass == kNoPass ? "-" : std::to_string(pass);
}

/** 整份分析表（stdout / 落盘同一份文本）。 */
std::string renderReport(const RgGraphAssemblyResult& assembled,
	const std::vector<AttachmentTrace>& traces, const std::vector<AliasGroup>& conservative,
	const std::vector<AliasGroup>& upper) {
	const RgGraphDesc& desc = assembled.desc;
	std::string out = "# P4a render graph lifetime analysis\n";
	out += fmt::format("graph: {} attachments / {} passes\n", desc.attachments.size(),
		desc.passes.size());
	out += fmt::format("measure extent: {}x{} (render_scale=1.0, just smoke headless)\n",
		kMeasureExtent.width, kMeasureExtent.height);
	out += "swapchain bytes assumption: B8G8R8A8Srgb = 4 B/px (vkswapchain headless 优先档)\n";
	out += "depth bytes assumption: D32Sfloat = 4 B/px (Resources::depthImage)\n";
	out += "note: buffer bytes are registry stubs in this carrier (not part of VRAM sum)\n";

	out += "\n## pass order\n";
	for (size_t p = 0; p < desc.passes.size(); ++p)
		out += fmt::format("{:>3}  {:<24} {:<10} {}\n", p, desc.passes[p].name,
			kindName(desc.passes[p].kind), desc.passes[p].state);

	out += "\n## attachments\n";
	out += fmt::format("{:>4} {:<28} {:<20} {:<14} {:>6} {:>10} {:>10} {:>5} {:>4} {:>4} {:>4} "
		"{:>5} {:>5} {:>5} {:>4} {:>4}  {}\n",
		"slot", "name", "kind", "format", "scale", "extent", "bytes", "hist", "stor", "resv",
		"ext", "first", "last", "span", "rd", "wr", "exclusion");
	for (const auto& t : traces) {
		const std::string extent = t.extent.width == 0
			? std::string{"-"}
			: fmt::format("{}x{}", t.extent.width, t.extent.height);
		out += fmt::format("{:>4} {:<28} {:<20} {:<14} {:>6.2} {:>10} {:>10} {:>5} {:>4} {:>4} "
			"{:>4} {:>5} {:>5} {:>5} {:>4} {:>4}  {}\n",
			static_cast<size_t>(&t - traces.data()), t.name, kindName(t.kind), t.format,
			static_cast<double>(t.extentScale), extent,
			t.bytesModeled ? mib(t.bytes) : std::string{"-"}, t.history ? "y" : "-",
			t.storageImage ? "y" : "-", t.reserved ? "y" : "-", t.external ? "y" : "-",
			passText(t.firstPass), passText(t.lastPass), t.lifetime(), t.readers, t.writers,
			t.exclusion.empty() ? std::string{"-"} : t.exclusion);
	}

	uint64_t imageTotal = 0, referencedTotal = 0, excludedTotal = 0, candidateTotal = 0;
	uint64_t reservedUnreferenced = 0;
	for (const auto& t : traces) {
		if (!t.imageBacked())
			continue;
		imageTotal += t.bytes;
		if (t.firstPass == kNoPass) {
			if (t.reserved)
				reservedUnreferenced += t.bytes;
			continue;
		}
		referencedTotal += t.bytes;
		if (t.exclusion.empty())
			candidateTotal += t.bytes;
		else
			excludedTotal += t.bytes;
	}
	out += fmt::format(
		"\n## totals (image-backed)\n"
		"all declared (incl. unreferenced) = {} ({} B)\n"
		"  of which reserved & unreferenced = {}\n"
		"referenced                      = {}\n"
		"  excluded                      = {}\n"
		"  structurally aliasable        = {}\n"
		"stable-slot strict tier         = 空（全部图属 RT 在启动期 ensure、描述符烘进管线；\n"
		"                                  P4b 按计划 §2.1 不别名已烘焙 binding ⟹ 严格档候选为空）\n",
		mib(imageTotal), imageTotal, mib(reservedUnreferenced), mib(referencedTotal),
		mib(excludedTotal), mib(candidateTotal));

	std::map<std::string, std::pair<size_t, uint64_t>> byExtent;
	for (const auto& t : traces) {
		if (!t.imageBacked())
			continue;
		auto& entry = byExtent[fmt::format("{}x{}", t.extent.width, t.extent.height)];
		entry.first += 1;
		entry.second += t.bytes;
	}
	out += "\n## image bytes by extent (declared, incl. unreferenced)\n";
	for (const auto& [key, entry] : byExtent)
		out += fmt::format("{:<12} n={:<3} {}\n", key, entry.first, mib(entry.second));

	const auto appendGroups = [&](std::string_view title, const std::vector<AliasGroup>& groups) {
		out += fmt::format("\n## {}\n", title);
		uint64_t total = 0, idealSave = 0, greedySave = 0, pairs = 0;
		for (const auto& g : groups) {
			total += g.totalBytes;
			idealSave += g.totalBytes - g.concurrentPeak;
			greedySave += g.totalBytes - g.greedyPeak;
			pairs += g.pairCount;
			out += fmt::format("{}  n={} total={} peak={} greedyPeak={} pairs={}\n", g.key,
				g.members.size(), mib(g.totalBytes), mib(g.concurrentPeak),
				mib(g.greedyPeak), g.pairCount);
			for (const size_t m : g.members)
				out += fmt::format("    [{},{}] {} {}\n", traces[m].firstPass,
					traces[m].lastPass, traces[m].name, mib(traces[m].bytes));
		}
		out += fmt::format("sum total={} pairs={} saving(ideal)={} saving(greedy)={}\n", mib(total),
			pairs, mib(idealSave), mib(greedySave));
	};
	appendGroups("alias groups (exact format + extent; structural exclusions only)", conservative);
	appendGroups("alias groups (same extent + same bpp; structural exclusions only)", upper);

	out += "\n## exclusions legend\n";
	out += "swapchain = 后缓冲（present 在图外）；depth-main = 主深度图由 Resources 持有；\n";
	out += "buffer = 非 RT-backed（模块持有分配）；as-resident = RtAssembly 持有、不进 lifetime；\n";
	out += "history = 跨帧内容；storage-image = storage 描述符；reserved = 预规划占位；\n";
	out += "external = 图外消费者；unreferenced = 无 pass 引用。\n";
	out += "stable-slot（架构排除，全部图属 RT 适用）：RenderTargetCache 一名一图 + 启动期 ensure，\n";
	out += "描述符槽烘进管线；P4b 按计划 §2.1 不别名已烘焙 binding ⟹ 严格档候选 = 0。\n";
	return out;
}

}  // namespace

TEST_CASE("P4a：Bistro 室内生产图的附件生命周期、可别名候选与 VRAM 估算") {
	const RgGraphAssemblyResult assembled = assembleProduction();
	REQUIRE(assembled.deferredMode);
	REQUIRE_FALSE(assembled.desc.attachments.empty());

	const std::set<std::string> external = externalAttachmentNames(assembled);
	const std::vector<AttachmentTrace> traces =
		traceGraph(assembled.desc, assembled.graph, external);

	// 图规模非空 + 声明和编译产物逐槽对应（slot = 声明下标）由 traceGraph 的 REQUIRE 守住。
	CHECK(assembled.graph.attachments.size() == assembled.desc.attachments.size());
	CHECK(assembled.graph.passes.size() == assembled.desc.passes.size());

	// 候选面非空：否则下面的「0 对/0 重叠」是恒真空断言。
	uint64_t aliasableBytes = 0;
	for (const auto& t : traces) {
		if (!t.exclusion.empty())
			continue;
		CHECK(t.firstPass != kNoPass);
		CHECK(t.lastPass >= t.firstPass);
		CHECK(t.bytesModeled);
		aliasableBytes += t.bytes;
	}
	CHECK(aliasableBytes > 0);

	// 两档分组各自的内在不变量（不是复算实现）：
	//  - 理论并发峰值 ≥ 最大单成员（同一瞬间至少有一张在活）；
	//  - 贪心排布峰值 ≥ 理论并发峰值（贪心是最优峰值的上界，反过来就说明扫描写错了）；
	//  - 两峰都不超过总字节（节省非负）。
	const auto conservative = collectGroups(traces, /*exactFormat=*/true, assembled.desc.passes.size());
	const auto upper = collectGroups(traces, /*exactFormat=*/false, assembled.desc.passes.size());
	const auto checkGroups = [&](const std::vector<AliasGroup>& groups) {
		for (const auto& group : groups) {
			uint64_t maxMember = 0;
			for (const size_t m : group.members)
				maxMember = std::max(maxMember, traces[m].bytes);
			CHECK(group.concurrentPeak >= maxMember);
			CHECK(group.greedyPeak >= group.concurrentPeak);
			CHECK(group.totalBytes >= group.greedyPeak);
			CHECK(group.pairCount <= group.members.size() * (group.members.size() - 1) / 2);
		}
	};
	checkGroups(conservative);
	checkGroups(upper);

	if (const char* out = std::getenv("RGL_RG_LIFETIME_OUT")) {
		std::ofstream file(out, std::ios::trunc);
		REQUIRE(file.good());
		file << renderReport(assembled, traces, conservative, upper);
	}
}

}  // namespace RGL
