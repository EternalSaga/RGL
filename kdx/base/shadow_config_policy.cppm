module;
#include <fmt/format.h>
module shadow_config:policy;

// 点光阴影策略块（point_shadow_policy）的解析/校验分区。
// 拆的判据 = 职责边界（输入输出类型 + 失效形态），不是行数余量：
//  · 本分区只吃「Lua 表里的一棵策略子树」，吐 PointShadowPolicy（值）+ 可读错误串；
//    它不碰 mode/izb/contact_shadow/CSM 调参，也不认识图或设备。
//  · 失效形态是「策略数据非法」（类型错 / 预算越界 / 覆盖项缺 light），
//    与 :impl 那边的「顶层档位笔误 / 子表形态错」同族但不同轴。
//  · 旧档 `point_shadows = "off"/"rt"` 运行期不消费本分区的产物，但解析器总是跑它
//    （编辑器与未知键护栏需要回显/校验）——这条分工由 :impl 的调用点保证。
//
// 触发点 = shadow_config_impl 实测 566/500 代码行（Phase 1a 加策略块之后，现算）；
// 先例 = scene_config_entity / procedural_preset_parse 的 500 行红线拆分。

import shadow_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import vkerror;
import lua_config;
import scene_forward_types_generated;  // kPointShadowOverrideCapacity（策略块容量 = 契约数组长度，唯一声明点）

namespace Knodax {

/** pointShadowBackendName 定义：三态 ↔ 策略块配置名（与 parsePointShadowBackend 同集合）。 */
const char* pointShadowBackendName(PointShadowBackend backend) {
	switch (backend) {
		case PointShadowBackend::off: return "off";
		case PointShadowBackend::rtSsp: return "rt_ssp";
		case PointShadowBackend::evssm: return "evssm";
	}
	return "?";  // 不可达（枚举穷尽）
}

/** parsePointShadowBackend 定义：未知值 fail-fast 并列出全部合法值（不静默挑一个后端）。 */
std::expected<PointShadowBackend, Error> parsePointShadowBackend(std::string_view name) {
	if (name == "off")
		return PointShadowBackend::off;
	if (name == "rt_ssp")
		return PointShadowBackend::rtSsp;
	if (name == "evssm")
		return PointShadowBackend::evssm;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("point_shadow_policy backend must be \"off\", \"rt_ssp\" or \"evssm\", got \"{}\"",
			name)});
}

/** pointShadowLayerMetricName 定义：度量 ↔ 配置名（与 parsePointShadowLayerMetric 同集合）。 */
const char* pointShadowLayerMetricName(PointShadowLayerMetric metric) {
	switch (metric) {
		case PointShadowLayerMetric::viewDepth: return "view_depth";
	}
	return "?";  // 不可达（枚举穷尽）
}

/** parsePointShadowLayerMetric 定义：初版只认 view_depth；未知值 fail-fast 留位给编辑器扩展。 */
std::expected<PointShadowLayerMetric, Error> parsePointShadowLayerMetric(std::string_view name) {
	if (name == "view_depth")
		return PointShadowLayerMetric::viewDepth;
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("point_shadow_policy.layer_metric must be \"view_depth\", got \"{}\"", name)});
}

