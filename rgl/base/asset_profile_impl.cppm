module;
#include <glm/glm.hpp>
#include <fmt/format.h>
/**
 * asset_profile 的**装载实现单元**（`module asset_profile:impl;`）——sidecar 文本 → AssetProfile
 * 的全过程：键表 + 键轨迹采集 + 未知键 lint + 四个段解析器 + 风格合并的两半 + loadAssetProfile
 * + assetProfileKnownKeys。
 *
 * ## 这条缝的判据（职责 + 生命周期阶段，不是"哪个文件有空位"）
 * 接口单元答「一份 sidecar 长什么样、拿它怎么判」：`AssetProfile` 类型 + 七枚**零 Lua** 的纯判据
 * 函数（materialForName / styleForMaterial / reconcileAssetCounts / applyUnitScale / sidecarPathFor
 * / countDistinctMaterialIndices）+ 三个装载入口的声明。本单元答「**Lua 文本怎么变成那个类型**」：
 * 输入是 LuaTable、生效阶段是装载期、失效形态是「键被静默忽略 / 登记错了没炸在登记处」——
 * 与接口那七枚的输入输出类型、失效形态都不同轴。
 * 先例 = 本仓全部 `*_impl.cppm`（skill rgl-new-module）。触发时机 = 2026-12-06 加 `asset.size`
 * 键：搬移前接口侧实测 480/500 代码行（现算 `tools/checks/main.py --only style --file-threshold 1`），
 * 新键本体约 30 行 ⟹ 必撞红线。缝本身是本文件头注释早就画好的那一条（「类型+判据在接口，装载在
 * 下方 loadAssetProfile」），**不是**为了给新键腾位而临时挪东西。
 *
 * ## 键表为什么只能住这里（不能留在接口）
 * kAssetProfileKeys 与各 parse* 段里的 `trace.read.emplace_back` 是同一件事的两半，分两处必漂；
 * 而覆盖率护栏（tests「读过的键集合 == 键表键集合」双向断言）判的就是它们同源。消费者只经
 * `assetProfileKnownKeys()`（接口声明 / 本单元定义）看到键表内容，键表本体不进接口。
 *
 * ## 可见性
 * 接口声明、本单元定义（定义上不带 export）——同 blackbox / scene_config 的 impl 单元形态；
 * 漏 `import asset_profile` 由 source_checks §1.1 点名。
 */
module asset_profile:impl;

import asset_profile;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vkerror;
import rllogger;
import lua_config;
import gltf_loader;
import asset_profile_scene;  // parseSceneDefaults（接口侧已 export import，这里写出真实依赖）

