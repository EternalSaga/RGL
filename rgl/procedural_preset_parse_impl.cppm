module;
#include <sol/sol.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <fmt/ranges.h>  // fmt::join（未知键名单拼成一行）
/**
 * procedural_preset_parse 的实现分区单元（module procedural_preset_parse:impl;）。
 *
 * 【为什么从 procedural_preset_data:impl 拆出来】那个文件实测 **475 代码行 / 上限 500**，
 * 而 4b-1（闭式追交器）要往"校验"这一侧加东西 ⟹ 按护栏纪律**贴着上限就主动拆到有余量**，
 * 不等下一个改动撞墙。缝 = **输入形态**：本单元吃"磁盘上的一个路径"（失效形态 = 该炸没炸），
 * 剩下的 procedural_preset_data:impl 吃"一次查表请求"（失效形态 = 该装载没装载 / 该出声没出声）。
 * 完整裁决 → 本模块接口 `procedural_preset_parse.cppm` 的头注释。
 *
 * 【搬移无损性】本单元的函数体**逐字搬自** procedural_preset_data_impl.cppm（除下面
 * parseProceduralPresetFile 是把原先写在装载器里的调用序列整段搬过来），非注释行多重集差 = 0
 * 的核对方式与读数 → docs/rtgi批2_场景TLAS.md §1.9.6。
 *
 * 【可见性】定义**不带 export**（导出实体在接口 procedural_preset_parse.cppm 里声明）；
 * §1.1 禁 partition 实现单元内带 export 的实体。
 */
module procedural_preset_parse:impl;

import procedural_preset_parse;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vkerror;   // Error / ErrorCode / Error::describe
import procedural_preset_types;  // 判据函数（checkProceduralPresetValues 等，本单元不重述任何阈值）

namespace RGL {
namespace {

// ── 数据档的**结构**约定（写死在解析器里 = 单一来源；档里多一个键或少一个键即启动错误）──
constexpr std::string_view kRootPresetsKey = "presets";
constexpr std::string_view kEntryKeys[]{"type", "key", "shape", "role", "geometry", "appearance"};
constexpr std::string_view kAppearanceKeys[]{"baseColor", "metallic", "roughness"};
constexpr std::string_view kBoxKeys[]{"halfExtent"};
constexpr std::string_view kBox3Keys[]{"halfWidth", "halfHeight", "halfThickness"};
constexpr std::string_view kSphereKeys[]{"radius", "stacks", "slices"};
/** baseColor 四个分量的键路径后缀（错误消息用；下标即 lua 的 1 起索引）。 */
constexpr std::array<const char*, 4> kComponentNames{"r", "g", "b", "a"};
/** baseColor 的分量数（rgba；alpha 必须恰为 1，见 `parseColor`）。 */
constexpr int kColorComponents = 4;
/** 合法 role 拼写（判据角色；其余预设该键缺席 = 不担任任何判据对象）。 */
constexpr std::array<std::string_view, 2> kKnownRoles{kProcRoleGround, kProcRoleWall};
/** 启动错误（消息一律点名数据档路径 = 可归因的第一半；键路径 = 第二半）。 */
Error dataError(std::string_view path, std::string_view detail) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("procedural preset data ({}): {}", path, detail)};
}

/** sol::type 的白话名（错误消息用；不 switch 全枚举——-Wcovered-switch-default 红线）。 */
std::string_view luaKindName(sol::type t) {
	if (t == sol::type::none || t == sol::type::lua_nil)
		return "nil（键缺失）";
	if (t == sol::type::boolean)
		return "boolean";
	if (t == sol::type::number)
		return "number";
	if (t == sol::type::string)
		return "string";
	if (t == sol::type::table)
		return "table";
	return "other";
}

/**
 * 「表里出现了键表**不认识**的键」= 启动错误（不是 warn）。口径与理由见模块头。
 * @param allowed 该段允许的键名集合（与必填键判据**同源**，别抄两处）
 */
std::expected<void, Error> rejectUnknownKeys(const sol::table& t, std::string_view where,
	std::span<const std::string_view> allowed, std::string_view path) {
	for (auto&& kv : t) {
		sol::optional<std::string> k = kv.first.as<sol::optional<std::string>>();
		if (!k)
			return std::unexpected(dataError(path, fmt::format(
				"{} 段只准用字符串键（准：{}）", where, fmt::join(allowed, "/"))));
		if (std::ranges::find(allowed, *k) == allowed.end())
			return std::unexpected(dataError(path, fmt::format(
				"{} 段有未知键 '{}'（准：{}）", where, *k, fmt::join(allowed, "/"))));
	}
	return {};
}

