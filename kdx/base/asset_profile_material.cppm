module;
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * asset_profile:material —— `materials` 条目的**字段语法与值域**（自 :impl 拆出）。
 *
 * ## 这条缝的判据（职责边界，不是文件余量）
 * 本分区只答一件事：**materials 的一个条目长什么样、每个字段怎么判**——条目键白名单、
 * name/style 两串（style 仅显示标签）、三枚外观覆写、transmission/ior 物理覆写、显式数值
 * `render_mode`、可选 `wet_film` 嵌套表、可选 `emissive_strength` 自发光倍率。
 * 它不做数组遍历、不做重名检查、不记键轨迹（那是 :impl 的 parseMaterials：键表与读键点必须
 * 同单元，覆盖率护栏判的就是两者同源）。
 * 失效形态因此不同轴：本分区错了 = 某枚字段被误读或静默忽略（材质透明/表面语义漂，画面错）；
 * :impl 的材料段错了 = 条目漏读/重名放过（条数就少了）。
 * 触发点 = W-A2 加显式语义字段（现为 `render_mode` / `wet_film`）时 :impl 已 476/500 代码行（现算），按职责拆而非压行数。
 *
 * ## 依赖方向（单向）
 * :impl `import :material;` 调 parseMaterialEntry；本分区**不** import :impl。
 * 与 :lua_read 的关系：本分区 import :lua_read（类型/值读取与错误构造器的唯一来源），
 * 不复制一份错误口径。
 *
 * ## 可见性
 * parseMaterialEntry 住 `namespace Knodax` 非匿名 namespace = module 链接，同模块分区可见
 * （先例 = render_list:object_tables）；模块外消费者看不见。
 */
module asset_profile:material;

import asset_profile;  // AssetProfile::Material（条目产物类型）
import :lua_read;      // isMissingKind / typeError / shapeError / readStrReq / readNumOpt
import kdxstd;
import vkerror;
import lua_config;
import material_lobes;  // WetFilmParams（水膜 overlay）
import render_mode;     // RenderMode / renderModeList（唯一数值渲染模式通道）

