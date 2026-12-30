module;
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
 * 先例 = 本仓全部 `*_impl.cppm`（skill kdx-new-module）。触发时机 = 2026-12-06 加 `asset.size`
 * 键：搬移前接口侧实测 480/500 代码行（现算 `tools/checks/main.py --only style --file-threshold 1`），
 * 新键本体约 30 行 ⟹ 必撞红线。缝本身是本文件头注释早就画好的那一条（「类型+判据在接口，装载在
 * 下方 loadAssetProfile」），**不是**为了给新键腾位而临时挪东西。
 *
 * ## W-A2 再次按职责拆出两个分区（不压行数）
 * 加 `materials[].render_mode` / `wet_film` 前本单元实测 476/500 代码行（现算），新语法约 70 行 ⟹
 * 必撞红线。按职责拆：
 *  - `:lua_read`（asset_profile_lua_read.cppm）= 通用 Lua 值读取层（缺失判据 / 类型白话名 /
 *    错误构造器 / number·计数·段表·必填串·可选串五枚读取器）——所有段解析器共用，不认识任何段；
 *  - `:material`（asset_profile_material.cppm）= materials 条目的字段语法与值域
 *    （白名单 / name·style 显示 / 外观覆写 / 数值 render_mode / wet_film / parseMaterialEntry）;
 *  - 本单元留下：键表 / 键轨迹 / 未知键 lint / asset·pack·scene 段 / materials 数组循环与重名检查
 *    （键表与读键点必须同单元，覆盖率护栏判的就是两者同源）/ 合并两半 / loadAssetProfile。
 * 依赖单向：本单元 → :lua_read、:material；两个分区都不 import :impl。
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
import kdxglm;
import kdxfmt;

import asset_profile;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :lua_read;      // 通用 Lua 值读取 + 错误构造器（拆的判据 → 该文件头）
import :material;      // materials 条目字段语法（parseMaterialEntry；拆的判据 → 该文件头）
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）
import vkerror;
import kdxlogger;
import lua_config;
import lua_roles_generated;
import gltf_loader;
import asset_profile_scene;  // parseSceneDefaults（接口侧已 export import，这里写出真实依赖）

