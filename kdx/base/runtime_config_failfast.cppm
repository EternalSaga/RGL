module;
export module runtime_config:failfast;
import kdxfmt;

import lua_config;

/**
 * runtime_config:failfast —— **配置笔误不静默回落**那一族的键装配（本刀自 :impl 拆出）
 *
 * ## 为什么这是一条职责边界（判据 = 错误处理契约；这条缝是代码里本来就写好的）
 *
 * 本分区的每个函数都是同一个签名形状
 * `[[nodiscard]] static std::optional<std::string> f(...)`：**成功返回空、失败返回错误
 * 消息**，由调用方 fail-fast 成启动失败。文件里本来就有一条把它们成组的注释
 * （`applyFailFastKeys` 头注：「把「解析失败返回错误消息」的键串成一条……新增 fail-fast
 * 键 = 在此加一行」）——本刀只是把那条注释指向一个文件，让"在此加一行"有个明确落点。
 *
 * 与留在 `:impl` 的宽容装配是**相反**的契约，且两边都写明了为什么相反：
 * - 本分区：未知值 / 类型不对 = 启动失败点名键（`aa` / `present_mode` / `meshlet.*`）。
 *   理由 = 这些键决定"跑的是哪条路"，静默回落会让对照臂根本没跑而判据全绿。
 *   `readStrictBoolKey` / `readStrictIntKey` 因此也住这里：它们的存在理由就是这条纪律
 *   （错误消息里硬写着 `meshlet.`，不是通用机制，不该冒充通用取值层）。
 * - `:impl`：缺块 / 缺键 = 保持结构体默认，越界钳制 + warn，`ssr` / `wet` 两块甚至写明
 *   "原样透传，一条 warn 都不发"（校验会堵死合法消融档）。
 *
 * 把两种**刻意相反**的契约放在同一个文件里，正是"顺手给 ssr 也补一句 clamp"最容易发生的
 * 地方；分开之后各自的头注就是那条契约的告示牌。
 *
 * ## 可见性
 *
 * 接口分区。只有 `loadRuntimeConfig` 直接调的两处（链头 `applyFailFastKeys` 与
 * `applyPresentModeKey`）需要 `export`，其余保持文件内 `static`——与拆行前一致。主接口不
 * `export import` 本分区 ⟹ 模块外不可见。
 *
 * ## 搬移性质
 *
 * **纯搬移**：函数体逐行原样（脚本按行区间切片；两段区间内部顺序不变，`applyAaKey` 仍先于
 * `applyFailFastKeys`、meshlet 族内部顺序原样）。两个链头定义去掉 `static`、加 `export`
 * （内部链接 → 模块链接，运行期零差别，否则跨分区不可见）。本分区不 import `:keys`——
 * 它不需要键名判据。
 */

import runtime_config;  // clang 不给 partition 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

/**
 * `aa` 键解析（批 14.6 抗锯齿三态开关）：字符串 → `AaMode`。
 *
 * 缺键 = 保持默认 off（出厂态 = 红线 A）；未知值 = 返回错误消息由调用方 fail-fast
 * （present_mode 的既有纪律：配置笔误不静默回落——静默回落的失效形态 = 你以为开着
 * 抗锯齿在量图，其实跑在关档上，而图看起来"只是糊了一点"）。
 * 抽成函数 = 认知复杂度红线（先例 applyRenderScale），也为了让 tests 能单独打它。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 present_mode 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyAaKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("aa");
	std::optional<std::string> raw = root["aa"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "off")
		cfg.aa = AaMode::off;
	else if (*raw == "fsr") {
		// fsr 态隐含打开速度场（FSR 的 motionVectors 输入就是那张图），但**不在这里写**
		// `cfg.velocityField`：那是 `deriveVelocityField` 的事（所有键解析完之后调一次）。
		// 本函数只负责把字符串翻成枚举——`rtgi.denoise_shape` 是第二条来源，住在本函数看不见的
		// 解析段里；在这里写一个 `true` 会让 deriv 变成"两处置点"，而漏掉第二来源时症状是
		// 去噪器的 motion 静默退回假 0（画面能动、只是运动机位拖影）。
		cfg.aa = AaMode::fsr;
	} else if (*raw == "taa")
		cfg.aa = AaMode::taa;
	else
		return fmt::format(
			"runtime config ({}): aa must be \"off\", \"fsr\" or \"taa\", got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `ao_producer` 两态字符串键解析（docs/ssgi_gtao_plan.md 阶段 2，形态先例 = `applyAaKey`）。
 *
 * 缺键 = 保持默认 `"ray"`（出厂 = RTAO）；**未知值 = 返回错误消息由调用方 fail-fast**，不
 * 静默回落（选路位静默回落 = 以为在跑 GTAO 其实跑 RTAO、A/B 臂根本没跑而判据全绿）。
 * 旧 `ao.mode` 键已删且绝不复活（写它会被未知键 lint 报出来）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyAoProducerKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("ao_producer");
	std::optional<std::string> raw = root["ao_producer"].asString();
	if (!raw)
		return std::nullopt;
	auto parsed = parseAoProducer(*raw);
	if (!parsed)
		return fmt::format("runtime config ({}): {}", path, parsed.error().message);
	cfg.aoProducer = *parsed;
	return std::nullopt;
}

/**
 * `gi_producer` 四态字符串键解析（docs/ssgi_gtao_plan.md 阶段 3；形态先例 = `applyAoProducerKey`）。
 *
 * 缺键 = 保持默认 `"auto"`（由 `rtgi.realtime` 派生，100% 兼容既有配置）；**未知值 = 返回错误
 * 消息由调用方 fail-fast**，不静默回落（选路位静默回落 = 以为在跑 SSGI 其实跑 RTGI）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyGiProducerKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("gi_producer");
	std::optional<std::string> raw = root["gi_producer"].asString();
	if (!raw)
		return std::nullopt;
	auto parsed = parseGiProducer(*raw);
	if (!parsed)
		return fmt::format("runtime config ({}): {}", path, parsed.error().message);
	cfg.giProducer = *parsed;
	return std::nullopt;
}

/**
 * `di_producer` 三态字符串键解析（docs/raster_di_plan.md 阶段 0；形态先例 = `applyGiProducerKey`）。
 *
 * 缺键 = 保持默认 `"auto"`（由 `rtgi.di` 派生，100% 兼容既有配置）；**未知值 = 返回错误消息
 * 由调用方 fail-fast**，不静默回落（选路位静默回落 = 以为在跑 di.raster 其实跑 di.restir、
 * A/B 臂根本没跑而判据全绿）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyDiProducerKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("di_producer");
	std::optional<std::string> raw = root["di_producer"].asString();
	if (!raw)
		return std::nullopt;
	auto parsed = parseDiProducer(*raw);
	if (!parsed)
		return fmt::format("runtime config ({}): {}", path, parsed.error().message);
	cfg.diProducer = *parsed;
	return std::nullopt;
}

/**
 * `tonemap.curve` 两态字符串键解析（P1-F1；形态先例 = `applyMeshletCoplanarKey`）。
 *
 * 缺键 / 缺块 = 保持默认 `aces`（= 出厂态 = 红线锚那份 SPV）。**未知值 = 返回错误消息由
 * 调用方 fail-fast 并点名全部合法值**，不静默回落：本键选的是 tonemap 的 SPV 变体，
 * 静默回落 = 你以为在看新曲线的图、实际跑的是 ACES 档，而两个曲线都"像一张正常的图"，
 * 没有错误信号（`aa` / `meshlet.coplanar` 同一批假绿的同一个形状）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyTonemapCurveKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("tonemap.curve");
	const LuaTable tonemap = root.getTable("tonemap");
	if (!tonemap.valid())
		return std::nullopt;  // 缺块 = 默认 aces（出厂态）
	std::optional<std::string> raw = tonemap["curve"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "aces")
		cfg.tonemapCurve = TonemapCurve::aces;
	else if (*raw == "filmic")
		cfg.tonemapCurve = TonemapCurve::filmic;
	else
		return fmt::format(
			"runtime config ({}): tonemap.curve must be \"aces\" or \"filmic\", got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `meshlet.coplanar` 三态字符串键解析（★0.5-b2 共面双臂；形态先例 = `applyAaKey`）。
 *
 * 缺键 = 保持默认 `off`（= 不碰动态状态 = 门关/off 动态状态序列逐 bit 不变，A1 构造性
 * 保证）。**未知值 = 返回错误消息由调用方 fail-fast**，不静默回落（present_mode/aa 的既有
 * 纪律，本批尤其致命：主判据 = 四臂截图哈希全同，笔误值静默回落成 off 会让 equal/ne 两臂
 * 根本没跑而四臂照样全绿 = 整批假绿）。
 * @param root meshlet 块表（与 readMeshletBlock 同层）
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa/present_mode 同口径带配置文件路径）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyMeshletCoplanarKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path) {
	std::optional<std::string> raw = root["coplanar"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "off")
		cfg.meshletCoplanar = MeshletCoplanarMode::off;
	else if (*raw == "equal")
		cfg.meshletCoplanar = MeshletCoplanarMode::equal;
	else if (*raw == "ne")
		cfg.meshletCoplanar = MeshletCoplanarMode::ne;
	else
		return fmt::format(
			"runtime config ({}): meshlet.coplanar must be \"off\", \"equal\" or \"ne\", got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * 严格布尔键读取（★1-a1ii-β-1 起 **meshlet 块专用**；与 `readBoolKey` 的唯一差别 =
 * **值不是布尔时立即报错**，而不是静默当键缺失）。
 *
 * 为什么必须换（实测，不是推测）：`LuaValue::asBool()` 在值是字符串或数字时
 * **静默给 nullopt** —— `meshlet.cull = "yes"` 与 `meshlet.cull = 1` 两条都按「键不存在」
 * 跑完整程，errors=0 warnings=0、日志零行。对 meshlet 块这是最坏的失效形态：β 的主判据是
 * 「截图哈希对基线」，键被静默吃掉 ⟹ 实际跑的是旧路径而判据全绿。`present_mode` / `aa` /
 * `meshlet.coplanar` 的「笔误不静默回落」纪律同向。
 * 缺键仍 = 保持结构体默认（门关 / off 护栏不动）。旧块（fsr/ssr/wet）不改——零回归面，
 * 严格化整张配置表是另一批的事。
 * @return nullopt = 缺键或类型正确；有值 = 错误消息（调用方 fail-fast）
 */