namespace {

/**
 * 策略块的一枚 double 子键：缺键 = 不改；有值但非数字 = 错误（fail-fast，不静默回落）。
 * @param prefix 错误消息里的完整键前缀（顶层块或 overrides[i]）
 * @param t 子表
 * @param key 字段名
 * @param out 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> readPolicyF64(std::string_view prefix, const LuaTable& t, const char* key,
	double& out) {
	const LuaValue v = t[key];
	if (!v.valid())
		return std::nullopt;
	const std::optional<double> d = v.asDouble();
	if (!d)
		return fmt::format("{}.{} must be a number, got {}", prefix, key, luaTypeName(v.get_type()));
	out = *d;
	return std::nullopt;
}

/**
 * 策略块的一枚无符号整数子键（asUint32 = 非负、整数、不越界；负数/小数同样拒）。
 * @param prefix 错误消息里的完整键前缀
 * @param t 子表
 * @param key 字段名
 * @param out 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> readPolicyU32(std::string_view prefix, const LuaTable& t, const char* key,
	uint32_t& out) {
	const LuaValue v = t[key];
	if (!v.valid())
		return std::nullopt;
	const std::optional<uint32_t> n = v.asUint32();
	if (!n)
		return fmt::format("{}.{} must be a non-negative integer, got {}", prefix, key,
			luaTypeName(v.get_type()));
	out = *n;
	return std::nullopt;
}

/**
 * 覆盖数组的单个元素（`overrides[i]`）：必须是表，`light` 必填（缺了会静默覆盖 0 号灯
 * = 最坏的失效形态），`backend` / `ssp` / `near_distance` 可选（缺省 = 结构体默认 / 用全局）。
 * 未知子键不在这里拒：collectPresentKeys 只下钻一层，未知键 lint 看不到数组元素内部；
 * 字段集合以 `PointShadowLightOverride` 为准。
 * @param e 元素表（非表 = invalid）
 * @param i 数组下标（错误消息用）
 * @return 解析好的覆盖项；失败 = 可读错误串
 */
std::expected<PointShadowLightOverride, std::string> parsePolicyOverride(const LuaTable& e,
	size_t i) {
	const std::string prefix = fmt::format("point_shadow_policy.overrides[{}]", i);
	if (!e.valid())
		return std::unexpected(fmt::format("{} must be a table", prefix));
	if (!e["light"].valid())
		return std::unexpected(fmt::format("{}.light is required", prefix));
	PointShadowLightOverride o;
	if (auto err = readPolicyU32(prefix, e, "light", o.lightIndex))
		return std::unexpected(*err);
	if (auto err = readPolicyF64(prefix, e, "near_distance", o.nearDistance))
		return std::unexpected(*err);
	if (auto err = readPolicyU32(prefix, e, "ssp", o.ssp))
		return std::unexpected(*err);
	const LuaValue backend = e["backend"];
	if (backend.valid()) {
		const std::optional<std::string> s = backend.asString();
		if (!s)
			return std::unexpected(fmt::format("{}.backend must be a string, got {}", prefix,
				luaTypeName(backend.get_type())));
		const auto b = parsePointShadowBackend(*s);
		if (!b)
			return std::unexpected(b.error().message);
		o.backend = *b;
	}
	return o;
}

/**
 * per-light 覆盖数组（`point_shadow_policy.overrides`）：缺省 = 不动；出现必须是数组状的
 * 表，逐元素走 parsePolicyOverride。解析成功才整体换入（半截失败不留部分覆盖）。
 * @param block point_shadow_policy 表
 * @param p 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> applyPolicyOverrides(const LuaTable& block, PointShadowPolicy& p) {
	const LuaValue v = block["overrides"];
	if (!v.valid())
		return std::nullopt;
	if (v.get_type() != LuaType::Table)
		return fmt::format("point_shadow_policy.overrides must be an array of tables, got {}",
			luaTypeName(v.get_type()));
	const LuaTable arr = asTable(v);
	// 数组状判据：有具名键但没有数组长度 = 写成了 map（`overrides = { light = 1 }`），
	// 静默当空表会把用户唯一一条覆盖吞掉。
	if (arr.size() == 0 && !arr.entries().empty())
		return "point_shadow_policy.overrides must be an array of tables (got named keys)";
	std::vector<PointShadowLightOverride> parsed;
	parsed.reserve(arr.size());
	for (size_t i = 0; i < arr.size(); ++i) {
		auto o = parsePolicyOverride(arr.getTable(static_cast<int>(i)), i);
		if (!o)
			return o.error();
		parsed.push_back(*o);
	}
	p.overrides = std::move(parsed);
	return std::nullopt;
}

/**
 * 策略块全局字段的取值域（七条，一条一个键）。
 * @param p 待校验策略
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> validatePolicyGlobals(const PointShadowPolicy& p) {
	if (!(p.nearDistance >= 0.0) || !std::isfinite(p.nearDistance))
		return "point_shadow_policy.near_distance must be finite and >= 0";
	if (p.nearSsp < 1 || p.nearSsp > 64)
		return "point_shadow_policy.near_ssp must be in [1, 64]";
	if (p.evssmMaxLights < 1)
		return "point_shadow_policy.evssm_max_lights must be >= 1";
	// 上限 = scene data 契约的固定容量（PointShadowFaceBlock 灯数组 8 项 / 48 face 槽），
	// 不 clamp：超预算若被夹取，读数看起来正常而实际只画了 8 盏灯 = 「配置写了、一半没发生」。
	if (p.evssmMaxLights > kPointShadowEvssmMaxLights)
		return fmt::format("point_shadow_policy.evssm_max_lights must be <= {} (PointShadowFaceBlock capacity)",
			kPointShadowEvssmMaxLights);
	const uint32_t r = p.evssmFaceResolution;
	if (r < 64 || r > 1024 || (r & (r - 1)) != 0)
		return "point_shadow_policy.evssm_face_resolution must be a power of two in [64, 1024]";
	if (!(p.evssmExponent > 0.0) || p.evssmExponent > 8.0)
		return "point_shadow_policy.evssm_exponent must be in (0, 8]";
	if (!(p.evssmSearchRadius > 0.0) || !std::isfinite(p.evssmSearchRadius))
		return "point_shadow_policy.evssm_search_radius must be finite and > 0";
	if (!(p.evssmMaxPenumbra > 0.0) || !std::isfinite(p.evssmMaxPenumbra))
		return "point_shadow_policy.evssm_max_penumbra must be finite and > 0";
	return std::nullopt;
}

/**
 * per-light 覆盖项的取值域：`ssp` 只准 0（用全局）或 [1, 64]，`near_distance` 必须有限
 * （负数 = 用全局的哨兵，合法）。
 * @param overrides 覆盖表
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> validatePolicyOverrides(
	const std::vector<PointShadowLightOverride>& overrides) {
	// 容量 = scene data 契约数组长度（PointShadowPolicyBlock::overrides[8]，schema 常量）。
	// 超容量 fail-fast 而不是截断：被静默丢掉的覆盖项 = 「配置写了、什么都没发生」。
	if (overrides.size() > kPointShadowOverrideCapacity)
		return fmt::format("point_shadow_policy.overrides supports at most {} entries, got {}",
			kPointShadowOverrideCapacity, overrides.size());
	for (const auto& o : overrides) {
		if (o.ssp > 64)
			return fmt::format("point_shadow_policy.overrides light {} ssp must be 0 or in [1, 64]",
				o.lightIndex);
		if (!std::isfinite(o.nearDistance))
			return fmt::format("point_shadow_policy.overrides light {} near_distance must be finite",
				o.lightIndex);
	}
	return std::nullopt;
}

/**
 * 策略块取值域校验（fail-fast：非法预算/阈值启动即拒，**不 clamp**）。
 *
 * 为什么是拒而不是夹取：这些值是资源预算与算法前提（面分辨率要是 2 的幂、指数要落在
 * fp16 安全区、SSP 至少 1），夹取会把「配置写错」变成「跑了一个你没选的档」——读数看起来
 * 正常，归因全错。NaN 用 `!(x >= 0)` 形式捕获（NaN 与任何数比较都为假）。
 * @param p 待校验策略
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> validatePointShadowPolicy(const PointShadowPolicy& p) {
	if (auto err = validatePolicyGlobals(p))
		return err;
	return validatePolicyOverrides(p.overrides);
}

/**
 * 两枚后端键（backend_near / backend_far）：字符串 → 枚举，未知值 fail-fast。
 * 用数组驱动而不是写两遍：两枚键的校验口径必须逐字一致（漏一枚 = 静默用默认后端）。
 * @param block point_shadow_policy 表
 * @param p 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> applyPolicyBackends(const LuaTable& block, PointShadowPolicy& p) {
	for (const auto& [key, backend] : std::array<std::pair<const char*, PointShadowBackend*>, 2>{{
			 {"backend_near", &p.nearBackend}, {"backend_far", &p.farBackend}}}) {
		const LuaValue v = block[key];
		if (!v.valid())
			continue;
		const std::optional<std::string> s = v.asString();
		if (!s)
			return fmt::format("point_shadow_policy.{} must be a string, got {}", key,
				luaTypeName(v.get_type()));
		const auto parsed = parsePointShadowBackend(*s);
		if (!parsed)
			return parsed.error().message;
		*backend = *parsed;
	}
	return std::nullopt;
}

/**
 * 分层度量（layer_metric）：字符串 → 枚举（初版只有 view_depth），未知值 fail-fast。
 * @param block point_shadow_policy 表
 * @param p 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> applyPolicyLayerMetric(const LuaTable& block, PointShadowPolicy& p) {
	const LuaValue metric = block["layer_metric"];
	if (!metric.valid())
		return std::nullopt;
	const std::optional<std::string> s = metric.asString();
	if (!s)
		return fmt::format("point_shadow_policy.layer_metric must be a string, got {}",
			luaTypeName(metric.get_type()));
	const auto parsed = parsePointShadowLayerMetric(*s);
	if (!parsed)
		return parsed.error().message;
	p.layerMetric = *parsed;
	return std::nullopt;
}

/**
 * 七枚数值键：SSP / 灯预算 / 面分辨率 / 指数 / 搜索半径 / 半影上限 / 分界距离。
 * 类型由 readPolicy* 把关，取值域由 validatePointShadowPolicy 统一把关。
 * @param block point_shadow_policy 表
 * @param p 写入目标
 * @return 合法 = nullopt；有值 = 错误消息
 */
std::optional<std::string> applyPolicyNumbers(const LuaTable& block, PointShadowPolicy& p) {
	if (auto err = readPolicyF64("point_shadow_policy", block, "near_distance", p.nearDistance))
		return err;
	if (auto err = readPolicyU32("point_shadow_policy", block, "near_ssp", p.nearSsp))
		return err;
	if (auto err = readPolicyU32("point_shadow_policy", block, "evssm_max_lights", p.evssmMaxLights))
		return err;
	if (auto err = readPolicyU32("point_shadow_policy", block, "evssm_face_resolution",
			p.evssmFaceResolution))
		return err;
	if (auto err = readPolicyF64("point_shadow_policy", block, "evssm_exponent", p.evssmExponent))
		return err;
	if (auto err = readPolicyF64("point_shadow_policy", block, "evssm_search_radius",
			p.evssmSearchRadius))
		return err;
	return readPolicyF64("point_shadow_policy", block, "evssm_max_penumbra", p.evssmMaxPenumbra);
}

}  // namespace