namespace Knodax {
namespace {

/**
 * 键表 = 「解析器认识哪些键」的单一真相源（kSceneKeys 同角色，债-11）：
 * ① 未知键 lint 的判据表；② tests 双向覆盖率断言的输入。
 * 🔴 **没有 `useProfile`，且不许加**——它的"未知"状态就是 A6 活口在前向兼容方向上的门
 * （模块头「A6 落点」）；同理，任何未来键先改键表再写解析，顺序反了 = 静默忽略新键。
 * materials 是数组段（条目字段 name/style/render_mode）；asset.aabb 只到
 * 块名一层（二级子键不被采集 = 已知盲区，兜底 = 严格解析报错，见模块头）；scene 段是**两层**
 * 点分键（`scene.environment.hdr`）⟹ 采集器要多钻一层，且 `scene.environment` 这类中间路径
 * 由 isKnownAssetKey 认成已知（判据与「要不要再钻」同一个 declaresDeeper，两处不各写一遍）。
 */
constexpr std::string_view kAssetProfileKeys[]{
	"asset.unitScale",
	"asset.primCount",
	"asset.materialCount",
	"asset.aabb",
	// 资产原生 AABB 尺寸（子键是数字 ⟹ 采集器不往里钻，与 asset.aabb 同一处已知盲区；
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
	// 物理参数覆写（逐材质可选；transmission/ior 写进 materialExtensions，驱动透射路径）
	"materials.transmission",
	"materials.ior",
	// 显式语义字段（逐材质可选；值域/未知子键判据在 :material 的 parseRenderMode /
	// parseWetFilm）。注意它们与条目里其它键一样是**数组元素**的子键：采集器不往数组元素里
	// 钻 ⟹ present 里永远没有它们，未知子键由严格解析兜底（同一处已知盲区，同 asset.aabb）。
	"materials.render_mode",
	"materials.wet_film",
	// 自发光倍率覆写（逐材质可选；值域/类型判据在 :material 的 readEmissiveStrengthOpt，
	// 投影在 applyMaterialOverrides 乘进 GltfPrimitive::emissive）
	"materials.emissive_strength",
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
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownAssetKey(key))
			logger->warn("asset profile: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/**
 * `asset.aabb` 子段严格解析（资产空间精确 AABB；语义 → 接口侧 `AssetProfile::Asset::aabb`）：
 * aabb 在场 ⟹ `min`/`max` 各恰好 3 个有限 number，且逐分量 min <= max；缺分量/类型错/非有限/
 * 反向 = 启动错误点名到 `asset.aabb.min[N]` 这类全路径。
 * 拆成独立函数 = 认知复杂度红线，缝 = 子段边界（parseBounds 同形态）。
 * @param asset   asset 段表（aabb 键的宿主）
 * @param profile 目标 profile（过 aabb 在场时写 asset.aabb）
 */
std::expected<void, Error> parseAabb(const LuaTable& asset, AssetProfile& profile) {
	auto b = readSection(asset, "aabb", "asset.aabb");
	if (!b)
		return std::unexpected(b.error());
	if (!*b)
		return {};  // aabb 缺省 = 未登记（该资产不参与自动推导）
	const LuaTable aabb = **b;
	auto readCorner = [&](const char* name, glm::dvec3& out) -> std::expected<void, Error> {
		auto c = readSection(aabb, name, fmt::format("asset.aabb.{}", name));
		if (!c)
			return std::unexpected(c.error());
		if (!*c)
			return std::unexpected(shapeError(fmt::format("asset.aabb.{}", name),
				"aabb 在场时 min/max 必填"));
		const LuaTable corner = **c;
		if (corner.size() != 3)
			return std::unexpected(shapeError(fmt::format("asset.aabb.{}", name),
				fmt::format("须恰好 3 个分量，实得 {}", corner.size())));
		for (int i = 0; i < 3; ++i) {
			const LuaType ty = corner[i].get_type();
			if (ty != LuaType::Number)
				return std::unexpected(typeError(
					fmt::format("asset.aabb.{}[{}]", name, i + 1), "number", ty));
			const double v = corner[i].asDouble().value_or(0.0);
			if (!std::isfinite(v))
				return std::unexpected(shapeError(
					fmt::format("asset.aabb.{}[{}]", name, i + 1),
					fmt::format("须为有限数，实得 {}", v)));
			out[i] = v;
		}
		return {};
	};
	Aabb3 out{};
	if (auto r = readCorner("min", out.min); !r)
		return std::unexpected(r.error());
	if (auto r = readCorner("max", out.max); !r)
		return std::unexpected(r.error());
	for (int i = 0; i < 3; ++i)
		if (out.min[i] > out.max[i])
			return std::unexpected(shapeError("asset.aabb",
				fmt::format("min[{}]={} > max[{}]={}", i + 1, out.min[i], i + 1, out.max[i])));
	profile.asset.aabb = out;
	return {};
}

/**
 * `asset.size` 子段严格解析（资产原生 AABB 尺寸，米；语义与「中心在原点」的导出约定 → 接口侧
 * `AssetProfile::Asset::size` 字段注释）。在场 ⟹ **恰好** 3 个分量、每个有限且 > 0；
 * 缺/多分量、非 number、0/负/非有限 = 启动错误点名到 `asset.size[N]（轴名）`。
 * 为什么值域判据比 aabb 的 min/max 更严（那里 0 与负数合法）：aabb 只描述"资产在哪、多大"，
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
	trace.read.emplace_back("asset.aabb");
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

	if (auto r = parseAabb(asset, profile); !r)
		return std::unexpected(r.error());
	if (auto r = parseSize(asset, profile); !r)
		return std::unexpected(r.error());
	return parseNormalConvention(asset, profile);
}

/**
 * `materials` 段解析（数组形态：{ name=..., style=..., render_mode=... } 逐条。
 * 🔴 为什么不是 plan §3 草案的 map 形态（材质名直接当键）：Lua 表**重复键静默覆盖**，
 * 重名检测在 map 形态下结构性写不出来，而 §6 弱点①的处置要求"多命中即启动错误点名"；
 * 数组形态让重名可检，代价 = 键名从表键变成 name 字段（精确匹配判据在 materialForName）。
 * 键轨迹在段入口无条件记 name/style/alpha/roughness/metallic/transmission/ior/
 * render_mode/wet_film/emissive_strength 十键（覆盖率护栏输入与文件内容无关）。
 * @return 结构/类型/重名违例 = Error
 */
std::expected<void, Error> parseMaterials(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("materials.name");
	trace.read.emplace_back("materials.style");
	trace.read.emplace_back("materials.alpha");
	trace.read.emplace_back("materials.roughness");
	trace.read.emplace_back("materials.metallic");
	trace.read.emplace_back("materials.transmission");
	trace.read.emplace_back("materials.ior");
	trace.read.emplace_back("materials.render_mode");
	trace.read.emplace_back("materials.wet_film");
	trace.read.emplace_back("materials.emissive_strength");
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
		// ≥ 0（0 = 关，口径 = KdxMeshlets.cmake「写 |0 关闭」）；NaN 被 >= 拦下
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
 * 外观/物理覆写 + 显式数值渲染模式 + 可选水膜的写入（projectProfileStyles 的第二个动作，
 * 抽出 = 认知复杂度红线）：可选字段逐个"在才写"。写进 prim 字段 ⟹ buildMaterialAssets
 * 取首图元样本、checkMaterialConsistency 逐图元比对，两侧看到同一个值（任务书约束，勿改金丝雀）。
 * transmission/ior 写进 materialExtensions（必须早于 resolveRenderMode，物理事实才能参与回落）；
 * `render_mode` 仍是唯一显式渲染模式覆盖（显式优先于物理事实）；style 只写显示标签；wet_film
 * 是 G-buffer 调制数据，unlit 不读 PBR 参数但保留声明无害；emissive_strength 乘进 prim.emissive
 * （loader 已预乘 KHR_materials_emissive_strength，0 = 关闭发光，>1 = 放大）。
 */
void applyMaterialOverrides(GltfPrimitive& prim, const AssetProfile::Material& m) {
	if (m.alpha)
		prim.baseColor.a = *m.alpha;
	if (m.roughness)
		prim.roughness = *m.roughness;
	if (m.metallic)
		prim.metallic = *m.metallic;
	if (m.transmission)
		prim.materialExtensions.transmission = *m.transmission;
	if (m.ior)
		prim.materialExtensions.ior = *m.ior;
	prim.renderMode = resolveRenderMode(prim.unlit, prim.materialExtensions.transmission,
		m.renderMode);
	if (m.wetFilm)
		prim.wetFilm = m.wetFilm;
	if (m.emissiveStrength)
		prim.emissive *= *m.emissiveStrength;
}

/**
 * 合并的**生效半边**：逐图元按精确名查表写显示标签 `prim.style` + 外观覆写/显式语义字段。
 * 与「存在半边」（findUnregisteredNames）分成两个函数不是控复杂度：两条判据问的是不同的问题
 * ——「登记有没有落到图元上」与「登记的名字在不在资产里」。
 * 显示标签与外观/渲染模式覆写各自独立：style 只给人和 GUI 看，不再因 unlit 元数据被抑制
 * （它已不影响渲染模式/管线路由）；render_mode 显式覆盖对 unlit 同样生效（显式优先）。
 */
void projectProfileStyles(GltfModel& model, const AssetProfile& profile) {
	for (auto& prim : model.primitives) {
		const AssetProfile::Material* m = materialForName(profile, prim.materialName);
		if (!m)
			continue;
		prim.style = m->style;  // 显示标签（人/GUI），不参与任何渲染判断
		applyMaterialOverrides(prim, *m);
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
	auto* logger = KDXLogger::getInstance();
	// 键轨迹**总是**记录（未知键 lint 在装载期就要工作，调用方传 nullptr 也不例外）；
	// 给了出参就带出去，没给落在本地（loadSceneConfig 同口径）。
	AssetProfileKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		if (!file_io::readable(path)) {
			if (logger)
				logger->warn("Asset profile not found ({}), 无 sidecar（门关态 = 现状行为）",
					std::string(path));
			return std::nullopt;
		}
	}

	auto loaded = loadLuaConfigFile(path, kLuaRoleSidecarAsset);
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
}  // namespace Knodax