namespace RGL {
namespace {

/**
 * 键表 = 「解析器认识哪些键」的单一真相源（kSceneKeys 同角色，债-11）：
 * ① 未知键 lint 的判据表；② tests 双向覆盖率断言的输入。
 * 🔴 **没有 `useProfile`，且不许加**——它的"未知"状态就是 A6 活口在前向兼容方向上的门
 * （模块头「A6 落点」）；同理，任何未来键先改键表再写解析，顺序反了 = 静默忽略新键。
 * materials 是数组段（条目字段 name/style，同 material_styles 形态）；asset.bounds 只到
 * 块名一层（二级子键不被采集 = 已知盲区，兜底 = 严格解析报错，见模块头）；scene 段是**两层**
 * 点分键（`scene.environment.hdr`）⟹ 采集器要多钻一层，且 `scene.environment` 这类中间路径
 * 由 isKnownAssetKey 认成已知（判据与「要不要再钻」同一个 declaresDeeper，两处不各写一遍）。
 */
constexpr std::string_view kAssetProfileKeys[]{
	"asset.unitScale",
	"asset.primCount",
	"asset.materialCount",
	"asset.bounds",
	// 资产原生 AABB 尺寸（子键是数字 ⟹ 采集器不往里钻，与 asset.bounds 同一处已知盲区；
	// 形态违例由 parseAssetSize 兜住 = 它是摆放盒的唯一尺寸来源，不许静默）
	"asset.size",
	// 资产组标志（多图元资产的唯一分组依据；缺省 = 单图元，目录层回落文件名基名）。
	// 值是非空字符串，形态违例由 parseAssetSection 的 readStrOpt 兜住。
	"asset.groupId",
	// 法线贴图约定（"gl" 缺省 / "dx" 旧 DirectX 显式兼容）；值域与错误口径 → parseNormalConvention
	"asset.normal_convention",
	"materials.name",
	"materials.style",
	// 外观覆写（逐材质可选；entry 级白名单在 parseMaterialEntry，未知键 = 启动错误）
	"materials.alpha",
	"materials.roughness",
	"materials.metallic",
	"pack.mustL0Diag",
	// scene 段（两层子键 ⟹ 采集器要多钻一层，判据 = declaresDeeper；解析本体在
	// asset_profile_scene.cppm，值域口径逐条对齐 configs/scene.lua 的全局解析）
	"scene.environment.hdr",
	"scene.environment.hdr_size",
	"scene.environment.dir",
	"scene.environment.faces",
	"scene.environment.intensity",
	"scene.light.direction",
	"scene.light.color",
	"scene.light.intensity",
	"scene.light.ambient",
	"scene.exposure",
	"scene.ao.strength",
};

/**
 * 键表里是否存在比 `prefix` **更深一层**的键（`prefix` 是中间块名，例如 `scene` 相对
 * `scene.environment.hdr`、`scene.environment` 相对同一条）。两个用途共用同一个判据：
 * ① 采集器要不要继续下钻（`scene` 两层键由此被看见，只钻一层 = 那 6 条键永远比不到）；
 * ② present 里的**点分中间名**（`scene.environment`）算不算已知键——它是采集器为了「还能再
 * 钻」而顺手记下的路径，不是用户拼错的键，喊它 = 出厂 sidecar 一装载就刷未知键 warn。
 * 「能不能钻」与「钻出来的名字认不认」因此由同一张表回答，不会出现一处认、一处不认。
 * @param prefix 已采集到的路径（不带尾点）
 */
bool declaresDeeper(std::string_view prefix) {
	for (const auto& k : kAssetProfileKeys) {
		if (k.size() > prefix.size() + 1 && k.starts_with(prefix) && k[prefix.size()] == '.')
			return true;
	}
	return false;
}

/**
 * 「文件里实际出现的键」采集（collectPresentKeys 同构），**递归深度由键表决定**（判据见
 * declaresDeeper）：记到 `块.子键` 后，只要键表里还有更深的键、且该子值真的是表，就再钻一层。
 * 数字键（materials 条目、faces 面名）取不到字符串名 ⟹ 天然不贡献，与旧的一层口径同果。
 * @param table 当前表
 * @param prefix 已走过的路径（顶层 = 空串）
 * @param trace 键轨迹（present 追加目标）
 */
void collectKeysUnder(const LuaTable& table, std::string_view prefix, AssetProfileKeyTrace& trace) {
	for (auto&& kv : table.entries()) {
		std::optional<std::string> k = kv.first.asString();
		if (!k)
			continue;
		const std::string name = prefix.empty() ? *k : fmt::format("{}.{}", prefix, *k);
		trace.present.push_back(name);
		if (kv.second.get_type() != LuaType::Table || !declaresDeeper(name))
			continue;
		collectKeysUnder(asTable(kv.second), name, trace);
	}
}

/**
 * 顶层入口（保持与 scene_config_impl 同名同签名的既有形状，调用点零改动）。
 * @param root  配置根表
 * @param trace 键轨迹（present 追加目标）
 */
void collectPresentKeys(const LuaTable& root, AssetProfileKeyTrace& trace) {
	collectKeysUnder(root, {}, trace);
}

/**
 * 单键已知判据（isKnownSceneKey 同判据）：
 *  - 含 `.` 的键 = 键表**精确成员**，或 declaresDeeper（中间块名，采集器的副产品）；
 *  - 不含 `.` 的键 = 键表任一键名的「`.` 前缀」等于它（顶层块名 asset/materials/pack/scene）。
 * @param key present 里的键名
 */
bool isKnownAssetKey(std::string_view key) {
	if (key.find('.') == std::string::npos) {
		for (const auto& k : kAssetProfileKeys)
			if (k.substr(0, k.find('.')) == key)
				return true;
		return false;
	}
	for (const auto& k : kAssetProfileKeys)
		if (k == key)
			return true;
	return declaresDeeper(key);
}

/**
 * 未知键 lint（lintUnknownSceneKeys 同判据）：present 里每个键过 isKnownAssetKey，
 * 未知 = warn 点名（出声不改装载结果；A6 门的出声通道）。
 * @param trace 解析期键轨迹
 */
void lintUnknownAssetKeys(const AssetProfileKeyTrace& trace) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownAssetKey(key))
			logger->warn("asset profile: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/** 键缺失判据：缺键 = Nil（LuaValue 默认构造）。 */
bool isMissingKind(LuaType t) { return t == LuaType::Nil; }

/** LuaType 的白话名（错误消息用；不 switch 全枚举——-Wcovered-switch-default 红线）。 */
std::string_view luaKindName(LuaType t) {
	if (isMissingKind(t))
		return "nil（键缺失）";
	if (t == LuaType::Boolean)
		return "boolean";
	if (t == LuaType::Number)
		return "number";
	if (t == LuaType::String)
		return "string";
	if (t == LuaType::Table)
		return "table";
	return "other";
}

/** 类型错误（启动错误口径：点名键、期望类型、实得类型；不静默回落）。 */
Error typeError(std::string_view key, std::string_view want, LuaType got) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: 键 '{}' 应为 {}，实得 {}", key, want, luaKindName(got))};
}

/** 必填违例（段/条目/分量形态错 = 启动错误，键名带路径便于归因）。 */
Error shapeError(std::string_view what, std::string_view detail) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: {} {}", what, detail)};
}

