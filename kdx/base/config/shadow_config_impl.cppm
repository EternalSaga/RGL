module;
module shadow_config:impl;
import kdxfmt;

import shadow_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :policy;        // point_shadow_policy 的解析/校验分区（拆的判据见该文件头）
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）
import kdxlogger;
import vkerror;
import lua_config;
import lua_roles_generated;

namespace Knodax {

/**
 * shadowFormPlan 定义（接口注释见 shadow_config.cppm）：**形态决策表的唯一实现体**
 * （docs/shadow_routes_plan.md §2 红线 4——表只住这里，文档与注释都不抄映射）。
 *
 * 逐条与改造前的消费点判据等价：
 * - `drawAtlas` = 旧 `diagnostics().shadowPass`：none 之外三档都要图首画投影体（pcss/evssm
 *   的软影全部建立在同一张 CSM 图集上，旧世界它们也必然与 shadow_pass=true 同开）。
 * - `spvSuffix` = 旧 `softShadowVariantSpec` 的「shadowEvssm 优先、shadowPcss 次之」让位链。
 *   枚举下两门同开表达不出来 ⟹ 让位链不是被修好，是被**消掉**（本函数没有优先级分支）。
 * - `buildEvssmMoments` = 旧 `shadowEvssm && shadowPass`：枚举下 mode==evssm 天然蕴含
 *   drawAtlas，故不必再掺第二个判据（与旧判据逐档等价）。
 * - `consumeIzbMask` = 旧 `izbShadow` **单独一个判据**：⚠ 刻意不掺 drawAtlas——IZB 的构造
 *   判据今天就只有 izbShadow（`IzbShadow::recordFrame` 无条件跑清零是债-32 的收口，掺了
 *   就把它拆了）。「izb × mode=none 必然一帧阴影也不产」是 gate_lint 的 error，不是这里的
 *   运行期早退——两者判据同形但职责不同（lint 喊人，运行期不改形态）。
 *
 * @param cfg 阴影配置（返回值引用其调参块，见接口生命周期条）
 * @return 本形态的四件事 + 本档调参
 */
ShadowFormPlan shadowFormPlan(const ShadowConfig& cfg, ShadowMode mode) {
	std::string_view suffix;
	switch (mode) {  // S3d：变体来自解析结果，不再读 cfg.mode（一参重载才读它）
		case ShadowMode::none: break;  // 原版 SPV（门关红线：零后缀 = 零变体）
		case ShadowMode::csm: break;   // 同上：CSM 就是原版 4 抽头 PCF
		case ShadowMode::pcss: suffix = "_PCSS_SOFT"; break;
		case ShadowMode::evssm: suffix = "_EVSSM_SOFT"; break;
	}
	return ShadowFormPlan{
		.drawAtlas = mode != ShadowMode::none,
		.spvSuffix = suffix,
		.buildEvssmMoments = mode == ShadowMode::evssm,
		.consumeIzbMask = cfg.izb,
		// 债-178 接触阴影：**直通**，刻意**不**掺 drawAtlas。理由逐字同上面 consumeIzbMask
		// 那一条（IZB 的构造判据今天就只有 izbShadow，掺了就把它拆的东西重新立一遍）。
		// ⚠ 与 IZB 有一处**不同**：IZB 是阴影图**自己**的近场替身（mode=none 时它确实无意义，
		// 那条 error 由 gate_lint 喊），而接触阴影是一条**独立的光照遮挡源**——mode=none 时
		// 阴影图不画，但太阳还在照，接触那一圈**照样缺**。所以这里不判 mode，也不该让
		// gate_lint 拿 izb 那条 error 的形去报它。
		.contactShadow = cfg.contactShadow,
		// 前向点光硬阴影：**直通**（同 contactShadow，不掺 mode/drawAtlas）。它在 shadeLights
		// 的点光分支施加，与 CSM 那条软影轴、contact shadow 那条定向光轴三者互不覆盖。
		.pointShadows = cfg.pointShadows,
	};
}

/** 一参重载（测试/兼容）：cfg 自带 mode，等价于纯函数的显式两参形态。 */
ShadowFormPlan shadowFormPlan(const ShadowConfig& cfg) {
	return shadowFormPlan(cfg, cfg.mode);
}

/**
 * shadowConfig 定义：单例存储（进程级，main setShadowConfig 一次，此后只读）。
 * 默认构造 = 交付形态（mode=csm、izb=false，2026-10-10 换红线）⟹ 未接线的调用方（如
 * `just test` 里不加载配置的用例）拿到的就是出厂形态，与改造前 `diagnostics()` 的旧字段
 * 默认值同形。
 */
ShadowConfig& shadowConfig() {
	static ShadowConfig instance;
	return instance;
}

/**
 * 进程级装配变体的**函数内静态**（与 shadowConfig() 同一范式）：main 在 ShaderRegistry
 * 之前写一次，之后所有消费点只读；不构成场景状态，也不需要进 baseline。
 */
std::optional<ShadowMode>& resolvedShadowModeStorage() {
	static std::optional<ShadowMode> value;
	return value;
}

/** setShadowConfig 定义：整体赋值到单例，同时清掉旧解析变体（换配置 = 旧解析失效）。 */
void setShadowConfig(const ShadowConfig& cfg) {
	shadowConfig() = cfg;
	resolvedShadowModeStorage().reset();  // 换配置 = 旧解析失效
}

/** setResolvedShadowMode 定义（声明见主接口）。 */
void setResolvedShadowMode(ShadowMode mode) { resolvedShadowModeStorage() = mode; }

/** resolvedShadowMode 定义（声明见主接口）。 */
std::optional<ShadowMode> resolvedShadowMode() { return resolvedShadowModeStorage(); }

/** 装配消费点唯一入口（声明见主接口）：已设置用解析值，未设置回落 cfg.mode。 */
ShadowFormPlan activeShadowFormPlan() {
	const ShadowConfig& cfg = shadowConfig();
	return shadowFormPlan(cfg, resolvedShadowMode().value_or(cfg.mode));
}

/**
 * shadowModeName 定义：四态 ↔ `mode` 配置名的唯一映射（回显与告警共用）。
 * 与 parseShadowMode 的解析表**必须同集合**——tests/test_scene_config.cppm 的
 * 「回显 = 配置名」往返断言钉住这一层（改一边就红）。
 * @param mode 阴影路线
 * @return 配置名
 */
const char* shadowModeName(ShadowMode mode) {
	switch (mode) {
		case ShadowMode::none: return "none";
		case ShadowMode::csm: return "csm";
		case ShadowMode::pcss: return "pcss";
		case ShadowMode::evssm: return "evssm";
	}
	return "?";  // 不可达（枚举穷尽）；写出来只为不调用 UB 兜底路径的 printf 风格断言
}

/**
 * parseShadowMode 定义（接口注释见 shadow_config.cppm）。合法值清单与 shadowModeName
 * 同集合；未知值 fail-fast 的理由（静默回落 = "你以为在测 EVSSM 其实跑的是 CSM"）
 * → `ShadowMode` 注释（`cull_replay` 的同一条纪律）。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed
 */
std::expected<ShadowMode, Error> parseShadowMode(std::string_view name) {
	if (name == "none")
		return ShadowMode::none;
	if (name == "csm")
		return ShadowMode::csm;
	if (name == "pcss")
		return ShadowMode::pcss;
	if (name == "evssm")
		return ShadowMode::evssm;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("mode must be \"none\", \"csm\", \"pcss\" or \"evssm\", got \"{}\"", name)});
}

