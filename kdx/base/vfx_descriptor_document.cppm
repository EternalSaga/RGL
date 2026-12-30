module;

/**
 * vfx_descriptor 的文档层分区（`module vfx_descriptor:document;`，实现分区）。
 *
 * 拆的判据 = 失效形态：本分区回答「整份导出产物自不自洽」——顶层键集、format/id/mode、
 * duration/markers/events 三方一致性、budget 与 burst 总和、emitter id 唯一性，以及三个
 * 对外入口（表 / 源 / 文件）的定义。单发射器的字段组合在 :emitters，Lua 值的形状在
 * :values；这里的错误都点名到文档级路径（`markers.hit`、`budget.maxParticles`）。
 *
 * 口径裁决：`markers.end` 缺省时按 duration 落地（并参与 burst 的 `at` 展开与
 * events 一致性）；显式给出时只要求落在 `[0,duration]`，**不强制等于 duration**——
 * 运行时按 marker 语义消费它，导出器负责让它与时长对齐。
 */
module vfx_descriptor:document;
import kdxfmt;
import kdxglm;

import vfx_descriptor;
import :values;
import :emitters;
import kdxstd;
import lua_config;
import lua_roles_generated;

namespace Knodax {

namespace {

/** 顶层允许键（作者配置 + 导出合并后的并集）。 */
constexpr std::string_view kRootKeys[]{"format", "id", "mode", "budget", "events", "emitters",
	"duration", "markers"};
/** budget 允许键。 */
constexpr std::string_view kBudgetKeys[]{"maxParticles"};
/** 事件允许键。 */
constexpr std::string_view kEventKeys[]{"kind", "space", "offset", "color", "intensity", "range",
	"duration"};

/** 缺省粒子上限（`budget` 整段或 `maxParticles` 单键缺省时）。 */
constexpr int kDefaultMaxParticles = 2048;
/** 单效果硬上限。 */
constexpr int kHardMaxParticles = 8192;

/** budget 段：缺省 2048、整数、>0、≤8192。 */
VfxParseResult<int> parseBudget(const LuaTable& root, std::string_view chunk) {
	const LuaValue value = root["budget"];
	if (!value.valid())
		return kDefaultMaxParticles;
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, "budget", fmt::format("must be a table, got {}",
			luaTypeName(value.get_type())));
	if (auto error = lintKeys(table, kBudgetKeys, chunk, "budget"); !error)
		return std::unexpected(std::move(error.error()));
	if (!table["maxParticles"].valid())
		return kDefaultMaxParticles;
	auto maxParticles = requiredInt(table, "maxParticles", chunk, "budget");
	if (!maxParticles)
		return std::unexpected(std::move(maxParticles.error()));
	if (*maxParticles <= 0)
		return vfxError(chunk, "budget.maxParticles", fmt::format("= {} must be > 0",
			*maxParticles));
	if (*maxParticles > kHardMaxParticles)
		return vfxError(chunk, "budget.maxParticles", fmt::format("= {} exceeds hard cap {}",
			*maxParticles, kHardMaxParticles));
	return maxParticles;
}

/**
 * markers 段：逐名有限数、落在 `[0,duration]`；release/hit 必填；end 缺省按 duration。
 * @return {markers, marker 名→秒 的查找表（含缺省后的 end）}
 */
VfxParseResult<std::pair<VfxMarkers, std::map<std::string, double>>> parseMarkers(
	const LuaTable& root, double duration, std::string_view chunk) {
	const LuaValue value = root["markers"];
	if (!value.valid())
		return vfxError(chunk, "markers", "'markers' is required");
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, "markers", fmt::format("must be a table, got {}",
			luaTypeName(value.get_type())));
	std::map<std::string, double> times;
	for (const auto& [key, item] : table.entries()) {
		const auto name = key.asString();
		if (!name || name->empty())
			return vfxError(chunk, "markers", "marker names must be non-empty strings");
		const auto seconds = item.asDouble();
		if (!seconds)
			return vfxError(chunk, fmt::format("markers.{}", *name),
				fmt::format("must be a number, got {}", luaTypeName(item.get_type())));
		if (!std::isfinite(*seconds) || *seconds < 0.0 || *seconds > duration)
			return vfxError(chunk, fmt::format("markers.{}", *name), fmt::format(
				"= {} must be finite and in [0, {}]", *seconds, duration));
		times.emplace(*name, *seconds);
	}
	if (!times.contains("release"))
		return vfxError(chunk, "markers", "missing required marker 'release'");
	if (!times.contains("hit"))
		return vfxError(chunk, "markers", "missing required marker 'hit'");
	if (!times.contains("end"))
		times.emplace("end", duration);
	VfxMarkers markers;
	markers.release = times.at("release");
	markers.hit = times.at("hit");
	markers.end = times.at("end");
	return std::pair{markers, std::move(times)};
}

