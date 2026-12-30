module;
export module material_wiring:impl;
import kdxfmt;

import material_wiring;  // clang 不给 partition impl 隐式 import 主接口——必须显式
import kdxstd;
import file_io;  // 文件 IO 唯一出口
import vkerror;
import lua_config;
import lua_roles_generated;
import render_mode;  // renderModeName / renderModeFromName（数据档边界唯一显示名映射）

namespace Knodax {
namespace {

using Err = std::expected<MaterialWiring, Error>;

/** 造一个 ConfigLoadFailed 错误（值通道，不抛）。 */
std::unexpected<Error> bad(std::string msg)
{
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(msg)});
}

/** 取非空字符串键；缺 / 非串 / 空串都点名（带 context，如 "fallback.deferred"）。 */
std::expected<std::string, Error> reqStr(const LuaTable& t, std::string_view key,
	std::string_view where)
{
	const LuaValue v = t[key];
	if (v.get_type() != LuaType::String)
		return bad(fmt::format("{}: 键 {} 缺失或不是字符串", where, key));
	const auto s = v.asString();
	if (!s || s->empty())
		return bad(fmt::format("{}: 键 {} 是空串", where, key));
	return *s;
}

/** 未知键 lint：present 里不在 allow 中的字符串键 = 拒（点名键与所在段）。 */
std::expected<void, Error> lintKeys(const LuaTable& t, std::span<const std::string_view> allow,
	std::string_view where)
{
	for (const auto& [k, v] : t.entries()) {
		if (!k.asString())
			continue;  // 整数键（数组项）；非连续数组另由 size() 口径覆盖
		const std::string name = *k.asString();
		const bool known = std::ranges::any_of(allow,
			[&](std::string_view a) { return a == name; });
		if (!known)
			return bad(fmt::format("{}: 未知键 {}（合法键由 material_wiring 装载器定义）",
				where, name));
	}
	return {};
}

constexpr std::string_view kRootKeys[]{"fallback", "specs", "routes"};
constexpr std::string_view kFallbackKeys[]{"deferred", "transparent"};
constexpr std::string_view kSpecKeys[]{"name", "mesh", "frag"};
constexpr std::string_view kRouteKeys[]{"mode", "family", "spec"};

/** 解析 fallback 表（两族回落值）。 */
std::expected<MaterialWiring::Fallback, Error> parseFallback(const LuaTable& root)
{
	const LuaTable t = root.getTable("fallback");
	if (!t.valid())
		return bad("material_wiring: 缺 fallback 表（两族回落值）");
	if (auto e = lintKeys(t, kFallbackKeys, "fallback"); !e)
		return std::unexpected(e.error());
	auto d = reqStr(t, "deferred", "fallback");
	if (!d)
		return std::unexpected(d.error());
	auto x = reqStr(t, "transparent", "fallback");
	if (!x)
		return std::unexpected(x.error());
	return MaterialWiring::Fallback{std::move(*d), std::move(*x)};
}

/** 解析 specs 数组（非空、重名拒）。 */
std::expected<std::vector<WiringSpec>, Error> parseSpecs(const LuaTable& root)
{
	const LuaTable arr = root.getTable("specs");
	if (!arr.valid() || arr.size() == 0)
		return bad("material_wiring: specs 必须是非空数组");
	std::vector<WiringSpec> out;
	out.reserve(arr.size());
	for (size_t i = 0; i < arr.size(); ++i) {
		const LuaTable item = arr.getTable(static_cast<int>(i));
		const std::string where = fmt::format("specs[{}]", i);
		if (!item.valid())
			return bad(fmt::format("{}: 不是表", where));
		if (auto e = lintKeys(item, kSpecKeys, where); !e)
			return std::unexpected(e.error());
		auto n = reqStr(item, "name", where);
		if (!n)
			return std::unexpected(n.error());
		auto m = reqStr(item, "mesh", where);
		if (!m)
			return std::unexpected(m.error());
		auto f = reqStr(item, "frag", where);
		if (!f)
			return std::unexpected(f.error());
		if (std::ranges::any_of(out, [&](const WiringSpec& s) { return s.name == *n; }))
			return bad(fmt::format("{}: spec 名 {} 重复（数组项重名必须拒）", where, *n));
		out.push_back(WiringSpec{std::move(*n), std::move(*m), std::move(*f)});
	}
	return out;
}