/**
 * 顶层 `point_shadow_policy` 读取（Phase 1a：策略契约面；`docs/I2_混合阴影_plan.md` §3.1）。
 *
 * **总是**把 11 枚键记入 read 轨迹（回显覆盖率护栏的输入），块缺省 = 全默认。类型错 /
 * 非法值一律 fail-fast（取值域 → shadow_config.cppm 的 PointShadowPolicy 注释）。
 * 🔴 `point_shadows` 为 `"off"`/`"rt"` 时本函数仍被调用（编辑器与未知键护栏需要解析
 * 结果），但运行期不消费它 = 旧档逐位不变；这一分工由 `:impl` 的调用点保证，不在这里
 * 判档位。非导出名（模块内部缝）：`:impl` 经 `import :policy;` 调用。
 * @param root 配置根表
 * @param into 写入目标（ShadowConfig::pointShadowPolicy）
 * @param trace 键轨迹
 * @return 合法（含缺键）= nullopt；有值 = 错误消息
 */
std::optional<std::string> applyPointShadowPolicyBlock(const LuaTable& root,
	PointShadowPolicy& into, ShadowKeyTrace& trace) {
	static constexpr std::array<const char*, 11> kKeys{{"backend_near", "backend_far",
		"layer_metric", "near_distance", "near_ssp", "evssm_max_lights", "evssm_face_resolution",
		"evssm_exponent", "evssm_search_radius", "evssm_max_penumbra", "overrides"}};
	for (const char* key : kKeys)
		trace.read.push_back(fmt::format("point_shadow_policy.{}", key));
	const LuaValue o = root["point_shadow_policy"];
	if (!o.valid())
		return std::nullopt;
	if (o.get_type() != LuaType::Table)
		return fmt::format("point_shadow_policy must be a table, got {}", luaTypeName(o.get_type()));
	const LuaTable block = asTable(o);
	PointShadowPolicy p = into;
	if (auto err = applyPolicyBackends(block, p))
		return err;
	if (auto err = applyPolicyLayerMetric(block, p))
		return err;
	if (auto err = applyPolicyNumbers(block, p))
		return err;
	if (auto err = applyPolicyOverrides(block, p))
		return err;
	if (auto err = validatePointShadowPolicy(p))
		return err;
	into = std::move(p);
	return std::nullopt;
}

}  // namespace Knodax