/** 可选数字键：键不在 = 缺失（nullopt）；非 number = 类型错（只认 number；数字串/表/布尔在此拦下并点名）。keyPath = 错误消息里的**全路径**（段内键要点名到
 *  `段.键`，只报裸键名在 asset/pack 两段里不可归因），缺省 = 裸键名（顶层键）。 */
std::expected<std::optional<double>, Error> readNumOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = t[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Number)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "number", ty));
	return {t[key].asDouble()};
}

/** 可选计数键（对账键专用值域）：[0, 2^32) 内的整数。1591.5 / -1 / NaN 都是登记错误，
 *  不是"差不多"——截断入库 = 对账键自己先漂（弱点②的天花板管不到形态错）。 */
std::expected<std::optional<uint32_t>, Error> readCountOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	auto num = readNumOpt(t, key, keyPath);
	if (!num)
		return std::unexpected(num.error());
	if (!*num)
		return {std::nullopt};
	const double d = **num;
	if (!(d >= 0.0 && d <= 4294967295.0) || d != static_cast<double>(static_cast<uint64_t>(d)))
		return std::unexpected(shapeError(keyPath.empty() ? std::string(key) : std::string(keyPath),
			fmt::format("计数键须为 [0, 2^32) 整数，实得 {}", d)));
	return {static_cast<uint32_t>(d)};
}

/** 段表读取：键不在 = 缺段（nullopt）；非表 = 类型错点名。 */
std::expected<std::optional<LuaTable>, Error> readSection(const LuaTable& root, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = root[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Table)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "table", ty));
	return {asTable(root[key])};
}

/** 必填字符串键：缺失/非串/空串都点名（materials 条目的 name/style 无缺省语义可言）。 */
std::expected<std::string, Error> readStrReq(const LuaTable& t, std::string_view keyPath, const char* key) {
	const LuaType ty = t[key].get_type();
	if (ty != LuaType::String)
		return std::unexpected(typeError(keyPath, "string", ty));
	std::string v = t[key].asString().value_or(std::string{});
	if (v.empty())
		return std::unexpected(shapeError(keyPath, "不得为空串"));
	return v;
}

/** 可选非空字符串键：缺 = nullopt；非 string = 类型错；空串 = 形态错。
 *  与 readStrReq 的唯一差别是"缺失合法"，其余判据逐字相同（空串同样拒绝：组标志没有
 *  「空组」语义，写成 "" 等于登记了一个所有模型都能撞上的组名）。 */