[[nodiscard]] static std::optional<std::string> readStrictBoolKey(const LuaTable& root,
	const char* key, std::string_view dotted, bool& dst, std::string_view path) {
	const LuaValue value = root[key];
	const LuaType type = value.get_type();
	if (type == LuaType::Nil)
		return std::nullopt;  // 缺键 = 出厂默认（门关护栏）
	if (type != LuaType::Boolean)
		return fmt::format("runtime config ({}): {} must be a boolean, got {}",
			path, dotted, luaTypeName(type));
	dst = value.asBool().value_or(false);
	return std::nullopt;
}

/**
 * 严格整数键读取（★18-B1 起 **meshlet 块专用**；与 `readStrictBoolKey` 同一条纪律，只是
 * 目标类型是 `int32_t`）：**类型不对立即报错点名键**，🔴 **不许**静默当键缺失。
 *
 * 理由不重抄——见 `readStrictBoolKey` 注释里那条实测（`LuaValue::as*()` 在值类型不匹配时
 * **静默给 nullopt**，键被吃掉而 errors=0 warnings=0、日志零行 ⟹ 截图哈希判据整批假绿）。
 * 本键的失效形态同样致命：`shadow_lod = "5"` 被静默吃掉 = 跑的是关档，而"门开了、条目建了、
 * 图没变"会被读成「LOD 不影响图像」。
 * Lua 的 number 全是 double，故整数判据 = 「是 number 且无小数部分」；`5.0` 放行（Lua 里
 * `5` 与 `5.0` 是同一个值），`5.5` 报错而不是悄悄截断成 5。
 * @return nullopt = 缺键或类型正确；有值 = 错误消息（调用方 fail-fast）
 */
[[nodiscard]] static std::optional<std::string> readStrictIntKey(const LuaTable& root,
	const char* key, std::string_view dotted, int32_t& dst, std::string_view path) {
	const LuaValue value = root[key];
	const LuaType type = value.get_type();
	if (type == LuaType::Nil)
		return std::nullopt;  // 缺键 = 保持结构体默认（-1 = 本档关）
	if (type != LuaType::Number)
		return fmt::format("runtime config ({}): {} must be an integer, got {}",
			path, dotted, luaTypeName(type));
	const double raw = value.asDouble().value_or(0.0);
	// 整数判据 = 无小数部分；范围判据 = int32_t 可表示（越界不截断，报错——截断出来的
	// 是个语义完全不同的数，比"启动失败"难查得多）。
	constexpr double lo = static_cast<double>(std::numeric_limits<int32_t>::min());
	constexpr double hi = static_cast<double>(std::numeric_limits<int32_t>::max());
	if (raw != std::floor(raw) || raw < lo || raw > hi)
		return fmt::format(
			"runtime config ({}): {} must be an integer (got {})", path, dotted, raw);
	dst = static_cast<int32_t>(raw);
	return std::nullopt;
}