/**
 * contactShadowModeName 定义：三态 ↔ `contact_shadow` 配置名的唯一映射（回显与告警共用）。
 * 与 parseContactShadowMode 的解析表**必须同集合**——tests/test_scene_config.cppm 的
 * 「回显 = 配置名」往返断言钉住这一层（改一边就红）。
 * @param mode 接触阴影档位
 * @return 配置名
 */
const char* contactShadowModeName(ContactShadowMode mode) {
	switch (mode) {
		case ContactShadowMode::off: return "off";
		case ContactShadowMode::screenSpace: return "ss";
		case ContactShadowMode::rayTraced: return "rt";
	}
	return "?";  // 不可达（枚举穷尽）；写出来只为不调用 UB 兜底路径的 printf 风格断言
}

/**
 * parseContactShadowMode 定义（接口注释见 shadow_config.cppm）。合法值清单与
 * contactShadowModeName 同集合；未知值 fail-fast 的理由（静默回落 = 「你以为在测 ss 其实跑的是
 * rt」，而两档的画面差别正是本刀要量的东西）→ `ContactShadowMode` 注释。
 * @param name 配置里的字符串值
 * @return 枚举值；非法串返回 ConfigLoadFailed
 */
std::expected<ContactShadowMode, Error> parseContactShadowMode(std::string_view name) {
	if (name == "off")
		return ContactShadowMode::off;
	if (name == "ss")
		return ContactShadowMode::screenSpace;
	// 🔴 `"rt"` 是**有效档**（2026-11-07 恢复）。它一度被改名成 `"rt-experimental"` 并显式拒绝
	// 旧名，理由是「实测把接触阴影加在向阳侧，物理方向错误，根因挂债-186 的 TLAS/BLAS 几何」——
	// **那个归因是错的**。真根因 = `RtgiGridTuning::rtOrigin` 只在 `surface_probes_consume` 门开时
	// 才被赋值，出厂态是零值哨兵 ⟹ scene data 的 `rtgiGridShift` 退化成渲染原点 ⟹ 射线原点偏一整枚
	// RT 原点（用户机位 2 偏 2.4 m、旧机位偏 4.5 m）。修好后（债-187）向阳侧暗块归零、旧机位从
	// 0 命中变成命中正确实例。BLAS/TLAS 几何与光栅逐字段核对通过（1591/1591），不是它坏的。
	// 读数与因果 A/B → `docs/contact_shadow_plan.md` §7.2b。
	if (name == "rt")
		return ContactShadowMode::rayTraced;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("contact_shadow must be \"off\", \"ss\" or \"rt\", got \"{}\"",
			name)});
}