std::expected<std::optional<std::string>, Error> readStrOpt(const LuaTable& t, const char* key,
	std::string_view keyPath) {
	const LuaType ty = t[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::String)
		return std::unexpected(typeError(keyPath, "string", ty));
	std::string v = t[key].asString().value_or(std::string{});
	if (v.empty())
		return std::unexpected(shapeError(keyPath, "不得为空串"));
	return {std::move(v)};
}

/**
 * `asset.bounds` 子段严格解析（文档性数据不许说谎，见模块头）：bounds 在场 ⟹
 * center = 三数字表 + radius = 数字，缺任一分量/类型错 = 启动错误点名。
 * 拆成独立函数 = 认知复杂度红线（parseAssetSection 首版 23 > 15 实测），缝 = 子段边界。
 * @param asset   asset 段表（bounds 键的宿主）
 * @param profile 目标 profile（过 bounds 在场时写 asset.bounds）
 */
std::expected<void, Error> parseBounds(const LuaTable& asset, AssetProfile& profile) {
	auto b = readSection(asset, "bounds", "asset.bounds");
	if (!b)
		return std::unexpected(b.error());
	if (!*b)
		return {};  // bounds 缺省 = 未登记（不校验）
	const LuaTable bounds = **b;
	auto c = readSection(bounds, "center", "asset.bounds.center");
	if (!c)
		return std::unexpected(c.error());
	if (!*c)
		return std::unexpected(shapeError("asset.bounds.center", "bounds 在场时 center 必填"));
	AssetProfile::Bounds out;
	const LuaTable center = **c;
	for (int i = 0; i < 3; ++i) {
		const LuaType ty = center[i].get_type();
		if (ty != LuaType::Number)
			return std::unexpected(typeError(
				fmt::format("asset.bounds.center[{}]", i + 1), "number", ty));
		out.center[i] = static_cast<float>(center[i].asDouble().value_or(0.0));
	}
	auto r = readNumOpt(bounds, "radius", "asset.bounds.radius");
	if (!r)
		return std::unexpected(r.error());
	if (!*r)
		return std::unexpected(shapeError("asset.bounds.radius", "bounds 在场时 radius 必填"));
	out.radius = static_cast<float>(**r);
	profile.asset.bounds = out;
	return {};
}

/**
 * `asset.size` 子段严格解析（资产原生 AABB 尺寸，米；语义与「中心在原点」的导出约定 → 接口侧
 * `AssetProfile::Asset::size` 字段注释）。在场 ⟹ **恰好** 3 个分量、每个有限且 > 0；
 * 缺/多分量、非 number、0/负/非有限 = 启动错误点名到 `asset.size[N]（轴名）`。
 * 为什么值域判据比 bounds 的 center 更严（那里 0 与负数合法）：bounds 只描述"资产在哪、多大"，
 * 写错只是文档说谎；size 是**摆放盒的唯一尺寸来源**，0 会让矩阵缩放除以 0（inf 进 render list），
 * 负数会把资产翻面——两者都该炸在登记处而不是在第 0 帧的画面上（同 unitScale > 0 那条先例）。
 * 键表只到 `asset.size` 一层（分量是数字键，采集器不往里钻）⟹ 这里就是唯一的兜底。
 * 拆成独立函数 = 认知复杂度红线，缝 = 子段边界（parseBounds 同形态）。
 */
std::expected<void, Error> parseSize(const LuaTable& asset, AssetProfile& profile) {
	constexpr std::string_view kAxes[]{
		"asset.size[1]（宽 x）", "asset.size[2]（高 y）", "asset.size[3]（深 z）"};
	auto s = readSection(asset, "size", "asset.size");
	if (!s)
		return std::unexpected(s.error());
	if (!*s)
		return {};  // size 缺省 = 未登记（不进摆放盒目录 = 门关）
	const LuaTable size = **s;
	if (size.size() != 3)
		return std::unexpected(shapeError("asset.size",
			fmt::format("须恰好 3 个分量（宽x 高y 深z，米），实得 {}", size.size())));
	std::array<double, 3> out{};
	for (int i = 0; i < 3; ++i) {
		const LuaValue value = size[i];
		if (value.get_type() != LuaType::Number)
			return std::unexpected(typeError(kAxes[i], "number", value.get_type()));
		out[i] = value.asDouble().value_or(0.0);
		if (!std::isfinite(out[i]) || out[i] <= 0.0)
			return std::unexpected(shapeError(kAxes[i],
				fmt::format("尺寸须有限且 > 0，实得 {}", out[i])));
	}
	profile.asset.size = out;
	return {};
}

