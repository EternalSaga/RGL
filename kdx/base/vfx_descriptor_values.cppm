module;
#include <fmt/format.h>  // 错误消息拼装（kdxstd 不带 fmt；先例 = audio_config_impl）
#include <glm/glm.hpp>             // vec 值类型（import 不传递，本 TU 用就得自己 include）
#include <glm/gtc/quaternion.hpp>  // glm::dquat

/**
 * vfx_descriptor 的值解析分区（`export module vfx_descriptor:values;`）。
 *
 * 拆的判据 = 数据流方向与失效形态：本分区只做「Lua 值 → 已校验的基础值」这一跳
 * （未知键 lint / 数组形状 / 有限数 / vecN / 枚举白名单 / 曲线 / 轨迹），错误一律带
 * chunk + 路径 + 键值；它不认识 emitter 的字段组合，也不做顶层文档编排（那在 :document，
 * 单发射器的 schema 在 :emitters）。三处失效形态不同轴：值形状错 / 发射器交叉字段错 /
 * 文档级一致性错。
 *
 * 可见性：本分区不被主接口 re-export，外部 import vfx_descriptor 一个名字都看不见；
 * 兄弟分区以 `import :values;` 复用（先例 = rt_assembly:core 的共享内核分区）。
 */
export module vfx_descriptor:values;

import vfx_descriptor;
import kdxstd;
import lua_config;