/**
 * `meshlet.mode` 三态字符串键解析（债-129 S2 O1-1.2 = 原 `overlay` + `switch` 两布尔合并，
 * `aa` 三态先例复刻；形态先例 = `applyMeshletCoplanarKey` / `applyMeshletInstrumentKey`）。
 *
 * 缺键 = 保持默认 `off`（= 原两布尔全 false = 出厂不叠加不取代，债-105「不白付」+ P5 逐位
 * 不变护栏的构造性前提）。**未知值 = 返回错误消息由调用方 fail-fast 且点名全部合法值**，
 * 不静默回落（`aa` / `meshlet.coplanar` 的既有纪律：选路位被静默回落 = 取代臂根本没跑而
 * 截图判据全绿 = 整批假绿）。🔴 配置串 `"switch"` 对应枚举值 `inplaceSwitch`（`switch` 是
 * C++ 关键字，只有枚举值名让位，用户写的东西不让位）。
 * 🔴 旧两布尔键 `overlay` / `switch` **无兼容双读**（本仓硬切红线）——残留旧键由未知键护栏
 * 出声（`runtime: 未知键 'meshlet.overlay'`，tests 变异红线钉死）；两布尔的「同真」互斥态
 * 从此**写不出来**（合并的存在理由，实测证据 = /tmp/opencode/o3b_premerge_anchors.txt 第四行）。
 * @param root meshlet 块表（与 readMeshletBlock 同层）
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa/present_mode 同口径带配置文件路径）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyMeshletModeKey(
	const LuaTable& root, RuntimeConfig& cfg, std::string_view path) {
	std::optional<std::string> raw = root["mode"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "off")
		cfg.meshletMode = MeshletMode::off;
	else if (*raw == "overlay")
		cfg.meshletMode = MeshletMode::overlay;
	else if (*raw == "switch")
		cfg.meshletMode = MeshletMode::inplaceSwitch;
	else
		return fmt::format(
			"runtime config ({}): meshlet.mode must be \"off\", \"overlay\" or \"switch\", "
			"got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `meshlet.instrument` 三态字符串键解析（债-129 S2 O1-1.1 = 原 `debug` + `tint` 两布尔
 * 合并，`aa` 三态先例复刻；形态先例 = `applyMeshletCoplanarKey`）。
 *
 * 缺键 = 保持默认 `none`（= 正常叠加档 = 原两布尔全 false）。**未知值 = 返回错误消息由
 * 调用方 fail-fast 且点名全部合法值**，不静默回落（`aa` / `meshlet.coplanar` 的既有纪律：
 * 仪器位的笔误值静默回落成 none = 「阳性对照臂根本没跑而截图判据全绿」= 整批假绿）。
 * 🔴 旧两布尔键 `debug` / `tint` **无兼容双读**（本仓硬切红线）——残留旧键由未知键护栏
 * 出声（`runtime: 未知键 'meshlet.debug'`，tests 变异红线钉死）。
 * @param root meshlet 块表（与 readMeshletBlock 同层）
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa/present_mode 同口径带配置文件路径）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyMeshletInstrumentKey(
	const LuaTable& root, RuntimeConfig& cfg, std::string_view path) {
	std::optional<std::string> raw = root["instrument"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "none")
		cfg.meshletInstrument = MeshletInstrument::none;
	else if (*raw == "offset")
		cfg.meshletInstrument = MeshletInstrument::offset;
	else if (*raw == "tint")
		cfg.meshletInstrument = MeshletInstrument::tint;
	else
		return fmt::format(
			"runtime config ({}): meshlet.instrument must be \"none\", \"offset\" or \"tint\", "
			"got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `meshlet.shadow_lod_fallback` 字符串键解析（★18-B1；形态先例 = `applyMeshletCoplanarKey`）。
 *
 * 缺键 = 保持默认 `deepest`。**未知值 = 返回错误消息由调用方 fail-fast**，不静默回落
 * （`meshlet.coplanar` 的理由在此更硬：§18.2 实测 D=7 下 deepest = 3.32% 而 l0 = 34.97%
 * 三角，笔误值静默回落成默认会让「成本判据」整批读到错的臂）。
 * ⚠ 覆盖面与先例同边界：只有**字符串**值进得了本判据，数字值被 `asString()`
 * 读成 nullopt = 走缺键保默认（实机对照 `meshlet.coplanar = 0` 同形）。整数键的严格类型面
 * 在 `readStrictIntKey`（走 `get_type()`，另一条代码形状），两者不是一回事，别混着指望。
 * @param root meshlet 块表（与 readMeshletBlock 同层）
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa/present_mode 同口径带配置文件路径）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
[[nodiscard]] static std::optional<std::string> applyMeshletShadowLodFallbackKey(
	const LuaTable& root, RuntimeConfig& cfg, std::string_view path) {
	std::optional<std::string> raw = root["shadow_lod_fallback"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "deepest")
		cfg.meshletShadowLodFallback = MeshletLodFallbackMode::deepest;
	else if (*raw == "l0")
		cfg.meshletShadowLodFallback = MeshletLodFallbackMode::l0;
	else
		return fmt::format("runtime config ({}): meshlet.shadow_lod_fallback must be "
			"\"deepest\" or \"l0\", got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `meshlet.mdi_shadow_direct` 三态字符串键解析（债-140 §27 直派模拟，gfx1151 workaround，
 * 上游 Mesa#16670；形态先例 = `applyMeshletShadowLodFallbackKey`，含其 ⚠ 覆盖面边界：
 * 只有字符串值进得了判据，非字符串 = 缺键保默认）。
 * 值域 = "auto"（默认）/ "true" / "false"；未知值 = 启动 fail-fast（笔误静默回落 = 把
 * workaround 读丢，比崩更糟）。语义展开 → RuntimeConfig::meshletMdiShadowDirect 注释。
 */
[[nodiscard]] static std::optional<std::string> applyMdiShadowDirectEmuKey(
	const LuaTable& root, RuntimeConfig& cfg, std::string_view path) {
	std::optional<std::string> raw = root["mdi_shadow_direct"].asString();
	if (!raw)
		return std::nullopt;
	if (*raw == "auto")
		cfg.meshletMdiShadowDirect = MdiShadowDirectEmu::Auto;
	else if (*raw == "true")
		cfg.meshletMdiShadowDirect = MdiShadowDirectEmu::On;
	else if (*raw == "false")
		cfg.meshletMdiShadowDirect = MdiShadowDirectEmu::Off;
	else
		return fmt::format("runtime config ({}): meshlet.mdi_shadow_direct must be "
			"\"auto\", \"true\" or \"false\", got \"{}\"",
			path, *raw);
	return std::nullopt;
}