/** 解析一条 route 的所有字段（mode 显示名 → RenderMode 数值；族字符串 → WiringFamily；非法值点名合法值）。 */
std::expected<WiringRoute, Error> parseOneRoute(const LuaTable& item, std::string_view where)
{
	if (!item.valid())
		return bad(fmt::format("{}: 不是表", where));
	if (auto e = lintKeys(item, kRouteKeys, where); !e)
		return std::unexpected(e.error());
	auto mode = reqStr(item, "mode", where);
	if (!mode)
		return std::unexpected(mode.error());
	const auto renderMode = renderModeFromName(*mode);
	if (!renderMode)
		return bad(fmt::format("{}: mode={} 不是合法渲染模式（只接受 {}）",
			where, *mode, renderModeList()));
	auto family = reqStr(item, "family", where);
	if (!family)
		return std::unexpected(family.error());
	auto spec = reqStr(item, "spec", where);
	if (!spec)
		return std::unexpected(spec.error());
	if (*family != "deferred" && *family != "transparent")
		return bad(fmt::format("{}: family={} 不是合法族（deferred / transparent）",
			where, *family));
	const WiringFamily fam = *family == "deferred" ? WiringFamily::Deferred
		: WiringFamily::Transparent;
	return WiringRoute{*renderMode, fam, std::move(*spec)};
}

/** 对账：每条 route 的 spec 名都在 specs 表里。 */
std::expected<void, Error> checkSpecRefs(const std::vector<WiringRoute>& routes,
	const std::vector<WiringSpec>& specs)
{
	for (const auto& r : routes)
		if (!std::ranges::any_of(specs, [&](const WiringSpec& s) { return s.name == r.spec; }))
			return bad(fmt::format("route {}/{}: spec={} 不在 specs 表里",
				renderModeName(r.mode),
				r.family == WiringFamily::Deferred ? "deferred" : "transparent", r.spec));
	return {};
}

/** 对账：mode×family 二元组不重复。 */
std::expected<void, Error> checkNoDupRoutes(const std::vector<WiringRoute>& routes)
{
	for (size_t i = 0; i < routes.size(); ++i)
		for (size_t j = i + 1; j < routes.size(); ++j)
			if (routes[i].mode == routes[j].mode && routes[i].family == routes[j].family)
				return bad(fmt::format("routes[{}] 与 [{}]: mode={} × family={} 重复", i, j,
					renderModeName(routes[i].mode),
					routes[i].family == WiringFamily::Deferred ? "deferred" : "transparent"));
	return {};
}

/**
 * 对账 routes 全部约束：spec 存在、style×family 不重。
 *
 * 材质类别收敛刀 B 删掉了"两族同数且逐 style 成对"那条旧不变量：deferred 族的类别从
 * 4 个 shader 变体改成逐物体运行时数据（一份 deferred_geometry 覆盖所有类别）⟹
 * deferred 族没有风格维度、不再有 routes；透明族刀 C 前仍有三格。两族不再成对是**设计**。
 * 仍保留的判据：spec 名存在（checkSpecRefs）、同族 style 不重（checkNoDupRoutes）——
 * 那两条才是"拼错就静默走错着色"的失效面。
 */
std::expected<void, Error> validateRoutes(const std::vector<WiringRoute>& routes,
	const std::vector<WiringSpec>& specs)
{
	if (auto e = checkSpecRefs(routes, specs); !e)
		return e;
	return checkNoDupRoutes(routes);
}

/** 解析 routes 数组（非空，逐条解析 + 批量对账）。 */
std::expected<std::vector<WiringRoute>, Error> parseRoutes(const LuaTable& root,
	const std::vector<WiringSpec>& specs)
{
	const LuaTable arr = root.getTable("routes");
	if (!arr.valid() || arr.size() == 0)
		return bad("material_wiring: routes 必须是非空数组");
	std::vector<WiringRoute> out;
	out.reserve(arr.size());
	for (size_t i = 0; i < arr.size(); ++i) {
		auto one = parseOneRoute(arr.getTable(static_cast<int>(i)), fmt::format("routes[{}]", i));
		if (!one)
			return std::unexpected(one.error());
		out.push_back(std::move(*one));
	}
	if (auto e = validateRoutes(out, specs); !e)
		return std::unexpected(e.error());
	return out;
}

/**
 * 文本层重复键计数：扫原始源码里 `<key>\s*=` 的出现次数（跳过 -- 注释与字符串字面量内的
 * 匹配），返回计数。真 Lua 表构造器 `{name="a", name="b"}` 解析后**只剩一个** name，
 * schema 校验数不出来；这层把"文本出现 N 次 vs 解析出 M 条"对上，抓出被静默折叠的重复键。
 * 实现刻意保守：只数标识符 + `=`，不解析表达式——读不懂的写法（如动态 key `[k]=`）不计入，
 * 由 schema 校验的"条目字段重名"那条继续守。
 */
