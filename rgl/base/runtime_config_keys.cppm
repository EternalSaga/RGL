module;
#include <fmt/format.h>
export module runtime_config:keys;

import lua_config;

/**
 * runtime_config:keys —— 「解析器认识哪些键」的键名真相源 + 未知键 lint（本刀自 :impl 拆出）
 *
 * ## 为什么这是一条职责边界（判据 = 输入输出类型 + 消费方）
 *
 * 本分区回答的问题全部是**关于键名本身**的，与"某个键写进哪个结构体字段"无关：
 * - 这个键名解析器认识吗（`isKnownRuntimeKey` / `kRuntimeKeys`）？
 * - 这个块是固定字段块、可以下钻吗（`declaresNestedKeys`）？
 * - 文件里**实际出现**了哪些键（`collectPresentKeys`，与"读没读"相对）？
 * - 出现而不认识的键怎么出声（`lintUnknownRuntimeKeys`）？
 * - 外界怎么拿到这份名单（`runtimeConfigKnownKeys`）？
 *
 * 类型面因此自成一族：进出全是 `std::string_view` / `RuntimeKeyTrace` / `LuaTable`，
 * **没有一处**写 `RuntimeConfig` 的字段。而留在 `:impl` 的装配函数（applyRenderScale /
 * readFsrBlock / readSsrBlock / readWetBlock / readCoordinateBlock / readUiFont）
 * 恰好相反：它们的存在理由就是"键 → 字段"，一条键名判据都不写。
 *
 * 消费方也不同：键表同时被**测试**当真相源读（`runtimeConfigKnownKeys()` 与解析器读过的
 * 键集合做双向覆盖率断言、gate_lint 吃它的 `meshlet.` 前缀键），装配函数则零测试直连——
 * 两者同处一文件时，"改一个字段"和"改一份对外承诺的名单"会落在同一个 diff 里。
 *
 * ## 为什么两侧都依赖本分区、而本分区不依赖任何一侧
 *
 * 键表是**叶子**：只 import 主接口拿 `RuntimeKeyTrace`，不认识任何装配函数。`:impl` 与
 * `:failfast` 因此各自独立 `import :keys;`，分区间没有横向耦合。
 *
 * ## 可见性
 *
 * 接口分区。`export` 只给 `:impl`（loadRuntimeConfig）看得见的两个入口；主接口
 * `runtime_config` 不 `export import` 本分区 ⟹ 模块外不可见（等价于拆行之前的文件内可见性）。
 * `kRuntimeKeys` / `declaresNestedKeys` / `isKnownRuntimeKey` 仍在匿名命名空间里，与拆行前一致。
 *
 * ## 搬移性质
 *
 * **纯搬移**：函数体逐行原样（脚本按行区间切片，非重打）。唯一的结构性改动 = 原本同一个
 * 匿名命名空间里的五个实体按"要不要给 :impl 用"分成两组（**组内相对顺序不变**，全部
 * 被调者仍先于调用者定义），两个入口加 `export`。`kRuntimeKeys` 是 `constexpr`，
 * 重排不引入任何静态初始化次序问题。
 */

import runtime_config;  // clang 不给 partition 隐式 import 主接口——必须显式
import rlstd;
import rllogger;