/**
 * pointShadowModeName 定义：五态 ↔ `point_shadows` 配置名的唯一映射（回显/报错共用）。
 * 与 parsePointShadowMode 同集合——tests/test_scene_config.cppm 的往返断言钉住这一层。
 */
const char* pointShadowModeName(PointShadowMode mode) {
	switch (mode) {
		case PointShadowMode::off: return "off";
		case PointShadowMode::rt: return "rt";
		case PointShadowMode::rtSsp: return "rt_ssp";
		case PointShadowMode::evssm: return "evssm";
		case PointShadowMode::hybrid: return "hybrid";
	}
	return "?";  // 不可达（枚举穷尽）
}

/**
 * parsePointShadowMode 定义（接口注释见 shadow_config.cppm）。合法值清单与
 * pointShadowModeName 同集合；未知值 fail-fast 的理由同 ContactShadowMode——静默回落会让
 * 「你以为在测点光阴影，其实跑的是无阴影」，而画面差别正是本刀要量的东西。
 */
std::expected<PointShadowMode, Error> parsePointShadowMode(std::string_view name) {
	if (name == "off")
		return PointShadowMode::off;
	if (name == "rt")
		return PointShadowMode::rt;
	if (name == "rt_ssp")
		return PointShadowMode::rtSsp;
	if (name == "evssm")
		return PointShadowMode::evssm;
	if (name == "hybrid")
		return PointShadowMode::hybrid;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("point_shadows must be \"off\", \"rt\", \"rt_ssp\", \"evssm\" or \"hybrid\", got \"{}\"",
			name)});
}

/** pointShadowBackendName / parsePointShadowBackend / pointShadowLayerMetricName /
 * parsePointShadowLayerMetric 定义在 :policy 分区（策略契约面与策略解析同单元）。 */