/**
 * 位置 i 是否是 `<key>\s*=` 的起点（标识符边界 + 跳过中间空格）。
 * 从 countKeyInText 拆出（后者认知复杂度 33 > 30）。
 */
bool keyStartsAt(std::string_view src, size_t i, std::string_view key)
{
	if (i + key.size() > src.size() || src.substr(i, key.size()) != key)
		return false;
	if (i != 0) {
		const char prev = src[i - 1];
		const bool ident = (prev >= 'a' && prev <= 'z') || (prev >= 'A' && prev <= 'Z')
			|| (prev >= '0' && prev <= '9') || prev == '_';
		if (ident)
			return false;
	}
	size_t j = i + key.size();
	while (j < src.size() && (src[j] == ' ' || src[j] == '\t'))
		++j;
	return j < src.size() && src[j] == '=';
}

/**
 * 从位置 i 起，跳过一段字符串字面量或 -- 注释（非代码），返回跳后的 i；
 * 若 i 处不是字符串/注释起点则返回原 i（由调用方按普通字符处理）。
 */
size_t skipNonCode(std::string_view src, size_t i)
{
	const char c = src[i];
	if (i + 1 < src.size() && c == '-' && src[i + 1] == '-') {
		while (i < src.size() && src[i] != '\n') ++i;
		return i;
	}
	if (c != '"' && c != '\'')
		return i;
	const char quote = c;
	++i;
	while (i < src.size()) {
		if (src[i] == '\\') { i += 2; continue; }
		if (src[i] == quote) return i + 1;
		++i;
	}
	return i;
}

/** 扫原始源码里 `<key>\s*=` 的出现次数（跳过字符串字面量与 -- 注释）。 */
size_t countKeyInText(std::string_view src, std::string_view key)
{
	size_t n = 0;
	size_t i = 0;
	while (i < src.size()) {
		const size_t skipped = skipNonCode(src, i);
		if (skipped != i) { i = skipped; continue; }
		if (keyStartsAt(src, i, key)) {
			++n;
			i += key.size();
			continue;
		}
		++i;
	}
	return n;
}

/** 文本层重复键守卫：每个条目的字段名在文本出现次数必须恰等于解析出的条目数。 */
std::expected<void, Error> guardDuplicateTextKeys(std::string_view src,
	const MaterialWiring& w)
{
	// fallback 的两个键各恰好一次；specs/routes/patterns 每字段名 = 对应条目数。
	struct Check { std::string_view key; size_t want; std::string_view why; };
	const auto need = [&](const Check& c) -> std::expected<void, Error> {
		const size_t got = countKeyInText(src, c.key);
		if (got != c.want)
			return bad(fmt::format("material_wiring: 文本层重复键守卫失败——键 '{}' 在源码出现 {} 次，"
				"但解析出 {} 个（{}）；真 Lua 表会折叠同名键，拒绝启动",
				c.key, got, c.want, c.why));
		return {};
	};
	// 必填段头各恰好一次。
	for (const Check& c : {
		Check{"deferred", 1, "fallback"}, Check{"transparent", 1, "fallback"},
		Check{"fallback", 1, "段头"}, Check{"specs", 1, "段头"}, Check{"routes", 1, "段头"},
		Check{"name", w.specs.size(), "specs"}, Check{"mesh", w.specs.size(), "specs"},
		Check{"frag", w.specs.size(), "specs"}, Check{"spec", w.routes.size(), "routes"},
		Check{"family", w.routes.size(), "routes"}, Check{"mode", w.routes.size(), "routes"},
	}) {
		if (auto e = need(c); !e)
			return e;
	}
	return {};
}

}  // namespace