/** 必填数字键：缺失 / 非数字 / 非有限值（NaN、±inf）都点名（sol2 会把 "0.5" 强转成 0.5，
 *  非数字串与表/布尔在这里拦下）。keyPath = 错误消息里的全路径。 */
template <class K>
std::expected<double, Error> readNum(const sol::table& t, std::string_view keyPath, K key,
	std::string_view path) {
	const sol::type ty = t[key].get_type();
	if (ty != sol::type::number)
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 应为 number，实得 {}", keyPath, luaKindName(ty))));
	const double v = t[key].template get<double>();
	if (!std::isfinite(v))
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 必须是有限数，实得 {}", keyPath, v)));
	return v;
}

/** 必填整数键（stacks / slices）：非整数（1.5 / NaN）是登记错误，不是"差不多"。 */
template <class K>
std::expected<uint32_t, Error> readInt(const sol::table& t, std::string_view keyPath, K key,
	std::string_view path) {
	auto v = readNum(t, keyPath, key, path);
	if (!v)
		return std::unexpected(v.error());
	if (*v < 0.0 || *v != std::floor(*v) || *v > 4294967295.0)
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 应为非负整数，实得 {}", keyPath, *v)));
	return static_cast<uint32_t>(*v);
}

/** 必填字符串键：缺失 / 非串 / 空串都点名（type 与 key 没有缺省语义可言）。 */
template <class K>
std::expected<std::string, Error> readStr(const sol::table& t, std::string_view keyPath,
	K key, std::string_view path) {
	const sol::type ty = t[key].get_type();
	if (ty != sol::type::string)
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 应为 string，实得 {}", keyPath, luaKindName(ty))));
	std::string v = t[key].template get<std::string>();
	if (v.empty())
		return std::unexpected(dataError(path, fmt::format("键 '{}' 不得为空串", keyPath)));
	return v;
}

/** 子表读取：键不在 = nullopt（调用方决定"缺席"是否合法）；非表点名。 */
template <class K>
std::expected<std::optional<sol::table>, Error> readBlock(const sol::table& t,
	std::string_view keyPath, K key, std::string_view path) {
	const sol::type ty = t[key].get_type();
	if (ty == sol::type::none || ty == sol::type::lua_nil)
		return {std::nullopt};
	if (ty != sol::type::table)
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 应为 table，实得 {}", keyPath, luaKindName(ty))));
	return {t[key].template get<sol::table>()};
}

/** 可选字符串键（只有 role 用它：缺席 = 该预设不担任任何判据角色）。 */
template <class K>
std::expected<std::string, Error> readStrOpt(const sol::table& t, std::string_view keyPath,
	K key, std::string_view path) {
	const sol::type ty = t[key].get_type();
	if (ty == sol::type::none || ty == sol::type::lua_nil)
		return std::string{};
	if (ty != sol::type::string)
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 应为 string，实得 {}", keyPath, luaKindName(ty))));
	std::string v = t[key].template get<std::string>();
	if (v.empty())
		return std::unexpected(dataError(path, fmt::format("键 '{}' 不得为空串（不写 = 省略该键）", keyPath)));
	return v;
}

/** 必填的 [0,1] 区间数（metallic / roughness 共用；越界 = 登记错误，不钳制）。 */
template <class K>
std::expected<void, Error> readUnit(const sol::table& t, std::string_view keyPath, K key,
	std::string_view path, float& dst) {
	auto v = readNum(t, keyPath, key, path);
	if (!v)
		return std::unexpected(v.error());
	if (!(*v >= 0.0 && *v <= 1.0))
		return std::unexpected(dataError(path,
			fmt::format("键 '{}' 须 ∈ [0, 1]，实得 {}", keyPath, *v)));
	dst = static_cast<float>(*v);
	return {};
}

/**
 * `appearance.baseColor` 四元表（三分量 ∈ (0,1]、alpha 恰 1）。
 * 值域与 `checkProceduralPresetValues` 有意**重叠**：装载期先拦形态错（点名键路径与实得值），
 * 判据函数再作为"纯函数可独立单测"的那一份（tests 直接喂内存对象，不碰磁盘）。
 */