namespace {

/**
 * 软影调参块读取（pcss / evssm 两段共用；缺表 = 全默认）。三个数值键**总是**记入键
 * 轨迹（解析器全量问一遍 = 回显覆盖率护栏的输入，同 diagnostics 标量门的做法）；
 * clamp 口径沿用旧 `pcss_*` 三键（sun [0,5]、两半径 [1,64]）。
 * @param root 配置根表
 * @param table 子表名（"pcss" / "evssm"，键轨迹拼写 `表名.字段`）
 * @param into 写入目标（ShadowConfig 的对应调参块）
 * @param trace 键轨迹
 */
void applyTuningBlock(const LuaTable& root, std::string_view table, ShadowTuning& into,
	ShadowKeyTrace& trace) {
	const LuaTable block = root.getTable(table);
	auto readF64 = [&](const char* key, double def) {
		trace.read.push_back(fmt::format("{}.{}", table, key));
		if (!block.valid())
			return def;
		std::optional<double> v = block[key].asDouble();
		return v ? *v : def;
	};
	into.sunDegrees = std::clamp(readF64("sun_degrees", into.sunDegrees), 0.0, 5.0);
	into.searchRadius = std::clamp(readF64("search_radius", into.searchRadius), 1.0, 64.0);
	into.maxPenumbra = std::clamp(readF64("max_penumbra", into.maxPenumbra), 1.0, 64.0);
	// 核宽下限（批 N6d）：**0 = 不设下限**（回退到"半影多窄就多窄" = 单纹素比较的形态）
	into.minFootprintTexels = std::clamp(readF64("min_footprint_texels", into.minFootprintTexels), 0.0, 64.0);
}

/**
 * CSM 档调参块读取（configs/shadow.lua 的 `csm`；缺表/缺键 = 全默认）。形态与
 * `applyTuningBlock` 同构：键轨迹**总是**记 `csm.slope_bias` / `csm.force_cascade`（回显
 * 覆盖率护栏的输入），值 clamp [0, 64]（防手滑，与 pcss 两半径的 clamp 口径同形。量程上限
 * 不是实测出来的档：offset = m·dZ/dpixel 对 m 单调，出厂 16 已在"抬掠射面自遮"这个方向上走得
 * 很远，64 只是给"手滑多写一个 0"留的闸门，不代表 64 处有什么语义）。
 * `force_cascade` 的 clamp [-1, 7] 同理：-1 = 关（出厂），0..3 是现有 4 级级联的射程，
 * 上限 7 **不代表 7 处有语义**——它是"手滑多写一个 0"的闸门（与 slope_bias 的 64 同性质），
 * 真正的射程判定在消费函数 `forceShadowCascadeSplits`（force >= count 原样返回）。
 * @param root 配置根表
 * @param into 写入目标（ShadowConfig::csm）
 * @param trace 键轨迹
 */
void applyCsmBlock(const LuaTable& root, ShadowCsmTuning& into, ShadowKeyTrace& trace) {
	trace.read.emplace_back("csm.slope_bias");
	trace.read.emplace_back("csm.force_cascade");
	const LuaTable block = root.getTable("csm");
	if (!block.valid())
		return;
	std::optional<double> v = block["slope_bias"].asDouble();
	into.slopeBias = std::clamp(v ? *v : into.slopeBias, 0.0, 64.0);
	// 缺键回落**当前值**（= 结构体默认 -1），与 slope_bias 同一写法。🔴 本键**必须**保持
	// `f ? *f : …` 而不是真值判据 `f && *f`：0 是合法档（钉到第 0 级），写成后者会把"钉级 0"
	// 静默读成"关"——量具最要紧的那一臂（级 0 vs 级 3 差分）会退化成"关 vs 级 3"，而日志里
	// 两臂的回显都写着各自被写进的值，看不出来。判据 = tests/test_scene_config.cppm 的
	// 「0 不被吞」断言。
	std::optional<double> f = block["force_cascade"].asDouble();
	into.forceCascade = static_cast<int>(
		std::clamp(f ? *f : static_cast<double>(into.forceCascade), -1.0, 7.0));
}

/**
 * 子表存在性 + 类型闸门：键存在但不是表 = 配置笔误，**报错不静默回落**（本项目最怕
 * 的失效形态 = 「配置写了、什么都没发生」）。
 * @param root 配置根表
 * @param name 子表名（错误信息用）
 * @return 合法（含缺键）= nullopt；有值 = 错误消息
 */
std::optional<std::string> checkTableOrAbsent(const LuaTable& root, std::string_view name) {
	const LuaValue o = root[name];
	if (!o.valid())
		return std::nullopt;
	if (o.get_type() == LuaType::Table)
		return std::nullopt;
	return fmt::format("{} must be a table, got {}", name, luaTypeName(o.get_type()));
}

/**
 * `izb` 正交修饰读取：**只收子表形态**（债-129 第三刀护栏照出扁平布尔 = 「扁平键双读
 * 兼容 = 两个真相源」红线的活体违反，2026-10-17 主 agent 裁硬切；docs/shadow_routes_plan.md
 * §2 的布尔形状与 N6a 收编的子表形态不再并存）：
 *   `izb = { on = true, grid = 512, dump_frame = 0 }` = 三键各可选回落默认。
 * 扁平布尔与其他非表类型 = 报错（不静默）。grid clamp [64, 2048]、dump_frame 负数 = 0
 * （沿用旧键口径）。
 * @param root 配置根表
 * @param cfg 写入目标（izb / izbGrid / izbDumpFrame）
 * @param trace 键轨迹（izb.on / izb.grid / izb.dump_frame 总是记录）
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> applyIzbKey(const LuaTable& root, ShadowConfig& cfg,
	ShadowKeyTrace& trace) {
	trace.read.emplace_back("izb.on");
	trace.read.emplace_back("izb.grid");
	trace.read.emplace_back("izb.dump_frame");
	const LuaValue o = root["izb"];
	if (!o.valid())
		return std::nullopt;
	if (o.get_type() != LuaType::Table)
		return fmt::format("izb must be a table {{ on, grid, dump_frame }}, got {}",
			luaTypeName(o.get_type()));
	const LuaTable t = asTable(o);
	if (std::optional<bool> on = t["on"].asBool())
		cfg.izb = *on;
	std::optional<double> grid = t["grid"].asDouble();
	cfg.izbGrid = static_cast<uint32_t>(std::clamp<int64_t>(
		static_cast<int64_t>(grid ? *grid : cfg.izbGrid), 64, 2048));
	std::optional<double> dump = t["dump_frame"].asDouble();
	cfg.izbDumpFrame = static_cast<uint32_t>(
		std::max<int64_t>(0, static_cast<int64_t>(dump.value_or(0))));
	return std::nullopt;
}

/**
 * 顶层 `contact_shadow` 读取（债-178 接触阴影，2026-11-07 三档化）：**只收字符串**，
 * 其他类型 = 报错不静默回落（与 `applyIzbKey` / `checkTableOrAbsent` 同一族类型闸门），
 * 合法值集合由 `parseContactShadowMode` 单点持有（未知值 fail-fast，理由 → `ContactShadowMode`）。
 *
 * 🔴 为什么不用 `LuaValue::asString()` 直读（`mode` 那一行的写法）：那条路径对**非字符串**
 * 值返回 nullopt（宽松回落），`contact_shadow = true` 会被当成缺键而**不报错**；
 * 而本键刚从布尔换成枚举，**旧配置文件里就躺着 `contact_shadow = false` 这种活体**——布尔必须
 * 明确拒掉并点名新写法，让「改了代码没改配置」以启动失败出声，而不是静默变成「关」（关恰好是
 * 默认值，静默回落会让一个已经配好接触阴影的目录看起来一切正常）。键轨迹**总是**记
 * `contact_shadow`（回显覆盖率护栏的输入）。
 * @param root 配置根表
 * @param cfg 写入目标（contactShadow）
 * @param trace 键轨迹
 * @return 合法（含缺键）= nullopt；有值 = 错误消息
 */
std::optional<std::string> applyContactShadowKey(const LuaTable& root, ShadowConfig& cfg,
	ShadowKeyTrace& trace) {
	trace.read.emplace_back("contact_shadow");
	const LuaValue o = root["contact_shadow"];
	if (!o.valid())
		return std::nullopt;
	if (o.get_type() == LuaType::Boolean)
		return std::string(
			"contact_shadow 现在是档位字符串 \"off\" / \"ss\" / \"rt\"（不再是布尔）；"
			"旧的 true 请写 \"rt\" 或 \"ss\"，旧的 false 请写 \"off\" 或整行删掉");
	if (o.get_type() != LuaType::String)
		return fmt::format("contact_shadow must be a string \"off\", \"ss\" or \"rt\", got {}",
			luaTypeName(o.get_type()));
	const std::optional<std::string> text = o.asString();
	auto mode = parseContactShadowMode(text.value_or(std::string{}));
	if (!mode)
		return mode.error().message;
	cfg.contactShadow = *mode;
	return std::nullopt;
}

/**
 * 顶层 `point_shadows` 读取（前向点光阴影，五档 off/rt/rt_ssp/evssm/hybrid）：**只收字符串**，
 * 布尔/数字/表都报错并点名合法值（与 applyContactShadowKey 同一族类型闸门）。为什么不用
 * `asString()` 宽松直读：`point_shadows = true` 会被当成缺键静默回落成 off，而代码默认已是
 * off——一个写了门却什么都没接的配置目录看起来一切正常，正是本仓最怕的失效形态。键轨迹恒记
 * `point_shadows`（回显覆盖率护栏的输入）。
 */
std::optional<std::string> applyPointShadowKey(const LuaTable& root, ShadowConfig& cfg,
	ShadowKeyTrace& trace) {
	trace.read.emplace_back("point_shadows");
	const LuaValue o = root["point_shadows"];
	if (!o.valid())
		return std::nullopt;
	if (o.get_type() == LuaType::Boolean)
		return std::string(
			"point_shadows 是档位字符串 \"off\" / \"rt\" / \"rt_ssp\" / \"evssm\" / \"hybrid\""
			"（不是布尔）；旧的 true 请写 \"rt\"，旧的 false 请写 \"off\" 或整行删掉");
	if (o.get_type() != LuaType::String)
		return fmt::format(
			"point_shadows must be a string \"off\", \"rt\", \"rt_ssp\", \"evssm\" or \"hybrid\", got {}",
			luaTypeName(o.get_type()));
	const std::optional<std::string> text = o.asString();
	auto mode = parsePointShadowMode(text.value_or(std::string{}));
	if (!mode)
		return mode.error().message;
	cfg.pointShadows = *mode;
	return std::nullopt;
}

// ———— 门回显（kGateEcho 同派生化，git:docs/archive/gate_lint_plan.md §3-B）————

/** 回显表条目：lua 键名 + 取值器（非捕获 lambda → 函数指针，格式化用 fmt）。 */
struct ShadowGateEcho {
	std::string_view key;
	std::string (*value)(const ShadowConfig& cfg);
};

/**
 * 门回显表 = 「阴影门 ↔ lua 键名 ↔ 怎么打印」的单一真相源（diagnostics 的 kGateEcho
 * 同构）：**加门 = 加一行**，回显与 shadowConfigEchoKeys() 自动跟上；忘加的人被
 * tests/test_scene_config.cppm 的覆盖率护栏拦下。`csm.slope_bias` 取代了批 N6a 定案形状里
 * 的预留空块条目（当时 `csm` 无调参键、回显恒 "reserved"）——本表从此**只有真键**，
 * 没有"占位行"。
 */
// ⚠ **原生数组**（尺寸自动推导），不是 `std::array<T, N>`：N 写错时 std::array 不报错，
// 而是把剩余元素**零填充** ⟹ 空键名 + **空调用 std::function = SIGSEGV**（实测踩过：删两个
// 调参键忘改 N，症状是测试段错误而不是编译错，排查成本远高于本行注释）。
const ShadowGateEcho kShadowEcho[]{
	{"mode", [](const ShadowConfig& c) { return std::string(shadowModeName(c.mode)); }},
	{"izb.on", [](const ShadowConfig& c) { return fmt::format("{}", c.izb); }},
	{"izb.grid", [](const ShadowConfig& c) { return fmt::format("{}", c.izbGrid); }},
	{"izb.dump_frame", [](const ShadowConfig& c) { return fmt::format("{}", c.izbDumpFrame); }},
	// 债-178 接触阴影（顶层三档枚举）。加这一行同时拿到三件事：回显差集自动带出、未知键护栏认得它、
	// 覆盖率护栏要求解析器读过它（漏记者被 tests 的覆盖率断言拦下）。
	{"contact_shadow",
		[](const ShadowConfig& c) { return std::string(contactShadowModeName(c.contactShadow)); }},
	// 前向点光硬阴影（顶层两档枚举）：一行同时拿到回显差集、未知键识别、覆盖率护栏。
	{"point_shadows",
		[](const ShadowConfig& c) { return std::string(pointShadowModeName(c.pointShadows)); }},
	{"csm.slope_bias", [](const ShadowConfig& c) { return fmt::format("{}", c.csm.slopeBias); }},
	{"csm.force_cascade", [](const ShadowConfig& c) { return fmt::format("{}", c.csm.forceCascade); }},
	{"pcss.sun_degrees", [](const ShadowConfig& c) { return fmt::format("{}", c.pcss.sunDegrees); }},
	{"pcss.search_radius", [](const ShadowConfig& c) { return fmt::format("{}", c.pcss.searchRadius); }},
	{"pcss.max_penumbra", [](const ShadowConfig& c) { return fmt::format("{}", c.pcss.maxPenumbra); }},
	{"pcss.min_footprint_texels",
		[](const ShadowConfig& c) { return fmt::format("{}", c.pcss.minFootprintTexels); }},
	{"evssm.sun_degrees", [](const ShadowConfig& c) { return fmt::format("{}", c.evssm.sunDegrees); }},
	{"evssm.search_radius", [](const ShadowConfig& c) { return fmt::format("{}", c.evssm.searchRadius); }},
	{"evssm.max_penumbra", [](const ShadowConfig& c) { return fmt::format("{}", c.evssm.maxPenumbra); }},
	{"evssm.min_footprint_texels",
		[](const ShadowConfig& c) { return fmt::format("{}", c.evssm.minFootprintTexels); }},
	// 点光策略块（Phase 1a）：11 枚键一行一枚——回显差集、未知键识别、覆盖率护栏自动跟上。
	{"point_shadow_policy.backend_near", [](const ShadowConfig& c) { return std::string(pointShadowBackendName(c.pointShadowPolicy.nearBackend)); }},
	{"point_shadow_policy.backend_far", [](const ShadowConfig& c) { return std::string(pointShadowBackendName(c.pointShadowPolicy.farBackend)); }},
	{"point_shadow_policy.layer_metric", [](const ShadowConfig& c) { return std::string(pointShadowLayerMetricName(c.pointShadowPolicy.layerMetric)); }},
	{"point_shadow_policy.near_distance", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.nearDistance); }},
	{"point_shadow_policy.near_ssp", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.nearSsp); }},
	{"point_shadow_policy.evssm_max_lights", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.evssmMaxLights); }},
	{"point_shadow_policy.evssm_face_resolution", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.evssmFaceResolution); }},
	{"point_shadow_policy.evssm_exponent", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.evssmExponent); }},
	{"point_shadow_policy.evssm_search_radius", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.evssmSearchRadius); }},
	{"point_shadow_policy.evssm_max_penumbra", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.evssmMaxPenumbra); }},
	// overrides 是开放数组：回显只报条数（元素内部不在键空间里；未知键 lint 只下钻一层）。
	{"point_shadow_policy.overrides", [](const ShadowConfig& c) { return fmt::format("{}", c.pointShadowPolicy.overrides.size()); }},
};