/** 单个事件条目：字段齐全、值域合法（名字已由外层对过 marker）。 */
VfxParseResult<VfxEvent> parseEventEntry(std::string_view name, const LuaValue& item,
	std::string_view chunk) {
	const std::string where = fmt::format("events['{}']", name);
	const LuaTable eventTable = asTable(item);
	if (!eventTable.valid())
		return vfxError(chunk, where, fmt::format("must be a table, got {}",
			luaTypeName(item.get_type())));
	if (auto error = lintKeys(eventTable, kEventKeys, chunk, where); !error)
		return std::unexpected(std::move(error.error()));
	VfxEvent event;
	event.name = std::string{name};
	auto kind = parseEventKind(eventTable, "kind", chunk, where);
	if (!kind)
		return std::unexpected(std::move(kind.error()));
	event.kind = *kind;
	auto space = parseSpace(eventTable, "space", chunk, where);
	if (!space)
		return std::unexpected(std::move(space.error()));
	event.space = *space;
	auto offset = requiredVec3(eventTable, "offset", chunk, where);
	if (!offset)
		return std::unexpected(std::move(offset.error()));
	event.offset = *offset;
	auto color = requiredVec3(eventTable, "color", chunk, where);
	if (!color)
		return std::unexpected(std::move(color.error()));
	for (int c = 0; c < 3; ++c)
		if (!((*color)[c] >= 0.0))
			return vfxError(chunk, where, fmt::format(
				"'color' component {} = {} must be >= 0", c, (*color)[c]));
	event.color = *color;
	auto intensity = requiredNumber(eventTable, "intensity", chunk, where);
	if (!intensity)
		return std::unexpected(std::move(intensity.error()));
	if (*intensity < 0.0)
		return vfxError(chunk, where, fmt::format("'intensity' = {} must be >= 0",
			*intensity));
	event.intensity = *intensity;
	auto range = requiredNumber(eventTable, "range", chunk, where);
	if (!range)
		return std::unexpected(std::move(range.error()));
	if (!(*range > 0.0))
		return vfxError(chunk, where, fmt::format("'range' = {} must be > 0", *range));
	event.range = *range;
	auto eventDuration = requiredNumber(eventTable, "duration", chunk, where);
	if (!eventDuration)
		return std::unexpected(std::move(eventDuration.error()));
	if (!(*eventDuration > 0.0))
		return vfxError(chunk, where, fmt::format("'duration' = {} must be > 0",
			*eventDuration));
	event.duration = *eventDuration;
	return event;
}

/** events 段：键必须是 marker 名；首版只有 light_flash；未知键/坏值全拒。 */
VfxParseResult<std::map<std::string, VfxEvent>> parseEvents(const LuaTable& root,
	const std::map<std::string, double>& markerTimes, std::string_view chunk) {
	const LuaValue value = root["events"];
	std::map<std::string, VfxEvent> events;
	if (!value.valid())
		return events;
	const LuaTable table = asTable(value);
	if (!table.valid())
		return vfxError(chunk, "events", fmt::format("must be a table, got {}",
			luaTypeName(value.get_type())));
	for (const auto& [key, item] : table.entries()) {
		const auto name = key.asString();
		if (!name || name->empty())
			return vfxError(chunk, "events", "event names must be non-empty strings");
		if (!markerTimes.contains(*name))
			return vfxError(chunk, fmt::format("events['{}']", *name),
				"has no matching marker of the same name");
		auto event = parseEventEntry(*name, item, chunk);
		if (!event)
			return std::unexpected(std::move(event.error()));
		// 事件时刻 = 同名 marker 的秒数（运行时按 (prev,cur] 判跨越，不在运行时重查 marker 表）
		event->at = markerTimes.at(*name);
		events.emplace(*name, std::move(*event));
	}
	return events;
}

/** emitters 数组：非空、id 唯一、burst 总和记账（budget 交叉检查在调用方）。 */
VfxParseResult<int64_t> parseEmitters(const LuaTable& root, VfxDescriptor& descriptor,
	const std::map<std::string, double>& markerTimes, std::string_view chunk) {
	const LuaValue emittersValue = root["emitters"];
	if (!emittersValue.valid())
		return vfxError(chunk, "emitters", "'emitters' is required");
	const LuaTable emittersTable = asTable(emittersValue);
	if (!emittersTable.valid())
		return vfxError(chunk, "emitters", fmt::format("must be an array, got {}",
			luaTypeName(emittersValue.get_type())));
	auto items = arrayValues(emittersTable, chunk, "emitters");
	if (!items)
		return std::unexpected(std::move(items.error()));
	if (items->empty())
		return vfxError(chunk, "emitters", "must contain at least one emitter");
	std::set<std::string> ids;
	int64_t totalBurstCount = 0;
	for (size_t i = 0; i < items->size(); ++i) {
		auto emitter = parseEmitter((*items)[i], i, descriptor.duration, markerTimes, chunk);
		if (!emitter)
			return std::unexpected(std::move(emitter.error()));
		if (!ids.insert(emitter->id).second)
			return vfxError(chunk, fmt::format("emitters[{}].id", i),
				fmt::format("duplicate emitter id '{}'", emitter->id));
		for (const VfxBurst& burst : emitter->bursts)
			totalBurstCount += burst.count;
		descriptor.emitters.push_back(std::move(*emitter));
	}
	return totalBurstCount;
}