std::expected<glm::vec4, Error> parseColor(const sol::table& appearance, std::string_view where,
	std::string_view path) {
	auto block = readBlock(appearance, fmt::format("{}.baseColor", where), "baseColor", path);
	if (!block)
		return std::unexpected(block.error());
	if (!*block)
		return std::unexpected(dataError(path,
			fmt::format("{}.baseColor 必填（rgba 四元表）", where)));
	const sol::table color = **block;
	if (static_cast<int>(color.size()) != kColorComponents)
		return std::unexpected(dataError(path, fmt::format("{}.baseColor 应为 {} 个分量，实得 {}",
			where, kColorComponents, color.size())));
	glm::vec4 out{0.0f, 0.0f, 0.0f, 1.0f};
	for (int i = 0; i < kColorComponents; ++i) {
		const std::string keyPath = fmt::format("{}.baseColor[{}]", where, kComponentNames[i]);
		// 🔴 键是**整数** i+1（lua 的数组下标），不是字符串 "1"：t["1"] 与 t[1] 是两回事，
		// 传字符串键会读到 nil，症状是"每个分量都缺"（本刀实测踩过，报错长得像档写坏了）。
		auto v = readNum(color, keyPath, i + 1, path);
		if (!v)
			return std::unexpected(v.error());
		// 三分量 ∈ (0,1]：0 会让色度距离的分母退化、也让"这枚是黑的"混进合法值；
		// alpha 恒 1：混合模式不是预设这一层能表达的东西（GltfPrimitive::alphaModeBlend 另有来源）。
		if (i < 3 && !(*v > 0.0 && *v <= 1.0))
			return std::unexpected(dataError(path,
				fmt::format("键 '{}' 须 ∈ (0, 1]（线性域），实得 {}", keyPath, *v)));
		if (i == 3 && *v != 1.0)
			return std::unexpected(dataError(path,
				fmt::format("键 '{}' 必须恰为 1.0（不透明），实得 {}", keyPath, *v)));
		out[i] = static_cast<float>(*v);  // 落库处收窄（Lua 本体是 double）
	}
	return out;
}

/** `appearance` 段解析（baseColor + metallic + roughness，全部必填、值域严格）。 */
std::expected<ProceduralPresetAppearance, Error> parseAppearance(const sol::table& entry,
	std::string_view where, std::string_view path) {
	const std::string blockPath = fmt::format("{}.appearance", where);
	auto block = readBlock(entry, blockPath, "appearance", path);
	if (!block)
		return std::unexpected(block.error());
	if (!*block)
		return std::unexpected(dataError(path,
			fmt::format("{} 缺 appearance 段（外观没有缺省值可言）", where)));
	const sol::table appearance = **block;
	if (auto r = rejectUnknownKeys(appearance, blockPath, kAppearanceKeys, path); !r)
		return std::unexpected(r.error());
	ProceduralPresetAppearance out;
	auto color = parseColor(appearance, blockPath, path);
	if (!color)
		return std::unexpected(color.error());
	out.baseColor = *color;
	if (auto r = readUnit(appearance, blockPath + ".metallic", "metallic", path, out.metallic); !r)
		return std::unexpected(r.error());
	if (auto r = readUnit(appearance, blockPath + ".roughness", "roughness", path, out.roughness); !r)
		return std::unexpected(r.error());
	return out;
}

/** shape → `geometry` 段允许的键集（未知键判据与必填键判据同源，别抄两处）。 */
std::span<const std::string_view> geometryKeysOf(ProcShapeKind shape) {
	if (shape == ProcShapeKind::box3)
		return kBox3Keys;
	if (shape == ProcShapeKind::uvSphere)
		return kSphereKeys;
	return kBoxKeys;
}

/** 读一个几何数字键（键路径与收窄只写一遍）。 */
std::expected<void, Error> readGeomNum(const sol::table& geometry, std::string_view where,
	const char* key, std::string_view path, float& dst) {
	const std::string keyPath = fmt::format("{}.geometry.{}", where, key);
	auto v = readNum(geometry, keyPath, key, path);
	if (!v)
		return std::unexpected(v.error());
	dst = static_cast<float>(*v);  // 落库处收窄（数据档本体是 double）
	return {};
}