/**
 * 回显表是否声明了 `块.` 前缀的点分键（= 该块是**固定字段块**，可下钻；债-129 第三刀，
 * runtime_config_impl 同构）。izb 块的 `on` 子键自硬切起**就是**回显成员（回显/门名 =
 * `izb.on`，扁平布尔双读已删——「扁平键双读 = 两个真相源」红线的活体违反，2026-10-17
 * 主 agent 裁）。csm/pcss/evssm 三块各有点分成员 ⟹ 都钻（批 N6a 时代 `csm` 是预留空块、
 * 无 `csm.` 声明故不钻，那扇"写了不认识的子键也不报错"的门随第一枚键落地一起关上）。
 * 已知存量：`scene.lua`
 * 的 `taa.enabled`（键随批 14.6 已删，env_band / nm_rig 两靶残留）会被本护栏 warn——
 * 已知存量，待裁决，见 git:docs/archive/配置正交性_plan.md；为凑「存量零告警」删靶或改 `aa` 是禁手。
 * @param block 顶层键名（候选块名）
 */
bool declaresNestedKeys(std::string_view block) {
	for (const auto& e : kShadowEcho) {
		const auto dot = e.key.find('.');
		if (dot != std::string_view::npos && e.key.substr(0, dot) == block)
			return true;
	}
	return false;
}