/** 顶层头字段：format/id/mode/duration（值层与范围逐条点名）。 */
VfxParseResult<void> parseHeader(const LuaTable& root, VfxDescriptor& descriptor,
	std::string_view chunk) {
	auto format = requiredInt(root, "format", chunk, "root");
	if (!format)
		return std::unexpected(std::move(format.error()));
	if (*format != 1)
		return vfxError(chunk, "format", fmt::format("= {} must be 1", *format));
	descriptor.format = *format;
	auto id = requiredString(root, "id", chunk, "root");
	if (!id)
		return std::unexpected(std::move(id.error()));
	descriptor.id = std::move(*id);
	auto mode = parseMode(root, "mode", chunk, "root");
	if (!mode)
		return std::unexpected(std::move(mode.error()));
	descriptor.mode = *mode;
	auto duration = requiredNumber(root, "duration", chunk, "root");
	if (!duration)
		return std::unexpected(std::move(duration.error()));
	if (!(*duration > 0.0))
		return vfxError(chunk, "duration", fmt::format("= {} must be > 0", *duration));
	descriptor.duration = *duration;
	return {};
}

/** marker ↔ events 双向一致性（events 侧对 marker 的检查在 parseEvents 里）。 */
VfxParseResult<void> checkMarkerEvents(const std::map<std::string, double>& markerTimes,
	const std::map<std::string, VfxEvent>& events, std::string_view chunk) {
	for (const auto& [name, seconds] : markerTimes) {
		(void)seconds;
		if (name == "release" || name == "hit" || name == "end")
			continue;
		if (!events.contains(name))
			return vfxError(chunk, fmt::format("markers.{}", name),
				"has no matching declaration in 'events'");
	}
	return {};
}

}  // namespace

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：已执行根表的纯函数校验与编排。 */
std::expected<VfxDescriptor, std::string> parseVfxDescriptorTable(const LuaTable& root,
	std::string_view chunkName) {
	if (!root.valid())
		return vfxError(chunkName, "root", "must be a table");
	if (auto error = lintKeys(root, kRootKeys, chunkName, "root"); !error)
		return std::unexpected(std::move(error.error()));

	VfxDescriptor descriptor;
	if (auto error = parseHeader(root, descriptor, chunkName); !error)
		return std::unexpected(std::move(error.error()));

	auto budget = parseBudget(root, chunkName);
	if (!budget)
		return std::unexpected(std::move(budget.error()));
	descriptor.maxParticles = *budget;

	auto markers = parseMarkers(root, descriptor.duration, chunkName);
	if (!markers)
		return std::unexpected(std::move(markers.error()));
	descriptor.markers = markers->first;

	auto events = parseEvents(root, markers->second, chunkName);
	if (!events)
		return std::unexpected(std::move(events.error()));
	descriptor.events = std::move(*events);

	if (auto error = checkMarkerEvents(markers->second, descriptor.events, chunkName); !error)
		return std::unexpected(std::move(error.error()));

	auto totalBurstCount = parseEmitters(root, descriptor, markers->second, chunkName);
	if (!totalBurstCount)
		return std::unexpected(std::move(totalBurstCount.error()));
	if (*totalBurstCount > descriptor.maxParticles)
		return vfxError(chunkName, "budget.maxParticles", fmt::format(
			"= {} is smaller than the total burst count {} (all emitters)",
			descriptor.maxParticles, *totalBurstCount));
	return descriptor;
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：源码 → parseLuaConfig → 表校验。 */
std::expected<VfxDescriptor, std::string> parseVfxDescriptor(std::string_view source,
	std::string_view chunkName) {
	auto root = parseLuaConfig(source, chunkName, kLuaRoleDescriptorVfx);
	if (!root)
		return std::unexpected(root.error());
	return parseVfxDescriptorTable(*root, chunkName);
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：唯一的文件 IO 入口 + id 与基名对账。 */
std::expected<VfxDescriptor, std::string> loadVfxDescriptorFile(std::string_view path) {
	auto root = loadLuaConfigFile(path, kLuaRoleDescriptorVfx);
	if (!root)
		return std::unexpected(fmt::format("{}: {}", path, root.error()));
	auto descriptor = parseVfxDescriptorTable(*root, path);
	if (!descriptor)
		return descriptor;
	std::string base = std::filesystem::path(std::string(path)).filename().string();
	constexpr std::string_view kSuffix = ".kdx.lua";
	if (base.size() > kSuffix.size() && base.ends_with(kSuffix))
		base.resize(base.size() - kSuffix.size());
	if (descriptor->id != base)
		return std::unexpected(fmt::format("{}: id '{}' does not match file basename '{}'",
			path, descriptor->id, base));
	return descriptor;
}

}  // namespace Knodax