namespace Knodax {
namespace {

/**
 * materials 条目的**键白名单**（覆盖 name/style 的旧缺口）：过去只认 name/style 两串，
 * 任何拼错的多余键都被顶层 lint 漏掉（materials 是数组段，条目子键是数字，采集器不往里钻），
 * 于是 `alhpa` 这类拼写错误被静默忽略 = 透明材质又变回不透明。这里把白名单做成**启动错误**，
 * 与项目「登记错了要炸在登记处」的纪律一致（不能靠 warn：warn 一多就没人看）。
 * W-A2 增两枚语义字段：`render_mode`（显式数值渲染模式，取代旧 surface_model 字符串）、
 * `wet_film`（水膜 overlay）。
 */
constexpr std::string_view kMaterialEntryKeys[]{
	"name", "style", "alpha", "roughness", "metallic", "transmission", "ior", "render_mode",
	"wet_film", "emissive_strength"};

/**
 * 单枚键是否属于 materials 条目白名单（kMaterialEntryKeys 的精确成员判据）。
 * @param key 条目里的字符串键名
 * @return 白名单成员 = true；否则 false（= 启动错误的未知键）
 */
bool isKnownMaterialEntryKey(std::string_view key) {
	for (const auto& k : kMaterialEntryKeys)
		if (k == key)
			return true;
	return false;
}

/** `wet_film` 的键白名单（具名子键；未知键 = 启动错误，不静默）。 */
constexpr std::string_view kFilmKeys[]{"amount", "thickness", "absorption", "ior", "roughness"};

/**
 * 单枚键是否属于 wet_film 白名单（精确成员判据，同 isKnownMaterialEntryKey）。
 * @param key 水膜表里的字符串键名
 */
bool isKnownFilmKey(std::string_view key) {
	for (const auto& k : kFilmKeys)
		if (k == key)
			return true;
	return false;
}

/**
 * `materials[].render_mode`：可选**数值**枚举（`RenderMode` 固定数值 anchor，0..18）。
 * 缺键 = nullopt；非数 / 非整数 / 非有限 / 越界 = 启动错误，点名路径与**实得值**。
 * 只收数值：字符串（含旧 `surface_model` 五名）、布尔、表一律拒收——渲染模式只走数值通道，
 * 字符串只留给人和 GUI。
 * @param item 条目表
 * @param i    条目序号（1 起，错误路径点名用）
 */
std::expected<std::optional<RenderMode>, Error> parseRenderMode(const LuaTable& item, int i) {
	const std::string path = fmt::format("materials[{}].render_mode", i);
	const double maxValue = static_cast<double>(kRenderModes.size() - 1);
	const LuaType ty = item["render_mode"].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty == LuaType::String) {
		const std::string text = item["render_mode"].asString().value_or(std::string{});
		return std::unexpected(shapeError(path,
			fmt::format("须为整数 RenderMode 数值 0..{}，实得字符串 \"{}\"（字符串只留给显示/GUI，"
				"不再作为渲染模式来源）", maxValue, text)));
	}
	if (ty != LuaType::Number)
		return std::unexpected(typeError(path, "number", ty));
	const double value = item["render_mode"].asDouble().value_or(0.0);
	if (!std::isfinite(value) || value < 0.0 || value > maxValue
		|| value != static_cast<double>(static_cast<uint32_t>(value)))
		return std::unexpected(shapeError(path,
			fmt::format("须为整数 RenderMode 数值 0..{}（可取值: {}），实得 {}", maxValue,
				renderModeList(), value)));
	return static_cast<RenderMode>(static_cast<uint32_t>(value));
}

/**
 * `wet_film` 的必填数字字段：缺 = 错误（声明水膜必须写全五个目标值，无隐式默认）、
 * 非数 = 类型错、非有限（NaN/Inf）= 形态错、越 [lo,hi] = 形态错；消息点名
 * `materials[N].wet_film.<key>`。hi = nullopt 表示只有下界。
 */
std::expected<float, Error> readFilmNumber(const LuaTable& film, std::string_view base,
	const char* key, double lo, std::optional<double> hi) {
	const std::string path = fmt::format("{}.{}", base, key);
	const LuaType ty = film[key].get_type();
	if (isMissingKind(ty))
		return std::unexpected(shapeError(path,
			"必填（声明水膜即须写全 amount/thickness/absorption/ior/roughness，无隐式默认）"));
	if (ty != LuaType::Number)
		return std::unexpected(typeError(path, "number", ty));
	const double v = film[key].asDouble().value_or(0.0);
	if (!std::isfinite(v))
		return std::unexpected(shapeError(path, fmt::format("须为有限数，实得 {}", v)));
	if (v < lo || (hi && v > *hi))
		return std::unexpected(shapeError(path, hi
			? fmt::format("须在 [{}, {}]，实得 {}", lo, *hi, v)
			: fmt::format("须 >= {}，实得 {}", lo, v)));
	return static_cast<float>(v);
}

/**
 * `wet_film.absorption`：恰好 3 个有限且 >= 0 的数（RGB）。
 * 缺 = 错误、非表 = 类型错、分量数不是 3 / 带多余键 = 形态错、非数 / 负 / 非有限 = 形态错；
 * 消息点名 `materials[N].wet_film.absorption[<k>]`（数组元素是数字键，同样要可归因）。
 */
std::expected<glm::vec3, Error> readFilmAbsorption(const LuaTable& film, std::string_view base) {
	const std::string path = fmt::format("{}.absorption", base);
	const LuaType ty = film["absorption"].get_type();
	if (isMissingKind(ty))
		return std::unexpected(shapeError(path, "必填（水膜声明必须写全五个目标值，无隐式默认）"));
	if (ty != LuaType::Table)
		return std::unexpected(typeError(path, "table", ty));
	const LuaTable arr = asTable(film["absorption"]);
	if (arr.size() != 3 || arr.entries().size() != 3)
		return std::unexpected(shapeError(path,
			fmt::format("须恰好 3 个分量（RGB，无多余键），实得 {} 项", arr.entries().size())));
	glm::vec3 out{0.0f};
	for (int i = 0; i < 3; ++i) {
		const std::string comp = fmt::format("{}[{}]", path, i + 1);
		const LuaType ct = arr[i].get_type();
		if (ct != LuaType::Number)
			return std::unexpected(typeError(comp, "number", ct));
		const double v = arr[i].asDouble().value_or(0.0);
		if (!std::isfinite(v) || v < 0.0)
			return std::unexpected(shapeError(comp, fmt::format("须为有限且 >= 0，实得 {}", v)));
		out[i] = static_cast<float>(v);
	}
	return out;
}

/**
 * `materials[].wet_film`：可选嵌套表，**在场即严格**。
 *
 * 字段策略 = **五字段全必填**（amount / thickness / absorption / ior / roughness，无隐式默认）：
 * 任何缺省字段都会变成静默 no-op（roughness 缺省 0 会被派生 clamp 成 0.04、ior 缺省 0 会被
 * max 成 1、thickness 缺省 0 = 不吸收）。`amount = 0` 是**显式**关闭（作者写了整张表），
 * 不是省略字段。
 * 值域（越界 = 启动错误，不等到派生时 clamp 才"看起来对"）：amount/roughness ∈ [0,1]、
 * thickness >= 0、absorption 三分量有限且 >= 0、ior >= 1；全部有限（NaN/Inf 拒收）。
 * 未知子键（含数组/数字键）= 启动错误，消息点名 `materials[N].wet_film.<key>`。
 * @param item 条目表
 * @param i    条目序号（1 起，错误路径点名用）
 */
std::expected<std::optional<WetFilmParams>, Error> parseWetFilm(const LuaTable& item, int i) {
	const std::string path = fmt::format("materials[{}].wet_film", i);
	const LuaType ty = item["wet_film"].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Table)
		return std::unexpected(typeError(path, "table", ty));
	const LuaTable film = asTable(item["wet_film"]);
	for (auto&& kv : film.entries()) {
		const auto key = kv.first.asString();
		if (!key)
			return std::unexpected(shapeError(
				fmt::format("{}[{}]", path, kv.first.asInt().value_or(-1)),
				"未知键（水膜只认具名 amount/thickness/absorption/ior/roughness，数组键不放行）"));
		if (!isKnownFilmKey(*key))
			return std::unexpected(shapeError(fmt::format("{}.{}", path, *key),
				"未知键（水膜只认 amount/thickness/absorption/ior/roughness，拼错不放行）"));
	}
	WetFilmParams wet;
	auto amount = readFilmNumber(film, path, "amount", 0.0, 1.0);
	if (!amount)
		return std::unexpected(amount.error());
	auto thickness = readFilmNumber(film, path, "thickness", 0.0, std::nullopt);
	if (!thickness)
		return std::unexpected(thickness.error());
	auto ior = readFilmNumber(film, path, "ior", 1.0, std::nullopt);
	if (!ior)
		return std::unexpected(ior.error());
	auto roughness = readFilmNumber(film, path, "roughness", 0.0, 1.0);
	if (!roughness)
		return std::unexpected(roughness.error());
	auto absorption = readFilmAbsorption(film, path);
	if (!absorption)
		return std::unexpected(absorption.error());
	wet.amount = *amount;
	wet.thickness = *thickness;
	wet.absorption = *absorption;
	wet.ior = *ior;
	wet.roughness = *roughness;
	return {wet};
}