/**
 * 单键已知判据（lintUnknownShadowKeys 的判据本体，债-129 第三刀）：**含 `.`** 的键
 * （下钻采集的 `块.子键`）🔴 必须是回显表的**精确成员**；**不含 `.`** 的键保持原判据
 * （回显表任一键名的「`.` 前缀」等于它即已知）。抽成函数是认知复杂度红线（先例 applyAaKey）。
 * @param key present 里的键名
 */
bool isKnownShadowKey(std::string_view key) {
	const bool dotted = key.find('.') != std::string::npos;
	for (const auto& e : kShadowEcho) {
		const bool hit = dotted
			? (e.key == key)                               // 点分名 = 精确成员
			: (e.key.substr(0, e.key.find('.')) == key);   // 无 `.` 时 = 全名比对
		if (hit)
			return true;
	}
	return false;
}

/**
 * 未知键 lint（lintUnknownDiagnosticsKeys 同判据 + 债-129 第三刀）：present 里每个键过
 * isKnownShadowKey（顶层 = 前缀判据、点分名 = 精确成员，判据本体见该函数）。判据来自
 * 回显表本身，不另立名单。
 * @param trace 解析期键轨迹
 */
void lintUnknownShadowKeys(const ShadowKeyTrace& trace) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownShadowKey(key))
			logger->warn("shadow: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/**
 * 「文件里实际出现的键」采集（diagnostics 同构；未知键 lint 的输入）。顶层键照旧记；
 * 债-129 第三刀：回显表声明了 `块.` 点分前缀的块（izb/csm/pcss/evssm）**下钻一层**，
 * 子键以 `块.子键` 追加；非表值不钻（izb 扁平布尔由 applyIzbKey 的类型闸门报错）、
 * 无点分成员的块不钻（判据见 declaresNestedKeys）。
 * @param root 配置根表
 * @param trace 键轨迹（present 追加目标）
 */
void collectPresentKeys(const LuaTable& root, ShadowKeyTrace& trace) {
	for (auto&& kv : root.entries()) {
		std::optional<std::string> k = kv.first.asString();
		if (!k)
			continue;
		trace.present.push_back(*k);
		if (!declaresNestedKeys(*k) || kv.second.get_type() != LuaType::Table)
			continue;
		const LuaTable sub = asTable(kv.second);
		for (auto&& child : sub.entries())
			if (std::optional<std::string> ck = child.first.asString())
				trace.present.push_back(fmt::format("{}.{}", *k, *ck));
	}
}

/**
 * 门回显打印（从 loadShadowConfig 拆出，守认知复杂度阈值）：路线行恒打（"这台机器跑的
 * 哪条阴影路"是排障第一问），差集 info（全默认不喊第二行），全量走 debug。
 * @param cfg 解析后的配置
 */
void logShadowGateEcho(const ShadowConfig& cfg) {
	auto* lg = KDXLogger::getInstance();
	if (!lg)
		return;
	lg->info("shadow: mode={} izb.on={}", shadowModeName(cfg.mode), cfg.izb);
	if (const std::string changed = describeShadowGates(cfg, ShadowConfig{}); !changed.empty())
		lg->info("shadow: {}", changed);
	lg->debug("shadow all gates: {}", describeAllShadowGates(cfg));
}

}  // namespace