/**
 * `asset.normal_convention` 解析（"gl" = 标准 +Y，缺省；"dx" = 旧 DirectX 兼容标记）。
 * 值不是这两串 = 启动错误（点名键与实得值）——法线约定错了整个画面翻面，静默回落
 * 比拒启动贵一整条归因链；"按名字猜"则被本键的显式性从结构上排除。
 * 拆成独立函数 = parseAssetSection 认知复杂度预算（同 parseBounds/parseSize 的缝）。
 * @param asset   asset 段表
 * @param profile 目标 profile（键在场时写 asset.normalConvention）
 */
std::expected<void, Error> parseNormalConvention(const LuaTable& asset, AssetProfile& profile) {
	const LuaType ty = asset["normal_convention"].get_type();
	if (isMissingKind(ty))
		return {};  // 缺键 = 标准 glTF +Y（现状语义）
	if (ty != LuaType::String)
		return std::unexpected(typeError("asset.normal_convention", "string", ty));
	const std::string value = asset["normal_convention"].asString().value_or(std::string{});
	if (value == "gl")
		profile.asset.normalConvention = NormalConvention::OpenGl;
	else if (value == "dx")
		profile.asset.normalConvention = NormalConvention::DirectX;
	else
		return std::unexpected(shapeError("asset.normal_convention",
			fmt::format("只接受 \"gl\"（标准 +Y，缺省）或 \"dx\"（旧 DirectX 兼容），实得 \"{}\"",
				value)));
	return {};
}

/**
 * `asset` 段解析（键轨迹在段入口**无条件**记全字段键 = 覆盖率护栏输入，parseEntities 同口径）。
 * @return 结构/类型违例 = Error
 */
std::expected<void, Error> parseAssetSection(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("asset.unitScale");
	trace.read.emplace_back("asset.primCount");
	trace.read.emplace_back("asset.materialCount");
	trace.read.emplace_back("asset.bounds");
	trace.read.emplace_back("asset.size");
	trace.read.emplace_back("asset.groupId");
	trace.read.emplace_back("asset.normal_convention");
	auto sec = readSection(root, "asset");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};  // 缺段 = 全键现状值
	const LuaTable asset = **sec;

	auto u = readNumOpt(asset, "unitScale", "asset.unitScale");
	if (!u)
		return std::unexpected(u.error());
	if (*u) {
		// unitScale > 0：同 scene_config entities.scale 的先例（0/负 = 资产塌成点/翻面，
		// 是登记错误不是形态；炸在登记处，不炸在第 0 帧的退化矩阵上）
		if (**u <= 0.0)
			return std::unexpected(shapeError("asset.unitScale",
				fmt::format("须 > 0，实得 {}", **u)));
		profile.asset.unitScale = static_cast<float>(**u);  // Lua double 原样，落库处收窄
	}

	auto p = readCountOpt(asset, "primCount", "asset.primCount");
	if (!p)
		return std::unexpected(p.error());
	profile.asset.primCount = *p;

	auto m = readCountOpt(asset, "materialCount", "asset.materialCount");
	if (!m)
		return std::unexpected(m.error());
	profile.asset.materialCount = *m;

	// 资产组标志（可选；多图元资产的放行判据在目录层，本层只管"登记形态对不对"）。
	auto g = readStrOpt(asset, "groupId", "asset.groupId");
	if (!g)
		return std::unexpected(g.error());
	profile.asset.groupId = std::move(*g);

	if (auto r = parseBounds(asset, profile); !r)
		return std::unexpected(r.error());
	if (auto r = parseSize(asset, profile); !r)
		return std::unexpected(r.error());
	return parseNormalConvention(asset, profile);
}

