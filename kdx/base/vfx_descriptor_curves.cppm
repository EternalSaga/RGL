module;
#include <fmt/format.h>
#include <glm/glm.hpp>             // vec 值类型（import 不传递）
#include <glm/gtc/quaternion.hpp>  // glm::dquat

/**
 * vfx_descriptor 的曲线/轨迹解析分区（`export module vfx_descriptor:curves;`）。
 *
 * 拆的判据 = 失效形态与职责：本分区只认「一串按时间排序的 key」这一形态
 * （标量/vec4 曲线、caster/target 与 between 轨迹），错误点名到 `[...][i].字段`；
 * 标量/vec/枚举的基础形状在 :values，发射器字段组合在 :emitters。拆分触发点 =
 * :values 实测 551/500 代码行（护栏纪律：按职责拆，不压行数）。
 */
export module vfx_descriptor:curves;

import vfx_descriptor;
import :values;
import kdxstd;
import lua_config;

namespace Knodax {

namespace {

/** 曲线 key 的允许键。 */
constexpr std::string_view kCurveKeyNames[]{"t", "v"};
/** caster/target 轨迹 key 的允许键。 */
constexpr std::string_view kTransformKeyNames[]{"t", "pos", "rot", "scale"};
/** between 轨迹 key 的允许键。 */
constexpr std::string_view kBetweenKeyNames[]{"t", "u", "offset", "scale", "yaw_deg"};

/** 曲线条目外层：必须是表且至少 1 项。 */
VfxParseResult<std::vector<LuaValue>> curveItems(const LuaValue& value, std::string_view chunk,
	std::string_view where) {
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, where, fmt::format("must be a curve table, got {}",
			luaTypeName(value.get_type())));
	auto items = arrayValues(table, chunk, where);
	if (!items)
		return std::unexpected(std::move(items.error()));
	if (items->empty())
		return vfxError(chunk, where, "curve must have at least 1 key");
	return items;
}

/** 一个 key 的时间：有限、落在 `[0,domainMax]` 且严格大于前一个（首 key 无前值）。 */
VfxParseResult<double> parseKeyTime(const LuaTable& key, std::optional<double>& previous,
	double domainMax, std::string_view chunk, std::string_view where) {
	auto t = requiredNumber(key, "t", chunk, where);
	if (!t)
		return std::unexpected(std::move(t.error()));
	if (*t < 0.0 || *t > domainMax)
		return vfxError(chunk, where, fmt::format("t = {} must be in [0, {}]", *t, domainMax));
	if (previous && !(*t > *previous))
		return vfxError(chunk, where, fmt::format(
			"t = {} must be strictly greater than previous t = {}", *t, *previous));
	previous = *t;
	return *t;
}

/** key 必须是表（错误带路径与真实类型）。 */
VfxParseResult<LuaTable> keyTable(const LuaValue& value, std::string_view chunk,
	std::string_view where) {
	const LuaTable key = asTable(value);
	if (!key.valid())
		return vfxError(chunk, where, fmt::format("key must be a table, got {}",
			luaTypeName(value.get_type())));
	return key;
}

/** between 轨迹的单 key（字段集互斥、u ∈ [0,1]、scale 非负）。 */
VfxParseResult<VfxBetweenKey> parseBetweenKey(const LuaTable& key, std::string_view keyWhere,
	double duration, std::optional<double>& previous, std::string_view chunk) {
	if (auto error = lintKeys(key, kBetweenKeyNames, chunk, keyWhere); !error)
		return std::unexpected(std::move(error.error()));
	auto t = parseKeyTime(key, previous, duration, chunk, keyWhere);
	if (!t)
		return std::unexpected(std::move(t.error()));
	auto u = requiredNumber(key, "u", chunk, keyWhere);
	if (!u)
		return std::unexpected(std::move(u.error()));
	if (*u < 0.0 || *u > 1.0)
		return vfxError(chunk, keyWhere, fmt::format("'u' = {} must be in [0, 1]", *u));
	auto offset = requiredVec2(key, "offset", chunk, keyWhere);
	if (!offset)
		return std::unexpected(std::move(offset.error()));
	auto scale = requiredVec3(key, "scale", chunk, keyWhere);
	if (!scale)
		return std::unexpected(std::move(scale.error()));
	for (int c = 0; c < 3; ++c)
		if (!((*scale)[c] >= 0.0))
			return vfxError(chunk, keyWhere, fmt::format(
				"'scale' component {} = {} must be >= 0", c, (*scale)[c]));
	auto yaw = requiredNumber(key, "yaw_deg", chunk, keyWhere);
	if (!yaw)
		return std::unexpected(std::move(yaw.error()));
	return VfxBetweenKey{*t, *u, *offset, *scale, *yaw};
}

/** caster/target 轨迹的单 key（rot 必须非零并被归一化、scale 非负）。 */
VfxParseResult<VfxTransformKey> parseTransformKey(const LuaTable& key,
	std::string_view keyWhere, double duration, std::optional<double>& previous,
	std::string_view chunk) {
	if (auto error = lintKeys(key, kTransformKeyNames, chunk, keyWhere); !error)
		return std::unexpected(std::move(error.error()));
	auto t = parseKeyTime(key, previous, duration, chunk, keyWhere);
	if (!t)
		return std::unexpected(std::move(t.error()));
	auto pos = requiredVec3(key, "pos", chunk, keyWhere);
	if (!pos)
		return std::unexpected(std::move(pos.error()));
	auto rot = requiredVec4(key, "rot", chunk, keyWhere);
	if (!rot)
		return std::unexpected(std::move(rot.error()));
	const double len2 = (*rot).x * (*rot).x + (*rot).y * (*rot).y
		+ (*rot).z * (*rot).z + (*rot).w * (*rot).w;
	if (!(len2 > 0.0))
		return vfxError(chunk, keyWhere, "'rot' must be a non-zero quaternion (x,y,z,w)");
	const double inv = 1.0 / std::sqrt(len2);
	auto scale = requiredVec3(key, "scale", chunk, keyWhere);
	if (!scale)
		return std::unexpected(std::move(scale.error()));
	for (int c = 0; c < 3; ++c)
		if (!((*scale)[c] >= 0.0))
			return vfxError(chunk, keyWhere, fmt::format(
				"'scale' component {} = {} must be >= 0", c, (*scale)[c]));
	return VfxTransformKey{*t, *pos,
		glm::dquat{(*rot).w * inv, (*rot).x * inv, (*rot).y * inv, (*rot).z * inv}, *scale};
}

/** 轨迹逐 key 分发：between 档走 parseBetweenKey，其余走 parseTransformKey，共享时间序状态。 */
VfxParseResult<void> appendTrackKey(VfxTrack& track, const LuaTable& key,
	std::string_view keyWhere, double duration, std::optional<double>& previous,
	std::string_view chunk) {
	if (track.kind == VfxTrackKind::Between) {
		auto parsed = parseBetweenKey(key, keyWhere, duration, previous, chunk);
		if (!parsed)
			return std::unexpected(std::move(parsed.error()));
		track.between.push_back(std::move(*parsed));
		return {};
	}
	auto parsed = parseTransformKey(key, keyWhere, duration, previous, chunk);
	if (!parsed)
		return std::unexpected(std::move(parsed.error()));
	track.transform.push_back(std::move(*parsed));
	return {};
}

}  // namespace