/**
 * `meshlet` 嵌套块解析（★0-b1 簇路径**资源门**（assets：决定条目烘不烘、4 段簇 buffer 与描述符槽
 * 在不在；不是块内 8 键的总门——生效前置不含它的只有 mode 的 `"overlay"` 档，三条语义的权威展开
 * → RuntimeConfig::meshletAssets 注释）+ ★1-a1ii-α/β-1 选路档（mode，债-129 S2 由 overlay/switch
 * 两布尔合并）+ ★1-a1ii-α/★0.5-b2 仪器档（instrument，债-129 S2 由 debug/tint 两布尔合并）+
 * ★0.5-b2 coplanar + ★1-a2-i cull + ★18-B1 shadow_lod 阴影段选级 + ★18-B2 shadow_lod_near
 * 近级（c0）选级 + ★M-0 mdi_shadow 真 MDI 档）：
 * `meshlet = { assets, mode, instrument, coplanar, cull, shadow_lod, shadow_lod_near,
 * shadow_lod_fallback, mdi_shadow, mdi_shadow_direct, shadow_proxy }`。
 * 缺块 / 缺键 = 保持结构体默认（🔴 ★18-C 起 `meshletAssets = true`；`meshletShadowLod` 曾 5、
 * N10 起 7 且 `meshletShadowProxy = true`（2026-10-20 用户拍板，依据 → 数 8）
 * = 出厂即开簇路径与阴影远级联 LOD，2026-10-12 用户拍板。`meshletShadowLodNear` 出厂 = **6**
 * （2026-11-20：c0 用 D=7 时街面路缘成片假自遮挡；6 把假条纹能量降到 7 的 9.5%，c0 成本 +0.009 ms；
 * -1 = 继承 shadow_lod，是回退档）。
 * P5「门关 = 逐位不变」**仍是硬护栏**，
 * 只是门关态现在要显式 `assets = false` + `shadow_lod = -1` + `shadow_proxy = false`（N10 起
 * 三脚；实测精确复现旧锚 54e40665…）。
 * 逐键默认值唯一真相源 = RuntimeConfig 成员初始化，本行只列其余形态：`meshletMode = off` =
 * 不叠加不取代（债-129 S2 合并原 overlay/switch 两布尔，「同真」互斥态写不出来；债-105 起
 * 出厂不再白付 1.59ms）；`meshletInstrument = none` =
 * 正常叠加档（不选仪器变体，债-129 S2 合并原 debug/tint 两布尔）；`meshletCoplanar = off` =
 * 不碰动态状态；`shadow_lod_fallback = deepest`；
 * `meshletMdiShadow = false` = 不走 MDI（★M-1b 起本键**有消费者**：键开则烘 MDI 条目并回填，
 * 宿主条件 → 字段注释）。
 * 形态先例 = readFsrBlock（嵌套块，无扁平键双读兼容）；coplanar / shadow_lod_fallback /
 * instrument / mode 四枚三态键先例 = applyAaKey（未知值 fail-fast，错误经返回值上抛给调用方）。
 * 四枚布尔走 readStrictBoolKey、shadow_lod / shadow_lod_near 两枚走 readStrictIntKey（类型错 =
 * 启动失败，理由 → 各自注释）。
 * 债-106 已挂号：gate_lint 的 `Ctx` 现含 `RuntimeConfig` 与它的出厂默认，整块键逐枚
 * 申报（规则表 → `gate_lint_impl.cppm` 的 meshlet 段；判据出处 = 各字段注释 + `wireMeshlet*`
 * 消费者）。★18-C 的就近 WARNING（`warnIfShadowLodOrphaned`）与叠加仪器的就近 warn
 * （`warnMeshletVariantInstruments`）判据是纯配置组合，已随迁移删除（同一根因两条喊 =
 * 影子真相源）；其余装配层 warn 依赖装配期事实（条目数 / 载体在不在），保留。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标
 * @param path 仅用于错误消息
 * @param trace 键轨迹（块内全部键在块入口**无条件**记全 = 覆盖率护栏输入；五枚三态字符串键
 *              由本函数记，不进 applyMeshlet*Key 内部记——每键恰好记一次）
 * @return nullopt = 合法；有值 = 首个错误消息（调用方 fail-fast）
 */
[[nodiscard]] static std::optional<std::string> readMeshletBlock(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("meshlet.assets");
	trace.read.emplace_back("meshlet.mode");
	trace.read.emplace_back("meshlet.instrument");
	trace.read.emplace_back("meshlet.cull");
	trace.read.emplace_back("meshlet.shadow_lod");
	trace.read.emplace_back("meshlet.shadow_lod_near");
	trace.read.emplace_back("meshlet.shadow_lod_fallback");
	trace.read.emplace_back("meshlet.mdi_shadow");
	trace.read.emplace_back("meshlet.mdi_shadow_direct");
	trace.read.emplace_back("meshlet.shadow_proxy");
	trace.read.emplace_back("meshlet.coplanar");
	const LuaTable meshlet = root.getTable("meshlet");
	if (!meshlet.valid())
		return std::nullopt;
	// 顺序 = 键在 configs/runtime.lua 里的出现序；任一失败即返回（fail-fast，不收集后合并）
	if (auto err = readStrictBoolKey(meshlet, "assets", "meshlet.assets", cfg.meshletAssets, path))
		return err;
	// 债-129 S2 选路三态键（off/overlay/switch = 原 overlay/switch 两布尔合并，互斥态写不出来；
	// 债-105 α 影子叠加段 = "overlay" 档，出厂 "off" ⟹ 出厂不再白付 +1.59ms）
	if (auto err = applyMeshletModeKey(meshlet, cfg, path))
		return err;
	// 债-129 S2 仪器位三态键（none/offset/tint = 原 debug/tint 两布尔合并，让位态写不出来）
	if (auto err = applyMeshletInstrumentKey(meshlet, cfg, path))
		return err;
	// ★1-a2-i 逐簇视锥剔除
	if (auto err = readStrictBoolKey(meshlet, "cull", "meshlet.cull", cfg.meshletCull, path))
		return err;
	// ★18-B1 阴影段簇路径选级（-1 = 关 / 0 = 阳性对照 L0 臂 / N≥1 = uniform 选级 D=N）
	if (auto err = readStrictIntKey(meshlet, "shadow_lod", "meshlet.shadow_lod", cfg.meshletShadowLod, path))
		return err;
	// ★18-B2 近级（c0）选级（-1 = 继承 shadow_lod / 0 = c0 用 L0 / N≥1 = c0 用 D=N）；
	// 整条簇路径的门仍是上面那枚，本键在门外无消费者 → gate_lint 申报
	if (auto err = readStrictIntKey(meshlet, "shadow_lod_near", "meshlet.shadow_lod_near",
	        cfg.meshletShadowLodNear, path))
		return err;
	// ★18-B1 回落策略（三态字符串键，未知值 fail-fast）
	if (auto err = applyMeshletShadowLodFallbackKey(meshlet, cfg, path))
		return err;
	// ★M-0（§19.2 D2）真 MDI 阴影段档（本批零消费者 = 读到也不改变任何一帧行为）
	if (auto err = readStrictBoolKey(meshlet, "mdi_shadow", "meshlet.mdi_shadow", cfg.meshletMdiShadow, path))
		return err;
	// 债-140 §27 直派模拟三态键（gfx1151 workaround，宿主 = mdi_shadow 的宿主；语义 → 字段注释）
	if (auto err = applyMdiShadowDirectEmuKey(meshlet, cfg, path))
		return err;
	// N10 P2 阴影代理钉段表档（🔴 P2 本批零消费者：建表 + 打日志，接消费点 = P3）
	if (auto err = readStrictBoolKey(meshlet, "shadow_proxy", "meshlet.shadow_proxy", cfg.meshletShadowProxy, path))
		return err;
	return applyMeshletCoplanarKey(meshlet, cfg, path);
}

/**
 * 读一枚**类型必须是数**的浮点键（★ 本文件里第一枚严格**数值**键；`rtgi.denoise` 块专用）。
 *
 * 与 `readFloatKey`（`:impl`，宽容侧）的唯一差别 = 类型不对时**报错点名键**，而不是静默当
 * 键缺失。理由逐字同 `readStrictBoolKey` 那条实测：`LuaValue::as*()` 在值类型不匹配时给
 * **静默 nullopt**，与"键不存在"不可分 ⟹ 写 `slow_history = "12"` 会跑在默认档上而
 * errors=0 warnings=0。对调参块这是最坏的失效形态：扫参表里那一档**根本没跑**，而两列读数
 * 会被写成"这一档不动"。
 * 缺键仍 = 保持成员默认（`RtgiDenoiseTuning` 声明处 = 唯一真相源，本函数不写 fallback）。
 * 值先落 `double`：Lua 的 number 全是 double，先按 double 判有限性与值域，**再**收窄成 float
 * 写进成员——反过来（先 float 再判）会让 `1e39` 这类"double 有限、float 变 inf"的输入
 * 从判据底下溜走。
 * @param block   块表（调用方保证在场）
 * @param key     块内键名
 * @param dotted  点分全名（只用于错误消息：报错要能直接对着 lua 改）
 * @param dst     输出（缺键时原样保留传入值 = 成员默认）
 * @param path    仅用于错误消息（与 aa / present_mode 同口径带配置文件路径）
 * @return nullopt = 缺键或类型正确；有值 = 错误消息（调用方 fail-fast）
 */