namespace {

/**
 * 材质接线档文本解析的共享实现：按需带期望角色解析并做键/重复键守卫。
 * @param source 接线档 Lua 源码文本
 * @param name 错误消息里的档名
 * @param expected 期望角色；nullptr = 兼容旧文本入口，不校验角色头
 * @return 解析后的接线表；解析或校验失败 = ConfigLoadFailed
 */
std::expected<MaterialWiring, Error> loadMaterialWiringTextImpl(std::string_view source,
	std::string_view name, const LuaRole* expected)
{
	auto root = expected != nullptr
		? parseLuaConfig(source, name, *expected)
		: parseLuaConfig(source, name);
	if (!root)
		return bad(fmt::format("material_wiring: 解析 {} 失败 —— {}", name, root.error()));
	if (auto e = lintKeys(*root, kRootKeys, "material_wiring"); !e)
		return std::unexpected(e.error());
	auto fb = parseFallback(*root);
	if (!fb)
		return std::unexpected(fb.error());
	auto specs = parseSpecs(*root);
	if (!specs)
		return std::unexpected(specs.error());
	auto routes = parseRoutes(*root, *specs);
	if (!routes)
		return std::unexpected(routes.error());
	MaterialWiring out{std::move(*fb), std::move(*specs), std::move(*routes)};
	// 文本层守卫：解析后数不出的重复键，这里在源码文本上拦。
	if (auto e = guardDuplicateTextKeys(source, out); !e)
		return std::unexpected(e.error());
	return out;
}

}  // namespace

std::expected<MaterialWiring, Error> loadMaterialWiringText(std::string_view source,
	std::string_view name)
{
	return loadMaterialWiringTextImpl(source, name, nullptr);
}

std::expected<MaterialWiring, Error> loadMaterialWiring(std::string_view path)
{
	auto source = file_io::readText(path);
	if (!source)
		return bad(fmt::format("material_wiring: 读不到 {}", path));
	return loadMaterialWiringTextImpl(*source, path, &kLuaRoleConfigEngine);
}

std::string_view resolveSpecName(const MaterialWiring& wiring, RenderMode mode,
	WiringFamily family)
{
	for (const auto& r : wiring.routes)
		if (r.mode == mode && r.family == family)
			return r.spec;
	return family == WiringFamily::Deferred ? wiring.fallback.deferred
		: wiring.fallback.transparent;
}

const WiringSpec* findSpec(const MaterialWiring& wiring, std::string_view name)
{
	for (const auto& s : wiring.specs)
		if (s.name == name)
			return &s;
	return nullptr;
}

std::string syntheticStyleLua(const MaterialWiring& wiring)
{
	std::string out;
	for (const WiringFamily fam : {WiringFamily::Deferred, WiringFamily::Transparent}) {
		const char* key = fam == WiringFamily::Deferred ? "deferred_styles" : "transparent_styles";
		out += fmt::format("    {} = {{", key);
		bool first = true;
		for (const auto& r : wiring.routes) {
			if (r.family != fam)
				continue;
			if (!first)
				out += ",";
			first = false;
			out += fmt::format(" {} = \"{}\"", renderModeName(r.mode), r.spec);
		}
		out += " },\n";
	}
	return out;
}

namespace {

/** 给一条 SPV 路径拼 dump 行（存在性 + 字节数；缺 = 更新 allPresent）。 */
std::string spvLine(const std::filesystem::path& p, bool& allPresent)
{
	std::error_code ec;
	const bool exists = std::filesystem::exists(p, ec);
	if (!exists)
		allPresent = false;
	const std::string status = exists
		? fmt::format("OK {}B", std::filesystem::file_size(p, ec))
		: "MISSING";
	return fmt::format("{} {}\n", p.generic_string(), status);
}

}  // namespace

WiringDump dumpWiring(const MaterialWiring& wiring, std::string_view spvBaseDir)
{
	WiringDump out;
	std::string text;
	text += "material wiring dump (configs/material_wiring.lua)\n";
	text += fmt::format("fallback: deferred={} transparent={}\n", wiring.fallback.deferred,
		wiring.fallback.transparent);
	text += fmt::format("specs: {}\n", wiring.specs.size());
	for (const auto& s : wiring.specs)
		text += fmt::format("  {} <- {} | {}\n", s.name, s.mesh, s.frag);
	text += fmt::format("routes: {}\n", wiring.routes.size());
	for (const auto& r : wiring.routes) {
		const char* fam = r.family == WiringFamily::Deferred ? "deferred" : "transparent";
		text += fmt::format("  {}/{} -> {} ({})\n", renderModeName(r.mode), fam, r.spec,
			resolveSpecName(wiring, r.mode, r.family));
	}
	if (!spvBaseDir.empty()) {
		text += "spv:\n";
		out.allSpvPresent = true;
		const std::filesystem::path base{spvBaseDir};
		for (const auto& s : wiring.specs) {
			text += spvLine(base / s.mesh, out.allSpvPresent);
			text += spvLine(base / s.frag, out.allSpvPresent);
		}
	}
	out.text = std::move(text);
	out.routeCount = wiring.routes.size();
	return out;
}

}  // namespace Knodax
