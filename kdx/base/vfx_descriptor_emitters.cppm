module;
#include <fmt/format.h>
#include <glm/glm.hpp>  // vec 值类型（import 不传递）

/**
 * vfx_descriptor 的发射器 schema 分区（`export module vfx_descriptor:emitters;`）。
 *
 * 拆的判据 = 失效形态：本分区只回答「一个 emitter 的字段组合合不合法」
 * （必填/交叉字段/缺省落地/burst 的 marker 展开与时间序），不碰顶层文档一致性，
 * 也不碰 Lua 值的基础形状（:values）与 key 序列（:curves）。错误路径形如
 * `emitters[2].overLife.size[1]`，点名到具体 emitter 与 key。
 */
export module vfx_descriptor:emitters;

import vfx_descriptor;
import :values;
import :curves;
import kdxstd;
import lua_config;

namespace Knodax {

namespace {

/** emitter 顶层允许键。 */
constexpr std::string_view kEmitterKeys[]{"id", "space", "shape", "mesh", "material", "blend",
	"soft", "emit", "bursts", "lifetime", "speed", "spread", "gravity", "drag", "overLife",
	"track"};
/** spread 允许键。 */
constexpr std::string_view kSpreadKeys[]{"angle", "radius", "direction"};
/** overLife 允许键。 */
constexpr std::string_view kOverLifeKeys[]{"size", "color", "spin"};
/** emit 允许键。 */
constexpr std::string_view kEmitKeys[]{"rate"};
/** burst 条目允许键。 */
constexpr std::string_view kBurstKeys[]{"at", "count"};

/** shape 与 mesh 的交叉字段（mesh 档必填且只认白名单；billboard 档出现即拒）。 */
VfxParseResult<void> parseShapeAndMesh(const LuaTable& table, VfxEmitter& emitter,
	std::string_view chunk, std::string_view where) {
	auto shape = parseShape(table, "shape", chunk, where);
	if (!shape)
		return std::unexpected(std::move(shape.error()));
	emitter.shape = *shape;
	const LuaValue meshValue = table["mesh"];
	if (emitter.shape == VfxShape::Mesh) {
		if (!meshValue.valid())
			return vfxError(chunk, where, "'mesh' is required when shape = 'mesh'");
		const auto mesh = meshValue.asString();
		if (!mesh)
			return vfxError(chunk, where, fmt::format("'mesh' must be a string, got {}",
				luaTypeName(meshValue.get_type())));
		if (*mesh != "proc:shard")
			return vfxError(chunk, where, fmt::format("'mesh' = '{}' is not a known mesh "
				"(allowed: proc:shard)", *mesh));
		emitter.mesh = *mesh;
		return {};
	}
	if (meshValue.valid())
		return vfxError(chunk, where, "'mesh' is only allowed when shape = 'mesh'");
	return {};
}

/** material + blend/soft 缺省落地（产物存已解析后的值）。 */
VfxParseResult<void> parseMaterialLook(const LuaTable& table, VfxEmitter& emitter,
	std::string_view chunk, std::string_view where) {
	auto material = parseMaterial(table, "material", chunk, where);
	if (!material)
		return std::unexpected(std::move(material.error()));
	emitter.material = *material;
	emitter.blend = vfxDefaultBlend(emitter.material);
	if (table["blend"].valid()) {
		auto blend = parseBlend(table, "blend", chunk, where);
		if (!blend)
			return std::unexpected(std::move(blend.error()));
		emitter.blend = *blend;
	}
	emitter.soft = vfxDefaultSoft(emitter.material);
	if (table["soft"].valid()) {
		auto soft = optionalBool(table, "soft", emitter.soft, chunk, where);
		if (!soft)
			return std::unexpected(std::move(soft.error()));
		emitter.soft = *soft;
	}
	return {};
}

/** emit.rate（标量效果时间曲线、值 ≥0）。 */
VfxParseResult<void> parseEmitRate(const LuaTable& table, VfxEmitter& emitter,
	double duration, std::string_view chunk, std::string_view where) {
	const LuaValue emitValue = table["emit"];
	if (!emitValue.valid())
		return {};
	const std::string emitWhere = fmt::format("{}.emit", where);
	const LuaTable emitTable = asTable(emitValue);
	if (!emitTable.valid())
		return vfxError(chunk, emitWhere, fmt::format("must be a table, got {}",
			luaTypeName(emitValue.get_type())));
	if (auto error = lintKeys(emitTable, kEmitKeys, chunk, emitWhere); !error)
		return std::unexpected(std::move(error.error()));
	const LuaValue rateValue = emitTable["rate"];
	if (!rateValue.valid())
		return vfxError(chunk, emitWhere, "'rate' is required");
	auto rate = parseScalarCurve(rateValue, chunk, fmt::format("{}.rate", emitWhere), duration);
	if (!rate)
		return std::unexpected(std::move(rate.error()));
	if (auto error = requireScalarAtLeast(*rate, 0.0, chunk,
			fmt::format("{}.rate", emitWhere)); !error)
		return std::unexpected(std::move(error.error()));
	emitter.emitRate = std::move(*rate);
	return {};
}

/** 单枚 burst：at = marker 名或秒数（展开后落在 `[0,duration]`），count 正整数。 */
VfxParseResult<VfxBurst> parseBurstItem(const LuaTable& item, std::string_view itemWhere,
	double duration, const std::map<std::string, double>& markerTimes, std::string_view chunk) {
	if (auto error = lintKeys(item, kBurstKeys, chunk, itemWhere); !error)
		return std::unexpected(std::move(error.error()));
	const LuaValue atValue = item["at"];
	if (!atValue.valid())
		return vfxError(chunk, itemWhere, "'at' is required");
	double at = 0.0;
	if (const auto name = atValue.asString()) {
		const auto found = markerTimes.find(*name);
		if (found == markerTimes.end())
			return vfxError(chunk, itemWhere, fmt::format(
				"'at' = '{}' is not a declared marker", *name));
		at = found->second;
	} else if (const auto seconds = atValue.asDouble()) {
		if (!std::isfinite(*seconds))
			return vfxError(chunk, itemWhere, fmt::format("'at' = {} must be finite", *seconds));
		at = *seconds;
	} else {
		return vfxError(chunk, itemWhere, fmt::format(
			"'at' must be a marker name string or seconds number, got {}",
			luaTypeName(atValue.get_type())));
	}
	if (at < 0.0 || at > duration)
		return vfxError(chunk, itemWhere, fmt::format("'at' resolves to {} outside [0, {}]",
			at, duration));
	auto count = requiredInt(item, "count", chunk, itemWhere);
	if (!count)
		return std::unexpected(std::move(count.error()));
	if (*count <= 0)
		return vfxError(chunk, itemWhere, fmt::format("'count' = {} must be > 0", *count));
	return VfxBurst{at, *count};
}

/** bursts 数组（按解析后时间非降序，乱序点名下标）。 */
VfxParseResult<void> parseBursts(const LuaTable& table, VfxEmitter& emitter, double duration,
	const std::map<std::string, double>& markerTimes, std::string_view chunk,
	std::string_view where) {
	const LuaValue burstsValue = table["bursts"];
	if (!burstsValue.valid())
		return {};
	const std::string burstsWhere = fmt::format("{}.bursts", where);
	const LuaTable burstsTable = asTable(burstsValue);
	if (!burstsTable.valid())
		return vfxError(chunk, burstsWhere, fmt::format("must be an array, got {}",
			luaTypeName(burstsValue.get_type())));
	auto items = arrayValues(burstsTable, chunk, burstsWhere);
	if (!items)
		return std::unexpected(std::move(items.error()));
	std::optional<double> previous;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::string itemWhere = fmt::format("{}[{}]", burstsWhere, i);
		const LuaTable item = asTable((*items)[i]);
		if (!item.valid())
			return vfxError(chunk, itemWhere, fmt::format("burst must be a table, got {}",
				luaTypeName((*items)[i].get_type())));
		auto burst = parseBurstItem(item, itemWhere, duration, markerTimes, chunk);
		if (!burst)
			return std::unexpected(std::move(burst.error()));
		if (previous && burst->at < *previous)
			return vfxError(chunk, itemWhere, fmt::format(
				"burst time {} is out of order (previous {})", burst->at, *previous));
		previous = burst->at;
		emitter.bursts.push_back(*burst);
	}
	return {};
}

/** spread：angle ∈ [0,180]、radius ≥0、direction 缺省 (0,0,1) 且非零。 */
VfxParseResult<void> parseSpread(const LuaTable& table, VfxEmitter& emitter,
	std::string_view chunk, std::string_view where) {
	const LuaValue spreadValue = table["spread"];
	if (!spreadValue.valid())
		return vfxError(chunk, where, "'spread' is required");
	const std::string spreadWhere = fmt::format("{}.spread", where);
	const LuaTable spreadTable = asTable(spreadValue);
	if (!spreadTable.valid())
		return vfxError(chunk, spreadWhere, fmt::format("must be a table, got {}",
			luaTypeName(spreadValue.get_type())));
	if (auto error = lintKeys(spreadTable, kSpreadKeys, chunk, spreadWhere); !error)
		return std::unexpected(std::move(error.error()));
	auto angle = requiredNumber(spreadTable, "angle", chunk, spreadWhere);
	if (!angle)
		return std::unexpected(std::move(angle.error()));
	if (*angle < 0.0 || *angle > 180.0)
		return vfxError(chunk, spreadWhere, fmt::format("'angle' = {} must be in [0, 180]",
			*angle));
	emitter.spread.angle = *angle;
	auto radius = requiredNumber(spreadTable, "radius", chunk, spreadWhere);
	if (!radius)
		return std::unexpected(std::move(radius.error()));
	if (*radius < 0.0)
		return vfxError(chunk, spreadWhere, fmt::format("'radius' = {} must be >= 0", *radius));
	emitter.spread.radius = *radius;
	auto direction = optionalVec3(spreadTable, "direction", glm::dvec3{0.0, 0.0, 1.0}, chunk,
		spreadWhere);
	if (!direction)
		return std::unexpected(std::move(direction.error()));
	if (!(glm::dot(*direction, *direction) > 0.0))
		return vfxError(chunk, spreadWhere, "'direction' must be a non-zero vector");
	emitter.spread.direction = *direction;
	return {};
}

/** lifetime/speed/spread/gravity/drag。 */
VfxParseResult<void> parseEmitterMotion(const LuaTable& table, VfxEmitter& emitter,
	double duration, std::string_view chunk, std::string_view where) {
	const LuaValue lifetimeValue = table["lifetime"];
	if (!lifetimeValue.valid())
		return vfxError(chunk, where, "'lifetime' is required");
	auto lifetime = parseScalarCurveOrNumber(lifetimeValue, chunk,
		fmt::format("{}.lifetime", where), duration);
	if (!lifetime)
		return std::unexpected(std::move(lifetime.error()));
	if (auto error = requireScalarAtLeast(*lifetime, 0.0, chunk,
			fmt::format("{}.lifetime", where)); !error)
		return std::unexpected(std::move(error.error()));
	emitter.lifetime = std::move(*lifetime);
	const LuaValue speedValue = table["speed"];
	if (!speedValue.valid())
		return vfxError(chunk, where, "'speed' is required");
	auto speed = parseScalarCurveOrNumber(speedValue, chunk, fmt::format("{}.speed", where),
		duration);
	if (!speed)
		return std::unexpected(std::move(speed.error()));
	if (auto error = requireScalarAtLeast(*speed, 0.0, chunk, fmt::format("{}.speed", where));
		!error)
		return std::unexpected(std::move(error.error()));
	emitter.speed = std::move(*speed);
	if (auto error = parseSpread(table, emitter, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	auto gravity = optionalVec3(table, "gravity", glm::dvec3{0.0}, chunk, where);
	if (!gravity)
		return std::unexpected(std::move(gravity.error()));
	emitter.gravity = *gravity;
	auto drag = optionalNumber(table, "drag", 0.0, chunk, where);
	if (!drag)
		return std::unexpected(std::move(drag.error()));
	if (*drag < 0.0)
		return vfxError(chunk, where, fmt::format("'drag' = {} must be >= 0", *drag));
	emitter.drag = *drag;
	return {};
}

/** overLife（size/color 必填，spin 可选；时间域 [0,1]）与 track。 */
VfxParseResult<void> parseEmitterVisuals(const LuaTable& table, VfxEmitter& emitter,
	double duration, std::string_view chunk, std::string_view where) {
	const LuaValue overLifeValue = table["overLife"];
	if (!overLifeValue.valid())
		return vfxError(chunk, where, "'overLife' is required");
	const std::string overWhere = fmt::format("{}.overLife", where);
	const LuaTable overTable = asTable(overLifeValue);
	if (!overTable.valid())
		return vfxError(chunk, overWhere, fmt::format("must be a table, got {}",
			luaTypeName(overLifeValue.get_type())));
	if (auto error = lintKeys(overTable, kOverLifeKeys, chunk, overWhere); !error)
		return std::unexpected(std::move(error.error()));
	const LuaValue sizeValue = overTable["size"];
	if (!sizeValue.valid())
		return vfxError(chunk, overWhere, "'size' is required");
	auto size = parseScalarCurve(sizeValue, chunk, fmt::format("{}.size", overWhere), 1.0);
	if (!size)
		return std::unexpected(std::move(size.error()));
	if (auto error = requireScalarAtLeast(*size, 0.0, chunk, fmt::format("{}.size", overWhere));
		!error)
		return std::unexpected(std::move(error.error()));
	emitter.overLife.size = std::move(*size);
	const LuaValue colorValue = overTable["color"];
	if (!colorValue.valid())
		return vfxError(chunk, overWhere, "'color' is required");
	auto color = parseVec4Curve(colorValue, chunk, fmt::format("{}.color", overWhere), 1.0);
	if (!color)
		return std::unexpected(std::move(color.error()));
	if (auto error = requireColorCurve(*color, chunk, fmt::format("{}.color", overWhere));
		!error)
		return std::unexpected(std::move(error.error()));
	emitter.overLife.color = std::move(*color);
	if (overTable["spin"].valid()) {
		auto spin = parseScalarCurve(overTable["spin"], chunk, fmt::format("{}.spin", overWhere),
			1.0);
		if (!spin)
			return std::unexpected(std::move(spin.error()));
		emitter.overLife.spin = std::move(*spin);
	}
	const LuaValue trackValue = table["track"];
	if (!trackValue.valid())
		return vfxError(chunk, where, "'track' is required");
	auto track = parseTrack(trackValue, emitter.space, duration, chunk,
		fmt::format("{}.track", where));
	if (!track)
		return std::unexpected(std::move(track.error()));
	emitter.track = std::move(*track);
	return {};
}

}  // namespace

/**
 * 解析并校验一个 emitter（数组下标用于错误定位；id 唯一性由文档层查）。
 * @param value 原始值（必须是表）
 * @param index 数组下标（错误路径 `emitters[index]`）
 * @param duration 效果时长（曲线/轨迹时间域上界）
 * @param markerTimes marker 名 → 秒（burst 的 `at` 展开用；含缺省后的 end）
 * @param chunk chunk 名
 * @return 已校验且缺省落地的发射器或错误
 */
VfxParseResult<VfxEmitter> parseEmitter(const LuaValue& value, size_t index, double duration,
	const std::map<std::string, double>& markerTimes, std::string_view chunk) {
	const std::string where = fmt::format("emitters[{}]", index);
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, where, fmt::format("must be a table, got {}",
			luaTypeName(value.get_type())));
	if (auto error = lintKeys(table, kEmitterKeys, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	VfxEmitter emitter;
	auto id = requiredString(table, "id", chunk, where);
	if (!id)
		return std::unexpected(std::move(id.error()));
	emitter.id = std::move(*id);
	auto space = parseSpace(table, "space", chunk, where);
	if (!space)
		return std::unexpected(std::move(space.error()));
	emitter.space = *space;
	if (auto error = parseShapeAndMesh(table, emitter, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	if (auto error = parseMaterialLook(table, emitter, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	if (auto error = parseEmitRate(table, emitter, duration, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	if (auto error = parseBursts(table, emitter, duration, markerTimes, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	if (auto error = parseEmitterMotion(table, emitter, duration, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	if (auto error = parseEmitterVisuals(table, emitter, duration, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	return emitter;
}

}  // namespace Knodax