[[nodiscard]] static std::optional<std::string> readStrictDoubleKey(const LuaTable& block,
	const char* key, std::string_view dotted, double& dst, std::string_view path) {
	const LuaValue value = block[key];
	const LuaType type = value.get_type();
	if (type == LuaType::Nil)
		return std::nullopt;  // 缺键 = 保持成员默认
	if (type != LuaType::Number)
		return fmt::format("runtime config ({}): {} must be a number, got {}",
			path, dotted, luaTypeName(type));
	dst = value.asDouble().value_or(0.0);
	return std::nullopt;
}

/**
 * 一枚已读出的调参值的**值域**判据（NaN / inf / 不等号方向，全部点名拒绝，不夹取）。
 *
 * 🔴 为什么"拒"而不是"钳"（与 `render_scale` 那条"钳制 + warn"的既有处理**刻意相反**）：
 * 降噪尾的读数是**逐档对比**出来的，钳制 = 静默换档 ⟹ 扫参表里那一列记的是"我请求的档"，
 * 跑的是另一个数。宁可启动失败让人改配置。（钳制只在"越界仍想要一张能看的图"的偏好量上成立，
 * 那条理由在 `applyRenderScale` 里，不适用于本块。）
 * ⚠ 下界用 `inclusive` 分两档是有区别的：帽子 `= 1` 是**合法档**（快历史退化成本帧透传，
 * 消融要用），而 γ / K 的 `= 0` 是让那条判据整条消失（γ=0 ⟹ 历史被钉到 μ；K=0 ⟹ σ_l = eps
 * ⟹ 只混几乎等亮的 = 边缘停止退化成硬阈值），两种都不是"该让你悄悄跑出来"的形态。
 * @param rangeText 合法域的**人话**拼法（只进错误消息，不进判据）
 */
[[nodiscard]] static std::optional<std::string> checkTuningRange(std::string_view path,
	std::string_view dotted, double value, double lower, bool inclusive, std::string_view rangeText,
	double upper = std::numeric_limits<double>::infinity()) {
	if (!std::isfinite(value))
		return fmt::format("runtime config ({}): {} 不是有限数（{}）——本块只收有限值，"
			"NaN/inf 会一路进 push 污染整张历史", path, dotted, value);
	// 🔴 两道有限性：`1e39` 这类"double 有限、收窄成 float 变 inf"的输入必须在这里就拦住——
	//   值最后是以 **float** 进 push 的（shader 侧没有第二次机会），而 inf 的帽子会把
	//   `min(len+1, inf)` 变成"帽子不存在"，症状与"没接这条机制"同形、不响亮。
	if (!std::isfinite(static_cast<float>(value)))
		return fmt::format("runtime config ({}): {} 超出 float 可表示范围（{}）——"
			"这四枚是以 float 进 push 的，收窄成 inf 之后 shader 侧读不出错", path, dotted, value);
	// 上界默认 +inf（= 只管下沿）。`upper` 这一侧今天没有消费者（P4c 唯一的双边域
	// `wet_far_weight` 已随债-204 删除），但判式与消息**保留**双边形态：`readOne` 的立身之本
	// 是"每一枚的契约一字不差地同"，给下一枚双边域留一个不必新开 `if` 的位置。
	const bool below = inclusive ? value < lower : value <= lower;
	if (below || value > upper)
		return fmt::format("runtime config ({}): {} 必须 {}（读到 {}）",
			path, dotted, rangeText, value);
	return std::nullopt;
}

/**
 * `rtgi.denoise` 里**可热载那六枚**（= `RtgiDenoiseTuning` 的全部成员）的读 + 值域 + 落地 + 交叉。
 *
 * ## 为什么这是一条缝（P4c 2026-11-19 拆的；判据 = 目标结构与契约，不是"哪里有余量"）
 * 本函数那六枚写进 `RtgiDenoiseTuning`，**全在** `diagnostics.config_reload` 白名单里
 * （写侧收口整份拷进活值载体，下一帧生效）。P4a 曾把三枚**结构键**（`wet_spec_filter` /
 * `_step` / `_firefly`）放在同一块下、靠注释区分"重启才生效"；那三枚已随债-204 删除，
 * 但**新增键时仍先问"它改不改图形态"**：改图形态的键不该进 `RtgiDenoiseTuning`，热套 = 假绿。
 *
 * 逐键默认值唯一真相源 = `RtgiDenoiseTuning` 成员初始化：每个局部量的**初值**取自成员，
 * 所以既不写第二份默认数，也让"只写一枚越界键"与"两枚合起来越界"两种现场都能拦住。
 * @param block `rtgi.denoise` 表（调用方已验 valid）
 * @param t     写入目标（`cfg.rtgiDenoise`）
 * @param path  仅用于错误消息
 * @return nullopt = 合法；有值 = 首个错误消息
 */
