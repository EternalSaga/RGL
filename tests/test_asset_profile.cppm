module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>  // scene 段的三元表判据要直接写 glm::vec3（各库的 GMF include 不导出）
#include <bit>         // std::bit_cast（逐位比较：恒等早退的判据是位形态不是数值）
#include <cmath>       // std::signbit（−0.0f/0.0f 两枚形态的区分算子）
#include <filesystem>  // 临时 lua 落盘（AGENTS.md GMF 例外清单成员）
#include <fstream>
#include <initializer_list>  // 花括号列表（modules 下不从 import 带进来——kdx-test-discipline §环境坑）
#include <iterator>    // std::istreambuf_iterator（LogTailer 读日志增量；modules 不靠传递 include）
#include <ranges>      // std::ranges::count（scene 键轨迹那条用例；同上，不靠传递 include）
#include <string>

// 债-161 批 A：asset_profile（每模型资产 sidecar 装载器 + 判据本体）的单测。
// 被测对象 = kdx/asset_profile.cppm（kdxbase，零 VkDevice）。批 B 起它有生产消费者
// （main:assets 装载点 + scene_config 的 rootTransformOf），本文件钉的是**判据本体**；
// 接线本身（装载点调不调、顺序对不对）单测打不到——它的机器出口 = 出厂截图三锚逐位不变
// + 「primCount 改错 ⟹ 拒启动」的 e2e 读数（→ docs/还债总账.md 债-161 行）。
//
// ## 变异红线（每条变异 → 哪条用例红；kdx-test-discipline）
//
// 1. `applyUnitScale` 恒等早退条件改恒真（恒 `return entityScale`）→ 「正常路径 2.0×0.5」红；
//    改恒假（恒走乘法）**在有限输入上不可观测**——这正是早退存在的理由（结构保证，不赌
//    IEEE，见函数注释）；本组把「1.0f 入参 ⟹ 逐位 = entityScale」钉成**契约**：任何未来
//    改写（加法融合 / 加 epsilon / 换域中转）破坏恒等 ⟹ −0.0f 那枚当场红。
// 2. `applyUnitScale` 早退改 `return entityScale + 0.0f`（先例 motionWithOriginShift 守的
//    同族赌注：加法把 −0.0f 洗成 +0.0f）→ 「恒等早退逐位」的 −0.0f 形态红。
// 3. `reconcileAssetCounts` 失配改只 warn 不 error（return {}）→ 「失配点名两侧数字」红。
// 4. 同函数错误消息丢掉实得值（或期望值）→ 「消息同时含登记值与实得值」红。
// 5. `styleForMaterial` 的 `==` 改 `find`（pattern 连连看复活）→ 「子串未命中」红；
//    改大小写不敏感 → 「大小写不同未命中」红。
// 6. 重名材质检查删掉（装载期）→ 「重名 = unexpected」红；反向半边（不同名同风格合法）
//    防「恒拒」冒充。
// 7. 缺文件出口从 nullopt 改成返回默认 profile → 「缺文件 = nullopt」红（门关态 = 无
//    sidecar 与空 sidecar 必须是两个可区分的出口）。
// 8. `useProfile` 加进键表 / 解析（A6 门拆除）→ 「useProfile 未知键出声」红——键表里
//    「没有」它就是判据本体。
// 9. `readCountOpt` 的整数/值域校验删掉（1.5 截断入库）→ 「非整数计数 = unexpected」红。
// 10. 键表删一条 → 覆盖率「解析器读了而表不列」红；解析器删一处 emplace_back → 「表列了
//     而解析器不读」红（双向，同 test_scene_config 债-11 组）。
// 11. 沙箱四行删任一行 → 「dofile 真文件」用例红（该用例的 includee **真实存在**：无沙箱
//     时 dofile 成功装载 = has_value，与沙箱态的 unexpected 可分——用不存在的路径测会被
//     「文件找不到」的错误冒充「沙箱生效」，假阳性锚点）。
// 12. 出厂草稿文件本体（assets/bistro_exterior.kdx.lua）：改坏其中任一数值/名字 →
//     「出厂草稿解析」对应断言红；给它加任意未知键 → 零 warn 断言红（草稿必须在 lint 下
//     干净，批 B 接线前它是唯一入库样本）。
//
// 批 B 接线新增（三个吃 loader 产物的纯函数 + 路径约定）：
//
// 13. `sidecarPathFor` 的 `replace_extension` 改成 `+=`（不去旧扩展名）→ 「.glb → .kdx.lua」
//     红（拼出 bistro_exterior.glb.kdx.lua = 永远找不到 sidecar = 静默门关，出厂画面会漂）；
//     改成按整个路径找点（`find('.')` 不区分目录段）→ 「archive.old/a.glb」那条红
//     （sidecar 落到不存在的目录 ⟹ 同上静默）。
// 14. `countDistinctMaterialIndices` 的去重删掉（返回 primitives.size()）→ 「1591 图元 /
//     132 材质」那条红（读成 1591）；`insert` 前跳过 -1 → 「-1 占一格」红（口径漂 =
//     对账键自己先错，materialCount 从此在正常资产上报假失配）。
// 15. `applyProfileStyles` 的精确名查表换成"全部图元都写"（去掉 `if (!style) continue`）→
//     「未登记留 nullopt」红（未登记图元被写进空串 = 运行期查序把 nullopt 与"登记为空"混掉）；
//     0 命中判据删掉 → 「登记名 0 命中 = 启动错误」红（登记错了静默通过 = 本批要杀的形态）；
//     unlit 分支删掉 → 「unlit 登记不生效 + warn」红（登记静默覆盖资产元数据）。
// 16. 出厂草稿的 22 条登记与真实 bistro 的**逐名对账**（0 命中即启动错误）在单测里**打不到**
//     ——它要 481MB glb，判据落在校验点 e2e（任务验收 4/5：改 primCount / 改名 sidecar）。
//     本文件只钉「草稿解析干净 + 22 条数值」，不假装钉住了名字对账。
//
// 场景下沉批 1 新增（`scene` 段 = 场景默认；类型与校验口径在 asset_profile_scene.cppm）：
//
// 17. `parseSceneSection` 的缺段早退删掉 / 各字段的 optional 判据丢掉（"没写"当"写了 0"）
//     → 「scene 段块内可选」红；present 采集里 `scene` 只钻一层（把 declaresDeeper 的
//     深度条件写死成 1）→ 「🔴 未知键 lint 能看见 scene 的两层键」的第一条 CHECK 红。
// 18. `parseSceneDefaults` 四段调度里任一段的解析结果丢掉（不写进 SceneDefaults）
//     → 「scene 段正常解析」里对应那组断言红（environment/light/exposure/ao 各钉了值，
//     不是只钉"有值"）。
// 19. 校验降级（faces 数量、2 的幂、类型判据改成 warn 或直接放行）
//     → 「scene 段错形态六连」对应那条红（每条都断言 `REQUIRE_FALSE(r.has_value())` +
//     消息点名键，所以"改成 warn 后返回默认值"同样红）。
// 20. 键表加了 `scene.*` 而解析器不记键轨迹（或反过来）→ 「键覆盖率护栏」与
//     「scene 的两层键进键表」双向红（后者额外钉"恰好记一遍"）。
// 21. `isKnownAssetKey` 的中间路径半边（`declaresDeeper(key)`）删掉 → 同 17 那条用例的
//     `CHECK_FALSE(hasUnknownKeyWarn(delta, "scene.environment"))` 红：出厂 sidecar 一装载
//     就刷一串假未知键（warn 一多就等于没有 warn）。
//
// 材质外观覆写批（alpha / roughness / metallic，逐材质可选）：
//
// 22. 三枚覆写不解析 / 解析进错字段 → 「外观覆写解析」那条红（缺省 nullopt 不是 0，边界 0/1 合法）。
// 23. 条目级白名单或 [0,1] 值域判据删掉（或降级 warn）→ 「外观覆写反向」四条红（`alhpa`
//     拼错必须响亮失败，否则透明材质静默又变不透明）。
// 24. `projectProfileStyles` 只解析不写 prim 字段 → 「applyProfileStyles 外观覆写」的正向锚点
//     与逐枚断言红；unlit 分支把外观覆写一起 `continue` 掉 → 同用例的 unlit 段红。
//
// 资产摆放盒批（`asset.size` = 资产原生 AABB 尺寸，CellMap 唯一尺寸来源；解析在
// `asset_profile_impl.cppm`，2026-12-06 拆装载单元那次一并落在这里）：
//
// 25. `parseSize` 落库丢一半 / 轴序写错（三枚都写 `out[0]`、或 x/z 互换）→ 「asset.size 正解析」
//     红（三轴**互不相等且顺序承重**，1 / 0.8 / 0.08 就是导出侧那枚 fence 的实测 AABB）。
//     收窄成 float（`std::array<float,3>`）→ 同用例的逐位那三条红（这枚数是摆放矩阵的除数）。
// 26. `size.size() != 3` 判据删掉 → 两分量 / 四分量 / 空表三条红（缺 z = 深向静默塌成默认值）；
//     `<= 0.0` 删掉 → 0 与负数两条红（0 是**除以 0**：inf 进 render list；负数 = 资产翻面）；
//     `!std::isfinite` 单独删掉 → NaN 那条红（`NaN <= 0` 为假 ⟹ 值域判据看不见非有限，
//     这是"对称判据的每半边各要一条用例"的那半边）。消息点名到 `asset.size[N]（轴名）`。
// 27. `"asset.size"` 从 kAssetProfileKeys 删掉（解析器照读）→ 「键覆盖率护栏」双向红 +
//     「进键表」那条的 CHECK_FALSE(不误报) 红（正确 sidecar 被喊成拼错）；反向删掉
//     `trace.read.emplace_back("asset.size")`（表列了而不读）→ 覆盖率另一半红。
//     数字键不往里钻（present 里没有 `asset.size[1]`）由「正解析」那条钉住 = 与 aabb 同一处
//     已知盲区，兜底是这里的严格解析而不是采集器。
//
// 资产组批（`asset.groupId` = 多图元资产的分组标志，用户拍板「分组必须显式」）：
//
// 28. `"asset.groupId"` 从 kAssetProfileKeys 删掉 / parseAssetSection 不记 `trace.read` →
//     「键覆盖率护栏」双向红；`readStrOpt` 的 string 类型判据删掉 → 数字/表/布尔三条红；
//     空串判据删掉 → 空串那条红（"" = 所有模型都撞得上的组名，等于没分组）；把解析挪到
//     一个不执行的分支（如 aabb 缺省早退之后）→ 「正解析」红。
//
// 法线约定批（`asset.normal_convention` = 显式兼容标记，P1）：
//
// 29. 键表/读键点删一处 → 覆盖率双向红；"dx" 不解析或非法串静默回落 → 对应用例红
//     （法线约定错了整个画面翻面，登记错了必须炸在登记处）。
// 30. `applyProfileNormalConvention` 改成复用 `applyProfileStyles`（空 materials 早退）
//     或只写首个图元 → 「空 materials 也生效」那条红。
//
// W-A2 显式材质语义批（`materials[].surface_model` / `wet_film`；解析在 :material 分区）：
//
// 31. surface_model 名映射改大小写不敏感 / 改 find（pattern 连连看复活）→ 「surface_model 反向」
//     的 sm_case 红；解析结果不落库（entry.surfaceModel 不写）→ 「surface_model 正解析」红；
//     缺键写成默认 OpaquePbr（而不是 nullopt）→ 同用例 M_NONE 的 CHECK_FALSE 红
//     （「没声明」与「声明了默认值」必须是两个可区分的事实）。
// 32. wet_film 的「五字段全必填」放松成缺省 0 → wf_empty / wf_partial / wf_missing_r 红
//     （任何缺省字段都是静默 no-op：roughness 0 被 clamp 成 0.04、ior 0 被 max 成 1）；
//     未知子键白名单删掉 → wf_typo 红；absorption 的多余键/分量数判据删掉 → wf_abs_extra /
//     wf_abs_short 红；非有限判据删掉 → wf_amount_nan / wf_amount_inf / wf_abs_nan 红
//     （`NaN < 0` 为假 ⟹ 只写下界判据看不见非有限，这是对称判据每半边各要一条用例的那半边）。
// 33. 键表删 materials.surface_model / wet_film 或 parseMaterials 少记一条 trace.read →
//     「键覆盖率护栏」双向红；条目里合法写这两个键 → 「语义字段键轨迹」的零未知键断言红。
// 34. projectProfileStyles 不把两字段投影到 prim（只解析不写）→ 「surface_model 正解析」的
//     投影段与「wet_film 正解析」的投影段红；只写首个图元 → 同名第二图元那条红；
//     unlit 分支把语义字段一起 `continue` 掉 → wet_film 用例的 unlit 段红（style 仍不写）。
//
// 自发光倍率批（`materials[].emissive_strength`；解析在 :material，投影在 :impl）：
//
// 36. `readEmissiveStrengthOpt` 不落库 / 值域放宽（负数、NaN/Inf 放行）→ 「emissive_strength
//     正解析」与「反向」各自红；白名单漏列该键 → 正解析报未知键红；键表漏列或 trace.read 漏记 →
//     「键覆盖率护栏」双向红。
// 37. `applyMaterialOverrides` 漏写 `prim.emissive *= *m.emissiveStrength`（只解析不应用）→
//     「乘法语义」的 0 / >1 / <1 三条正向锚点红；把乘法写进 `projectProfileStyles` 之外且不走
//     同名全图元 → 多图元那条红；缺省误写 1.0×（引入舍入）或写死 0 → 缺省不变那条红。
//
// ## 临时文件与日志策略
//
// loader 只吃文件路径（dofile），形态照 test_scene_config::TempLua（那份住在测试文件里
// 而不是 test_support，抽公共 = 顺手改别人——test_attachment_buffer 同结论，本文件自带）。
// LogTailer 同（warn 阳性锚点的观测通道；依赖 CWD = 仓库根能读到 configs/log_level.json，
// `just test` 保证，test_scene_config 既有事实）。