/**
 * 条目键白名单校验（未知键 = 启动错误，消息点名 `materials[N].<key>`；数字键是数组部分，
 * 不是拼写面，跳过）。抽成独立函数 = parseMaterialEntry 认知复杂度红线。
 */
std::expected<void, Error> validateMaterialEntryKeys(const LuaTable& item, int i) {
	for (auto&& kv : item.entries()) {
		const auto key = kv.first.asString();
		if (!key)
			continue;
		if (!isKnownMaterialEntryKey(*key))
			return std::unexpected(shapeError(fmt::format("materials[{}].{}", i, *key),
				"未知键（条目只认 name/style/alpha/roughness/metallic/transmission/ior/"
				"render_mode/wet_film/emissive_strength，拼错不放行）"));
	}
	return {};
}

/** 外观覆写 [0,1] 的数：缺 = nullopt；非数 / 越界（含 NaN，被 >= 拦下）= 启动错误。 */
std::expected<std::optional<float>, Error> readFactorOpt(const LuaTable& item, const char* key,
	std::string_view path) {
	auto v = readNumOpt(item, key, path);
	if (!v)
		return std::unexpected(v.error());
	if (!*v)
		return std::nullopt;
	const double d = **v;
	if (!(d >= 0.0 && d <= 1.0))
		return std::unexpected(shapeError(path, fmt::format("须在 [0,1]，实得 {}", d)));
	return {static_cast<float>(d)};
}

/** IOR 物理覆写：缺 = nullopt；非数 / 非有限 / < 1 = 启动错误（KHR_materials_ior 约定 >= 1）。 */
std::expected<std::optional<float>, Error> readIorOpt(const LuaTable& item, std::string_view path) {
	auto v = readNumOpt(item, "ior", path);
	if (!v)
		return std::unexpected(v.error());
	if (!*v)
		return std::nullopt;
	const double d = **v;
	if (!(std::isfinite(d) && d >= 1.0))
		return std::unexpected(shapeError(path,
			fmt::format("须为有限且 >= 1（KHR_materials_ior 约定），实得 {}", d)));
	return {static_cast<float>(d)};
}