/**
 * materials 条目的**键白名单**（新，覆盖 name/style 的旧缺口）：过去只认 name/style 两串，
 * 任何拼错的多余键都被顶层 lint 漏掉（materials 是数组段，条目子键是数字，采集器不往里钻），
 * 于是 `alhpa` 这类拼写错误被静默忽略 = 透明材质又变回不透明。这里把白名单做成**启动错误**，
 * 与项目「登记错了要炸在登记处」的纪律一致（不能靠 warn：warn 一多就没人看）。
 */
constexpr std::string_view kMaterialEntryKeys[]{
	"name", "style", "alpha", "roughness", "metallic"};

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

/**
 * materials 单条目解析（name/style 两串必填 + 三枚外观覆写可选；重名检查在调用方——它要全表）。
 * 未知键 / 覆写越界 / 覆写非数 = 启动错误，消息点名到 `materials[N].<key>`。
 * @param item  条目表
 * @param i     条目序号（1 起，错误路径点名用）
 */
std::expected<AssetProfile::Material, Error> parseMaterialEntry(const LuaTable& item, int i) {
	AssetProfile::Material entry;
	// 未知键先拦（含拼写错的外观键）。数字键（数组部分）不是外观键的拼写面，跳过。
	for (auto&& kv : item.entries()) {
		const auto key = kv.first.asString();
		if (!key)
			continue;
		if (!isKnownMaterialEntryKey(*key))
			return std::unexpected(shapeError(fmt::format("materials[{}].{}", i, *key),
				"未知键（条目只认 name/style/alpha/roughness/metallic，拼错不放行）"));
	}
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

	// 三枚外观覆写：[0,1] 的数；缺 = nullopt；非数 / 越界（含 NaN，被 >= 拦下）= 启动错误。
	auto readFactor = [&](const char* key, std::string_view path)
		-> std::expected<std::optional<float>, Error> {
		auto v = readNumOpt(item, key, path);
		if (!v)
			return std::unexpected(v.error());
		if (!*v)
			return std::nullopt;
		const double d = **v;
		if (!(d >= 0.0 && d <= 1.0))
			return std::unexpected(shapeError(path, fmt::format("须在 [0,1]，实得 {}", d)));
		return {static_cast<float>(d)};
	};
	if (auto a = readFactor("alpha", fmt::format("materials[{}].alpha", i)); !a)
		return std::unexpected(a.error());
	else
		entry.alpha = *a;
	if (auto r = readFactor("roughness", fmt::format("materials[{}].roughness", i)); !r)
		return std::unexpected(r.error());
	else
		entry.roughness = *r;
	if (auto m = readFactor("metallic", fmt::format("materials[{}].metallic", i)); !m)
		return std::unexpected(m.error());
	else
		entry.metallic = *m;
	return entry;
}

/**
 * `materials` 段解析（数组形态 = material_styles 同族：{ name=..., style=... } 逐条。
 * 🔴 为什么不是 plan §3 草案的 map 形态（材质名直接当键）：Lua 表**重复键静默覆盖**，
 * 重名检测在 map 形态下结构性写不出来，而 §6 弱点①的处置要求"多命中即启动错误点名"；
 * 数组形态让重名可检，代价 = 键名从表键变成 name 字段（精确匹配判据在 materialForName）。
 * 键轨迹在段入口无条件记 name/style/alpha/roughness/metallic 五键（覆盖率护栏输入与文件内容无关）。
 * @return 结构/类型/重名违例 = Error
 */
std::expected<void, Error> parseMaterials(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("materials.name");
	trace.read.emplace_back("materials.style");
	trace.read.emplace_back("materials.alpha");
	trace.read.emplace_back("materials.roughness");
	trace.read.emplace_back("materials.metallic");
	auto sec = readSection(root, "materials");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	const LuaTable mats = **sec;
	for (int i = 0; i < static_cast<int>(mats.size()); ++i) {
		const LuaType ty = mats[i].get_type();
		if (ty != LuaType::Table)
			return std::unexpected(shapeError(fmt::format("materials[{}] 条目", i + 1),
				fmt::format("应为 table，实得 {}", luaKindName(ty))));
		auto entry = parseMaterialEntry(mats.getTable(i), i + 1);
		if (!entry)
			return std::unexpected(entry.error());
		// 重名 = 装载期错误（§6 弱点①处置：多命中不静默走回落）
		for (const auto& prev : profile.materials)
			if (prev.name == entry->name)
				return std::unexpected(shapeError("材质名重复",
					fmt::format("'{}'（materials[{}] 与更早条目）", entry->name, i)));
		profile.materials.push_back(std::move(*entry));
	}
	return {};
}