namespace RGL {

namespace {

/**
 * 键表 = 「解析器认识哪些键」的单一真相源（diagnostics 的 kGateEcho 同角色，债-11）：
 * ① 未知键 lint 的判据表；② tests 里「读过的键集合 == 键表键集合」双向覆盖率断言的输入。
 * 嵌套块字段用 `表名.字段`；数组形字段（headless_size/win_size 的 [1][2]）无键名只记
 * 表名；债-129 第三刀起未知键 lint 对**本表声明了 `块.` 点分前缀**的块下钻一层
 * （fsr/ssr/wet/meshlet/rtgi）。⟹ 表形态块必须同时记「表名一条 + `表.子键` 各一条」——
 * 只记表名 ⟹ 该块子键全在射程外（diagnostics 的回显表同边界）。
 * ⚠ **原生数组**（尺寸自动推导）不是 `std::array<T, N>`——shadow_config_impl 同款教训。
 */
constexpr std::string_view kRuntimeKeys[]{
	"headless",
	"headless_size",
	"win_size",
	"render_scale",
	"aa",
	"fsr.temporal",
	"fsr.jitter",
	"ssr.enabled",
	"ssr.max_distance_radii",
	"ssr.thickness_px",
	"ssr.bias_px",
	"ssr.rough_full",
	"ssr.rough_cutoff",
	"ssr.blur_scale",
	"wet.strength",
	"wet.dark",
	"wet.rough_lo",
	"wet.rough_hi",
	"wet.ripple_amp",
	"wet.puddle_freq_radii",
	"meshlet.assets",
	"meshlet.mode",
	"meshlet.instrument",
	"meshlet.cull",
	"meshlet.shadow_lod",
	"meshlet.shadow_lod_fallback",
	"meshlet.mdi_shadow",
	"meshlet.mdi_shadow_direct",
	"meshlet.shadow_proxy",
	"meshlet.coplanar",
	"coordinate.rebase",
	"rtgi.enabled",
	// 实时烘焙（RTGI 刀 1）的门：嵌在 rtgi.enabled 之内。不登记进这张表 = 每次设这个键都被
	// lintUnknownRuntimeKeys 报「未知键…拼错？已忽略」（键表就是解析器的真相源）。
	// 全文 → `RuntimeConfig::rtgiRealtime` 声明处。
	"rtgi.realtime",
	// 实时链的探针先验门（history-fix 后半，默认 true；A/B 对照臂写 false）。
	// 全文 → `RuntimeConfig::rtgiHistoryFix` 声明处。
	"rtgi.history_fix",
	// 天空亮格显式采样门（rtgi_skynee pass，默认 false）。蕴含 realtime、与 gi_source="ddgi" 互斥，
	// 不满足 = 启动期硬失败并点名。全文 → `RuntimeConfig::rtgiSkyNee` 声明处。
	"rtgi.sky_nee",
	// ReSTIR GI 第 1 段门（restir_init + restir_resolve，默认 false）。蕴含 realtime，与 sky_nee、
	// 与 gi_source="ddgi" 都互斥。全文 → `RuntimeConfig::rtgiRestir` 声明处。
	"rtgi.restir",
	// ReSTIR 初始候选数 K（默认 4，合法域 1..8；判点在唯一消费点 RtgiRestirInit，非法拒启动）。
	// 全文 → `RuntimeConfig::rtgiRestirCandidates` 声明处。
	"rtgi.restir_candidates",
	// ReSTIR GI 第 3 段（同帧空间重采样）门（默认 false）。蕴含 rtgi.restir。全文 →
	// `RuntimeConfig::rtgiRestirSpatial` 声明处（含"为什么必须独立成门"的实测理由）。
	"rtgi.restir_spatial",
	// spatial 邻居样本数（默认 **2** = 规格 §5.2 的默认档，合法域 1..8；判点在唯一消费点
	// RtgiRestirSpatial，非法拒启动）。全文 → `RuntimeConfig::rtgiRestirSpatialSamples` 声明处。
	"rtgi.restir_spatial_samples",
	// spatial 邻居半径，半分辨率像素（默认 **32.0** = 规格 §5.2 的默认档，合法域 >0；判点同上）。
	// 全文 → `RuntimeConfig::rtgiRestirSpatialRadius` 声明处（含"32 实际是 31"那条 ⚠）。
	"rtgi.restir_spatial_radius",
	// ReSTIR 时域窗长（默认 8 = 带时域复用，合法域 0..20；判点在唯一消费点 RtgiRestirTemporal）。
	// 全文 → `RuntimeConfig::rtgiRestirHistory` 声明处。
	"rtgi.restir_history",
	// 键 `rtgi.boiling_filter` / `rtgi.boiling_filter_strength` 已删除（2026-11-13）；如需再引入，
	// 走新的自研判据（理由 → `RuntimeConfig` 里那条同名注）。
	// NRD 形状去噪尾门（默认 false）。蕴含 rtgi.restir（判点在 `decorateRtgiTraceOrThrow`，
	// 不满足 = 启动期硬失败并点名）。全文 → `RuntimeConfig::rtgiNrdShape` 声明处
	// （含"承载形状、不是 NRD 库"那条 🔴）。
	"rtgi.nrd_shape",
	// 降噪尾的 **8 枚可热载常数**（`rtgi.denoise` 块，2026-11-17 四枚；P1.5 起第五枚
	// `hitdist_meter_scale` = 命中距离归一化的米刻度，两条消费路 pack/resolve 同一个活值；
	// **P3（2026-11-18）起第六/七枚** `confidence_extra` / `confidence_extra_spec` = 慢历史帽的
	// 置信度加成，diffuse / specular 各一枚，出厂 **0.0** = 帽子逐位等于 `slow_history`；
	// **P4c（2026-11-19）起第八枚** `wet_far_weight` = 湿面空间滤波的**远处平台高度** ∈ [0,1]，
	// 出厂 **0.0** = 远处不滤波 = 逐位锚所在档）。
	// 🔴 表形态块的键口径 =
	// 表名一条 + `表.子键` 各一条（`rtgi.grid` 确立的那条），少一条 = 该子键在未知键 lint 的
	// 射程外（下钻只认键表声明过的点分前缀）。四枚的语义/档位来历/值域 → `RtgiDenoiseTuning`
	// 声明处；解析与拒绝 → `runtime_config_failfast.cppm::readRtgiDenoiseBlock`。
	// ⚠ 本块**不受 `rtgi.nrd_shape` 管辖**：`sigma_luma` 走 à-trous，而它门关也在跑 ⟹
	//   三枚门关逐位锚吃的是这五枚的默认值（改默认值 = 动锚；`hitdist_meter_scale` 与
	//   `sigma_luma` 两枚例外——前者只在两条命中距离消费路上，后者走 à-trous 但出厂 1.0 逐位安全）。
	"rtgi.denoise",
	"rtgi.denoise.slow_history",
	"rtgi.denoise.fast_history",
	"rtgi.denoise.clip_gamma",
	"rtgi.denoise.sigma_luma",
	"rtgi.denoise.hitdist_meter_scale",
	"rtgi.denoise.confidence_extra",
	"rtgi.denoise.confidence_extra_spec",
	// P4c（2026-11-19）第八枚，**可热载**（与上面七枚同一族、同一条写入收口）。它是湿面距离
	// 权重里那条**地板**的高度：`rtgi_wet_weight.x` 的 `max(1 − sm(5,12,·), 本值 ·
	// (1 − sm(12,30,·)))`，公式与 12/30 m 两个端点住 `rtgi_nrd_shape.slang::
	// nrdWetDistanceWeight`（端点**不是**旋钮 = 用户明确要求远处强度只留这一枚键）。
	// ⚠ 它同时是**生效距离**的旋钮：sm 左端 clamp ⟹ 地板在 12 m 之内也是满高，实测 0.25 档从
	//   9.72 m、0.5 档从 8.50 m 起接管（近景 ≤8.33 m 不受影响）。机制与读数 → 声明处那条 🔴。
	// 语义/值域来历 → `RtgiDenoiseTuning::wetFarWeight` 声明处；解析与拒绝 →
	// `readRtgiDenoiseTuning`。⚠ 它与下面三枚 `wet_spec_*` **不同族**：那三枚改图形态、不热载。
	"rtgi.denoise.wet_far_weight",
	// P4d（2026-11-19）第九枚，**可热载**：上面那条地板的**衰减终点**（米，出厂 **30.0**）。
	// 它管**覆盖距离**、`wet_far_weight` 管**平台高度** ⟹ 两枚正交（抬高度会把地板伸到更近，买不到
	// 覆盖；要治 15–30 m 的中景颗粒得推这枚端点）。合法域 **> 12**（= 12 会让 smoothstep 分母为 0），
	// 本块唯一严格下沿；不封顶、不钳制。语义与实测 → `RtgiDenoiseTuning::wetFarEnd`。
	"rtgi.denoise.wet_far_end",
	// P4a（2026-11-19）能力组两枚：键在本块下（"降噪尾的参数"都归这一块），但**不是**那九枚
	// 可热载常数的一部分 —— 它们改图形态，不在热重载白名单里（重启才生效）。
	// 🔴 湿面权重的**阈值**不在这里（它不是旋钮，唯一声明处 = shader 侧的
	//   `rtgi_nrd_shape.slang::nrdWetSpecWeight`）。语义 → `RuntimeConfig::rtgiDenoiseWetSpecFilter`
	//   / `rtgiDenoiseWetSpecStep` 声明处；解析与拒绝 → `readRtgiDenoiseBlock`。
	"rtgi.denoise.wet_spec_filter",
	"rtgi.denoise.wet_spec_step",
	// P4b（2026-11-19）火点抑制档：同样**不是**那九枚可热载常数的一部分（结构档、不热载），
	// 且蕴含 `wet_spec_filter`。阈值/窗口不住在配置里（shader 侧常数）。
	// 语义 → `RuntimeConfig::rtgiDenoiseWetSpecFirefly` 声明处；解析 → `readRtgiDenoiseBlock`。
	"rtgi.denoise.wet_spec_firefly",
	// 真 NRD（descriptor-set vendor）门（默认 false）；蕴含 nrd_shape + restir。
	"rtgi.nrd_external",
	// 自研尾**分通道档**门（P2a，默认 false）；蕴含 nrd_shape + restir、与 nrd_external 互斥。
	// 语义 → `RuntimeConfig::rtgiNrdSplitTail` 声明处；设计 → docs/denoiser_replay_plan.md §4。
	"rtgi.nrd_split_tail",
	// ReSTIR DI 门（Stage 2 = 独立灯 buffer，默认 false；本刀无 shader 消费者）。
	// 语义 → `RuntimeConfig::rtgiDi` 声明处；阶段计划 → docs/restir_di_plan.md。
	"rtgi.di",
	// DI spatial 的 pairwise MIS 档（非默认 mode；默认 false = Basic = 规格 §4.3 的默认档）。
	// 语义 → `RuntimeConfig::rtgiDiPairwise` 声明处。
	"rtgi.di_pairwise",
	// 键 `rtgi.di_visibility_shortcut` 已删除（2026-11-13）：可见性复用/写回整套下线，
	// final 每帧无条件追一根（判决 = scope cut，规格 §9 第 31 行）。如需再引入，走新的自研
	// 判据（理由 → `runtime_config_impl.cppm` 对应注释）。
	// 逐帧 refit TLAS 门（拍板 ⑥ 的一小步，默认 false）。蕴含 enabled && realtime，不满足 =
	// 启动期硬失败。全文 → `RuntimeConfig::rtgiDynamicTlas` 声明处。
	"rtgi.dynamic_tlas",
	// GT 离线参考路径追踪的门（GT 刀 6-A）：嵌在 rtgi.enabled 之内，开 = 额外启用
	// VK_KHR_ray_tracing_pipeline。独立成门的理由 → `RuntimeConfig::rtgiReference` 声明处。
	"rtgi.reference",
	// 🔴 debug-only 门：开 = light.frag 的 GI 项采 `/gt-direct` 的屏幕空间逐像素直接辐照度
	// （2AFC「真 GT 渲染」前置）。默认关 = 出厂 bake 逐位不变。全文 → `RuntimeConfig::rtgiDirectGt`。
	"rtgi.direct_gt",
	// 🔴 验证通道（刀 5b）：开 = 烘焙发射色无视资产、按 instanceIndex%3 循环红/绿/蓝。
	// 用途 = 把"资产没颜色"与"发射色通路坏了"这两个**读数同形**的假设分开；默认关。
	// 全文 → `RuntimeConfig::rtgiGridDebugEmitRgbCycle` 声明处。
	"rtgi.debug_emit_rgb_cycle",
	// 表面探针播种门（RTGI 表面探针阶段 1）：开 = 启动期多跑一条播种 pass 落
	// rtgi_surface_probes.bin（只播种、零消费者）。默认关 = 出厂逐位不变。
	// 全文 → `RuntimeConfig::rtgiSurfaceProbes` 声明处。
	"rtgi.surface_probes",
	// 表面探针消费门（RTGI 表面探针阶段 3）：开 = light/transparent 的 GI 项改从「表面探针 +
	// 最近 K 查找」求值（体探针路径保留为回退）。🔴 无 rtgi.surface_probes = 启动期硬失败
	// （不静默回落）。默认关 = 出厂逐位不变。全文 → `RuntimeConfig::rtgiSurfaceProbesConsume`。
	"rtgi.surface_probes_consume",
	// AO 通道选路（2026-11-06 双通道重构，取代上一刀的 `rtao.enabled` 布尔）：两档各是一条**完整
	// 通道**（pass 身份 + 管线条目 + SPV + 施加点），不是一个 pass 的两个 SPV 变体。默认 "ssao"
	// = 四枚截图锚逐位不变；未知值 = 解析期硬失败；"rtao" **蕴含** rtgi.enabled（判点在装配层）。
	// 全文 → `AoMode` / `RuntimeConfig::aoMode`。
	"ao.mode",
	// GI 来源选路（DDGI 移植 M1-A）：两档互斥（"sh9" = 出厂 3D SH9 探针场 / "ddgi" = 世界空间
	// 探针网格）。默认 "sh9" = 四枚截图锚逐位不变；未知值 = 解析期硬失败；选路在装配期 ⟹ 改它
	// 要走重启。⚠ M1-A 本键**零消费者**（只落地地基，不接 pass），全文 → `GiSource` 声明处。
	"rtgi.gi_source",
	// rtgi.grid = 刀 5 的网格参数子表。**表名本身入表**（表形态块的键 = 表名一条 +
	// `表.子键` 各一条）；子键入表 ⟹ 下钻两层的 present 采集能抓 `rtgi.grid` 内
	// 拼错的键（collectPresentKeys 头注释）。
	"rtgi.grid",
	"rtgi.grid.aabb_min",
	"rtgi.grid.aabb_max",
	"rtgi.grid.res",
	"rtgi.grid.rays_per_probe",
	"show_after",
	"present_mode",
	"ui_font",
	"ui_font_size",
};

/**
 * 键表是否声明了 `块.` 前缀的点分键（= 该块是**固定字段块**，可下钻；债-129 第三刀）。
 * 开放 map 段（scene 的 deferred_styles：子键是用户自起的材质名，键表里没有）
 * 键表只有裸表名 ⟹ false ⟹ 不钻——「护栏喊错一次，以后所有 warn 都没人信」，规则
 * 自配置：键表没声明 `deferred_styles.` 就不报 `deferred_styles.xxx`。
 * @param block 候选块名（**可以是两层的**，如 `rtgi.grid` / `rtgi.denoise`）
 *
 * 🔴 **判据是「有没有以 `块.` 打头的键」，不是「第一个点号之前等于块名」**（2026-11-17 修）：
 * 旧写法对**两层**块名恒假 —— `declaresNestedKeys("rtgi.grid")` 时键表里那条
 * `rtgi.grid.aabb_min` 的第一个点号前缀是 `rtgi` 而不是 `rtgi.grid` ⟹ 永不返回 true ⟹
 * `collectPresentLevel` 里"再钻一层记 `块.子键.孙键`"那段（注释里明写着 `rtgi.grid` 是第一个
 * 孙子级固定字段块）**从未执行过**。现场：把 `rtgi.grid` 里任何一行拼错，lint 一声不响。
 * 本刀新增 `rtgi.denoise` 时给"块内拼错的键必须出 warn"写了一条阳性锚点，它红出来才抓到这条。
 * 改成前缀匹配后，一层块的行为逐字不变（`"rtgi"` 对 `rtgi.` 前缀仍命中），只有两层块从
 * "永不钻"变成"按深度上限钻"——即那条早已写在注释里的口径**真的生效**了。
 */
bool declaresNestedKeys(std::string_view block) {
	const std::string prefix = std::string{block} + '.';
	for (const auto& k : kRuntimeKeys)
		if (k.rfind(prefix, 0) == 0)
			return true;
	return false;
}

/**
 * 单键已知判据（lintUnknownRuntimeKeys 的判据本体，债-11 + 债-129 第三刀）：
 * **含 `.`** 的键（下钻采集的 `块.子键`）🔴 必须是键表的**精确成员**——块内拼错不再被
 * 顶层前缀判据吞掉；**不含 `.`** 的键（顶层名）保持原判据——键表任一键名的「`.` 前缀」
 * 等于它即已知（表名 = 前缀命中，不喊）。抽成函数是认知复杂度红线（先例 applyAaKey）。
 * @param key present 里的键名
 */
bool isKnownRuntimeKey(std::string_view key) {
	const bool dotted = key.find('.') != std::string::npos;
	for (const auto& k : kRuntimeKeys) {
		const bool hit = dotted ? (k == key)                      // 点分名 = 精确成员
		                        : (k.substr(0, k.find('.')) == key);  // 无 `.` 时 = 全名比对
		if (hit)
			return true;
	}
	return false;
}


}  // namespace

/**
 * 一层子键采集（collectPresentKeys 的循环体，拆出守认知复杂度红线）：字符串子键记
 * `块.子键`；若该子键**自身是表**且键表声明了 `块.子键.` 前缀（= 它也是固定字段块，
 * 刀 5 的 `rtgi.grid` 是第一个孙子级块）→ 再钻一层记 `块.子键.孙键`。深度上限 2；
 * 数字子键（headless_size/win_size 的 [1][2]）不是字符串 ⟹ 天然不贡献。
 * @param block 已带点分前缀的块名（顶层 = 裸名，二层 = `父.子`）
 * @param sub 本层表
 * @param depth 剩余可钻深度（顶层调用 = 2）
 */
static void collectPresentLevel(const std::string& block, const LuaTable& sub,
	RuntimeKeyTrace& trace, int depth) {
	for (auto&& child : sub.entries()) {
		std::optional<std::string> ck = child.first.asString();
		if (!ck)
			continue;
		const std::string dotted = fmt::format("{}.{}", block, *ck);
		trace.present.push_back(dotted);
		if (depth <= 1 || !declaresNestedKeys(dotted)
			|| child.second.get_type() != LuaType::Table)
			continue;
		collectPresentLevel(dotted, asTable(child.second), trace, depth - 1);
	}
}

/**
 * 「文件里实际出现的键」采集（diagnostics 的 collectPresentKeys 同构，未知键 lint
 * 的输入；present 来自文件本体不来自读取动作）。顶层键照旧记；债-129 第三刀：键表声明了
 * `块.` 点分前缀的块**下钻**，子键以 `块.子键` 追加——块内拼错的键此前完全静默
 * （拍板 A「meshlet.enable 改名 28 处」的硬前置护栏，旧名按拍板原文引）。刀 5 起下钻
 * 深度上限 = 2（`rtgi.grid` = 第一个孙子级固定字段块；既有块没有"声明了点分子的表值子键"
 * ⟹ 它们的采集逐键不变）。数组形子表（headless_size 的 [1][2]）子键是数字不是字符串键
 * ⟹ 天然不贡献；非表值跳过。
 * @param root 配置根表
 * @param trace 键轨迹（present 追加目标）
 */
export void collectPresentKeys(const LuaTable& root, RuntimeKeyTrace& trace) {
	for (auto&& kv : root.entries()) {
		std::optional<std::string> k = kv.first.asString();
		if (!k)
			continue;
		trace.present.push_back(*k);
		if (!declaresNestedKeys(*k) || kv.second.get_type() != LuaType::Table)
			continue;
		collectPresentLevel(*k, asTable(kv.second), trace, 2);
	}
}

/**
 * 未知键 lint（lintUnknownDiagnosticsKeys 同判据，债-11 + 债-129 第三刀）：present 里
 * 每个键过 isKnownRuntimeKey（顶层 = 前缀判据、点分名 = 精确成员，判据本体见该函数）。
 * 判据来自键表本身（= 解析器键名真相源），不另立名单——覆盖率护栏（测试）保证键表 ⊥
 * 解析器不会漂移，本函数因此只需查一张表。
 * @param trace 解析期键轨迹
 */
export void lintUnknownRuntimeKeys(const RuntimeKeyTrace& trace) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownRuntimeKey(key))
			logger->warn("runtime: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/** runtimeConfigKnownKeys 定义（接口注释见 runtime_config.cppm）。 */
std::vector<std::string> runtimeConfigKnownKeys() {
	std::vector<std::string> keys;
	keys.reserve(std::size(kRuntimeKeys));
	for (const auto& k : kRuntimeKeys)
		keys.emplace_back(k);
	return keys;
}

}  // namespace RGL