/** shadowConfigEchoKeys 定义（接口注释见 shadow_config.cppm）。 */
std::vector<std::string> shadowConfigEchoKeys() {
	std::vector<std::string> keys;
	keys.reserve(std::size(kShadowEcho));
	for (const auto& e : kShadowEcho)
		keys.emplace_back(e.key);
	return keys;
}

/** describeShadowGates 定义：按**格式化后字符串**比较差集（零类型机制；门全是标量）。 */
std::string describeShadowGates(const ShadowConfig& cfg, const ShadowConfig& defaults) {
	std::string out;
	for (const auto& e : kShadowEcho)
		if (const std::string v = e.value(cfg); v != e.value(defaults)) {
			if (!out.empty())
				out += ' ';
			out += fmt::format("{}={}", e.key, v);
		}
	return out;
}

/** describeAllShadowGates 定义（接口注释见 shadow_config.cppm）。 */
std::string describeAllShadowGates(const ShadowConfig& cfg) {
	std::string out;
	for (const auto& e : kShadowEcho) {
		if (!out.empty())
			out += ' ';
		out += fmt::format("{}={}", e.key, e.value(cfg));
	}
	return out;
}

/** loadShadowConfig 定义（接口注释见 shadow_config.cppm）。要点：缺文件 = 交付默认 + warn；`mode` 非法值 = fail-fast 并列出合法值；izb 只收子表形态（扁平布尔 = 报错，硬切 2026-10-17）；解析完成后打回显（路线行 info 恒打 + 差集 info + 全量 debug）。 */
[[nodiscard]] std::expected<ShadowConfig, Error> loadShadowConfig(
	std::string_view path, ShadowKeyTrace* trace) {
	auto* logger = KDXLogger::getInstance();
	ShadowConfig cfg;
	// 键轨迹**总是**记录（未知键 lint 在启动期就要工作，main 传 nullptr 也不例外）；
	// 调用方给了出参就带出去，没给就落在本地局部量。
	ShadowKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		if (!file_io::readable(path)) {
			if (logger)
				logger->warn("Shadow config not found ({}), defaults mode=csm izb.on=false",
					std::string(path));
			return cfg;
		}
	}

	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("shadow config ({}): {}", path, loaded.error())});
	// 子表类型闸门覆盖的三张表（都存在时必须是表；csm 自本批起有真键，仍留在闸门名单里）
	constexpr std::array<const char*, 3> kSubTables{{"csm", "pcss", "evssm"}};

	{
		// 局部量**必须**叫 `root`：imgqa 的键名校验器（tools/imgqa/engine.cpp 的
		// knownRootKeys）按 `root["键"]` 形态从本文件抽「解析器认识的键」，改名 = 抽不到
		// `mode` = 校验器反过来拒绝合法生成的 shadow.lua（自检失效比没校验更糟）。
		const LuaTable root = *loaded;
		collectPresentKeys(root, *trace);

		// mode：字符串枚举门（fail-fast：笔误不静默回落，见 ShadowMode 注释）
		trace->read.emplace_back("mode");
		if (std::optional<std::string> rawMode = root["mode"].asString(); rawMode) {
			auto mode = parseShadowMode(*rawMode);
			if (!mode)
				return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
					fmt::format("shadow config ({}): {}", path, mode.error().message)});
			cfg.mode = *mode;
		}

		if (auto err = applyIzbKey(root, cfg, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("shadow config ({}): {}", path, *err)});
		// 债-178 接触阴影（顶层布尔，类型闸门见 applyContactShadowKey）。
		if (auto err = applyContactShadowKey(root, cfg, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("shadow config ({}): {}", path, *err)});
		// 前向点光阴影（顶层五档枚举，类型闸门见 applyPointShadowKey）。
		if (auto err = applyPointShadowKey(root, cfg, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("shadow config ({}): {}", path, *err)});
		// 点光策略块（point_shadow_policy）：无论 point_shadows 是哪档都解析/校验/回显；
		// "off"/"rt" 的运行期不消费由后续 Phase 的消费者保证（此处只写 cfg 供编辑器/回显）。
		if (auto err = applyPointShadowPolicyBlock(root, cfg.pointShadowPolicy, *trace); err)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("shadow config ({}): {}", path, *err)});
		// csm/pcss/evssm：存在必须是表（类型错 = 报错不静默）。三块的读集 = 各自的**字段键**
		// （表名本身不重复记——覆盖率护栏断言 read 集合 == 回显表键集合）。
		for (const char* sub : kSubTables) {
			if (auto err = checkTableOrAbsent(root, sub); err)
				return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
					fmt::format("shadow config ({}): {}", path, *err)});
		}
		applyCsmBlock(root, cfg.csm, *trace);
		applyTuningBlock(root, "pcss", cfg.pcss, *trace);
		applyTuningBlock(root, "evssm", cfg.evssm, *trace);

		lintUnknownShadowKeys(*trace);

		logShadowGateEcho(cfg);  // 路线行 info 恒打 + 差集 info + 全量 debug（见 helper）
		return cfg;
	}
}

}  // namespace Knodax
