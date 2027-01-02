module;
export module gbuffer_contract;

import kdxstd;

// G-buffer 附件契约表（**叶子模块**）——2026-09-30 从 render_graph 抽出。
//
// ## 为什么抽出来
//
// 这张表是纯 constexpr 数据（名字 + 格式串，无任何 Vulkan 类型），消费方里有一个
// 是 **diagnostics_impl**——它只为 `kGBufferAttachments.size()` 这一个数字而
// `import render_graph`，从而把整条 Vulkan 栈（图编译器 / swapchain / RT 缓存 /
// descriptor heap）拖进一个**配置解析器**。后果不只是编译慢：
//
//   1. diagnostics 的配置加载无法进单元测试（测试 target 一旦链上它就得链整个引擎）；
//   2. 依赖图上出现"配置层 → 渲染后端"的边，与 AGENTS.md「配置模块不依赖执行模块」
//      的分层原则直接冲突（当时注释里写的"render_graph 不依赖本模块，无环"只查了
//      环，没查方向）。
//
// ## 抽出的收益
//
// diagnostics_impl 退回干净闭包 → diagnostics + profiler（含 Phase 9 帧相统计）
// 一起可进单元测试；render_graph 侧零改动（`export import` 转出口，见下）。
//
// ## 契约不变
//
// 表内容与顺序**逐字不动**：顺序即 light.frag binding 4-7 + 尾部 11 = emissive
// （见 light.frag.slang），且是 RPC `/shot {"gbuf":N}` 通道号的定义处（越界判定点 =
// frame_capture_impl 按表长）。改动本表 = 改 G-buffer 通道语义，必须走 shader 契约
// 流程（skill kdx-shader-contract）。