export module test_asset_profile;

import kdxstd;
import asset_profile;
import gltf_loader;  // GltfModel / GltfPrimitive（批 B 合并点与对账实得分的输入形态）
import material_lobes;  // SurfaceModel / WetFilmParams / surfaceModelName（W-A2 语义字段的判据面）
import render_mode;     // RenderMode / resolveRenderMode（唯一数值渲染模式通道）
import vkerror;
import kdxlogger;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除）。tag 全局唯一 = 文件名互不踩踏。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_aprof_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	/** 传给 loader 的路径字符串（生命周期随本对象）。 */
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** Error 的 message 是否含子串（可归因断言）。 */
bool msgHas(const Error& e, std::string_view needle) {
	return e.message.find(std::string(needle)) != std::string::npos;
}

bool containsKey(const std::vector<std::string>& keys, std::string_view key) {
	for (const auto& k : keys)
		if (k == key)
			return true;
	return false;
}

/**
 * 日志增量锚点（test_scene_config::LogTailer 同构，那份不住 test_support 故自带）：
 * KDXLogger 是进程单例，file sink 逐条 flush（flush_on(warn)），路径 = configs/log_level.json
 * 的 log_file。构造记大小、delta() 取增量；读不到文件 = REQUIRE 响亮失败（锚点自身不许假绿）。
 */
class LogTailer {
  public:
	LogTailer() {
		KDXLogger::getInstance();  // 逼出构造（含 truncate），顺序必须早于 file_size
		std::error_code ec;
		offset_ = std::filesystem::file_size(path(), ec);
		if (ec)
			offset_ = 0;
	}
	LogTailer(const LogTailer&) = delete;
	LogTailer& operator=(const LogTailer&) = delete;
	/** 自构造以来新增的日志文本。 */
	std::string delta() const {
		std::ifstream in(path(), std::ios::binary);
		REQUIRE(in.is_open());  // 读不到 = 判据不存在，FAIL 不 SKIP
		std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if (data.size() < offset_)
			return {};  // 文件被再次截断——按空增量处理，正向断言会红
		return data.substr(static_cast<size_t>(offset_));
	}

  private:
	static const std::filesystem::path& path() {
		static const std::filesystem::path cached = [] {
			std::ifstream json{"configs/log_level.json"};
			REQUIRE(json.is_open());  // 与 loader lint 同一条 CWD 依赖
			std::string text((std::istreambuf_iterator<char>(json)), std::istreambuf_iterator<char>());
			const auto keyPos = text.find("\"log_file\"");
			REQUIRE(keyPos != std::string::npos);
			const auto open = text.find('"', keyPos + 10);
			REQUIRE(open != std::string::npos);
			const auto close = text.find('"', open + 1);
			REQUIRE(close != std::string::npos);
			return std::filesystem::path(text.substr(open + 1, close - open - 1));
		}();
		return cached;
	}

	std::uint64_t offset_ = 0;
};

/** 断言 delta 里出现「asset profile: 未知键 '<key>'」warn 行（与 lint 文案逐字同拼写）。 */
bool hasUnknownKeyWarn(const std::string& delta, std::string_view key) {
	return delta.find("asset profile: 未知键 '" + std::string(key) + "'") != std::string::npos;
}

/**
 * 合成 loader 产物（批 B 两个吃 GltfModel 的纯函数的输入）。
 * 顶点数据与这两条判据无关（合并只看 materialName/unlit，对账只看 materialIndex），留空。
 * @param materials 逐图元的 (材质名, materialIndex)，顺序 = primitive 序
 * @param unlitNames 名字在此列表内的图元置 unlit（登记与元数据冲突那格的输入）
 */
GltfModel makeModel(std::initializer_list<std::pair<const char*, int>> materials,
	std::initializer_list<const char*> unlitNames = {}) {
	GltfModel model;
	for (const auto& [name, index] : materials) {
		GltfPrimitive prim;
		prim.materialName = name;
		prim.materialIndex = index;
		prim.unlit = std::ranges::find(unlitNames, prim.materialName) != unlitNames.end();
		prim.renderMode = resolveRenderMode(prim.unlit, 0.0f, std::nullopt);  // 同 loader 边界
		model.primitives.push_back(std::move(prim));
	}
	return model;
}