[[nodiscard]] static std::optional<std::string> readRtgiDenoiseTuning(const LuaTable& block,
	RtgiDenoiseTuning& t, std::string_view path) {
	// 每枚一个局部 double（初值 = 成员默认）：读 → 判 → **全部落地之后**再判交叉那一条，
	// 这样"只写 fast 越界"与"两枚合起来越界"两种现场都能拦住。
	double slow = t.slowHistory, fast = t.fastHistory, gamma = t.clipGamma, lumaK = t.sigmaLuma,
	       meter = t.hitdistMeterScale, extra = t.confidenceExtra;
	// 逐枚「读 + 判」的一条式子（写成 lambda 而不是六份复制：每一枚的**契约**必须一字不差地同，
	// 复制五份就有"第 3 枚忘了判有限"这种可错面）。错误消息里的点分全名由调用点给，不在此拼
	// `{}` 前缀——报错要能直接对着 lua 那一行改。
	auto readOne = [&](const char* name, std::string_view dotted, std::string_view range,
			double lower, bool inclusive, double& dst,
			double upper = std::numeric_limits<double>::infinity()) -> std::optional<std::string> {
		if (auto err = readStrictDoubleKey(block, name, dotted, dst, path))
			return err;
		return checkTuningRange(path, dotted, dst, lower, inclusive, range, upper);
	};
	if (auto err = readOne("slow_history", "rtgi.denoise.slow_history",
			">= 1（帧数帽，1 = 只用本帧）", 1.0, true, slow))
		return err;
	if (auto err = readOne("fast_history", "rtgi.denoise.fast_history",
			">= 1（同上）", 1.0, true, fast))
		return err;
	if (auto err = readOne("clip_gamma", "rtgi.denoise.clip_gamma",
			"> 0（0 = 每帧把慢历史钉到快历史的均值）", 0.0, false, gamma))
		return err;
	if (auto err = readOne("sigma_luma", "rtgi.denoise.sigma_luma",
			"> 0（0 = 亮度边缘停止整条消失）", 0.0, false, lumaK))
		return err;
	// P1.5 第五枚。语义/出厂值来历 → `RtgiDenoiseTuning::hitdistMeterScale` 声明处
	// （那里写了"它标的是本景深度量级，不是资产元数据"）。0 拒的是"分母塌到 1e-6"
	// 那种整屏判成命中无穷远的档；负值更不用说（f < 0 会被 max() 夹成同一个 1e-6，
	// 与 0 同效 ⟹ 两种写法画面上长得一样，所以两种都得在解析期拒掉）。
	if (auto err = readOne("hitdist_meter_scale", "rtgi.denoise.hitdist_meter_scale",
			"> 0（引擎单位 / 真实米；0 或负 = 每格都判成「命中无穷远」）", 0.0, false, meter))
		return err;
	// P3 第六枚（2026-11-18）：慢历史帽的置信度加成（spec 那枚随债-204 删除）。
	// 合法域 **≥ 0**（含 0）：0 是**出厂默认**，语义 = "帽子不加成"，而不是"这条机制没接"——
	// 与上面四枚"0 = 让那条判据整条消失，所以拒"的口径**刻意不同**，理由写在这里而不是错误消息里：
	// 本刀的全部逐位判据（分通道档 extra=0 与 P2b 归档相同）就落在"0 是合法档"上。
	// 负值必须拒：`slowCap = slow + extra·conf` 的 extra < 0 会让帽子**低于** slow_history，
	// 而 `historyLen` 的上界由它管 ⟹ 现场是"conf 越高越不信历史"，与本机制的方向相反，
	// 症状与"帽子本来就短"无法区分（不是钳制能救的形态）。
	if (auto err = readOne("confidence_extra", "rtgi.denoise.confidence_extra",
			">= 0（慢历史帽在 conf=1 时多出的帧数；0 = 不加成 = 出厂档）", 0.0, true, extra))
		return err;
	t.slowHistory = static_cast<float>(slow);
	t.fastHistory = static_cast<float>(fast);
	t.clipGamma = static_cast<float>(gamma);
	t.sigmaLuma = static_cast<float>(lumaK);
	t.hitdistMeterScale = static_cast<float>(meter);
	t.confidenceExtra = static_cast<float>(extra);
	// ⑩ 交叉判据（**全部落地**之后判：缺键那一侧吃成员默认）。
	if (t.fastHistory > t.slowHistory)
		return fmt::format("runtime config ({}): rtgi.denoise.fast_history ({}) 不能大于 "
			"slow_history ({})——快历史是慢历史裁剪的界来源，它必须不更长（界比被约束的那条历史"
			"更慢时，界恒等于历史自己 ⟹ 裁剪静默失效，画面上只表现为「更糊一点」）",
			path, t.fastHistory, t.slowHistory);
	return std::nullopt;
}

/**
 * `rtgi.denoise` 嵌套块解析（2026-11-17）：记键轨迹 + 读那六枚可热载调参
 * （→ `RtgiDenoiseTuning`，实现与拆函数的理由在 `readRtgiDenoiseTuning`）。
 *
 * ## 为什么住本分区（契约 = 职责，不是文件余量）
 *
 * 本块的契约与 `meshlet` 块逐字同族：**缺块/缺键 = 成员默认；类型不对/越界 = 返回错误消息
 * 由调用方 fail-fast 并点名键**。而 `:impl` 里的 `readRtgiBlock` 是**相反**的契约（同族其余
 * rtgi 调参一律原样透传、合法域在唯一消费点拒）。两种相反契约的告示牌在本文件头，
 * 所以本函数必须在 `:failfast` —— 留在 `:impl` 的读法就是"顺手给 ssr 也补一句 clamp"
 * 最容易发生的那个现场（那句话在本分区头注释里点过名）。
 * 为什么本块的判点在解析期而 restir 那几枚在构造期 → `RtgiDenoiseTuning` 声明处那条 🔴
 * （一句话：本块这些键的**全部**消费者就是 push 填值处，构造期没有别的判断要做，解析期就是
 * 唯一那一处；不是"多拦一层"，是"只有一层"）。
 *
 * ## 六条值域拒绝 + 一条交叉
 *
 * **热载那六枚**（写进 `RtgiDenoiseTuning`）：① `slow_history` ≥ 1 ② `fast_history` ≥ 1
 * ③ `clip_gamma` > 0 ④ `sigma_luma` > 0 ⑤ `hitdist_meter_scale` > 0 ⑥ `confidence_extra` ≥ 0
 * —— 六枚各自先过"是数 / 有限 / float 可表示"三道，再过各自的下沿；⑦
 * **`fast_history ≤ slow_history`**（两枚都读了之后判，任一枚缺键时拿成员默认参与判
 * ⟹ 只写一枚也能拦住越界那一侧）。⑦ 是机制约束不是笔误面：快历史是慢历史裁剪的界来源，
 * 它必须不更长（→ `RtgiDenoiseTuning::fastHistory`）。
 * ⚠ ⑥ 的**下界含 0** 与 ③④⑤ 的**不含 0** 是两套语义，不是笔误：③④⑤ 的 0 = "让那条判据
 * 整条消失"（要拒），而 ⑥ 的 0 = "帽子不加成"= **出厂档**（要收，逐位判据就落在它上面）。
 * ⟹ **含界/严格是按每个端点的语义定的**，不是"这一族统一怎么判"；新增键先问"这个边界值
 * 有没有合法语义"再选 `inclusive`，别照抄邻居那一行。
 * ⚠ P4a 那三枚结构键（`wet_spec_filter` / `_step` / `_firefly`）已随债-204 删除；新增键若改
 * 图形态或分支存在性，**不要**塞进 `RtgiDenoiseTuning`（那六枚全在热重载白名单里）。
 * 逐键默认值唯一真相源 = `RtgiDenoiseTuning` 成员初始化，本函数**不写**任何 fallback 数。
 *
 * ## 与热重载的边界
 *
 * 本块的**热载那六枚**（①–⑥）都在 `diagnostics.config_reload` 的白名单里（2026-11-17 起，写侧收口 =
 * `main_wiring.cppm::applyRuntimeTuningHotReload`）⟹ 它走的仍是**本函数**这条判点：热载那条
 * 写入路径收口处重跑一次 `loadRuntimeConfig`，非法档 = 解析失败 = 保留旧值并 warn。
 * 键轨迹在块入口**无条件**记全（表名一条 + 六枚子键 = 覆盖率护栏输入；表名一条的口径由
 * `rtgi.grid` 确立：表形态块 = 表名一条 + `表.子键` 各一条）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（只写 `rtgiDenoise` 一个字段）
 * @param path 仅用于错误消息
 * @param trace 键轨迹
 * @return nullopt = 合法；有值 = 首个错误消息（调用方 fail-fast）
 */
[[nodiscard]] static std::optional<std::string> readRtgiDenoiseBlock(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("rtgi.denoise");
	trace.read.emplace_back("rtgi.denoise.slow_history");
	trace.read.emplace_back("rtgi.denoise.fast_history");
	trace.read.emplace_back("rtgi.denoise.clip_gamma");
	trace.read.emplace_back("rtgi.denoise.sigma_luma");
	trace.read.emplace_back("rtgi.denoise.hitdist_meter_scale");
	trace.read.emplace_back("rtgi.denoise.confidence_extra");
	const LuaTable rtgi = root.getTable("rtgi");
	if (!rtgi.valid())
		return std::nullopt;  // 缺块 = 全默认（三枚门关锚的构造性前提）
	const LuaTable block = rtgi.getTable("denoise");
	if (!block.valid())
		return std::nullopt;
	// 可热载那六枚（写进 `RtgiDenoiseTuning`）单独一个函数；拆的理由与"结构键不进这里"的判据
	// 写在 `readRtgiDenoiseTuning` 的头注释里。
	if (auto err = readRtgiDenoiseTuning(block, cfg.rtgiDenoise, path))
		return err;
	return std::nullopt;
}