/**
 * 标量曲线解析：严格数组、至少 1 key、每 key 只许 `{t,v}`、t 在 `[0,domainMax]` 严格升序、
 * v 有限。
 * @param value 原始值（必须是表）
 * @param chunk chunk 名
 * @param where 字段路径
 * @param domainMax 时间域上界（效果时间 = duration；overLife = 1）
 * @return 曲线或错误
 */
VfxParseResult<VfxScalarCurve> parseScalarCurve(const LuaValue& value, std::string_view chunk,
	std::string_view where, double domainMax) {
	auto items = curveItems(value, chunk, where);
	if (!items)
		return std::unexpected(std::move(items.error()));
	VfxScalarCurve curve;
	curve.keys.reserve(items->size());
	std::optional<double> previous;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::string keyWhere = fmt::format("{}[{}]", where, i);
		auto key = keyTable((*items)[i], chunk, keyWhere);
		if (!key)
			return std::unexpected(std::move(key.error()));
		if (auto error = lintKeys(*key, kCurveKeyNames, chunk, keyWhere); !error)
			return std::unexpected(std::move(error.error()));
		auto t = parseKeyTime(*key, previous, domainMax, chunk, keyWhere);
		if (!t)
			return std::unexpected(std::move(t.error()));
		auto v = requiredNumber(*key, "v", chunk, keyWhere);
		if (!v)
			return std::unexpected(std::move(v.error()));
		curve.keys.push_back(VfxScalarKey{*t, *v});
	}
	return curve;
}

/**
 * 数字或标量曲线：数字按常量曲线（单 key，t=0）收，内部表示统一。
 * @param value 原始值
 * @param chunk chunk 名
 * @param where 字段路径
 * @param domainMax 时间域上界
 * @return 曲线或错误
 */
VfxParseResult<VfxScalarCurve> parseScalarCurveOrNumber(const LuaValue& value,
	std::string_view chunk, std::string_view where, double domainMax) {
	if (value.get_type() == LuaType::Number) {
		auto number = finiteNumber(value, chunk, where, "value");
		if (!number)
			return std::unexpected(std::move(number.error()));
		return VfxScalarCurve{{VfxScalarKey{0.0, *number}}};
	}
	return parseScalarCurve(value, chunk, where, domainMax);
}