namespace Knodax {

/** G-buffer 附件契约条目（名字 + 格式串）。 */
export struct RgGBufferDesc {
	std::string_view name;
	std::string_view format;
};

/**
 * Phase 7 D1：G-buffer 附件契约表（**单一真相源**）——消费方 =
 * deferredRenderGraphDesc（geometry outputs / light inputs 按本表顺序生成）、
 * render_graph_rtslot ensureDeferredGBufferSlots、drawFrame 帧内捕获（RPC `/shot`
 * 的 `gbuf` 通道 → 本表第 N 项）、frame_capture_impl 的通道越界判定点。
 * 格式串 = isKnownRgFormat 词表可解析名（render_graph::resolveRgFormat 物化）。
 * 顺序即 light.frag binding 4-7 + 尾部 11 = emissive（albedo/normal/position/
 * metalrough/emissive——Phase 8 剩余批次 B 加的第 5 通道 emissive，RGBA16F 保 HDR 域）。
 * 🔴 通道内语义：`gbuffer_position` 的 `.xyz` = 渲染相对空间世界位置，`.w` 自 P2a 起 =
 *   objectIndex（`deferred_geometry.frag` 写、`light.frag` 读，用来索引 per-object 材质扩展表
 *   binding 54）。`.w` 此前的口径是恒 0；全部既有消费者只读 `.xyz`（`/readback` 的
 *   `rt_gt_pixel_math`、接触阴影、点光阴影、SSR 同理），.w 的改动不改任何已有判据。
 */
export inline constexpr std::array<RgGBufferDesc, 5> kGBufferAttachments{{
	{"gbuffer_albedo", "rgba8_srgb"},
	{"gbuffer_normal", "rg16_snorm"},
	{"gbuffer_position", "rgba32_sfloat"},
	{"gbuffer_metalrough", "rgba8_unorm"},
	{"gbuffer_emissive", "rgba16_sfloat"},
}};

/** G-buffer 可 dump 通道数（= 表长；RPC `/shot` 的 `gbuf` 合法上界 + 1）。 */
export inline constexpr int kGBufferChannelCount =
	static_cast<int>(kGBufferAttachments.size());

/**
 * G-buffer **emissive** 通道名（批 15.1 后半）。判据 = ssr plan（`planSsr` 的 trace pass）追加
 * G-buffer 输入时**只跳过这一通道**（SSR 不消费 emissive，合成是加法）。与已退役的
 * kGBufferPositionName 同因（那条判据「图里有没有 position」已升级为「契约表全体在不在」，
 * 单通道常量随之删除）：比较侧用本常量、名字与契约表由下面的 static_assert 绑定——
 * 改名 = 编译不过，而不是留下恒 false 的死判据。
 */
export inline constexpr std::string_view kGBufferEmissiveName = "gbuffer_emissive";

/**
 * G-buffer **metalrough** 通道名（批 15.3 子步 B）。判据 = ssr plan 的 apply pass
 * 输入引用它（roughness = 螺旋模糊半径的自变量）。emissive 同款先例：比较侧用本常量、
 * 名字与契约表由 static_assert 绑定——改名 = 编译不过，而不是留下恒 false 的死判据。
 */
export inline constexpr std::string_view kGBufferMetalRoughName = "gbuffer_metalrough";

/**
 * G-buffer **normal** 通道名（实时链 compute pass 档第三刀）。判据 = `planRtgiTrace` 的
 * 输入引用它（trace 的法向半球就来自这一通道）。与 `kGBufferEmissiveName` / `kGBufferMetalRoughName`
 * 同一条先例：比较侧用本常量、名字与契约表由下面的 static_assert 绑定——改名 = 编译不过，
 * 而不是留下恒 false 的死判据。
 */
export inline constexpr std::string_view kGBufferNormalName = "gbuffer_normal";

/**
 * G-buffer **position** 通道名（债-178 接触阴影，2026-11-07 重新挂号）。判据 =
 * `contact_shadow` 两档 plan 的输入引用它（接触阴影的射线原点就来自这一通道）。
 * 本常量曾因「图里有没有 position」那条判据升级为「契约表全体在不在」而删除（见
 * `kGBufferEmissiveName` 那条的历史注记），今天**换了另一个判据**重新需要它：装饰器要按名字
 * 引用这条输入边，而名字抄字面量 = 与契约表两份真相。同款先例与 static_assert 绑定逐字照上面
 * 三条（改名 = 编译不过，而不是留下恒 false 的死判据）。
 */
export inline constexpr std::string_view kGBufferPositionName = "gbuffer_position";

/**
 * G-buffer **albedo** 通道名（ReSTIR spatial 材质相似，2026-11-09）。判据 =
 * `restir_spatial.comp.slang` 的 `g_albedo` 绑定与 `planRtgiTrace` 的输入边：
 * 邻居表面匹配除了法向/深度，还要拒掉跨材质（白墙 vs 门板）的复用。名字与契约表由下面的
 * static_assert 绑定（改名 = 编译不过）。
 */
export inline constexpr std::string_view kGBufferAlbedoName = "gbuffer_albedo";

namespace detail {
/** 名字是否在 kGBufferAttachments 表内（constexpr 版 any_of，本模块零算法头依赖）。 */
consteval bool inGBufferTable(std::string_view name) {
	for (const auto& gb : kGBufferAttachments)
		if (gb.name == name)
			return true;
	return false;
}
}  // namespace detail

static_assert(detail::inGBufferTable(kGBufferEmissiveName),
	"kGBufferEmissiveName 必须是 kGBufferAttachments 里的通道名（改表名/改常量都要两处同步）");
static_assert(detail::inGBufferTable(kGBufferMetalRoughName),
	"kGBufferMetalRoughName 必须是 kGBufferAttachments 里的通道名（同上）");
static_assert(detail::inGBufferTable(kGBufferNormalName),
	"kGBufferNormalName 必须是 kGBufferAttachments 里的通道名（同上）");
static_assert(detail::inGBufferTable(kGBufferPositionName),
	"kGBufferPositionName 必须是 kGBufferAttachments 里的通道名（同上）");
static_assert(detail::inGBufferTable(kGBufferAlbedoName),
	"kGBufferAlbedoName 必须是 kGBufferAttachments 里的通道名（同上）");

}  // namespace Knodax