/**
 * `materials[].emissive_strength`：可选自发光倍率覆写（KHR_materials_emissive_strength 的
 * sidecar 对应物，供缺该扩展的第三方脏资产逐材质校正）。缺 = nullopt；非数 / 非有限 / < 0
 * = 启动错误；0 = 允许显式关闭该材质发光，> 1 = 放大倍率（可超过 [0,1]）。
 */
std::expected<std::optional<float>, Error> readEmissiveStrengthOpt(const LuaTable& item,
	std::string_view path) {
	auto v = readNumOpt(item, "emissive_strength", path);
	if (!v)
		return std::unexpected(v.error());
	if (!*v)
		return std::nullopt;
	const double d = **v;
	if (!(std::isfinite(d) && d >= 0.0))
		return std::unexpected(shapeError(path,
			fmt::format("须为有限且 >= 0（0 = 关闭发光，> 1 = 放大），实得 {}", d)));
	return {static_cast<float>(d)};
}

/** 三枚外观覆写（alpha / roughness / metallic）+ 物理覆写（transmission / ior）读取并落进条目；任一非法即错误。 */
std::expected<void, Error> readAppearanceOverrides(const LuaTable& item, int i,
	AssetProfile::Material& entry) {
	if (auto a = readFactorOpt(item, "alpha", fmt::format("materials[{}].alpha", i)); !a)
		return std::unexpected(a.error());
	else
		entry.alpha = *a;
	if (auto r = readFactorOpt(item, "roughness", fmt::format("materials[{}].roughness", i)); !r)
		return std::unexpected(r.error());
	else
		entry.roughness = *r;
	if (auto m = readFactorOpt(item, "metallic", fmt::format("materials[{}].metallic", i)); !m)
		return std::unexpected(m.error());
	else
		entry.metallic = *m;
	if (auto t = readFactorOpt(item, "transmission",
		fmt::format("materials[{}].transmission", i)); !t)
		return std::unexpected(t.error());
	else
		entry.transmission = *t;
	if (auto f = readIorOpt(item, fmt::format("materials[{}].ior", i)); !f)
		return std::unexpected(f.error());
	else
		entry.ior = *f;
	return {};
}

}  // namespace

/**
 * materials 单条目解析（name/style 两串必填（style 仅显示标签）+ 三枚外观覆写 / transmission/ior
 * 物理覆写可选 + render_mode / wet_film 显式语义字段可选；重名检查在调用方 :impl 的
 * parseMaterials——它要全表）。
 * 未知键 / 覆写越界 / 覆写非数 / 语义字段非法 = 启动错误，消息点名到 `materials[N].<key>`。
 * @param item 条目表
 * @param i    条目序号（1 起，错误路径点名用）
 */
std::expected<AssetProfile::Material, Error> parseMaterialEntry(const LuaTable& item, int i) {
	AssetProfile::Material entry;
	if (auto r = validateMaterialEntryKeys(item, i); !r)
		return std::unexpected(r.error());
	// keyPath 实参 = fmt::format 临时量 → string_view 仅在同步调用内被消费
	//（Error.message 落库是拷贝），不悬空；不许把 keyPath 存进任何跨语句对象
	if (auto n = readStrReq(item, fmt::format("materials[{}].name", i), "name"); !n)
		return std::unexpected(n.error());
	else
		entry.name = *n;
	if (auto s = readStrReq(item, fmt::format("materials[{}].style", i), "style"); !s)
		return std::unexpected(s.error());
	else
		entry.style = *s;
	if (auto a = readAppearanceOverrides(item, i, entry); !a)
		return std::unexpected(a.error());
	// 显式语义字段：render_mode（数值枚举）/ wet_film（在场即五字段全必填）。
	if (auto s = parseRenderMode(item, i); !s)
		return std::unexpected(s.error());
	else
		entry.renderMode = *s;
	if (auto w = parseWetFilm(item, i); !w)
		return std::unexpected(w.error());
	else
		entry.wetFilm = *w;
	if (auto e = readEmissiveStrengthOpt(item,
		fmt::format("materials[{}].emissive_strength", i)); !e)
		return std::unexpected(e.error());
	else
		entry.emissiveStrength = *e;
	return entry;
}

}  // namespace Knodax