/** `geometry` 段按形态取键（box3 三个半轴 / uv_sphere 半径 + 两个分段数）。 */
std::expected<void, Error> parseShapeGeometry(const sol::table& geometry, ProceduralPreset& preset,
	std::string_view where, std::string_view path) {
	if (preset.shape == ProcShapeKind::box)
		return readGeomNum(geometry, where, "halfExtent", path, preset.halfExtent);
	if (preset.shape == ProcShapeKind::box3) {
		if (auto r = readGeomNum(geometry, where, "halfWidth", path, preset.halfWidth); !r)
			return r;
		if (auto r = readGeomNum(geometry, where, "halfHeight", path, preset.halfHeight); !r)
			return r;
		return readGeomNum(geometry, where, "halfThickness", path, preset.halfThickness);
	}
	if (auto r = readGeomNum(geometry, where, "radius", path, preset.radius); !r)
		return r;
	const std::string stacksPath = fmt::format("{}.geometry.stacks", where);
	auto stacks = readInt(geometry, stacksPath, "stacks", path);
	if (!stacks)
		return std::unexpected(stacks.error());
	preset.stacks = *stacks;
	const std::string slicesPath = fmt::format("{}.geometry.slices", where);
	auto slices = readInt(geometry, slicesPath, "slices", path);
	if (!slices)
		return std::unexpected(slices.error());
	preset.slices = *slices;
	return {};
}

/**
 * `geometry` 段解析。
 *
 * 🔴 **唯一**合法的缺席：`shape = "box"` 且不写 geometry ⟹ 继承本档里第一枚**声明了** geometry
 * 的 box 条目（地面与盒同几何，那半轴只写一份）。这不是"回落默认值"：找不到可继承的那枚
 * = 启动错误，且继承的是**已加载的值**而不是另一个字面数。
 */
std::expected<void, Error> parseGeometry(const sol::table& entry, ProceduralPreset& preset,
	bool& inheritsBoxGeometry, std::string_view where, std::string_view path) {
	const std::string blockPath = fmt::format("{}.geometry", where);
	auto block = readBlock(entry, blockPath, "geometry", path);
	if (!block)
		return std::unexpected(block.error());
	if (!*block) {
		if (preset.shape != ProcShapeKind::box)
			return std::unexpected(dataError(path, fmt::format(
				"{} 缺 geometry 段（只有 shape = \"box\" 可以省略，用于与盒同几何）", where)));
		inheritsBoxGeometry = true;
		return {};
	}
	const sol::table geometry = **block;
	if (auto r = rejectUnknownKeys(geometry, blockPath, geometryKeysOf(preset.shape), path); !r)
		return std::unexpected(r.error());
	return parseShapeGeometry(geometry, preset, where, path);
}

/** `role` 校验：只准 `ground` / `wall` 或省略（拼错的 role 会让可用性判据找错判据对象）。 */
std::expected<std::string, Error> parseRole(const sol::table& item, std::string_view where,
	std::string_view path) {
	auto role = readStrOpt(item, fmt::format("{}.role", where), "role", path);
	if (!role)
		return std::unexpected(role.error());
	if (role->empty() || std::ranges::contains(kKnownRoles, *role))
		return role;
	return std::unexpected(dataError(path, fmt::format("键 '{}.role' 只准 \"ground\" / \"wall\"（或省略），实得 '{}'",
		where, *role)));
}

/** 单条目解析（type / key / shape / role / geometry / appearance；值域校验在调用方，它要全表）。 */
std::expected<ProceduralPreset, Error> parseEntry(const sol::table& item, int index,
	bool& inheritsBoxGeometry, std::string_view path) {
	const std::string where = fmt::format("presets[{}]", index);
	if (auto r = rejectUnknownKeys(item, where, kEntryKeys, path); !r)
		return std::unexpected(r.error());
	ProceduralPreset preset;
	auto type = readStr(item, where + ".type", "type", path);
	if (!type)
		return std::unexpected(type.error());
	preset.type = *type;
	auto key = readStr(item, where + ".key", "key", path);
	if (!key)
		return std::unexpected(key.error());
	preset.key = *key;
	auto shape = readStr(item, where + ".shape", "shape", path);
	if (!shape)
		return std::unexpected(shape.error());
	const auto kind = procShapeKindOf(*shape);
	if (!kind)
		return std::unexpected(dataError(path, fmt::format(
			"键 '{}.shape' 未知拼写 '{}'（准：box / box3 / uv_sphere）", where, *shape)));
	preset.shape = *kind;
	auto role = parseRole(item, where, path);
	if (!role)
		return std::unexpected(role.error());
	preset.role = *role;
	if (auto r = parseGeometry(item, preset, inheritsBoxGeometry, where, path); !r)
		return std::unexpected(r.error());
	auto appearance = parseAppearance(item, where, path);
	if (!appearance)
		return std::unexpected(appearance.error());
	preset.appearance = *appearance;
	return preset;
}