/**
 * `pack` 段解析（Phase 1 只存不读 = A4 的第二车厢占位；键轨迹记 mustL0Diag）。
 * @return 类型/值域违例 = Error
 */
std::expected<void, Error> parsePack(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("pack.mustL0Diag");
	auto sec = readSection(root, "pack");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	const LuaTable pack = **sec;
	if (auto d = readNumOpt(pack, "mustL0Diag", "pack.mustL0Diag"); !d)
		return std::unexpected(d.error());
	else if (*d) {
		// ≥ 0（0 = 关，口径 = RglMeshlets.cmake「写 |0 关闭」）；NaN 被 >= 拦下
		if (**d < 0.0)
			return std::unexpected(shapeError("pack.mustL0Diag",
				fmt::format("须 ≥ 0（0 = 关），实得 {}", **d)));
		profile.pack.mustL0Diag = **d;
	}
	return {};
}

/**
 * `scene` 段调度（类型/校验本体在 `asset_profile_scene.cppm`；本函数只做三件事：键轨迹、
 * 段在场判断、把结果挂进 `profile.scene`）。
 * 🔴 键轨迹在段入口**无条件**记全 11 条键（parseAssetSection / parsePack 同口径：覆盖率护栏的
 * 输入必须与文件内容无关，否则「解析器读了而表不列」那一半判据就只在文件写了键时才跑）。
 * 缺段 = `profile.scene` 留 nullopt ⟹ 合并侧完全跳过 = 现状逐位不变（门关）。
 * @param root  sidecar 根表
 * @param file  来源文件名（只进错误消息）
 * @return 段形态（`scene` 不是表）/ 子键类型与值域违例 = Error
 */
std::expected<void, Error> parseSceneSection(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace, std::string_view file) {
	trace.read.emplace_back("scene.environment.hdr");
	trace.read.emplace_back("scene.environment.hdr_size");
	trace.read.emplace_back("scene.environment.dir");
	trace.read.emplace_back("scene.environment.faces");
	trace.read.emplace_back("scene.environment.intensity");
	trace.read.emplace_back("scene.light.direction");
	trace.read.emplace_back("scene.light.color");
	trace.read.emplace_back("scene.light.intensity");
	trace.read.emplace_back("scene.light.ambient");
	trace.read.emplace_back("scene.exposure");
	trace.read.emplace_back("scene.ao.strength");
	auto sec = readSection(root, "scene");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	auto parsed = parseSceneDefaults(**sec, file);
	if (!parsed)
		return std::unexpected(parsed.error());
	profile.scene = *parsed;
	return {};
}

/**
 * 合并的**生效半边**：逐图元按精确名查表写 `prim.style` + 三枚外观覆写。与「存在半边」
 * （findUnregisteredNames）分成两个函数不是控复杂度：两条判据问的是不同的问题——「登记
 * 有没有落到图元上」与「登记的名字在不在资产里」，unlit 图元恰好是两者唯一不同答案的那一格。
 *
 * 🔴 style 与外观覆写的 unlit 口径**刻意不同**：style 落在 unlit 图元上 = warn 且**不写**
 * （KHR_materials_unlit 是资产元数据，优先级高于按名字登记）；外观覆写**不管 unlit 都写**——
 * alpha 对 unlit 图元同样参与 BLEND 混合（未命名/无贴图时尤其关键），roughness/metallic 对
 * unlit 无意义但无害（unlit 片元不读 PBR 参数）。两者不能因为共用一个 `continue` 而互相绑死。
 */