/** 合成 profile（判据纯函数的输入不走文件——装载路径由 loadAssetProfile 组用例单独覆盖）。 */
AssetProfile makeProfile(std::initializer_list<std::pair<const char*, const char*>> materials,
	std::optional<uint32_t> prim = {}, std::optional<uint32_t> mat = {}) {
	AssetProfile p;
	p.asset.primCount = prim;
	p.asset.materialCount = mat;
	for (const auto& [name, style] : materials)
		p.materials.push_back(AssetProfile::Material{name, style});
	return p;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// loadAssetProfile 三态出口
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("缺文件 = nullopt（门关态）+ warn 出声；阳性对照 = 存在的最小文件返回 profile") {
	// 变异红线 7：缺文件改返回默认 profile → has_value()==false 红。
	// 阳性对照防「恒 nullopt」冒充门关态（否则门关/恒空两个形态不可分）。
	LogTailer log;
	const std::string missing =
		(std::filesystem::temp_directory_path() / "kdx_aprof_definitely_absent.lua").string();
	{
		auto r = loadAssetProfile(missing);
		REQUIRE(r.has_value());
		CHECK_FALSE(r->has_value());  // nullopt = 门关，不是错误也不是空 profile
	}
	// 门关态出声（warn 不静默）
	const std::string delta = log.delta();
	CHECK(delta.find("Asset profile not found") != std::string::npos);
	CHECK(delta.find("kdx_aprof_definitely_absent") != std::string::npos);
	// 阳性对照：同一路径存在 ⟹ 有 profile
	TempLua f("present", "return { asset = { unitScale = 3.0 } }\n");
	auto r2 = loadAssetProfile(f.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	CHECK(r2->value().asset.unitScale == 3.0f);
}

TEST_CASE("缺省 = 现状语义：空表 ⟹ unitScale 逐位 1.0f、无对账键、空 materials、无 pack/aabb/size") {
	// 「某键缺失 = 该键现状值」（plan §3 缺省语义）；unitScale 的缺省 1.0f 走
	// applyUnitScale 恒等早退 ⟹ 无 sidecar 键时出厂缩放逐位不变，这条是批 B 零漂移的地基。
	TempLua f("empty", "return {}\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile& p = **r;
	CHECK(std::bit_cast<uint32_t>(p.asset.unitScale) == std::bit_cast<uint32_t>(1.0f));
	CHECK_FALSE(p.asset.primCount.has_value());
	CHECK_FALSE(p.asset.materialCount.has_value());
	CHECK_FALSE(p.asset.aabb.has_value());
	CHECK_FALSE(p.asset.size.has_value());  // 无 size 登记 = 不进摆放盒目录（门关 = 回落原型表）
	CHECK_FALSE(p.asset.groupId.has_value());  // 无组标志 = 单图元回落（目录层派生文件名基名）
	CHECK(p.materials.empty());
	CHECK_FALSE(p.pack.mustL0Diag.has_value());
}

TEST_CASE("类型/值域错 = unexpected（启动错误口径，点名键；不静默回落）") {
	// 变异红线 9（整数校验）+ 类型判据。每条都断言消息点名键（可归因）。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"t_str", "return { asset = { unitScale = \"cm\" } }\n", "asset.unitScale"},
		{"t_tbl", "return { asset = { unitScale = { 1 } } }\n", "asset.unitScale"},
		{"t_zero", "return { asset = { unitScale = 0 } }\n", "unitScale"},
		{"t_neg", "return { asset = { unitScale = -1 } }\n", "unitScale"},
		{"t_frac", "return { asset = { primCount = 1591.5 } }\n", "primCount"},
		{"t_negc", "return { asset = { materialCount = -1 } }\n", "materialCount"},
		{"t_sec", "return { asset = 42 }\n", "asset"},
		{"t_pack", "return { pack = { mustL0Diag = -0.5 } }\n", "mustL0Diag"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("沙箱：dofile 一个**真实存在**的 includee 必须失败（无沙箱则成功 = 阳性锚点）") {
	// 变异红线 11：includee 真实存在——删沙箱行后 dofile 会**成功装载**它（has_value），
	// 与沙箱态的 unexpected 可分；用不存在的路径测会被「文件找不到」冒充「沙箱生效」。
	TempLua inc("sandbox_inc", "return { asset = { unitScale = 7.0 } }\n");
	const std::string body =
		"return dofile(\"" + inc.pathStr() + "\")\n";
	TempLua f("sandbox_main", body);
	const auto r = loadAssetProfile(f.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(msgHas(r.error(), "asset profile"));
}

TEST_CASE("沙箱：loadfile/require/package 调用即错（nil 被调 = 脚本错误，不静默）") {
	struct { const char* tag; const char* body; } cases[] = {
		{"sb_loadfile", "local g = loadfile(\"/nonexistent\") return g()\n"},
		{"sb_require", "return require(\"evil\")\n"},
		{"sb_package", "return { asset = { unitScale = package.path } }\n"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		// 🔴 命名持有 expected：错误判据要读 r.error()，临时量的 error 在语句结束即析构
		//（本文件曾在此 SIGSEGV——「取错误」helper 收临时量 ⟹ 返回悬空指针）
		const auto r = loadAssetProfile(f.pathStr());
		CHECK_FALSE(r.has_value());
	}
}

TEST_CASE("根形态错（return 42 / 无 return / 语法错）= unexpected") {
	struct { const char* tag; const char* body; } cases[] = {
		{"root_num", "return 42\n"},
		{"root_nil", "local x = 1\n"},
		{"root_syntax", "return { asset = {\n"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		CHECK_FALSE(r.has_value());
	}
}

TEST_CASE("重名材质 = unexpected（点名重复名）；反向半边：不同名同风格合法") {
	// 变异红线 6。数组形态让重名可检（map 形态 Lua 静默覆盖 = 结构性写不出来，
	// 这是 plan §3 草案 materials 从 map 改数组的原因）。
	TempLua dup("dup", "return { materials = { "
		"{ name = \"A\", style = \"light\" }, { name = \"A\", style = \"vegetation\" } } }\n");
	const auto r = loadAssetProfile(dup.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(msgHas(r.error(), "材质名重复"));
	CHECK(msgHas(r.error(), "A"));
	// 反向半边（防「恒拒」冒充）：同风格不同名 = 合法
	TempLua ok("dup_ok", "return { materials = { "
		"{ name = \"A\", style = \"light\" }, { name = \"B\", style = \"light\" } } }\n");
	auto r2 = loadAssetProfile(ok.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	CHECK(r2->value().materials.size() == 2);
}

TEST_CASE("materials 条目形态：非表 / 缺 name / style 空串 = unexpected（点名条目路径）") {
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"m_scalar", "return { materials = { 42 } }\n", "materials[1]"},
		{"m_noname", "return { materials = { { style = \"light\" } } }\n", "materials[1].name"},
		{"m_emptyst", "return { materials = { { name = \"A\", style = \"\" } } }\n",
			"materials[1].style"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), c.needle));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// materials 外观覆写（alpha / roughness / metallic）——逐材质、可选、[0,1]
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("materials 外观覆写解析：三枚可选 number 进 Material；缺省 = nullopt；边界 0/1 合法") {
	// 变异红线 22：外观覆写不解析 / 解析进错字段 → 本用例红。缺省 nullopt 不是 0（0 = 显式覆写）。
	TempLua f("m_fac_ok", R"lua(
return { materials = {
  { name = "Glass", style = "glass", alpha = 0.35, roughness = 0.05, metallic = 0.0 },
  { name = "Water", style = "water", alpha = 0.12, metallic = 0.3 },
  { name = "Edge", style = "glass", alpha = 1.0, roughness = 0.0 },
  { name = "Plain", style = "pbr" },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const auto& mats = r->value().materials;
	REQUIRE(mats.size() == 4);

	const AssetProfile::Material* glass = materialForName(**r, "Glass");
	REQUIRE(glass != nullptr);
	REQUIRE(glass->alpha.has_value());
	CHECK(*glass->alpha == doctest::Approx(0.35f));
	REQUIRE(glass->roughness.has_value());
	CHECK(*glass->roughness == doctest::Approx(0.05f));
	REQUIRE(glass->metallic.has_value());
	CHECK(*glass->metallic == 0.0f);
	const AssetProfile::Material* water = materialForName(**r, "Water");
	REQUIRE(water != nullptr);
	REQUIRE(water->alpha.has_value());
	CHECK(*water->alpha == doctest::Approx(0.12f));
	CHECK_FALSE(water->roughness.has_value());  // 缺省 = nullopt，不是 0
	REQUIRE(water->metallic.has_value());
	CHECK(*water->metallic == doctest::Approx(0.3f));
	const AssetProfile::Material* edge = materialForName(**r, "Edge");
	REQUIRE(edge != nullptr);
	REQUIRE(edge->alpha.has_value());
	CHECK(*edge->alpha == 1.0f);  // 边界 1.0 合法
	REQUIRE(edge->roughness.has_value());
	CHECK(*edge->roughness == 0.0f);  // 边界 0.0 合法
	CHECK_FALSE(edge->metallic.has_value());
	const AssetProfile::Material* plain = materialForName(**r, "Plain");
	REQUIRE(plain != nullptr);
	CHECK_FALSE(plain->alpha.has_value());
	CHECK_FALSE(plain->roughness.has_value());
	CHECK_FALSE(plain->metallic.has_value());
	// styleForMaterial 仍是薄包装（既有语义不变）
	const std::string* gs = styleForMaterial(**r, "Glass");
	REQUIRE(gs != nullptr);
	CHECK(*gs == "glass");
	CHECK(styleForMaterial(**r, "NoSuch") == nullptr);
}

TEST_CASE("materials 外观覆写反向：越界 / 非数 / 未知键 = unexpected（点名 materials[N].<key>）") {
	// 变异红线 23：值域/白名单判据删掉（或降级 warn）→ 对应那条红。`alhpa` 拼错必须响亮失败，
	// 否则透明材质静默又变不透明（条目级白名单覆盖 name/style 的旧缺口）。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"f_a_hi", "return { materials = { { name=\"G\", style=\"glass\", alpha=1.5 } } }\n",
			"materials[1].alpha"},
		{"f_r_lo", "return { materials = { { name=\"G\", style=\"glass\", roughness=-0.1 } } }\n",
			"materials[1].roughness"},
		{"f_m_str", "return { materials = { { name=\"G\", style=\"glass\", metallic=\"x\" } } }\n",
			"materials[1].metallic"},
		{"f_typo", "return { materials = { { name=\"G\", style=\"glass\", alhpa=0.4 } } }\n",
			"materials[1].alhpa"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 物理参数覆写：materials[].transmission / ior → materialExtensions → 透射路由
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("materials 物理参数覆写 transmission/ior：解析、投影、自动派生 TransmissivePbr 与显式 render_mode 优先") {
	// 变异红线 35：transmission/ior 不解析 / 不投影 / 投影晚于 resolveRenderMode → 对应断言红。
	TempLua f("mat_phys_ok", R"lua(
return { materials = {
  { name = "Glass", style = "glass", transmission = 1.0, ior = 1.55, alpha = 0.35 },
  { name = "Partial", style = "glass", transmission = 0.25, ior = 1.0 },
  { name = "Off", style = "pbr", transmission = 0.0 },
  { name = "Plain", style = "pbr" },
  { name = "Explicit", style = "pbr", transmission = 1.0, render_mode = 6 },
  { name = "UnlitG", style = "glass", transmission = 1.0, ior = 1.33 },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile::Material* glass = materialForName(**r, "Glass");
	REQUIRE(glass != nullptr);
	REQUIRE(glass->transmission.has_value());
	CHECK(*glass->transmission == doctest::Approx(1.0f));
	REQUIRE(glass->ior.has_value());
	CHECK(*glass->ior == doctest::Approx(1.55f));
	const AssetProfile::Material* partial = materialForName(**r, "Partial");
	REQUIRE(partial != nullptr);
	REQUIRE(partial->transmission.has_value());
	CHECK(*partial->transmission == doctest::Approx(0.25f));
	REQUIRE(partial->ior.has_value());
	CHECK(*partial->ior == 1.0f);  // 边界 1.0 合法
	const AssetProfile::Material* off = materialForName(**r, "Off");
	REQUIRE(off != nullptr);
	REQUIRE(off->transmission.has_value());
	CHECK(*off->transmission == 0.0f);  // 边界 0.0 合法（显式关闭透射）
	CHECK_FALSE(off->ior.has_value());
	const AssetProfile::Material* plain = materialForName(**r, "Plain");
	REQUIRE(plain != nullptr);
	CHECK_FALSE(plain->transmission.has_value());
	CHECK_FALSE(plain->ior.has_value());
	const AssetProfile::Material* unlit = materialForName(**r, "UnlitG");
	REQUIRE(unlit != nullptr);
	REQUIRE(unlit->ior.has_value());
	CHECK(*unlit->ior == doctest::Approx(1.33f));

	auto model = makeModel({{"Glass", 0}, {"Glass", 0}, {"Partial", 1}, {"Off", 2},
		{"Plain", 3}, {"Explicit", 4}, {"UnlitG", 5}}, {"UnlitG"});
	REQUIRE(applyProfileStyles(model, **r).has_value());
	for (size_t i = 0; i < 2; ++i) {
		CHECK(model.primitives[i].materialExtensions.transmission == doctest::Approx(1.0f));
		CHECK(model.primitives[i].materialExtensions.ior == doctest::Approx(1.55f));
		CHECK(model.primitives[i].renderMode == RenderMode::TransmissivePbr);
	}
	CHECK(model.primitives[2].materialExtensions.transmission == doctest::Approx(0.25f));
	CHECK(model.primitives[2].renderMode == RenderMode::TransmissivePbr);
	CHECK(model.primitives[3].materialExtensions.transmission == 0.0f);
	CHECK(model.primitives[3].renderMode == RenderMode::OpaquePbr);  // 0 = 不触发透射
	CHECK(model.primitives[4].materialExtensions.transmission == 0.0f);  // 缺省 = glTF 0
	CHECK(model.primitives[4].materialExtensions.ior == doctest::Approx(1.5f));  // 缺省 = glTF 1.5
	CHECK(model.primitives[4].renderMode == RenderMode::OpaquePbr);
	CHECK(model.primitives[5].materialExtensions.transmission == doctest::Approx(1.0f));
	CHECK(model.primitives[5].renderMode == RenderMode::ProcBrick);  // 显式 render_mode 压过物理事实
	CHECK(model.primitives[6].materialExtensions.transmission == doctest::Approx(1.0f));
	CHECK(model.primitives[6].materialExtensions.ior == doctest::Approx(1.33f));
	CHECK(model.primitives[6].renderMode == RenderMode::UnlitEmissive);  // unlit 事实仍优先于 transmission
}

TEST_CASE("materials 物理参数覆写反向：值域/类型/非有限/拼错键 = 启动错误（点名路径）") {
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"ph_tr_lo", "transmission = -0.1", "materials[1].transmission"},
		{"ph_tr_hi", "transmission = 1.5", "materials[1].transmission"},
		{"ph_tr_str", "transmission = \"1.0\"", "materials[1].transmission"},
		{"ph_tr_nan", "transmission = 0.0/0.0", "materials[1].transmission"},
		{"ph_tr_inf", "transmission = 1.0/0.0", "materials[1].transmission"},
		{"ph_tr_table", "transmission = {}", "materials[1].transmission"},
		{"ph_ior_lo", "ior = 0.5", "materials[1].ior"},
		{"ph_ior_str", "ior = \"1.5\"", "materials[1].ior"},
		{"ph_ior_nan", "ior = 0.0/0.0", "materials[1].ior"},
		{"ph_ior_inf", "ior = 1.0/0.0", "materials[1].ior"},
		{"ph_typo", "transmision = 1.0", "materials[1].transmision"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag,
			std::string("return { materials = { { name = \"A\", style = \"pbr\", ") + c.body + " } } }\n");
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// W-A2 显式材质语义：materials[].surface_model / wet_film
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("render_mode：数值枚举 0..18 进 Material；缺键 = nullopt；显式投影覆盖物理事实回落") {
	// 变异红线 31/34：数值解析不落库 / 不投影 / 投影漏图元 → 本用例红。
	TempLua f("rm_ok", R"lua(
return { materials = {
  { name = "M_OP", style = "pbr", render_mode = 0 },
  { name = "M_TR", style = "glass", render_mode = 1 },
  { name = "M_VG", style = "vegetation", render_mode = 2 },
  { name = "M_UL", style = "light", render_mode = 3 },
  { name = "M_WA", style = "water", render_mode = 4 },
  { name = "M_LI", style = "light", render_mode = 5 },
  { name = "M_PB", style = "proc_brick", render_mode = 6 },
  { name = "M_PW", style = "proc_waterweed", render_mode = 18 },
  { name = "M_NONE", style = "pbr" },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	struct { const char* name; RenderMode want; } cases[] = {
		{"M_OP", RenderMode::OpaquePbr},
		{"M_TR", RenderMode::TransmissivePbr},
		{"M_VG", RenderMode::Vegetation},
		{"M_UL", RenderMode::UnlitEmissive},
		{"M_WA", RenderMode::WaterBody},
		{"M_LI", RenderMode::Light},
		{"M_PB", RenderMode::ProcBrick},
		{"M_PW", RenderMode::ProcWaterweed},
	};
	for (const auto& c : cases) {
		INFO("name=" << std::string(c.name));
		const AssetProfile::Material* m = materialForName(**r, c.name);
		REQUIRE(m != nullptr);
		REQUIRE(m->renderMode.has_value());
		CHECK(*m->renderMode == c.want);
	}
	const AssetProfile::Material* none = materialForName(**r, "M_NONE");
	REQUIRE(none != nullptr);
	CHECK_FALSE(none->renderMode.has_value());  // 缺键 = nullopt，不是 OpaquePbr
	// 投影：同名多图元都写（不是只写首个）；显式 render_mode 压过 unlit/transmission 物理事实。
	auto model = makeModel({{"M_VG", 0}, {"M_VG", 0}, {"M_OP", 1}, {"M_NONE", 2}, {"M_TR", 3},
		{"M_UL", 4}, {"M_WA", 5}, {"M_LI", 6}, {"M_PB", 7}, {"M_PW", 8}, {"Unreg", 9}},
		{"M_VG", "M_NONE"});
	model.primitives[8].materialExtensions.transmission = 1.0f;  // 显式 ProcBrick 压过 transmission
	REQUIRE(applyProfileStyles(model, **r).has_value());
	CHECK(model.primitives[0].renderMode == RenderMode::Vegetation);  // 显式压过 unlit
	CHECK(model.primitives[1].renderMode == RenderMode::Vegetation);
	CHECK(model.primitives[2].renderMode == RenderMode::OpaquePbr);
	CHECK(model.primitives[3].renderMode == RenderMode::UnlitEmissive);  // 未声明 → unlit 事实
	CHECK(model.primitives[4].renderMode == RenderMode::TransmissivePbr);
	CHECK(model.primitives[5].renderMode == RenderMode::UnlitEmissive);  // 显式 3
	CHECK(model.primitives[6].renderMode == RenderMode::WaterBody);
	CHECK(model.primitives[7].renderMode == RenderMode::Light);
	CHECK(model.primitives[8].renderMode == RenderMode::ProcBrick);
	CHECK(model.primitives[9].renderMode == RenderMode::ProcWaterweed);
	CHECK(model.primitives[10].renderMode == RenderMode::OpaquePbr);  // 未登记 → 默认
}

TEST_CASE("render_mode 反向：字符串/非整数/负/越界/NaN/Inf/非数 = 启动错误，点名路径与实得值") {
	// 变异红线 31（值域/类型不严格）：字符串（旧 surface_model 五名）一律拒收。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"rm_str", "render_mode = \"vegetation\"", "vegetation"},
		{"rm_str_light", "render_mode = \"light\"", "light"},
		{"rm_float", "render_mode = 1.5", "1.5"},
		{"rm_neg", "render_mode = -1", "-1"},
		{"rm_hi", "render_mode = 19", "19"},
		{"rm_nan", "render_mode = 0.0/0.0", "nan"},
		{"rm_inf", "render_mode = 1.0/0.0", "inf"},
		{"rm_bool", "render_mode = true", "boolean"},
		{"rm_table", "render_mode = {}", "table"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag,
			std::string("return { materials = { { name = \"A\", style = \"pbr\", ") + c.body + " } } }\n");
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), "materials[1].render_mode"));
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("旧 materials[].surface_model 键 = 未知键启动错误（不再是渲染模式来源）") {
	TempLua f("sm_removed",
		"return { materials = { { name = \"A\", style = \"pbr\", surface_model = \"vegetation\" } } }\n");
	const auto r = loadAssetProfile(f.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(msgHas(r.error(), "materials[1].surface_model"));
}

TEST_CASE("wet_film：五字段全量解析；amount=0 是显式关闭（仍须写全）；缺键 = nullopt；投影含 unlit") {
	// 变异红线 32（字段丢一半 / 默认值冒充「未声明」）/ 34（不投影）。
	TempLua f("wf_ok", R"lua(
return { materials = {
  { name = "Wet", style = "pbr", wet_film = {
      amount = 0.5, thickness = 0.25, absorption = { 0.1, 0.2, 0.3 }, ior = 1.5, roughness = 0.2 } },
  { name = "Off", style = "pbr", wet_film = {
      amount = 0.0, thickness = 0.0, absorption = { 0.0, 0.0, 0.0 }, ior = 1.0, roughness = 0.0 } },
  { name = "Dry", style = "pbr" },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile::Material* wet = materialForName(**r, "Wet");
	REQUIRE(wet != nullptr);
	REQUIRE(wet->wetFilm.has_value());
	CHECK(wet->wetFilm->amount == doctest::Approx(0.5f));
	CHECK(wet->wetFilm->thickness == doctest::Approx(0.25f));
	CHECK(wet->wetFilm->absorption == glm::vec3(0.1f, 0.2f, 0.3f));
	CHECK(wet->wetFilm->ior == doctest::Approx(1.5f));
	CHECK(wet->wetFilm->roughness == doctest::Approx(0.2f));
	const AssetProfile::Material* off = materialForName(**r, "Off");
	REQUIRE(off != nullptr);
	REQUIRE(off->wetFilm.has_value());  // 显式写全的 amount=0 仍是「声明」（不是省略）
	CHECK(off->wetFilm->amount == 0.0f);
	const AssetProfile::Material* dry = materialForName(**r, "Dry");
	REQUIRE(dry != nullptr);
	CHECK_FALSE(dry->wetFilm.has_value());
	// 投影：与外观覆写同口径（unlit 也写；style 的 unlit 口径不变）
	auto model = makeModel({{"Wet", 0}, {"Wet", 0}, {"Off", 1}, {"Dry", 2}}, {"Wet"});
	REQUIRE(applyProfileStyles(model, **r).has_value());
	for (size_t i = 0; i < 2; ++i) {
		REQUIRE(model.primitives[i].wetFilm.has_value());
		CHECK(model.primitives[i].wetFilm->amount == doctest::Approx(0.5f));
		CHECK(model.primitives[i].wetFilm->absorption == glm::vec3(0.1f, 0.2f, 0.3f));
		REQUIRE(model.primitives[i].style.has_value());  // style 仅显示标签（unlit 也写）
		CHECK(*model.primitives[i].style == "pbr");
		CHECK(model.primitives[i].renderMode == RenderMode::UnlitEmissive);  // 未声明 → unlit 事实
	}
	REQUIRE(model.primitives[2].wetFilm.has_value());  // Off：显式 amount=0 仍投影
	CHECK(model.primitives[2].wetFilm->amount == 0.0f);
	CHECK_FALSE(model.primitives[3].wetFilm.has_value());  // Dry：未声明
	CHECK_FALSE(model.primitives[3].wetFilm.has_value());
}

TEST_CASE("wet_film 反向：空表 / 缺字段 / 未知子键 / 数组键 / 类型错 / 越界 / 非有限 = 启动错误") {
	// 变异红线 32。每条断言路径前缀 materials[1].wet_film + 具体字段。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		// 空表不静默接受：五字段全必填，缺的第一枚（amount）点名
		{"wf_empty", "wet_film = {}", "materials[1].wet_film.amount"},
		// 部分字段：声明了却缺目标值 = 错误（不是"缺省中性"）
		{"wf_partial", "wet_film = { amount = 0.5 }", "materials[1].wet_film.thickness"},
		{"wf_missing_r", "wet_film = { amount=0.5, thickness=0.1, absorption={0,0,0}, ior=1.5 }",
			"materials[1].wet_film.roughness"},
		// 未知子键（拼错）与数组键（不是具名字段）
		{"wf_typo", "wet_film = { amount=0.5, thicknes=0.1 }", "materials[1].wet_film.thicknes"},
		{"wf_numkey", "wet_film = { 1.0 }", "materials[1].wet_film["},
		// wet_film 本身不是表
		{"wf_scalar", "wet_film = 0.5", "materials[1].wet_film"},
		// 值域：amount / thickness / ior / roughness 的各半边
		{"wf_amount_hi",
			"wet_film = { amount=1.5, thickness=0.1, absorption={0,0,0}, ior=1.5, roughness=0.2 }",
			"materials[1].wet_film.amount"},
		{"wf_amount_lo",
			"wet_film = { amount=-0.1, thickness=0.1, absorption={0,0,0}, ior=1.5, roughness=0.2 }",
			"materials[1].wet_film.amount"},
		{"wf_amount_nan",
			"wet_film = { amount=0.0/0.0, thickness=0.1, absorption={0,0,0}, ior=1.5, roughness=0.2 }",
			"有限数"},
		{"wf_amount_inf",
			"wet_film = { amount=1.0/0.0, thickness=0.1, absorption={0,0,0}, ior=1.5, roughness=0.2 }",
			"有限数"},
		{"wf_thick_neg",
			"wet_film = { amount=0.5, thickness=-0.1, absorption={0,0,0}, ior=1.5, roughness=0.2 }",
			"materials[1].wet_film.thickness"},
		{"wf_ior_lo",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0,0,0}, ior=0.5, roughness=0.2 }",
			"materials[1].wet_film.ior"},
		{"wf_rough_hi",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0,0,0}, ior=1.5, roughness=1.5 }",
			"materials[1].wet_film.roughness"},
		// absorption：短 / 长 / 具名 / 多余键 / 负 / 非有限 / 非数 / 整段非表
		{"wf_abs_short",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,0.2}, ior=1.5, roughness=0.2 }",
			"absorption"},
		{"wf_abs_long",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,0.2,0.3,0.4}, ior=1.5, roughness=0.2 }",
			"absorption"},
		{"wf_abs_named",
			"wet_film = { amount=0.5, thickness=0.1, absorption={r=0.1,g=0.2,b=0.3}, ior=1.5, roughness=0.2 }",
			"absorption"},
		{"wf_abs_extra",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,0.2,0.3,extra=1}, ior=1.5, roughness=0.2 }",
			"absorption"},
		{"wf_abs_neg",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,-0.2,0.3}, ior=1.5, roughness=0.2 }",
			"absorption[2]"},
		{"wf_abs_nan",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,0.0/0.0,0.3}, ior=1.5, roughness=0.2 }",
			"absorption[2]"},
		{"wf_abs_str",
			"wet_film = { amount=0.5, thickness=0.1, absorption={0.1,\"x\",0.3}, ior=1.5, roughness=0.2 }",
			"absorption[2]"},
		{"wf_abs_notable",
			"wet_film = { amount=0.5, thickness=0.1, absorption=1.0, ior=1.5, roughness=0.2 }",
			"materials[1].wet_film.absorption"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag,
			std::string("return { materials = { { name = \"A\", style = \"pbr\", ") + c.body + " } } }\n");
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), "materials[1].wet_film"));
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("materials[].emissive_strength：非负有限数进 Material；缺省 = nullopt；0 与 >1 合法") {
	// 变异红线 36：解析不落库 / 误把值域限在 [0,1] / 白名单漏列 → 对应断言红。
	TempLua f("es_ok", R"lua(
return { materials = {
  { name = "Lamp", style = "light", emissive_strength = 3.5 },
  { name = "Off", style = "light", emissive_strength = 0.0 },
  { name = "Dim", style = "light", emissive_strength = 0.25 },
  { name = "Plain", style = "pbr" },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile::Material* lamp = materialForName(**r, "Lamp");
	REQUIRE(lamp != nullptr);
	REQUIRE(lamp->emissiveStrength.has_value());
	CHECK(*lamp->emissiveStrength == doctest::Approx(3.5f));  // > 1 放大合法
	const AssetProfile::Material* off = materialForName(**r, "Off");
	REQUIRE(off != nullptr);
	REQUIRE(off->emissiveStrength.has_value());
	CHECK(*off->emissiveStrength == 0.0f);  // 0 = 显式关闭发光
	const AssetProfile::Material* dim = materialForName(**r, "Dim");
	REQUIRE(dim != nullptr);
	REQUIRE(dim->emissiveStrength.has_value());
	CHECK(*dim->emissiveStrength == doctest::Approx(0.25f));
	const AssetProfile::Material* plain = materialForName(**r, "Plain");
	REQUIRE(plain != nullptr);
	CHECK_FALSE(plain->emissiveStrength.has_value());  // 缺键 = 不覆写（不是 1.0 或 0.0）
}

TEST_CASE("materials[].emissive_strength 反向：负/NaN/Inf/字符串/表/布尔 = 启动错误（点名路径）") {
	// 变异红线 36：`>= 0` 或 `std::isfinite` 任一半边删掉 → 对应那条红；NaN < 0 为假，
	// 只有 isfinite 拦得住 NaN/Inf（对称判据每半边各要一条）。
	struct { const char* tag; const char* body; const char* path; const char* needle; } cases[] = {
		{"es_neg", "emissive_strength = -0.5", "materials[1].emissive_strength", "-0.5"},
		{"es_nan", "emissive_strength = 0.0/0.0", "materials[1].emissive_strength", "nan"},
		{"es_inf", "emissive_strength = 1.0/0.0", "materials[1].emissive_strength", "inf"},
		{"es_neginf", "emissive_strength = -1.0/0.0", "materials[1].emissive_strength", "-inf"},
		{"es_str", "emissive_strength = \"2.0\"", "materials[1].emissive_strength", "number"},
		{"es_bool", "emissive_strength = true", "materials[1].emissive_strength", "boolean"},
		{"es_table", "emissive_strength = {}", "materials[1].emissive_strength", "table"},
		{"es_typo", "emissiveStrength = 2.0", "materials[1].emissiveStrength", "未知键"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag,
			std::string("return { materials = { { name = \"A\", style = \"pbr\", ") + c.body + " } } }\n");
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.path));
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("applyProfileStyles 自发光倍率：0 关闭 / >1 放大 / <1 缩小 / 缺省逐位不变，同名多图元全写") {
	// 变异红线 37：parse 到了但不乘进 prim.emissive → 三条正向锚点红；缺省做 1.0× 或写死 0
	// → 逐位不变那条红。期望值独立于实现：手算 glm::vec3 × 倍率。
	TempLua f("es_apply", R"lua(
return { materials = {
  { name = "Boost", style = "light", emissive_strength = 2.5 },
  { name = "Off", style = "light", emissive_strength = 0.0 },
  { name = "Dim", style = "light", emissive_strength = 0.2 },
  { name = "Plain", style = "light" },
} }
)lua");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	auto model = makeModel({{"Boost", 0}, {"Boost", 0}, {"Off", 1}, {"Dim", 2}, {"Plain", 3}});
	const glm::vec3 base{1.5f, 0.4f, 2.0f};
	// 正向锚点：先铺非零 emissive 并回读，防「只解析不应用」或「Prim 初值恰为 0」假绿
	for (auto& prim : model.primitives)
		prim.emissive = base;
	for (const auto& prim : model.primitives)
		REQUIRE(prim.emissive == base);
	REQUIRE(applyProfileStyles(model, **r).has_value());
	for (size_t i = 0; i < 2; ++i)
		CHECK(model.primitives[i].emissive == base * 2.5f);  // 同名多图元都乘
	CHECK(model.primitives[2].emissive == glm::vec3{0.0f});  // 0 = 关闭发光
	CHECK(model.primitives[3].emissive == base * 0.2f);
	CHECK(std::bit_cast<uint32_t>(model.primitives[4].emissive.r) == std::bit_cast<uint32_t>(base.r));
	CHECK(std::bit_cast<uint32_t>(model.primitives[4].emissive.g) == std::bit_cast<uint32_t>(base.g));
	CHECK(std::bit_cast<uint32_t>(model.primitives[4].emissive.b) == std::bit_cast<uint32_t>(base.b));
}

TEST_CASE("语义字段键轨迹：各记一遍；present 看不到条目子键（已知盲区）；合法 sidecar 零未知键") {
	// 变异红线 33/36。materials 是数组段：条目子键是数字，采集器不往里钻 ⟹ 未知子键由严格解析
	// 兜底（与 asset.aabb 二级子键同一处已知盲区）——这里把「盲区」本身钉成事实，
	// 免得哪天误以为 lint 覆盖了它。
	LogTailer log;
	TempLua f("wf_cov", R"lua(
return { materials = { { name = "A", style = "pbr", render_mode = 2, emissive_strength = 4.0,
  wet_film = { amount = 0.5, thickness = 0.1, absorption = { 0, 0, 0 }, ior = 1.5, roughness = 0.2 } } } }
)lua");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	CHECK(std::ranges::count(trace.read, "materials.transmission") == 1);
	CHECK(std::ranges::count(trace.read, "materials.ior") == 1);
	CHECK(std::ranges::count(trace.read, "materials.render_mode") == 1);
	CHECK(std::ranges::count(trace.read, "materials.wet_film") == 1);
	CHECK(std::ranges::count(trace.read, "materials.emissive_strength") == 1);
	CHECK_FALSE(containsKey(trace.present, "materials.transmission"));
	CHECK_FALSE(containsKey(trace.present, "materials.ior"));
	CHECK_FALSE(containsKey(trace.present, "materials.render_mode"));
	CHECK_FALSE(containsKey(trace.present, "materials.wet_film"));
	CHECK_FALSE(containsKey(trace.present, "materials.emissive_strength"));
	const std::string delta = log.delta();
	CHECK_FALSE(hasUnknownKeyWarn(delta, "materials.render_mode"));
	CHECK_FALSE(hasUnknownKeyWarn(delta, "materials.wet_film"));
	CHECK_FALSE(hasUnknownKeyWarn(delta, "materials.emissive_strength"));
}

TEST_CASE("applyProfileStyles 空 materials 早退：显式语义不写、loader 已解析的 renderMode 不动") {
	// 变异红线 34 的反向半边：早退语义必须原样（空 sidecar ≠ 缺 sidecar）。
	auto model = makeModel({{"A", 0}}, {"A"});
	REQUIRE(model.primitives[0].renderMode == RenderMode::UnlitEmissive);
	REQUIRE(applyProfileStyles(model, AssetProfile{}).has_value());
	CHECK(model.primitives[0].renderMode == RenderMode::UnlitEmissive);
	CHECK_FALSE(model.primitives[0].wetFilm.has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 键轨迹：覆盖率 + 未知键 lint（含 A6 门）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("键覆盖率护栏：读过的键集合 == 键表键集合（双向 + 恰好读一遍）") {
	// 变异红线 10（同 test_scene_config 债-11 组形态）。
	TempLua f("cov", "return {}\n");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const auto keys = assetProfileKnownKeys();
	CHECK_FALSE(keys.empty());  // 键表为空 = 判据不存在，先钉扫描面
	CHECK(trace.read.size() == keys.size());
	for (const auto& k : keys)
		CHECK(containsKey(trace.read, k));  // 表列了而解析器不读 = 陈旧键
	for (const auto& k : trace.read)
		CHECK(containsKey(keys, k));  // 解析器读了而表不列 = 表撒谎
}

TEST_CASE("未知键出声（LogTailer 阳性锚点）：顶层拼错 / 块内拼错都点名；正确键不误报") {
	LogTailer log;
	TempLua f("typo", "return { explosure_g5 = 2.0, asset = { unitScaleX = 1.0 }, "
		"pack = { mustL0Diag = 100 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());  // 未知键 = warn，不改变装载结果
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "explosure_g5"));
	CHECK(hasUnknownKeyWarn(delta, "asset.unitScaleX"));
	CHECK_FALSE(hasUnknownKeyWarn(delta, "pack.mustL0Diag"));  // 已知键不误报
	CHECK_FALSE(hasUnknownKeyWarn(delta, "pack"));             // 顶层块名不误报
}

TEST_CASE("🔴 A6 门：useProfile **不解析**——未知键当场出声（旧引擎遇未来键不静默）") {
	// 变异红线 8：把 useProfile 加进键表或写解析 = 本用例红（warn 消失）。
	// 这条钉的是「前向兼容护栏」：一对多的活口只准走资产侧显式引用（plan A6），而**任何**
	// 未实现的未来键都必须先出声——静默忽略 = 新旧引擎对同一 sidecar 各读各的。
	LogTailer log;
	TempLua f("a6", "return { useProfile = \"common.kdx.lua\", asset = { unitScale = 2.0 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	CHECK(r->value().asset.unitScale == 2.0f);  // 其余键照常解析（warn 不吞邻居）
	CHECK(hasUnknownKeyWarn(log.delta(), "useProfile"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 判据纯函数
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("styleForMaterial：精确名命中；大小写不同 / 子串 / 空串 = 未命中") {
	// 变异红线 5：== 改 find → 子串那条红；改大小写不敏感 → 大小写那条红。
	const auto p = makeProfile({{"Emissive_StreetLight", "light"}, {"Foliage_Trunk", "vegetation"}});
	const std::string* hit = styleForMaterial(p, "Emissive_StreetLight");
	REQUIRE(hit != nullptr);
	CHECK(*hit == "light");
	CHECK(styleForMaterial(p, "Foliage_Trunk") != nullptr);  // 第二条也命中 = 全表扫
	CHECK(styleForMaterial(p, "emissive_streetlight") == nullptr);  // 大小写敏感
	CHECK(styleForMaterial(p, "Emissive") == nullptr);              // 子串不算命中（pattern 已死）
	CHECK(styleForMaterial(p, "Emissive_StreetLight2") == nullptr);  // 超串不算
	CHECK(styleForMaterial(p, "") == nullptr);
}

TEST_CASE("reconcileAssetCounts：匹配过；失配 = error 且消息同时含登记值与实得值；键缺省 = 跳过") {
	// 变异红线 3/4。
	const auto full = makeProfile({}, 1591u, 132u);
	CHECK(reconcileAssetCounts(full, 1591, 132).has_value());
	{
		const auto r = reconcileAssetCounts(full, 1590, 132);
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), "primCount"));
		CHECK(msgHas(r.error(), "1591"));  // 登记值
		CHECK(msgHas(r.error(), "1590"));  // 实得值（变异红线 4：丢实得值 = 这里红）
	}
	{
		const auto r = reconcileAssetCounts(full, 1591, 131);
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), "materialCount"));
		CHECK(msgHas(r.error(), "132"));
		CHECK(msgHas(r.error(), "131"));
	}
	// 键缺省 = 跳过该键（不是校验 0，也不是恒拒）：任意实得值都过
	const auto none = makeProfile({});
	CHECK(reconcileAssetCounts(none, 0, 99999).has_value());
	// 只登记 prim：material 侧任意值不校验（两键独立）
	const auto onlyPrim = makeProfile({}, 1591u, {});
	CHECK(reconcileAssetCounts(onlyPrim, 1591, 7).has_value());
	CHECK_FALSE(reconcileAssetCounts(onlyPrim, 1592, 7).has_value());
}

TEST_CASE("applyUnitScale 恒等早退：1.0f 入参 ⟹ 逐位 = entityScale（含 −0.0f/0.0f 形态）") {
	// 变异红线 1/2。判据 = **位形态**不是数值相等（== 对 ±0 恒真，区分不了）。
	auto bits = [](float f) { return std::bit_cast<uint32_t>(f); };
	CHECK(bits(applyUnitScale(-0.0f, 1.0f)) == bits(-0.0f));  // 加法形态在此红（−0.0 被洗成 +0.0）
	CHECK(std::signbit(applyUnitScale(-0.0f, 1.0f)));
	CHECK(bits(applyUnitScale(0.0f, 1.0f)) == bits(0.0f));
	CHECK_FALSE(std::signbit(applyUnitScale(0.0f, 1.0f)));
	CHECK(bits(applyUnitScale(0.01f, 1.0f)) == bits(0.01f));      // 一般值逐位
	CHECK(bits(applyUnitScale(1e30f, 1.0f)) == bits(1e30f));      // 大值不被域转换碰
	CHECK(bits(applyUnitScale(1e-38f, 1.0f)) == bits(1e-38f));    // 次正规不被冲刷
}

TEST_CASE("applyUnitScale 正常路径：2.0×0.5 = 1.0（恒真早退的变异在此红）；−0.0×2 保号") {
	// 变异红线 1（早退恒真 = 乘法被跳过 ⟹ 这里红）。乘法路径对 ±0 保号（IEEE 符号规则），
	// 钉住它是为了「换实现」必须显式改语义，不许顺手。
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(2.0f, 0.5f)) == std::bit_cast<uint32_t>(1.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(0.01f, 100.0f)) == std::bit_cast<uint32_t>(1.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(-0.0f, 2.0f)) == std::bit_cast<uint32_t>(-0.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(3.0f, 0.0f)) == std::bit_cast<uint32_t>(0.0f));
}

// ═══════════════════════════════════════════════════════════════════════════
// 批 B 接线：路径约定 + 对账实得分 + 风格合并（三个吃 loader 产物的纯函数）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("sidecarPathFor：同名兄弟文件（A6 一对一的键）；目录段带点不许动") {
	// 变异红线 13。每条都是"拼错 = 找不到文件 = 静默门关"的形态，所以钉**字符串逐字**。
	CHECK(sidecarPathFor("models/bistro_exterior.glb") == "models/bistro_exterior.kdx.lua");
	CHECK(sidecarPathFor("models/a.gltf") == "models/a.kdx.lua");  // 换扩展名，不是追加
	CHECK(sidecarPathFor("models/no_ext") == "models/no_ext.kdx.lua");
	// 目录段带点：只动文件名的扩展名（filesystem::path 的语义，这里钉住它别被"顺手简化"掉）
	CHECK(sidecarPathFor("models/archive.old/a.glb") == "models/archive.old/a.kdx.lua");
	// 相对/绝对/Windows 分隔符都不改写目录（装载点传的就是 SceneEntityDesc::file 原值）
	CHECK(sidecarPathFor("/abs/dir/x.glb") == "/abs/dir/x.kdx.lua");
	// 已知边界（如实记，不当判据）：键 = 去扩展名的文件名 ⟹ 同目录 a.glb 与 a.gltf 会指向
	// 同一份 a.kdx.lua。仓库内无此形态（glb 一对一），出现时由对账键当场炸（一份 profile
	// 对不上两个资产的计数），不额外加机制。
	CHECK(sidecarPathFor("a.glb") == sidecarPathFor("a.gltf"));
}

TEST_CASE("countDistinctMaterialIndices：按 materialIndex 去重；-1 占一格；1591/132 不读成 1591") {
	// 变异红线 14。口径 = AssetTable 的材质去重键个数（模块头「对账键口径」）。
	CHECK(countDistinctMaterialIndices(GltfModel{}) == 0);  // 空模型（先钉算子不是恒 0）
	CHECK(countDistinctMaterialIndices(makeModel({{"A", 0}})) == 1);
	CHECK(countDistinctMaterialIndices(makeModel({{"A", 0}, {"B", 0}, {"C", 1}})) == 2);
	// -1「无材质」占一格：buildMaterialAssets 真给它建一条默认材质（口径逐字照它）
	CHECK(countDistinctMaterialIndices(makeModel({{"", -1}, {"", -1}})) == 1);
	CHECK(countDistinctMaterialIndices(makeModel({{"", -1}, {"B", 0}})) == 2);
	// bistro 实测口径：1591 图元共用 132 材质 ⟹ 132（去重删掉就读成 1591，对账键当场失效）
	GltfModel bistroLike;
	for (int i = 0; i < 1591; ++i) {
		GltfPrimitive prim;
		prim.materialIndex = i % 132;
		bistroLike.primitives.push_back(std::move(prim));
	}
	CHECK(countDistinctMaterialIndices(bistroLike) == 132);
	// 反向半边：名字相同但 index 不同 = 两个材质（去重键是 index，不是名字）
	CHECK(countDistinctMaterialIndices(makeModel({{"Same", 0}, {"Same", 1}})) == 2);
}

TEST_CASE("applyProfileStyles：精确名写显示标签 style；未登记留 nullopt；render_mode 显式压过 unlit") {
	// 变异红线 15：style 只作显示标签（unlit 也写）；渲染模式由 render_mode 数值决定。
	const auto profile = makeProfile({{"Lamp_A", "light"}, {"Tree_A", "vegetation"}});
	{
		auto model = makeModel({{"Lamp_A", 0}, {"Tree_A", 1}, {"Wall_Stone", 2}});
		REQUIRE(applyProfileStyles(model, profile).has_value());
		REQUIRE(model.primitives[0].style.has_value());
		CHECK(*model.primitives[0].style == "light");
		REQUIRE(model.primitives[1].style.has_value());
		CHECK(*model.primitives[1].style == "vegetation");
		// 未登记 = nullopt（不是空串）；renderMode 保持 loader 事实回落
		CHECK_FALSE(model.primitives[2].style.has_value());
		CHECK(model.primitives[0].renderMode == RenderMode::OpaquePbr);
		CHECK(model.primitives[1].renderMode == RenderMode::OpaquePbr);
	}
	// 同名多图元（bistro 的真实形态：1591 图元 / 132 材质）⟹ 每枚都写
	const auto lampOnly = makeProfile({{"Lamp_A", "light"}});
	{
		auto model = makeModel({{"Lamp_A", 0}, {"Lamp_A", 0}, {"Lamp_A", 0}});
		REQUIRE(applyProfileStyles(model, lampOnly).has_value());
		REQUIRE(model.primitives[0].style.has_value());
		CHECK(*model.primitives[0].style == "light");
		REQUIRE(model.primitives[2].style.has_value());
		CHECK(*model.primitives[2].style == "light");
	}
	// 登记落在 unlit 图元上：display label 照写；显式 render_mode 覆盖 unlit 事实
	{
		AssetProfile lampMode;
		lampMode.materials.push_back(AssetProfile::Material{.name = "Lamp_A", .style = "light",
			.renderMode = RenderMode::Light});
		auto model = makeModel({{"Lamp_A", 0}}, {"Lamp_A"});
		REQUIRE(model.primitives[0].renderMode == RenderMode::UnlitEmissive);
		REQUIRE(applyProfileStyles(model, lampMode).has_value());
		REQUIRE(model.primitives[0].style.has_value());
		CHECK(*model.primitives[0].style == "light");
		CHECK(model.primitives[0].renderMode == RenderMode::Light);  // 显式覆盖 unlit
	}
	// 空登记（sidecar 存在但没有 materials）= 什么都不写、不报错（空 sidecar ≠ 缺 sidecar）
	{
		auto model = makeModel({{"Lamp_A", 0}});
		REQUIRE(applyProfileStyles(model, AssetProfile{}).has_value());
		CHECK_FALSE(model.primitives[0].style.has_value());
	}
}

TEST_CASE("applyProfileStyles：登记名 0 命中 = 启动错误（点名名字）；且失败路径不写任何 style") {
	// 变异红线 15（0 命中判据）。plan §6 弱点①：登记即真相的另一半 = 登记错了要炸，
	// 静默走回落 = 把"改名/删材质"藏进画面里（bistro 的 22 条靠这条钉住，e2e 见任务验收 4）。
	const auto profile = makeProfile({{"Lamp_A", "light"}, {"Renamed_Away", "vegetation"}});
	auto model = makeModel({{"Lamp_A", 0}, {"Wall_Stone", 1}});
	const auto r = applyProfileStyles(model, profile);
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(msgHas(r.error(), "0 命中"));
	CHECK(msgHas(r.error(), "Renamed_Away"));   // 点名未命中的那个
	CHECK_FALSE(msgHas(r.error(), "Lamp_A"));   // 命中的不冤枉（消息只列未命中者）
	// 🔴 失败路径不留半成品：顺序判据（存在性先于投影）——否则"启动错误"与"已改写的模型"
	//    同时存在，抛异常前的状态取决于哪条判据先跑
	CHECK_FALSE(model.primitives[0].style.has_value());
}

TEST_CASE("applyProfileStyles：外观覆写进所有同名 primitive；未登记不动；unlit 无 style 但 alpha 生效 + warn；正向锚点") {
	// 变异红线 24：外观覆写只解析不应用（projectProfileStyles 不写 prim 字段）→ 正向锚点与逐枚断言红。
	// 这里同时钉「同材质多图元都拿到」（buildMaterialAssets 取首图元、金丝雀逐图元比对，同源）、
	// 「未登记不动」与「unlit 例外口径」（style 不写但外观覆写写）。
	AssetProfile profile;
	profile.materials.push_back(AssetProfile::Material{"Glass", "glass", 0.35f, 0.05f, 0.0f});
	profile.materials.push_back(AssetProfile::Material{"Plain", "pbr"});  // 登记但无覆写

	auto model = makeModel({{"Glass", 0}, {"Glass", 0}, {"Plain", 1}, {"Unreg", 2}});
	// 🔴 正向锚点：覆写前 prim.baseColor.a = 1.0（glTF 缺省），覆写后必须不同。
	// 只钉「解析到了 optional 有值」不够——那是"只解析不应用"的假绿。
	CHECK(model.primitives[0].baseColor.a == 1.0f);
	CHECK(model.primitives[1].baseColor.a == 1.0f);
	REQUIRE(applyProfileStyles(model, profile).has_value());
	for (size_t i = 0; i < 2; ++i) {
		CHECK(model.primitives[i].baseColor.a != 1.0f);  // 正向锚点（真的改了 prim）
		CHECK(model.primitives[i].baseColor.a == doctest::Approx(0.35f));
		CHECK(model.primitives[i].roughness == doctest::Approx(0.05f));
		CHECK(model.primitives[i].metallic == doctest::Approx(0.0f));
		REQUIRE(model.primitives[i].style.has_value());
		CHECK(*model.primitives[i].style == "glass");
	}
	// 未登记材质不动：Plain 登记了但没写覆写（glTF 原值 1.0/1.0/1.0）；Unreg 根本没登记
	CHECK(model.primitives[2].baseColor.a == 1.0f);
	CHECK(model.primitives[2].roughness == 1.0f);
	CHECK(model.primitives[2].metallic == 1.0f);
	CHECK(model.primitives[3].baseColor.a == 1.0f);
	CHECK_FALSE(model.primitives[3].style.has_value());

	// unlit 同名图元：显示标签照写（不再影响路由），三枚外观覆写照样生效（alpha 参与 BLEND 混合）
	AssetProfile glassOnly;  // 只登记 Glass，避免 Plain 在这份模型里 0 命中
	glassOnly.materials.push_back(AssetProfile::Material{"Glass", "glass", 0.35f, 0.05f, 0.0f});
	auto unlitModel = makeModel({{"Glass", 0}}, {"Glass"});
	CHECK(unlitModel.primitives[0].baseColor.a == 1.0f);
	REQUIRE(applyProfileStyles(unlitModel, glassOnly).has_value());
	REQUIRE(unlitModel.primitives[0].style.has_value());
	CHECK(*unlitModel.primitives[0].style == "glass");
	CHECK(unlitModel.primitives[0].renderMode == RenderMode::UnlitEmissive);  // 无显式 → unlit 事实
	CHECK(unlitModel.primitives[0].baseColor.a == doctest::Approx(0.35f));  // alpha 覆写生效
	CHECK(unlitModel.primitives[0].roughness == doctest::Approx(0.05f));
	CHECK(unlitModel.primitives[0].metallic == doctest::Approx(0.0f));
}

// ═══════════════════════════════════════════════════════════════════════════
// scene 段（场景默认；类型与校验口径 → kdx/base/asset_profile_scene.cppm）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("scene 段正常解析：environment / light / exposure / ao 全字段命中（缺段 = nullopt）") {
	// 变异红线 18。逐字段钉值 = 断言独立于实现：这些数就是出厂 sidecar 里的那批（另有用例
	// 钉出厂文件本体），不是从被测码里抄出来的。
	TempLua none("sd_none", "return { asset = { unitScale = 2.0 } }\n");
	auto r0 = loadAssetProfile(none.pathStr());
	REQUIRE(r0.has_value());
	REQUIRE(r0->has_value());
	CHECK_FALSE(r0->value().scene.has_value());  // 缺段 = 不参与合并（门关）

	TempLua full("sd_full", R"lua(
return {
  scene = {
    environment = { hdr = "env/x.hdr", hdr_size = 1024, dir = "skybox/x",
                    faces = { "a1","a2","a3","a4","a5","a6" }, intensity = 0.75 },
    light = { direction = { 0.5, -0.75, -0.45 }, color = { 1.0, 0.98, 0.95 },
              intensity = 12.0, ambient = { 0.25, 0.25, 0.28 } },
    exposure = 2.5,
    ao = { strength = 0.5 },
  },
}
)lua");
	auto r = loadAssetProfile(full.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().scene.has_value());
	const SceneDefaults& s = *r->value().scene;
	REQUIRE(s.environment.has_value());
	CHECK(*s.environment->hdr == "env/x.hdr");
	CHECK(*s.environment->hdrSize == 1024u);
	CHECK(*s.environment->dir == "skybox/x");
	REQUIRE(s.environment->faces.has_value());
	CHECK((*s.environment->faces)[0] == "a1");
	CHECK((*s.environment->faces)[5] == "a6");
	CHECK(*s.environment->intensity == doctest::Approx(0.75f));
	REQUIRE(s.light.has_value());
	CHECK(s.light->direction == glm::vec3(0.5f, -0.75f, -0.45f));
	CHECK(s.light->color == glm::vec3(1.0f, 0.98f, 0.95f));
	CHECK(*s.light->intensity == doctest::Approx(12.0f));
	CHECK(s.light->ambient == glm::vec3(0.25f, 0.25f, 0.28f));
	CHECK(*s.exposure == doctest::Approx(2.5f));
	REQUIRE(s.ao.has_value());
	CHECK(*s.ao->strength == doctest::Approx(0.5f));
}

TEST_CASE("scene 段块内可选：只写一块 ⟹ 其余块与标量留 nullopt（「没写」≠「写了 0」）") {
	// 变异红线 17（optional 半边）。合并侧整块/逐字段的"不动"判据全靠这几个 nullopt。
	TempLua f("sd_partial", "return { scene = { exposure = 1.0 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().scene.has_value());
	const SceneDefaults& s = *r->value().scene;
	CHECK_FALSE(s.environment.has_value());
	CHECK_FALSE(s.light.has_value());
	CHECK_FALSE(s.ao.has_value());
	REQUIRE(s.exposure.has_value());
	CHECK(*s.exposure == doctest::Approx(1.0f));
}

TEST_CASE("scene 段错形态六连：段不是表 / hdr 非串 / 三元表缺分量 / faces 非 6 / 空面名 / hdr_size 非 2 的幂") {
	// 变异红线 19：解析侧任一条校验被删（或降级成 warn）→ 对应那条红。口径 = **启动错误**，
	// 与 asset 段的"登记错了必须炸在登记处"同一条纪律（sidecar 是显式登记，不是可选建议）。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"sd_sec", "return { scene = 42 }\n", "scene"},
		{"sd_hdr", "return { scene = { environment = { hdr = 7 } } }\n", "scene.environment.hdr"},
		{"sd_dir", "return { scene = { environment = { dir = { 1 } } } }\n", "scene.environment.dir"},
		{"sd_int", "return { scene = { environment = { intensity = \"hot\" } } }\n",
			"scene.environment.intensity"},
		{"sd_lightvec", "return { scene = { light = { direction = { 0.5, -0.75 } } } }\n",
			"scene.light.direction"},
		{"sd_lightnum", "return { scene = { light = { intensity = \"bright\" } } }\n",
			"scene.light.intensity"},
		{"sd_faces5", "return { scene = { environment = { faces = { \"a\",\"b\",\"c\",\"d\",\"e\" } } } }\n",
			"faces 须恰好 6 项"},
		{"sd_faces7", "return { scene = { environment = { faces = { \"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\" } } } }\n",
			"faces 须恰好 6 项"},
		{"sd_facenum", "return { scene = { environment = { faces = { \"a\",\"b\",\"c\",\"d\",\"e\",7 } } } }\n",
			"faces[6]"},
		{"sd_faceempty", "return { scene = { environment = { faces = { \"a\",\"b\",\"c\",\"d\",\"e\",\"\" } } } }\n",
			"不得为空串"},
		{"sd_pow2", "return { scene = { environment = { hdr_size = 100 } } }\n", "hdr_size"},
		{"sd_pow2frac", "return { scene = { environment = { hdr_size = 1024.5 } } }\n", "hdr_size"},
		{"sd_exp", "return { scene = { exposure = \"bright\" } }\n", "scene.exposure"},
		{"sd_ao", "return { scene = { ao = { strength = true } } }\n", "scene.ao.strength"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("🔴 未知键 lint 能看见 scene 的**两层**键（采集器多钻一层；只钻一层 = 本用例红）") {
	// 变异红线 17（present 半边）+ 21。三条各钉一个方向：
	//  ① 深层拼错的键**必须**被点名（只钻一层时 present 里只有 `scene.environment`，
	//     `scene.environment.hdrX` 根本不在判据面上 = 这一段静默失明）；
	//  ② 中间路径 `scene.environment` 是采集器为「还能再钻」记下的，**不是**用户写的键
	//     ⟹ 不许喊（喊了 = 出厂 sidecar 一装载就刷 warn，而 warn 一多就没人看）；
	//  ③ 正确拼写的两层键不误报。
	LogTailer log;
	TempLua f("sd_typo", R"lua(
return {
  scene = {
    environment = { hdr = "env/x.hdr", hdrX = 1024 },
    exposure_g5 = 1.0,
  },
}
)lua");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "scene.environment.hdrX"));  // ① 两层键的拼错照样点名
	CHECK(hasUnknownKeyWarn(delta, "scene.exposure_g5"));       // 一层的拼错同样点名
	CHECK_FALSE(hasUnknownKeyWarn(delta, "scene.environment"));  // ② 中间路径不算未知键
	CHECK_FALSE(hasUnknownKeyWarn(delta, "scene"));              // 顶层块名不算未知键
	// 判据本体：present 里确实有**两层**的点分名（不靠日志也能看出采集器钻到了第二层）
	CHECK(containsKey(trace.present, "scene.environment.hdr"));
	CHECK(containsKey(trace.present, "scene.environment"));
	CHECK_FALSE(containsKey(trace.present, "scene.environment.hdrX.hdrXX"));
}

TEST_CASE("scene 的两层键进键表 ⟹ 覆盖率护栏双向跑得到（读了必列、列了必读）") {
	// 变异红线 20。本用例与「键覆盖率护栏」那条同构，但输入文件**带 scene 段**：
	// 覆盖率判据（trace.read）与文件内容无关，这里钉的是"scene 段在场时也不许重复记录"。
	TempLua f("sd_cov", "return { scene = { exposure = 1.0, ao = { strength = 0.5 } } }\n");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	for (const auto& k : assetProfileKnownKeys())
		CHECK(containsKey(trace.read, k));
	for (const auto& k : trace.read)
		CHECK(containsKey(assetProfileKnownKeys(), k));
	CHECK(std::ranges::count(trace.read, "scene.exposure") == 1);  // 重复读 = 记录点放错层
	CHECK(std::ranges::count(trace.read, "scene.environment.faces") == 1);
}

// ═══════════════════════════════════════════════════════════════════════════
// aabb / pack 段 + 出厂草稿文件本体
// ═══════════════════════════════════════════════════════════════════════════
TEST_CASE("asset.aabb：精确 min/max 解析；缺分量/缺角/非有限/反向 = unexpected（元数据不许说谎）") {
	TempLua ok("b_ok", "return { asset = { aabb = { min = { -3.5, 0.5, 17.5 }, "
		"max = { 2.5, 5.5, 20.0 } } } }\n");
	auto r = loadAssetProfile(ok.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().asset.aabb.has_value());
	CHECK(r->value().asset.aabb->min.x == -3.5);
	CHECK(r->value().asset.aabb->min.z == 17.5);
	CHECK(r->value().asset.aabb->max.y == 5.5);
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"b_nomin", "return { asset = { aabb = { max = { 2, 2, 2 } } } }\n", "min"},
		{"b_nomax", "return { asset = { aabb = { min = { -2, -2, -2 } } } }\n", "max"},
		{"b_short", "return { asset = { aabb = { min = { 1.0, 2.0 }, max = { 2, 3, 4 } } } }\n",
			"asset.aabb.min"},
		{"b_str", "return { asset = { aabb = { min = { 1, 2, 3 }, max = { 1, \"big\", 3 } } } }\n",
			"asset.aabb.max[2]"},
		{"b_nan", "return { asset = { aabb = { min = { 0.0 / 0.0, 0, 0 }, max = { 1, 1, 1 } } } }\n",
			"asset.aabb.min[1]"},
		{"b_rev", "return { asset = { aabb = { min = { 0, 0, 0 }, max = { 1, 1, -1 } } } }\n",
			"asset.aabb"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag, c.body);
		const auto rr = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(rr.has_value());
		CHECK(rr.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << rr.error().message);
		CHECK(msgHas(rr.error(), c.needle));
	}
}

TEST_CASE("reconcileAssetAabb：容差内过、缺省过、超差/空模型 = 点名期望与实得") {
	AssetProfile p;
	Aabb3 want{glm::dvec3{-116.26, -10.0, -116.26}, glm::dvec3{116.26, 116.26, 116.26}};
	// 缺省 = 跳过（该资产不参与自动推导，不报错）
	CHECK(reconcileAssetAabb(p, want).has_value());
	p.asset.aabb = want;
	CHECK(reconcileAssetAabb(p, want).has_value());
	// 容差内（小于 1e-3）过
	Aabb3 close = want;
	close.max.y += kAssetAabbReconcileToleranceMeters * 0.5;
	CHECK(reconcileAssetAabb(p, close).has_value());
	// 超差 = 错误，消息同时含登记值与实得值
	Aabb3 bad = want;
	bad.min.x -= 0.5;
	const auto r = reconcileAssetAabb(p, bad);
	REQUIRE_FALSE(r.has_value());
	CHECK(msgHas(r.error(), "-116.2600"));
	CHECK(msgHas(r.error(), "-116.7600"));
	CHECK(msgHas(r.error(), "asset.aabb"));
	// 登记了但模型没有顶点 = 错误
	const auto empty = reconcileAssetAabb(p, std::nullopt);
	REQUIRE_FALSE(empty.has_value());
	CHECK(msgHas(empty.error(), "asset.aabb"));
}

TEST_CASE("asset_profile：asset.size 正解析钉三分量与轴序；键轨迹记一遍、数字键不往里钻") {
	// 变异红线 25：`out[i] = value.asDouble()` 的轴序/落库丢一半（只写 [0]）→ 本用例后两枚红；
	// 把三分量当成同一值（`out[0]` 复制三遍）→ 三条各红一枚。
	// 期望值出处 = 导出侧实测的资产 AABB（`goldensun_assets/export/village_fence.kdx.lua` 的
	// size = { 1, 0.8, 0.08 }）——**故意三轴互不相等且顺序承重**，任何一处轴序写错都红。
	TempLua f("sz_ok", "return { asset = { size = { 1, 0.8, 0.08 } } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().asset.size.has_value());
	const std::array<double, 3>& s = *r->value().asset.size;
	CHECK(s[0] == 1.0);   // 宽 x
	CHECK(s[1] == 0.8);   // 高 y
	CHECK(s[2] == 0.08);  // 深 z
	// 键轨迹在场/不在场都必须记一遍（覆盖率护栏的输入与文件内容无关）
	AssetProfileKeyTrace trace;
	REQUIRE(loadAssetProfile(f.pathStr(), &trace).has_value());
	CHECK(std::ranges::count(trace.read, "asset.size") == 1);
	CHECK(containsKey(trace.present, "asset.size"));
	CHECK_FALSE(containsKey(trace.present, "asset.size[1]"));  // 数字键不往里钻（同 aabb）
	// 落库类型 = double 逐位（不经 float 收窄）：0.1 写成 float 会红。
	// 为什么值得单独钉：这枚数一路走到摆放矩阵的除数，收窄过一次的尺寸在 scale=1 时
	// 就已经不是登记的那个值（1 米 fence 深变 0.100000001490116 米），而截图上看不出来。
	TempLua exact("sz_exact", "return { asset = { size = { 0.1, 0.2, 0.3 } } }\n");
	const auto re = loadAssetProfile(exact.pathStr());
	REQUIRE(re.has_value());
	REQUIRE(re->has_value());
	REQUIRE(re->value().asset.size.has_value());
	const std::array<double, 3>& e = *re->value().asset.size;
	CHECK(std::bit_cast<uint64_t>(e[0]) == std::bit_cast<uint64_t>(0.1));
	CHECK(std::bit_cast<uint64_t>(e[1]) == std::bit_cast<uint64_t>(0.2));
	CHECK(std::bit_cast<uint64_t>(e[2]) == std::bit_cast<uint64_t>(0.3));
}

TEST_CASE("asset_profile：asset.size 错形态八连：段不是表 / 分量数 2、4、0 / 非数 / 0 / 负 / NaN = 启动错误") {
	// 变异红线 26：`size.size() != 3` 删掉 ⟹ 两分量（缺 z，深向塌成 1 米）与四分量都过 = 红；
	// `<= 0.0` 删掉 ⟹ 0（摆放矩阵**除以 0** ⟹ inf 进 render list）与负数（翻面）都过 = 红；
	// `!std::isfinite` 单独删掉 ⟹ NaN 那两条过（`NaN <= 0` 为假，拦不住）= 红。
	// 消息点名到 `asset.size[N]（轴名）`：三轴写错要能一眼分清是哪根轴。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"sz_sec", "return { asset = { size = 42 } }\n", "asset.size"},
		{"sz_two", "return { asset = { size = { 1.0, 2.0 } } }\n", "恰好 3 个分量"},
		{"sz_four", "return { asset = { size = { 1.0, 2.0, 3.0, 4.0 } } }\n", "恰好 3 个分量"},
		{"sz_str", "return { asset = { size = { 1.0, \"wide\", 3.0 } } }\n", "asset.size[2]"},
		{"sz_zero", "return { asset = { size = { 1.0, 0.0, 3.0 } } }\n", "asset.size[2]"},
		{"sz_neg", "return { asset = { size = { 1.0, 2.0, -3.0 } } }\n", "asset.size[3]"},
		{"sz_nan", "return { asset = { size = { 0.0 / 0.0, 2.0, 3.0 } } }\n", "asset.size[1]"},
		{"sz_empty", "return { asset = { size = {} } }\n", "恰好 3 个分量"},
	};
	for (const auto& c : cases) {
		// const char* 的 operator<< 是**自由**函数、不经 ADL，modules 下这里看不到它
		// ⟹ `<< c.tag` 落到成员 operator<<(const void*) 打个地址（本文件既有 8 处同病，
		// 修它会波及别人的用例）。红行要能一眼归因，所以这里显式转 std::string。
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
	// 反向半边（防「恒拒」冒充判据）：三枚合法小数 + 与 aabb 同段共存互不影响。
	TempLua both("sz_both", "return { asset = { size = { 0.5, 1.5, 0.25 }, "
		"aabb = { min = { 0, 0, 0 }, max = { 1, 2, 3 } } } }\n");
	auto rb = loadAssetProfile(both.pathStr());
	REQUIRE(rb.has_value());
	REQUIRE(rb->has_value());
	REQUIRE(rb->value().asset.size.has_value());
	REQUIRE(rb->value().asset.aabb.has_value());
}

TEST_CASE("asset_profile：asset.size 进键表 ⟹ 覆盖率双向 + 正确拼写不误报、拼错照喊") {
	// 变异红线 27：把 "asset.size" 从 kAssetProfileKeys 删掉 → 「键覆盖率护栏」的
	// 「解析器读了而表不列」半边红，且本用例的 CHECK_FALSE(未知键 warn) 也红（正确 sidecar
	// 被喊成拼错 = warn 一多没人看）；把 parseAssetSection 里的 emplace_back 删掉 →
	// 「表列了而解析器不读」红（键表撒谎 = 那条键永远比对不到，未知键 lint 对它静默失明）。
	LogTailer log;
	TempLua f("sz_cov", "return { asset = { size = { 1.0, 2.0, 3.0 }, sizex = 1.0 } }\n");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const auto keys = assetProfileKnownKeys();
	CHECK(containsKey(keys, "asset.size"));
	CHECK(containsKey(trace.read, "asset.size"));
	CHECK(trace.read.size() == keys.size());  // 双向（同「键覆盖率护栏」那条的口径）
	for (const auto& k : trace.read)
		CHECK(containsKey(keys, k));
	const std::string delta = log.delta();
	CHECK_FALSE(hasUnknownKeyWarn(delta, "asset.size"));  // 已知键不误报
	CHECK(hasUnknownKeyWarn(delta, "asset.sizex"));       // 拼错照喊
}

TEST_CASE("asset_profile：asset.groupId 正解析 = 非空字符串；缺省 nullopt；类型错/空串点名") {
	// 变异红线 28：键表/读键点删一处 → 覆盖率双向红；readStrOpt 的 string 判据删掉 →
	// 数字/表两条红；空串判据删掉 → 空串那条红（"" = 所有模型都能撞上的组名 = 等于没分组）。
	// 正向锚点先钉"真读到值"，防"恒 nullopt"冒充缺省语义。
	TempLua ok("gid_ok", "return { asset = { groupId = \"village_fantasy_gatehouse\" } }\n");
	auto r = loadAssetProfile(ok.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().asset.groupId.has_value());
	CHECK(*r->value().asset.groupId == "village_fantasy_gatehouse");
	// 键轨迹在场/不在场都必须记一遍（覆盖率护栏的输入与文件内容无关）
	AssetProfileKeyTrace trace;
	REQUIRE(loadAssetProfile(ok.pathStr(), &trace).has_value());
	CHECK(std::ranges::count(trace.read, "asset.groupId") == 1);
	CHECK(containsKey(trace.present, "asset.groupId"));
	// 缺省 = nullopt（单图元可省略；目录层回落文件名基名）
	TempLua none("gid_none", "return { asset = { unitScale = 2.0 } }\n");
	auto rn = loadAssetProfile(none.pathStr());
	REQUIRE(rn.has_value());
	REQUIRE(rn->has_value());
	CHECK_FALSE(rn->value().asset.groupId.has_value());
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"gid_num", "return { asset = { groupId = 7 } }\n", "asset.groupId"},
		{"gid_tbl", "return { asset = { groupId = { \"g\" } } }\n", "asset.groupId"},
		{"gid_bool", "return { asset = { groupId = true } }\n", "asset.groupId"},
		{"gid_empty", "return { asset = { groupId = \"\" } }\n", "不得为空串"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag, c.body);
		const auto bad = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(bad.has_value());
		CHECK(bad.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(msgHas(bad.error(), c.needle));
	}
	// 未知键 lint：正确拼写不误报，拼错照喊（groupId 的 'd' 大小写是真实的手滑形态）
	LogTailer log;
	TempLua typo("gid_typo", "return { asset = { groupID = \"x\" } }\n");
	REQUIRE(loadAssetProfile(typo.pathStr()).has_value());
	const std::string delta = log.delta();
	CHECK_FALSE(hasUnknownKeyWarn(delta, "asset.groupId"));
	CHECK(hasUnknownKeyWarn(delta, "asset.groupID"));
}

TEST_CASE("pack.mustL0Diag：double 解析；0 = 合法（关）；缺失 = nullopt（Phase 1 只存不读）") {
	TempLua f("p_ok", "return { pack = { mustL0Diag = 100 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().pack.mustL0Diag.has_value());
	CHECK(*r->value().pack.mustL0Diag == 100.0);
	TempLua zero("p_zero", "return { pack = { mustL0Diag = 0 } }\n");
	auto r2 = loadAssetProfile(zero.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	REQUIRE(r2->value().pack.mustL0Diag.has_value());
	CHECK(*r2->value().pack.mustL0Diag == 0.0);
}

TEST_CASE("asset.normal_convention：缺省 gl；\"dx\" 显式；键轨迹记一遍；未知串/非串点名键与值") {
	// 变异红线 29：缺键回落非 OpenGl / "dx" 解析丢失 → 对应断言红；键表或读键点删一处 →
	// 覆盖率双向红；非法串静默回落 → 点名用例红（法线约定错了整个画面翻面，必须炸在登记处，
	// 且不按资产名猜 = 本键存在的理由）。
	TempLua none("nc_none", "return {}\n");
	auto r0 = loadAssetProfile(none.pathStr());
	REQUIRE(r0.has_value());
	REQUIRE(r0->has_value());
	CHECK(r0->value().asset.normalConvention == NormalConvention::OpenGl);

	TempLua gl("nc_gl", "return { asset = { normal_convention = \"gl\" } }\n");
	auto r1 = loadAssetProfile(gl.pathStr());
	REQUIRE(r1.has_value());
	REQUIRE(r1->has_value());
	CHECK(r1->value().asset.normalConvention == NormalConvention::OpenGl);

	TempLua dx("nc_dx", "return { asset = { normal_convention = \"dx\" } }\n");
	LogTailer log;
	AssetProfileKeyTrace trace;
	auto r2 = loadAssetProfile(dx.pathStr(), &trace);
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	CHECK(r2->value().asset.normalConvention == NormalConvention::DirectX);
	CHECK(std::ranges::count(trace.read, "asset.normal_convention") == 1);
	// 未知键 lint：正确拼写不误报，拼错照喊（键表里有它才算已知）
	TempLua typo("nc_typo", "return { asset = { normalConvention = \"dx\" } }\n");
	REQUIRE(loadAssetProfile(typo.pathStr()).has_value());
	const std::string delta = log.delta();
	CHECK_FALSE(hasUnknownKeyWarn(delta, "asset.normal_convention"));
	CHECK(hasUnknownKeyWarn(delta, "asset.normalConvention"));

	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"nc_unknown", "return { asset = { normal_convention = \"gltf\" } }\n", "gltf"},
		{"nc_num", "return { asset = { normal_convention = 1 } }\n", "asset.normal_convention"},
		{"nc_bool", "return { asset = { normal_convention = true } }\n", "asset.normal_convention"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << std::string(c.tag));
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(msgHas(r.error(), "asset.normal_convention"));
		CHECK(msgHas(r.error(), c.needle));  // 实得值进消息（可归因）
	}
}

TEST_CASE("applyProfileNormalConvention：dx 写全图元；空 materials 也生效（不能靠会早退的 applyProfileStyles）") {
	// 变异红线 30：改成复用 applyProfileStyles（materials 为空早退）→ 本用例红；
	// 只写首个图元 → 第二枚断言红；缺省不写回 false → 反向半边红。
	auto model = makeModel({{"A", 0}, {"B", 1}});
	CHECK_FALSE(model.primitives[0].normalConventionDx);  // loader 缺省 = 标准 +Y
	AssetProfile dx;
	dx.asset.normalConvention = NormalConvention::DirectX;
	CHECK(dx.materials.empty());  // 关键前提：没有 materials 条目（applyProfileStyles 会早退）
	applyProfileNormalConvention(model, dx);
	CHECK(model.primitives[0].normalConventionDx);
	CHECK(model.primitives[1].normalConventionDx);
	// 反向半边：默认 profile = 显式写回 false（不是"不动"）
	model.primitives[1].normalConventionDx = true;
	applyProfileNormalConvention(model, AssetProfile{});
	CHECK_FALSE(model.primitives[0].normalConventionDx);
	CHECK_FALSE(model.primitives[1].normalConventionDx);
}

TEST_CASE("出厂草稿 assets/bistro_exterior.kdx.lua：解析干净 + 实测数值 + 对账过 + 零未知键") {
	// 变异红线 12。CWD = 仓库根（`just test`，LogTailer 同款既有事实）；文件缺失 =
	// REQUIRE 响亮红（入库草稿不在 = 判据不存在，FAIL 不 SKIP）。
	LogTailer log;
	auto r = loadAssetProfile("assets/bistro_exterior.kdx.lua");
	REQUIRE(r.has_value());  // 草稿本体不许触发启动错误
	REQUIRE(r->has_value());
	const AssetProfile& p = **r;
	// 数值 = 实测（python stdlib 解析 glb JSON chunk + loader 日志，2026-10-27）；
	// unitScale 一行随**世界单位归一到米**改 1.0（2026-11-17，`docs/world_units_plan.md` §2）。
	// 🔴 **这枚 1.0 是本批的尺度正锚**（验收 5）：出厂 sidecar 一旦被写回 0.01（= 偷偷把世界
	//    缩成 1:100 微缩），这条当场红 —— 而不是又一次靠人肉发现"三处口径互相矛盾"。
	//    为什么钉在 sidecar 而不是只钉运行时半径：sidecar 是**因**（1 行的数据档），
	//    `SceneBounds.radius` 是**果**（要 GPU + 全量装配才读得到，见 test_scene_bounds_metric）。
	//    两枚一起钉 = 因果两侧都有锚，任何一侧单独漂都出数。
	CHECK(std::bit_cast<uint32_t>(p.asset.unitScale) == std::bit_cast<uint32_t>(1.0f));
	REQUIRE(p.asset.primCount.has_value());
	CHECK(*p.asset.primCount == 1591u);
	REQUIRE(p.asset.materialCount.has_value());
	CHECK(*p.asset.materialCount == 132u);
	REQUIRE(p.asset.aabb.has_value());
	CHECK(p.asset.aabb->min.x == doctest::Approx(-62.4582));
	CHECK(p.asset.aabb->min.y == doctest::Approx(-7.5619));
	CHECK(p.asset.aabb->min.z == doctest::Approx(-87.9370));
	CHECK(p.asset.aabb->max.x == doctest::Approx(111.3020));
	CHECK(p.asset.aabb->max.y == doctest::Approx(43.5323));
	CHECK(p.asset.aabb->max.z == doctest::Approx(96.4815));
	REQUIRE(p.pack.mustL0Diag.has_value());
	CHECK(*p.pack.mustL0Diag == 100.0);
	// 法线约定 = 旧 DirectX 资产的显式兼容标记（P1）：删掉或改成 "gl" = 出厂法线贴图翻向。
	CHECK(p.asset.normalConvention == NormalConvention::DirectX);
	// materials = 数值 render_mode 显式登记（12 灯 = Light(5) + 10 植被 = Vegetation(2)）
	CHECK(p.materials.size() == 22);
	const AssetProfile::Material* lamp = materialForName(p, "Emissive_StreetLight");
	REQUIRE(lamp != nullptr);
	CHECK(lamp->style == "light");  // 仅显示标签
	REQUIRE(lamp->renderMode.has_value());
	CHECK(*lamp->renderMode == RenderMode::Light);
	const AssetProfile::Material* trunk = materialForName(p, "Foliage_Trunk");
	REQUIRE(trunk != nullptr);
	CHECK(trunk->style == "vegetation");
	REQUIRE(trunk->renderMode.has_value());
	CHECK(*trunk->renderMode == RenderMode::Vegetation);
	// 未登记名字不在表里（草稿只登记需要显式模式的材质；此名 glb 里真实存在，
	// 取自 JSON chunk 材质表实测 dump，不是编出来的假名）
	CHECK(materialForName(p, "MASTER_Brick_Small_Red") == nullptr);
	// 对账键 vs loader 实测口径（1591 primitives / 132 distinct materialIndex）
	CHECK(reconcileAssetCounts(p, 1591, 132).has_value());
	// 🔴 `scene` 段（场景默认，2026-11-21 从 configs/scene.lua 搬来）的**出厂值逐条钉住**。
	// 这批改动的全部风险都在"搬值"上：任何一枚漂了（少一位、改个面名、AO 从 0.5 变 0），
	// 画面会跟着变而没有任何编译期迹象 —— 这条用例 + 出厂截图锚就是它的两道闸。
	// 数值出处 = 搬动前的 configs/scene.lua（那些 look-dev 账已连注释一起搬进 sidecar）。
	// ⚠ 与 `unitScale=1.0` 那枚尺度正锚同理：**因侧**（数据档）在这里钉，**果侧**（运行时
	//   SceneEnv/SceneBounds）由截图锚与别的用例钉，两侧都有锚，任何一侧单独漂都出数。
	REQUIRE(p.scene.has_value());  // 没有 scene 段 = 出厂天空/主光/AO 全部回到引擎默认 = 画面必变
	const SceneDefaults& sd = *p.scene;
	REQUIRE(sd.environment.has_value());
	const SceneEnvironmentDefaults& senv = *sd.environment;
	CHECK(*senv.hdr == "env/san_giuseppe_bridge_4k.hdr");
	CHECK(*senv.hdrSize == 2048u);
	CHECK(*senv.dir == "skybox/rainbow");
	REQUIRE(senv.faces.has_value());
	// faces 顺序是契约（Vulkan 层序 +X,−X,+Y,−Y,+Z,−Z；rainbow 方案 B = ft,bk,up,dn,rt,lf）
	CHECK((*senv.faces)[0] == "rainbow_ft.png");
	CHECK((*senv.faces)[1] == "rainbow_bk.png");
	CHECK((*senv.faces)[2] == "rainbow_up.png");
	CHECK((*senv.faces)[3] == "rainbow_dn.png");
	CHECK((*senv.faces)[4] == "rainbow_rt.png");
	CHECK((*senv.faces)[5] == "rainbow_lf.png");
	CHECK(*senv.intensity == doctest::Approx(1.0f));
	REQUIRE(sd.light.has_value());
	const SceneLightDefaults& sun = *sd.light;
	CHECK(sun.direction == glm::vec3(0.5f, -0.75f, -0.45f));
	CHECK(sun.color == glm::vec3(1.0f, 0.98f, 0.95f));
	CHECK(*sun.intensity == doctest::Approx(12.0f));
	CHECK(sun.ambient == glm::vec3(0.25f, 0.25f, 0.28f));
	REQUIRE(sd.exposure.has_value());
	CHECK(*sd.exposure == doctest::Approx(1.0f));
	REQUIRE(sd.ao.has_value());
	CHECK(*sd.ao->strength == doctest::Approx(0.5f));
	// 草稿在 lint 下干净：零未知键 warn（`scene` 段的点分键同样不许出声）
	const std::string delta = log.delta();
	CHECK(delta.find("asset profile: 未知键") == std::string::npos);
}

TEST_CASE("出厂草稿 assets/bistro_interior_wine.kdx.lua：语义数值钉死 + 显示标签不参与判定") {
	// 与 exterior 同口径：文件缺失 / 解析错 = 响亮红（不 SKIP）。
	LogTailer log;
	auto r = loadAssetProfile("assets/bistro_interior_wine.kdx.lua");
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile& p = **r;
	// 2026-12-28 重导后法线贴图已由 bistro_pack 翻绿通道成 glTF 标准 OpenGL +Y，
	// sidecar 不再需要旧 DirectX 兼容标记（省略 = gl）。
	CHECK(p.asset.normalConvention == NormalConvention::OpenGl);
	REQUIRE(p.asset.primCount.has_value());
	CHECK(*p.asset.primCount == 2289u);
	REQUIRE(p.asset.materialCount.has_value());
	CHECK(*p.asset.materialCount == 74u);
	CHECK(reconcileAssetCounts(p, 2289, 74).has_value());
	REQUIRE(p.asset.aabb.has_value());
	CHECK(p.asset.aabb->min.x == doctest::Approx(-2.9478));
	CHECK(p.asset.aabb->min.y == doctest::Approx(0.2983));
	CHECK(p.asset.aabb->min.z == doctest::Approx(-20.3480));
	CHECK(p.asset.aabb->max.x == doctest::Approx(19.8801));
	CHECK(p.asset.aabb->max.y == doctest::Approx(10.9407));
	CHECK(p.asset.aabb->max.z == doctest::Approx(8.0135));
	CHECK(reconcileAssetAabb(p, Aabb3{glm::dvec3{-2.9478, 0.2983, -20.3480},
		glm::dvec3{19.8801, 10.9407, 8.0135}}).has_value());
	CHECK(p.materials.size() == 9u);
	const AssetProfile::Material* plants = materialForName(p, "Plants_plants.DoubleSided");
	REQUIRE(plants != nullptr);
	CHECK(plants->style == "vegetation");  // 仅显示标签
	REQUIRE(plants->renderMode.has_value());
	CHECK(*plants->renderMode == RenderMode::Vegetation);
	// glass / wine / water / ice 是透明 alpha-blend 外观分组：显示标签保留，数值通道不声明
	// （loader 按 transmission/alphaMode 事实与默认 OpaquePbr 解析；不按标签猜）。
	const char* labels[] = {"TransparentGlass", "MASTER_Glass_Exterior", "Red_Wine", "Water", "Ice"};
	for (const char* name : labels) {
		const AssetProfile::Material* m = materialForName(p, name);
		REQUIRE(m != nullptr);
		CHECK_FALSE(m->style.empty());
		CHECK_FALSE(m->renderMode.has_value());
	}
	CHECK_FALSE(materialForName(p, "TransparentGlass")->style.empty());
	// pyscene 覆盖的 7 个透射材质，物理参数已由重导写进 glb 标准扩展；
	// sidecar 不再抄它们的 alpha/roughness/transmission/ior（只留显示标签）。
	for (const char* name : {"TransparentGlass", "TransparentGlassWine", "Red_Wine", "Water", "Ice"}) {
		const AssetProfile::Material* m = materialForName(p, name);
		REQUIRE(m != nullptr);
		CHECK_FALSE(m->alpha.has_value());
		CHECK_FALSE(m->transmission.has_value());
		CHECK_FALSE(m->ior.has_value());
	}
	// 唯一例外：MASTER_Glass_Exterior 不在 Wine .pyscene 里，仍保留旧资产物理覆写。
	const AssetProfile::Material* extGlass = materialForName(p, "MASTER_Glass_Exterior");
	REQUIRE(extGlass != nullptr);
	REQUIRE(extGlass->transmission.has_value());
	CHECK(*extGlass->transmission == doctest::Approx(1.0f));
	REQUIRE(extGlass->ior.has_value());
	CHECK(*extGlass->ior == doctest::Approx(1.55f));
	CHECK(extGlass->alpha.has_value());
	CHECK(log.delta().find("asset profile: 未知键") == std::string::npos);
}

}  // namespace Knodax