/**
 * 一张固定字段表的键名校验（`readFsrTuningBlock` 的 `fsr` 块与 `fsr.tunables` 子表共用）：
 * 非字符串键 / 不在 `allowed` 里的键 = 返回错误消息点名（调用方 fail-fast）；合法 = nullopt。
 * 抽成函数 = 认知复杂度红线（`readFsrTuningBlock` 嵌两层循环时 19 > 15；两层表共用同一条
 * 判据，不是把两份一模一样的内联循环抄来抄去）。
 * @param table  待校验的表
 * @param allowed 该层允许的键名（不含父名前缀）
 * @param parent 错误消息里的父名（`fsr` / `fsr.tunables`）
 * @param hint   拼在「允许：…」后面的补充说明（可空）
 * @param path   配置文件路径（错误消息）
 * @return nullopt = 全部已知；有值 = 首个错误消息
 */
[[nodiscard]] static std::optional<std::string> rejectUnknownTableKeys(const LuaTable& table,
	std::span<const std::string_view> allowed, std::string_view parent, std::string_view hint,
	std::string_view path) {
	for (auto&& child : table.entries()) {
		const std::optional<std::string> name = child.first.asString();
		if (!name)
			return fmt::format("runtime config ({}): {} keys must be strings (got {})",
				path, parent, luaTypeName(child.first.get_type()));
		if (std::ranges::find(allowed, std::string_view{*name}) == allowed.end()) {
			std::string list;
			for (const std::string_view k : allowed) {
				if (!list.empty())
					list += " / ";
				list += k;
			}
			return fmt::format("runtime config ({}): {}.{} is not a known key（允许：{}）{}",
				path, parent, *name, list, hint);
		}
	}
	return std::nullopt;
}

/**
 * `fsr` 块的 `tunables` 嵌套表（阶段 5 第一步；用户 2026-12-31 裁决改成表形态）：
 * `velocity_factor` / `reactiveness_scale` / `shading_change_scale` /
 * `accumulation_added_per_frame` / `min_disocclusion_accumulation` 五枚旋钮。
 *
 * ## 为什么是嵌套表而不是五个平铺键
 *
 * 用户裁决：不想手工配置这些常量，最终要自动跑出来且参数远多于这 5 个；Lua 表能
 * 序列化/反序列化 —— `fsr.tunables = { ... }` 的形态直接对应训练输出可 dump 的
 * `return { ... }`，将来加旋钮不必再造平铺键名。**不再接受平铺的 `fsr.<旋钮>`**
 * （双真相源是本项目反复登记的反模式）：平铺键落在 `fsr` 块的未知键检查里，启动
 * fail-fast 点名，同时未知键 lint 也会喊。
 *
 * ## 契约 = 本分区
 *
 * 缺 `fsr` 块 / 缺 `tunables` 表 / 空表 / 缺字段 = 成员默认（`FsrTuning{}` = vendor
 * 基线）；块/表类型错、表内未知字段、非字符串键、坏类型、非有限值（含 double 有限但
 * 收窄 float 溢出）、越 vendor configure 合法域 = 返回错误消息由 `loadRuntimeConfig`
 * fail-fast 点名（旋钮一律点名 `fsr.tunables.<key>`）。复核：
 *  · 键名/默认值/合法域 → `FsrTuning` 声明处（单一真相源；本函数不写 fallback 数）；
 *  · 值域按 vendor `ffxFsr3UpscalerSetConstant` 的钳制范围收紧成**拒绝**（不静默钳——
 *    钳制 = 静默换档，申报值/生效值与请求档分家）；
 *  · 旧 `temporal` / `jitter` 仍由 `runtime_config_impl.cppm::readFsrBlock` 读（宽容侧），
 *    但它们是本块合法键，故在本函数的 allowed 表里一并放行；`tunables` 是唯一新增的
 *    合法子表名。
 *
 * ## 键 ↔ 字段名映射不变
 *
 * 表内仍 snake_case（`velocity_factor` 等），`/state` / C++ 仍是 camelCase
 * （`velocityFactor` 等）；映射在两处字段声明注释里。表结构可直接序列化/反序列化。
 *
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（只写 `cfg.fsrTuning`）
 * @param path 仅用于错误消息
 * @param trace 键轨迹（表名一条 + 五枚子键无条件记 = 覆盖率护栏输入）
 * @return nullopt = 合法；有值 = 首个错误消息
 */
[[nodiscard]] static std::optional<std::string> readFsrTuningBlock(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("fsr.tunables");
	trace.read.emplace_back("fsr.tunables.sharpness");
	trace.read.emplace_back("fsr.tunables.velocity_factor");
	trace.read.emplace_back("fsr.tunables.reactiveness_scale");
	trace.read.emplace_back("fsr.tunables.shading_change_scale");
	trace.read.emplace_back("fsr.tunables.accumulation_added_per_frame");
	trace.read.emplace_back("fsr.tunables.min_disocclusion_accumulation");
	const LuaValue raw = root["fsr"];
	const LuaType type = raw.get_type();
	if (type == LuaType::Nil)
		return std::nullopt;  // 缺块 = 全默认（出厂 configs/runtime.lua 当前只写 temporal/jitter）
	if (type != LuaType::Table)
		return fmt::format("runtime config ({}): fsr must be a table, got {}",
			path, luaTypeName(type));
	const LuaTable block = asTable(raw);
	static constexpr std::array<std::string_view, 4> kAllowed{"temporal", "jitter",
		"fixed_frame_time_ms", "tunables"};
	if (auto err = rejectUnknownTableKeys(block, kAllowed, "fsr",
			"；五枚运行期旋钮住在 fsr.tunables 表内，平铺旧键不再接受", path))
		return err;
	const LuaValue rawTunables = block["tunables"];
	const LuaType tunablesType = rawTunables.get_type();
	if (tunablesType == LuaType::Nil)
		return std::nullopt;  // 缺 tunables 表 = 全默认
	if (tunablesType != LuaType::Table)
		return fmt::format("runtime config ({}): fsr.tunables must be a table, got {}",
			path, luaTypeName(tunablesType));
	const LuaTable tunables = asTable(rawTunables);
	static constexpr std::array<std::string_view, 6> kTunablesAllowed{
		"sharpness", "velocity_factor", "reactiveness_scale", "shading_change_scale",
		"accumulation_added_per_frame", "min_disocclusion_accumulation"};
	if (auto err = rejectUnknownTableKeys(tunables, kTunablesAllowed, "fsr.tunables", "",
			path))
		return err;
	double sharpness = cfg.fsrTuning.sharpness;
	double velocity = cfg.fsrTuning.velocityFactor;
	double reactiveness = cfg.fsrTuning.reactivenessScale;
	double shading = cfg.fsrTuning.shadingChangeScale;
	double accum = cfg.fsrTuning.accumulationAddedPerFrame;
	double minDis = cfg.fsrTuning.minDisocclusionAccumulation;
	auto readOne = [&](const char* key, std::string_view dotted, std::string_view range,
			double lower, double upper, double& dst) -> std::optional<std::string> {
		if (auto err = readStrictDoubleKey(tunables, key, dotted, dst, path))
			return err;
		return checkTuningRange(path, dotted, dst, lower, true, range, upper);
	};
	if (auto err = readOne("sharpness", "fsr.tunables.sharpness", "∈ [0, 1]", 0.0, 1.0,
			sharpness))
		return err;
	if (auto err = readOne("velocity_factor", "fsr.tunables.velocity_factor",
			"∈ [0, 1]", 0.0, 1.0, velocity))
		return err;
	if (auto err = readOne("reactiveness_scale", "fsr.tunables.reactiveness_scale",
			"≥ 0", 0.0, std::numeric_limits<double>::infinity(), reactiveness))
		return err;
	if (auto err = readOne("shading_change_scale", "fsr.tunables.shading_change_scale",
			"≥ 0", 0.0, std::numeric_limits<double>::infinity(), shading))
		return err;
	if (auto err = readOne("accumulation_added_per_frame",
			"fsr.tunables.accumulation_added_per_frame", "∈ [0, 1]", 0.0, 1.0, accum))
		return err;
	if (auto err = readOne("min_disocclusion_accumulation",
			"fsr.tunables.min_disocclusion_accumulation", "∈ [-1, 1]", -1.0, 1.0, minDis))
		return err;
	cfg.fsrTuning.sharpness = static_cast<float>(sharpness);
	cfg.fsrTuning.velocityFactor = static_cast<float>(velocity);
	cfg.fsrTuning.reactivenessScale = static_cast<float>(reactiveness);
	cfg.fsrTuning.shadingChangeScale = static_cast<float>(shading);
	cfg.fsrTuning.accumulationAddedPerFrame = static_cast<float>(accum);
	cfg.fsrTuning.minDisocclusionAccumulation = static_cast<float>(minDis);
	return std::nullopt;
}