void projectProfileStyles(GltfModel& model, const AssetProfile& profile) {
	auto* logger = RLLogger::getInstance();
	for (auto& prim : model.primitives) {
		const AssetProfile::Material* m = materialForName(profile, prim.materialName);
		if (!m)
			continue;
		if (prim.unlit) {
			if (logger)
				logger->warn("asset profile: 材质 '{}' 登记 style='{}'，但图元带 "
					"KHR_materials_unlit ⟹ 资产元数据优先，本条 style 不生效（外观覆写仍写）",
					prim.materialName, m->style);
		} else {
			prim.style = m->style;
		}
		// 外观覆写（含 unlit）：写进 prim 字段 ⟹ buildMaterialAssets 取首图元样本、
		// checkMaterialConsistency 逐图元比对，两侧看到同一个值（任务书约束，勿改金丝雀）。
		if (m->alpha)
			prim.baseColor.a = *m->alpha;
		if (m->roughness)
			prim.roughness = *m->roughness;
		if (m->metallic)
			prim.metallic = *m->metallic;
	}
}

/**
 * 合并的**存在半边**：返回登记了、但资产里一个图元都不叫这个名字的材质名（逗号串，
 * 无未命中 = 空串）。判据 = 「资产里出现过的材质名」集合，**含 unlit 图元的名字**——
 * 登记存在性与登记生效性是两件事，后者上面已 warn，这里不该再把它报成"名字不存在"。
 */
std::string findUnregisteredNames(const AssetProfile& profile, const GltfModel& model) {
	std::set<std::string> names;
	for (const auto& prim : model.primitives)
		names.insert(prim.materialName);
	std::string missed;
	for (const auto& m : profile.materials)
		if (!names.contains(m.name))
			missed += (missed.empty() ? "" : ", ") + m.name;
	return missed;
}

}  // namespace

/** applyProfileStyles 定义（三态与出声口径见接口注释；两半本体在上方匿名 namespace）。 */
std::expected<void, Error> applyProfileStyles(GltfModel& model, const AssetProfile& profile) {
	if (profile.materials.empty())
		return {};  // 登记面为空：既无投影可做，也无 0 命中可报（空 sidecar ≠ 缺 sidecar）
	// 🔴 顺序 = 先**存在性**后**投影**：登记错了（0 命中）⟹ 一个 style 都没写，
	// 失败路径不留半成品状态（与 main_assets 里「对账在合并之前」同一条纪律）。
	if (const std::string missed = findUnregisteredNames(profile, model); !missed.empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile: materials 登记 0 命中（资产里没有这些材质名）：{}", missed)});
	projectProfileStyles(model, profile);
	return {};
}

/** loadAssetProfile 定义（三态契约见接口注释）：沙箱 dofile + 段调度 + 未知键 lint。 */
std::expected<std::optional<AssetProfile>, Error> loadAssetProfile(
	std::string_view path, AssetProfileKeyTrace* trace) {
	auto* logger = RLLogger::getInstance();
	// 键轨迹**总是**记录（未知键 lint 在装载期就要工作，调用方传 nullptr 也不例外）；
	// 给了出参就带出去，没给落在本地（loadSceneConfig 同口径）。
	AssetProfileKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		std::ifstream probe{std::string(path)};
		if (!probe.is_open()) {
			if (logger)
				logger->warn("Asset profile not found ({}), 无 sidecar（门关态 = 现状行为）",
					std::string(path));
			return std::nullopt;
		}
	}

	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;

	AssetProfile profile;
	collectPresentKeys(root, *trace);
	if (auto r = parseAssetSection(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parseMaterials(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parsePack(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parseSceneSection(root, profile, *trace, path); !r)
		return std::unexpected(r.error());
	lintUnknownAssetKeys(*trace);
	return profile;
}

/** assetProfileKnownKeys 定义（接口注释见上；sceneConfigKnownKeys 同角色）。 */
std::vector<std::string> assetProfileKnownKeys() {
	std::vector<std::string> keys;
	keys.reserve(std::size(kAssetProfileKeys));
	for (const auto& k : kAssetProfileKeys)
		keys.emplace_back(k);
	return keys;
}
}  // namespace RGL