/** 逐条读 entries（顺带记录哪些条目省略了 geometry，供第二遍继承）。 */
std::expected<ProceduralPresetTable, Error> parseEntries(const sol::table& entries,
	std::vector<bool>& inherit, std::vector<size_t>& declaredBox, std::string_view path) {
	ProceduralPresetTable table;
	for (int i = 1; i <= static_cast<int>(entries.size()); ++i) {
		const sol::type ty = entries[i].get_type();
		if (ty != sol::type::table)
			return std::unexpected(dataError(path, fmt::format("presets[{}] 应为 table，实得 {}",
				i, luaKindName(ty))));
		bool entryInherits = false;
		auto preset = parseEntry(entries[i].get<sol::table>(), i, entryInherits, path);
		if (!preset)
			return std::unexpected(preset.error());
		// 🔴 记录的是"**声明了** geometry 的 box 条目下标"，不是"halfExtent > 0 的那枚"：
		// 用值当条件会让"盒的半轴写成 0"这条违例**换出口**（报成"地面无可继承"而不是
		// "halfExtent 须 > 0"），归因就指错了地方（本刀实测踩过）。值域由校验管，继承只管来源。
		if (!entryInherits && preset->shape == ProcShapeKind::box)
			declaredBox.push_back(table.presets.size());
		inherit.push_back(entryInherits);
		table.presets.push_back(std::move(*preset));
	}
	return table;
}

/**
 * geometry 继承的第二遍（第一遍要按序看到盒那枚才能继承，故分两遍；两遍都在装载器内，
 * 中间没有任何"先入库再修"的窗口）。
 * @return 找不到可继承的那枚 = Error
 */
std::expected<void, Error> applyGeometryInheritance(ProceduralPresetTable& table,
	const std::vector<bool>& inherit, const std::vector<size_t>& declaredBox, std::string_view path) {
	if (declaredBox.empty()) {
		for (size_t i = 0; i < table.presets.size(); ++i)
			if (inherit[i])
				return std::unexpected(dataError(path, fmt::format(
					"presets[{}] 省略了 geometry，但本档没有任何声明了 geometry 的 box 条目可继承", i + 1)));
		return {};
	}
	const float donor = table.presets[declaredBox.front()].halfExtent;
	for (size_t i = 0; i < table.presets.size(); ++i)
		if (inherit[i])
			table.presets[i].halfExtent = donor;
	return {};
}

/**
 * 结构前提：`type` / `key` 两两不重，且**恰好一枚** `role = "ground"`、**至少一枚** `role = "wall"`。
 *
 * 🔴 brief 的变异 ③（"删掉档里一枚预设"）就是被这一条抓住的。为什么枚数绊线不能只写成"必须 4 枚"：
 * 那种写法既拦不住"删掉盒、留 3 枚"（3 枚照样能过两两判据），又把"加第五枚"误伤。
 * 按**角色**要求 ⟹ 少地面 / 少墙当场炸，多一枚无角色的新预设则照常工作。
 */
std::expected<void, Error> rejectStructuralViolations(const ProceduralPresetTable& table,
	std::string_view path) {
	for (size_t i = 0; i < table.presets.size(); ++i)
		for (size_t j = i + 1; j < table.presets.size(); ++j) {
			if (table.presets[i].type == table.presets[j].type)
				return std::unexpected(dataError(path, fmt::format("type '{}' 重复登记（presets[{}] 与 presets[{}]）",
					table.presets[i].type, i + 1, j + 1)));
			if (table.presets[i].key == table.presets[j].key)
				return std::unexpected(dataError(path, fmt::format("key '{}' 重复登记（presets[{}] 与 presets[{}]）",
					table.presets[i].key, i + 1, j + 1)));
		}
	const int ground = static_cast<int>(std::ranges::count(table.presets, kProcRoleGround,
		[](const ProceduralPreset& p) { return std::string_view{p.role}; }));
	const int wall = static_cast<int>(std::ranges::count(table.presets, kProcRoleWall,
		[](const ProceduralPreset& p) { return std::string_view{p.role}; }));
	if (ground != 1)
		return std::unexpected(dataError(path,
			fmt::format("必须**恰好一枚** role = \"ground\"（地面明度判据的判据对象），实得 {} 枚", ground)));
	if (wall < 1)
		return std::unexpected(dataError(path,
			"没有任何 role = \"wall\" 的预设（薄板判据无从谈起）"));
	return {};
}