/**
 * fail-fast 键链（★0.5-b2，认知复杂度预算）：把「解析失败返回错误消息」的键串成一条，
 * `loadRuntimeConfig` 只留一个 if+return（两处各一个曾把认知复杂度顶到 16>15）。
 * 新增 fail-fast 键 = 在此加一行，不再往 loadRuntimeConfig 里添 if。
 * 顺序契约：applyAaKey 必须先于 readFsrBlock（aa=fsr 隐含打开速度场在其内一行）；
 * readMeshletBlock 只读 meshlet 块、与其他键零耦合，链尾即可。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标
 * @param path 仅用于错误消息
 * @param trace 键轨迹（透传给链上各键）
 * @return nullopt = 全部合法；有值 = 首个错误消息
 */
export [[nodiscard]] std::optional<std::string> applyFailFastKeys(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	if (auto err = applyAaKey(root, cfg, path, trace))
		return err;
	// AO 单生产者选路（docs/ssgi_gtao_plan.md 阶段 2；与 aa 同一条 fail-fast 契约）
	if (auto err = applyAoProducerKey(root, cfg, path, trace))
		return err;
	// GI 单生产者选路（docs/ssgi_gtao_plan.md 阶段 3；同一条 fail-fast 契约）
	if (auto err = applyGiProducerKey(root, cfg, path, trace))
		return err;
	// DI 单生产者选路（docs/raster_di_plan.md 阶段 0；同一条 fail-fast 契约）
	if (auto err = applyDiProducerKey(root, cfg, path, trace))
		return err;
	// tonemap 曲线档（P1-F1，两态选路位；与 aa 同一条 fail-fast 契约）
	if (auto err = applyTonemapCurveKey(root, cfg, path, trace))
		return err;
	// 阶段 5：`fsr` 块五枚运行期旋钮（unknown/bad type/non-finite/越域 = 启动 fail-fast）
	if (auto err = readFsrTuningBlock(root, cfg, path, trace))
		return err;
	// 降噪尾那一族调参（`rtgi.denoise` 块，2026-11-17 起）。它与其它 rtgi 选路位同属 rtgi
	// 块、同一条"笔误不静默回落"契约，所以也住本分区；`readRtgiBlock`（`:impl`）读的是同块里
	// 那些**宽容**的键，两侧各记各的键轨迹、互不重复（覆盖率护栏要求每枚恰好读一遍）。
	if (auto err = readRtgiDenoiseBlock(root, cfg, path, trace))
		return err;
	return readMeshletBlock(root, cfg, path, trace);  // ★0-b1 簇路径资源门（非总门，语义 → readMeshletBlock 头注）+ ★0.5-b2 coplanar 三态键
}

/**
 * `present_mode` 键解析（批 9.3 present 模式偏好；抽函数 = loadRuntimeConfig 认知
 * 复杂度红线，先例 applyAaKey）。缺键 = 保持默认 immediate；未知值 = 返回错误消息由
 * 调用方 fail-fast（与类型错误同级，不静默回落）。
 * @param root runtime.lua 顶层表
 * @param cfg  写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息（与 aa 同口径带配置文件路径）
 * @param trace 键轨迹（缺键也记 = 解析器读过它，覆盖率护栏的输入）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
export [[nodiscard]] std::optional<std::string> applyPresentModeKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("present_mode");
	std::optional<std::string> presentMode = root["present_mode"].asString();
	if (!presentMode)
		return std::nullopt;
	if (*presentMode == "immediate")
		cfg.presentMode = PresentModePref::immediate;
	else if (*presentMode == "fifo")
		cfg.presentMode = PresentModePref::fifo;
	else
		return fmt::format(
			"runtime config ({}): present_mode must be \"immediate\" or \"fifo\", got \"{}\"",
			path, *presentMode);
	return std::nullopt;
}

/**
 * `headless_backend` 键解析：字符串 → `HeadlessBackend`。
 *
 * 缺键 = `autoSelect`（结构体默认：有 WSI 就走、没有退 surface-less）；未知值 = 返回错误
 * 消息由调用方 fail-fast——与 `present_mode` / `aa` 同一条纪律：静默回落会让「我以为在
 * 验证 WSI headless，其实跑的是 surface-less」变成看不出来的假绿。
 * @param root runtime.lua 顶层表
 * @param cfg 写入目标（仅在键存在且合法时被写）
 * @param path 仅用于错误消息
 * @param trace 键轨迹（缺键也记）
 * @return nullopt = 合法（含缺键）；有值 = 错误消息
 */
export [[nodiscard]] std::optional<std::string> applyHeadlessBackendKey(const LuaTable& root,
	RuntimeConfig& cfg, std::string_view path, RuntimeKeyTrace& trace) {
	trace.read.emplace_back("headless_backend");
	std::optional<std::string> backend = root["headless_backend"].asString();
	if (!backend)
		return std::nullopt;
	if (*backend == "auto")
		cfg.headlessBackend = HeadlessBackend::autoSelect;
	else if (*backend == "surface")
		cfg.headlessBackend = HeadlessBackend::surface;
	else if (*backend == "offscreen")
		cfg.headlessBackend = HeadlessBackend::offscreen;
	else
		return fmt::format(
			"runtime config ({}): headless_backend must be \"auto\", \"surface\" or "
			"\"offscreen\", got \"{}\"",
			path, *backend);
	return std::nullopt;
}

}  // namespace Knodax