namespace Knodax {

/** 解析结果的统一别名（错误 = 已带 chunk/路径的可读串）。 */
template <typename T>
using VfxParseResult = std::expected<T, std::string>;

/** 解析失败的统一类型。 */
using VfxParseError = std::unexpected<std::string>;

/**
 * 构造一条点名 chunk / 路径 / 原因的错误。
 * @param chunk chunk 名（文件路径或效果 id）
 * @param where 字段路径（如 `emitters[1].spread.angle`）
 * @param what 原因（含实际键值）
 * @return unexpected 错误串
 */
VfxParseError vfxError(std::string_view chunk, std::string_view where, std::string_view what) {
	return std::unexpected(fmt::format("{}: {}: {}", chunk, where, what));
}

/**
 * 未知键 lint：表里每个键都必须是字符串且落在 allow 中。
 * 只用于 map 形态的表；数组形态走 arrayValues（整数键会被这里拒绝）。
 * @param table 待查表
 * @param allowed 允许的键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 成功或点名第一个未知键的错误
 */
VfxParseResult<void> lintKeys(const LuaTable& table, std::span<const std::string_view> allowed,
	std::string_view chunk, std::string_view where) {
	for (const auto& [key, value] : table.entries()) {
		(void)value;
		const auto name = key.asString();
		if (!name)
			return vfxError(chunk, where,
				fmt::format("table keys must be strings, got {}", luaTypeName(key.get_type())));
		bool known = false;
		for (const auto candidate : allowed) {
			if (*name == candidate) {
				known = true;
				break;
			}
		}
		if (!known)
			return vfxError(chunk, where, fmt::format("unknown key '{}'", *name));
	}
	return {};
}

/**
 * 严格数组：键必须是连续的 0..n-1 整数（luacpp 0-based 方言），按序返回元素。
 * 混进命名键 / 空洞 / 负数下标都拒绝。
 * @param table 待查表
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 元素数组或错误
 */
VfxParseResult<std::vector<LuaValue>> arrayValues(const LuaTable& table, std::string_view chunk,
	std::string_view where) {
	std::vector<LuaValue> out;
	size_t expected = 0;
	for (const auto& [key, value] : table.entries()) {
		const auto index = key.asInt();
		if (!index || *index < 0 || static_cast<size_t>(*index) != expected)
			return vfxError(chunk, where,
				"must be a plain array (contiguous integer keys from 0)");
		out.push_back(value);
		++expected;
	}
	return out;
}

/**
 * 必填键的原始值。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 值或「缺键」错误
 */
VfxParseResult<LuaValue> requiredValue(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return vfxError(chunk, where, fmt::format("'{}' is required", key));
	return value;
}

/**
 * 有限数校验（类型错与 NaN/Inf 分别点名）。
 * @param value 原始值
 * @param chunk chunk 名
 * @param where 字段路径
 * @param what 名字（`'angle'` 或 `[1]`）
 * @return 有限 double 或错误
 */
VfxParseResult<double> finiteNumber(const LuaValue& value, std::string_view chunk,
	std::string_view where, std::string_view what) {
	const auto number = value.asDouble();
	if (!number)
		return vfxError(chunk, where, fmt::format("{} must be a number, got {}", what,
			luaTypeName(value.get_type())));
	if (!std::isfinite(*number))
		return vfxError(chunk, where, fmt::format("{} = {} must be finite", what, *number));
	return *number;
}

/**
 * 必填有限数。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 数值或错误
 */
VfxParseResult<double> requiredNumber(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const auto value = requiredValue(table, key, chunk, where);
	if (!value)
		return std::unexpected(std::move(value.error()));
	return finiteNumber(*value, chunk, where, fmt::format("'{}'", key));
}

/**
 * 可选有限数（缺键 = fallback；存在但坏 = 错误，不静默回落）。
 * @param table 表
 * @param key 键名
 * @param fallback 缺省值
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 数值或错误
 */
VfxParseResult<double> optionalNumber(const LuaTable& table, std::string_view key, double fallback,
	std::string_view chunk, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return fallback;
	return finiteNumber(value, chunk, where, fmt::format("'{}'", key));
}

/**
 * 必填整数（1.5 / 字符串 / 越界都拒绝）。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 整数或错误
 */
VfxParseResult<int> requiredInt(const LuaTable& table, std::string_view key, std::string_view chunk,
	std::string_view where) {
	const auto value = requiredValue(table, key, chunk, where);
	if (!value)
		return std::unexpected(std::move(value.error()));
	if (const auto integer = value->asInt())
		return *integer;
	const auto raw = value->asDouble();
	if (raw)
		return vfxError(chunk, where, fmt::format("'{}' must be an integer, got {}", key, *raw));
	return vfxError(chunk, where, fmt::format("'{}' must be an integer, got {}", key,
		luaTypeName(value->get_type())));
}

/**
 * 可选布尔（缺键 = fallback）。
 * @param table 表
 * @param key 键名
 * @param fallback 缺省值
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 布尔或错误
 */
VfxParseResult<bool> optionalBool(const LuaTable& table, std::string_view key, bool fallback,
	std::string_view chunk, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return fallback;
	const auto parsed = value.asBool();
	if (!parsed)
		return vfxError(chunk, where, fmt::format("'{}' must be a boolean, got {}", key,
			luaTypeName(value.get_type())));
	return *parsed;
}

/**
 * 必填非空字符串。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 字符串或错误
 */
VfxParseResult<std::string> requiredString(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const auto value = requiredValue(table, key, chunk, where);
	if (!value)
		return std::unexpected(std::move(value.error()));
	const auto text = value->asString();
	if (!text)
		return vfxError(chunk, where, fmt::format("'{}' must be a string, got {}", key,
			luaTypeName(value->get_type())));
	if (text->empty())
		return vfxError(chunk, where, fmt::format("'{}' must be a non-empty string", key));
	return *text;
}

/**
 * 严格定长数数组（`{x,y,z}` 形态）：恰好 count 个有限数，多余/缺失分量都拒绝。
 * @param table 表
 * @param count 期望分量数
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 分量数组或错误
 */
VfxParseResult<std::vector<double>> numberArray(const LuaTable& table, size_t count,
	std::string_view chunk, std::string_view where) {
	auto items = arrayValues(table, chunk, where);
	if (!items)
		return std::unexpected(std::move(items.error()));
	if (items->size() != count)
		return vfxError(chunk, where, fmt::format("expected {} components, got {}", count,
			items->size()));
	std::vector<double> out;
	out.reserve(count);
	for (size_t i = 0; i < items->size(); ++i) {
		auto number = finiteNumber((*items)[i], chunk, where, fmt::format("[{}]", i));
		if (!number)
			return std::unexpected(std::move(number.error()));
		out.push_back(*number);
	}
	return out;
}

/**
 * 必填 vec3。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return vec3 或错误
 */
VfxParseResult<glm::dvec3> requiredVec3(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const LuaTable vec = table.getTable(key);
	if (!vec.valid())
		return vfxError(chunk, where, fmt::format("'{}' must be a table of 3 numbers", key));
	auto values = numberArray(vec, 3, chunk, fmt::format("{}.{}", where, key));
	if (!values)
		return std::unexpected(std::move(values.error()));
	return glm::dvec3{(*values)[0], (*values)[1], (*values)[2]};
}

/**
 * 可选 vec3（缺键 = fallback）。
 * @param table 表
 * @param key 键名
 * @param fallback 缺省值
 * @param chunk chunk 名
 * @param where 字段路径
 * @return vec3 或错误
 */
VfxParseResult<glm::dvec3> optionalVec3(const LuaTable& table, std::string_view key,
	glm::dvec3 fallback, std::string_view chunk, std::string_view where) {
	if (!table[key].valid())
		return fallback;
	return requiredVec3(table, key, chunk, where);
}

/**
 * 必填 vec2。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return vec2 或错误
 */
VfxParseResult<glm::dvec2> requiredVec2(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const LuaTable vec = table.getTable(key);
	if (!vec.valid())
		return vfxError(chunk, where, fmt::format("'{}' must be a table of 2 numbers", key));
	auto values = numberArray(vec, 2, chunk, fmt::format("{}.{}", where, key));
	if (!values)
		return std::unexpected(std::move(values.error()));
	return glm::dvec2{(*values)[0], (*values)[1]};
}

/**
 * 必填 vec4。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return vec4 或错误
 */
VfxParseResult<glm::dvec4> requiredVec4(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	const LuaTable vec = table.getTable(key);
	if (!vec.valid())
		return vfxError(chunk, where, fmt::format("'{}' must be a table of 4 numbers", key));
	auto values = numberArray(vec, 4, chunk, fmt::format("{}.{}", where, key));
	if (!values)
		return std::unexpected(std::move(values.error()));
	return glm::dvec4{(*values)[0], (*values)[1], (*values)[2], (*values)[3]};
}

/**
 * 枚举字符串 → VfxSpace。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxSpace> parseSpace(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "caster")
		return VfxSpace::Caster;
	if (*text == "target")
		return VfxSpace::Target;
	if (*text == "between")
		return VfxSpace::Between;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known space "
		"(allowed: caster, target, between)", key, *text));
}

/**
 * 枚举字符串 → VfxMode。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxMode> parseMode(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "oneshot")
		return VfxMode::OneShot;
	if (*text == "loop")
		return VfxMode::Loop;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known mode "
		"(allowed: oneshot, loop)", key, *text));
}

/**
 * 枚举字符串 → VfxShape（ribbon 等未知值在这里被拒）。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxShape> parseShape(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "billboard")
		return VfxShape::Billboard;
	if (*text == "mesh")
		return VfxShape::Mesh;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known shape "
		"(allowed: billboard, mesh)", key, *text));
}

/**
 * 枚举字符串 → VfxMaterial（白名单）。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxMaterial> parseMaterial(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "spark")
		return VfxMaterial::Spark;
	if (*text == "fire_core")
		return VfxMaterial::FireCore;
	if (*text == "ember")
		return VfxMaterial::Ember;
	if (*text == "smoke")
		return VfxMaterial::Smoke;
	if (*text == "frost_mist")
		return VfxMaterial::FrostMist;
	if (*text == "ice_crystal")
		return VfxMaterial::IceCrystal;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known material "
		"(allowed: spark, fire_core, ember, smoke, frost_mist, ice_crystal)", key, *text));
}

/**
 * 枚举字符串 → VfxBlend。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxBlend> parseBlend(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "add")
		return VfxBlend::Add;
	if (*text == "alpha")
		return VfxBlend::Alpha;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known blend "
		"(allowed: add, alpha)", key, *text));
}

/**
 * 枚举字符串 → VfxEventKind（首版只有 light_flash）。
 * @param table 表
 * @param key 键名
 * @param chunk chunk 名
 * @param where 字段路径
 * @return 枚举值或错误
 */
VfxParseResult<VfxEventKind> parseEventKind(const LuaTable& table, std::string_view key,
	std::string_view chunk, std::string_view where) {
	auto text = requiredString(table, key, chunk, where);
	if (!text)
		return std::unexpected(std::move(text.error()));
	if (*text == "light_flash")
		return VfxEventKind::LightFlash;
	return vfxError(chunk, where, fmt::format("'{}' = '{}' is not a known event kind "
		"(allowed: light_flash)", key, *text));
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：space 可读名。 */
std::string_view vfxSpaceName(VfxSpace space) {
	switch (space) {
		case VfxSpace::Caster:
			return "caster";
		case VfxSpace::Target:
			return "target";
		case VfxSpace::Between:
			return "between";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：shape 可读名。 */
std::string_view vfxShapeName(VfxShape shape) {
	switch (shape) {
		case VfxShape::Billboard:
			return "billboard";
		case VfxShape::Mesh:
			return "mesh";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：material 可读名。 */
std::string_view vfxMaterialName(VfxMaterial material) {
	switch (material) {
		case VfxMaterial::Spark:
			return "spark";
		case VfxMaterial::FireCore:
			return "fire_core";
		case VfxMaterial::Ember:
			return "ember";
		case VfxMaterial::Smoke:
			return "smoke";
		case VfxMaterial::FrostMist:
			return "frost_mist";
		case VfxMaterial::IceCrystal:
			return "ice_crystal";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：blend 可读名。 */
std::string_view vfxBlendName(VfxBlend blend) {
	switch (blend) {
		case VfxBlend::Add:
			return "add";
		case VfxBlend::Alpha:
			return "alpha";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：mode 可读名。 */
std::string_view vfxModeName(VfxMode mode) {
	switch (mode) {
		case VfxMode::OneShot:
			return "oneshot";
		case VfxMode::Loop:
			return "loop";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：event kind 可读名。 */
std::string_view vfxEventKindName(VfxEventKind kind) {
	switch (kind) {
		case VfxEventKind::LightFlash:
			return "light_flash";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：track kind 可读名。 */
std::string_view vfxTrackKindName(VfxTrackKind kind) {
	switch (kind) {
		case VfxTrackKind::Transform:
			return "transform";
		case VfxTrackKind::Between:
			return "between";
	}
	return "?";
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：材质 blend 缺省表。 */
VfxBlend vfxDefaultBlend(VfxMaterial material) {
	switch (material) {
		case VfxMaterial::Spark:
		case VfxMaterial::FireCore:
		case VfxMaterial::Ember:
			return VfxBlend::Add;
		case VfxMaterial::Smoke:
		case VfxMaterial::FrostMist:
		case VfxMaterial::IceCrystal:
			return VfxBlend::Alpha;
	}
	return VfxBlend::Add;
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：材质 soft 缺省表。 */
bool vfxDefaultSoft(VfxMaterial material) {
	switch (material) {
		case VfxMaterial::Spark:
		case VfxMaterial::FireCore:
		case VfxMaterial::Ember:
		case VfxMaterial::IceCrystal:
			return false;
		case VfxMaterial::Smoke:
		case VfxMaterial::FrostMist:
			return true;
	}
	return false;
}
}  // namespace Knodax