/** 逐条值域校验（消息已由 `checkProceduralPresetValues` 点名预设与键）。 */
std::expected<void, Error> validateAllValues(const ProceduralPresetTable& table, std::string_view path) {
	for (const auto& preset : table.presets)
		if (const std::string why = checkProceduralPresetValues(preset); !why.empty())
			return std::unexpected(dataError(path, why));
	return {};
}

/** 在沙箱里执行数据档并取出根表（沙箱口径同 scene_config / asset_profile：禁 IO 与 require）。 */
std::expected<sol::table, Error> evalRoot(std::string_view path, sol::state& lua) {
	lua.open_libraries(sol::lib::base, sol::lib::table);
	lua["dofile"] = sol::nil;
	lua["loadfile"] = sol::nil;
	lua["package"] = sol::nil;
	lua["require"] = sol::nil;
	auto result = lua.do_file(std::string(path).c_str());
	if (!result.valid()) {
		sol::optional<sol::error> err = result.get<sol::optional<sol::error>>();
		return std::unexpected(dataError(path,
			fmt::format("解析失败：{}", err ? err->what() : "unknown lua error")));
	}
	if (result.return_count() < 1 || result[0].get_type() != sol::type::table)
		return std::unexpected(dataError(path, "根须 return 一张表（同 scene.lua 形态）"));
	return result[0].as<sol::table>();
}

/** 取 `presets` 段。🔴 顺序：先取段（缺段 / 空段是**更该出声**的形态），再 lint 未知根键。
 *  反过来写会把"少写一段 presets"报成"未知键 entries"——归因指向错的地方。 */
std::expected<sol::table, Error> readPresetsSection(const sol::table& root, std::string_view path) {
	auto block = readBlock(root, kRootPresetsKey, kRootPresetsKey.data(), path);
	if (!block)
		return std::unexpected(block.error());
	if (!*block)
		return std::unexpected(dataError(path, "缺 presets 段"));
	if (auto r = rejectUnknownKeys(root, "根", {&kRootPresetsKey, 1}, path); !r)
		return std::unexpected(r.error());
	const sol::table entries = **block;
	if (entries.size() == 0u)
		return std::unexpected(dataError(path, "presets 段为空（空表会让所有两两判据恒真 = 假绿）"));
	return entries;
}


}  // namespace

/** 一个路径 → 一张校验过的表（沙箱执行 → 段读取 → 逐条解析 → 继承 → 结构 → 值域）。
 *  🔴 声明在接口 `procedural_preset_parse.cppm`（导出），定义**不带 export**（§1.1），
 *     且必须在匿名 namespace **之外**——写在匿名 namespace 里会另立一个内部实体，
 *     接口那个导出声明就"没人定义"了（实测症状：`-Wunused-function` 而不是链接错误）。
 *  🔴 每一步失败都返回**点名文件与键路径**的 Error；**没有任何一条路径回落默认值**。 */
std::expected<ProceduralPresetTable, Error> parseProceduralPresetFile(std::string_view path) {
	if (path.empty())
		return std::unexpected(dataError(path, "数据档路径为空（构建配置或测试覆盖没到位）"));
	{
		std::ifstream probe{std::string(path)};
		if (!probe.is_open())
			return std::unexpected(dataError(path, "数据档打不开（缺失 / 路径错 / 无读权限）"));
	}
	sol::state lua;
	try {
		auto root = evalRoot(path, lua);
		if (!root)
			return std::unexpected(root.error());
		auto entries = readPresetsSection(*root, path);
		if (!entries)
			return std::unexpected(entries.error());
		std::vector<bool> inherit;
		std::vector<size_t> declaredBox;
		auto table = parseEntries(*entries, inherit, declaredBox, path);
		if (!table)
			return std::unexpected(table.error());
		if (auto r = applyGeometryInheritance(*table, inherit, declaredBox, path); !r)
			return std::unexpected(r.error());
		if (auto r = rejectStructuralViolations(*table, path); !r)
			return std::unexpected(r.error());
		if (auto r = validateAllValues(*table, path); !r)
			return std::unexpected(r.error());
		return table;
	} catch (const std::exception& e) {
		return std::unexpected(dataError(path, e.what()));
	}
}

}  // namespace RGL