/**
 * vec4 曲线解析：形状同标量曲线，v 必须是 4 个有限数。
 * @param value 原始值
 * @param chunk chunk 名
 * @param where 字段路径
 * @param domainMax 时间域上界
 * @return 曲线或错误
 */
VfxParseResult<VfxVec4Curve> parseVec4Curve(const LuaValue& value, std::string_view chunk,
	std::string_view where, double domainMax) {
	auto items = curveItems(value, chunk, where);
	if (!items)
		return std::unexpected(std::move(items.error()));
	VfxVec4Curve curve;
	curve.keys.reserve(items->size());
	std::optional<double> previous;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::string keyWhere = fmt::format("{}[{}]", where, i);
		auto key = keyTable((*items)[i], chunk, keyWhere);
		if (!key)
			return std::unexpected(std::move(key.error()));
		if (auto error = lintKeys(*key, kCurveKeyNames, chunk, keyWhere); !error)
			return std::unexpected(std::move(error.error()));
		auto t = parseKeyTime(*key, previous, domainMax, chunk, keyWhere);
		if (!t)
			return std::unexpected(std::move(t.error()));
		const LuaTable vTable = key->getTable("v");
		if (!vTable.valid())
			return vfxError(chunk, keyWhere, "'v' must be a table of 4 numbers");
		auto v = numberArray(vTable, 4, chunk, fmt::format("{}.v", keyWhere));
		if (!v)
			return std::unexpected(std::move(v.error()));
		curve.keys.push_back(VfxVec4Key{*t, glm::dvec4{(*v)[0], (*v)[1], (*v)[2], (*v)[3]}});
	}
	return curve;
}

/**
 * 标量曲线逐 key 下界校验（寿命/速度/尺寸 ≥0 这一族共用）。
 * @param curve 曲线
 * @param min 下界
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 成功或点名第几个 key 越界
 */
VfxParseResult<void> requireScalarAtLeast(const VfxScalarCurve& curve, double min,
	std::string_view chunk, std::string_view where) {
	for (size_t i = 0; i < curve.keys.size(); ++i) {
		if (curve.keys[i].v < min)
			return vfxError(chunk, where, fmt::format("key[{}] v = {} must be >= {}",
				i, curve.keys[i].v, min));
	}
	return {};
}

/**
 * 颜色曲线值域：每 key RGB ≥0、A ∈ [0,1]。
 * @param curve 曲线
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 成功或点名第几个 key 哪个分量越界
 */
VfxParseResult<void> requireColorCurve(const VfxVec4Curve& curve, std::string_view chunk,
	std::string_view where) {
	for (size_t i = 0; i < curve.keys.size(); ++i) {
		const glm::dvec4& v = curve.keys[i].v;
		for (int c = 0; c < 3; ++c) {
			if (!(v[c] >= 0.0))
				return vfxError(chunk, where, fmt::format(
					"key[{}] rgb[{}] = {} must be >= 0", i, c, v[c]));
		}
		if (!(v.w >= 0.0 && v.w <= 1.0))
			return vfxError(chunk, where, fmt::format("key[{}] a = {} must be in [0, 1]",
				i, v.w));
	}
	return {};
}

/**
 * 轨迹解析（按 space 分支；两档的字段集互斥，对方档的键按未知键拒绝）。
 * 每 key 的 t 必须有限、落在 `[0,duration]` 严格升序；caster/target 的 rot 必须非零并被
 * 归一化；scale 分量非负；between 的 u ∈ [0,1]。
 * @param value 原始值（必须是数组）
 * @param space 发射器空间
 * @param duration 效果时长
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 轨迹或错误
 */
VfxParseResult<VfxTrack> parseTrack(const LuaValue& value, VfxSpace space, double duration,
	std::string_view chunk, std::string_view where) {
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, where, fmt::format("must be an array of keys, got {}",
			luaTypeName(value.get_type())));
	auto items = arrayValues(table, chunk, where);
	if (!items)
		return std::unexpected(std::move(items.error()));
	if (items->empty())
		return vfxError(chunk, where, "track must have at least 1 key");
	VfxTrack track;
	track.kind = space == VfxSpace::Between ? VfxTrackKind::Between : VfxTrackKind::Transform;
	std::optional<double> previous;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::string keyWhere = fmt::format("{}[{}]", where, i);
		auto key = keyTable((*items)[i], chunk, keyWhere);
		if (!key)
			return std::unexpected(std::move(key.error()));
		if (auto error = appendTrackKey(track, *key, keyWhere, duration, previous, chunk); !error)
			return std::unexpected(std::move(error.error()));
	}
	return track;
}

}  // namespace Knodax
