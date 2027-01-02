module;
#include <doctest/doctest.h>
#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * test_render_mode —— 渲染模式匹配收敛的**防复发 / 不变量**判据（纯 CPU，零设备）。
 *
 * 核心主张（用户裁决）：字符串只留给人和 GUI 看，渲染方式只走唯一数值通道 `RenderMode`；
 * 自然语义靠数学物理参数/事实位回落，特殊非物理策略靠显式数值枚举覆盖。
 *
 * 覆盖三层：
 *  ① 只改显示名/材质名/style 标签，不改数值参数/显式 render_mode → RenderMode、MaterialClass、
 *     SurfaceModel、管线规格名、ObjectMaterialExt、rtgiMaterialRecord 逐位不变；
 *  ② 同一组物理参数 (unlit/transmission/ior/metallic/roughness) 在不同名字下得到相同模式；
 *     显式数值覆盖与未知枚举拒收有清晰正反断言；
 *  ③ 源码树护栏：扫描 kdx 目录下全部 `.cppm`（剥注释），禁止重新引入按材质名/风格字符串匹配决定
 *     渲染模式的入口；显示名映射（renderModeName/FromName）只允许在边界/日志白名单文件。
 *
 * 变异红线（哪个变异让我红）：
 *  - 把任何模式判定改回 `style == "vegetation"` / `materialName.find("Foliage")` / `surface_model`
 *    字符串匹配 → 用例 ③ 源码树护栏红（用例 ①/② 在行为层也红）；
 *  - resolveRenderMode 丢掉 unlit/transmission 回落 → 用例 ①/② 的期望模式断言红；
 *  - fillObjectMaterialExt / rtgiMaterialRecord 改回按 materialClass/transmission 二次猜测 →
 *    用例 ⑤ 的 renderMode 唯一投影断言红；
 *  - 只按显示名/材质名改变结果（例如把名字纳入映射）→ 用例 ①/② 红。
 */
export module test_render_mode;
import kdxglm;

import kdxstd;
import file_io;
import render_mode;
import material_lobes;
import asset_profile;
import gltf_loader;
import scene_config;
import asset_table;
import render_list;
import scene_forward_types_generated;
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor（rtgiMaterialRecord 产物）
import vkerror;

namespace Knodax {
namespace {

std::string readFile(const std::filesystem::path& p) {
	return Knodax::file_io::readText(p).value_or("");
}

/** 剥注释（保留字符串字面量：护栏判的 `find("Foliage")` 就在字符串里）。 */
std::string stripComments(const std::string& text) {
	std::string out;
	bool block = false;
	for (size_t i = 0; i < text.size();) {
		if (block) {
			if (text.compare(i, 2, "*/") == 0) {
				block = false;
				i += 2;
			} else {
				++i;
			}
			continue;
		}
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			block = true;
			i += 2;
			continue;
		}
		const char c = text[i];
		if (c == '"' || c == '\'') {
			const char q = c;
			out += c;
			++i;
			while (i < text.size()) {
				out += text[i];
				if (text[i] == '\\' && i + 1 < text.size()) {
					out += text[i + 1];
					i += 2;
					continue;
				}
				if (text[i] == q) {
					++i;
					break;
				}
				++i;
			}
			continue;
		}
		out += c;
		++i;
	}
	return out;
}

int countOccurrences(const std::string& hay, std::string_view needle) {
	int n = 0;
	for (size_t pos = hay.find(needle); pos != std::string::npos; pos = hay.find(needle, pos + 1))
		++n;
	return n;
}

/** 合成临时 sidecar（用于未知 enum 拒收断言）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_rmode_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role sidecar asset\n") + std::string(body));
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

struct DerivedSnapshot {
	RenderMode mode = RenderMode::OpaquePbr;
	MaterialClass cls = MaterialClass::Pbr;
	SurfaceModel surf = SurfaceModel::OpaquePbr;
	std::string spec;
	ObjectMaterialExt ext{};
	RtgiProbeGridColor rec{};
};

/** 走真实装载/资产边界（loader 事实 + sidecar display/style + 可选显式 render_mode），
 *  然后按生产消费点派生（pipeline spec / ObjectMaterialExt / rtgiMaterialRecord）。 */
DerivedSnapshot deriveFor(const char* materialName, const char* styleLabel, bool unlit,
	float transmission, std::optional<RenderMode> explicitMode) {
	GltfModel model;
	GltfPrimitive prim;
	prim.materialName = materialName;
	prim.materialIndex = 0;
	prim.unlit = unlit;
	prim.baseColor = glm::vec4(0.4f, 0.5f, 0.6f, 1.0f);
	prim.metallic = 0.2f;
	prim.roughness = 0.3f;
	prim.materialExtensions.transmission = transmission;
	prim.materialExtensions.ior = 1.33f;
	prim.materialExtensions.clearcoat = 0.1f;
	prim.materialExtensions.sheenColor = glm::vec3(0.05f, 0.05f, 0.05f);
	// loader 边界：先按物理/资产事实解析一次（applyMaterialMetadata 同款）
	prim.renderMode = resolveRenderMode(unlit, transmission, std::nullopt);
	model.primitives.push_back(prim);

	AssetProfile profile;
	AssetProfile::Material m;
	m.name = materialName;
	m.style = styleLabel;  // 仅显示标签
	m.renderMode = explicitMode;
	profile.materials.push_back(std::move(m));
	auto applied = applyProfileStyles(model, profile);
	REQUIRE(applied.has_value());
	const GltfPrimitive& p = model.primitives[0];

	DerivedSnapshot s;
	s.mode = p.renderMode;
	s.cls = materialClassOf(p.renderMode);
	s.surf = surfaceModelOf(p.renderMode);

	SceneConfig scene = defaultSceneConfig();
	scene.deferredModeMap = {{RenderMode::Light, "deferred_geometry_light"},
		{RenderMode::Vegetation, "deferred_geometry_vegetation"}};
	scene.transparentModeMap = {{RenderMode::UnlitEmissive, "transparent_unlit"},
		{RenderMode::TransmissivePbr, "transparent_glass"}};
	s.spec = resolvePipelineSpecName(scene, p.renderMode, false, transmission > 0.0f);

	MaterialAsset mat;
	mat.baseColor = p.baseColor;
	mat.metallic = p.metallic;
	mat.roughness = p.roughness;
	mat.unlit = p.unlit;
	mat.emissive = p.emissive;
	mat.materialClass = materialClassOf(p.renderMode);
	mat.materialExtensions = p.materialExtensions;
	mat.renderMode = p.renderMode;
	mat.wetFilm = p.wetFilm;
	fillObjectMaterialExt(s.ext, mat);
	s.rec = rtgiMaterialRecord(mat);
	return s;
}

bool sameExt(const ObjectMaterialExt& a, const ObjectMaterialExt& b) {
	return a.transmission == b.transmission && a.ior == b.ior && a.thickness == b.thickness
		&& a.attenuationDistance == b.attenuationDistance
		&& a.attenuationColor == b.attenuationColor && a.clearcoat == b.clearcoat
		&& a.clearcoatRoughness == b.clearcoatRoughness
		&& a.sheenRoughness == b.sheenRoughness && a.normalYSign == b.normalYSign
		&& a.sheenColor == b.sheenColor && a.surfaceModel == b.surfaceModel
		&& a.wetAmount == b.wetAmount && a.wetThickness == b.wetThickness
		&& a.wetAbsorption == b.wetAbsorption && a.wetIor == b.wetIor
		&& a.wetRoughness == b.wetRoughness;
}

bool sameRecord(const RtgiProbeGridColor& a, const RtgiProbeGridColor& b) {
	return a.r == b.r && a.g == b.g && a.b == b.b && a.pad == b.pad
		&& a.diffuseR == b.diffuseR && a.diffuseG == b.diffuseG && a.diffuseB == b.diffuseB
		&& a.specR == b.specR && a.specG == b.specG && a.specB == b.specB
		&& a.roughness == b.roughness && a.transmission == b.transmission
		&& a.surfaceModel == b.surfaceModel && a.behaviorFlags == b.behaviorFlags
		&& a.metallicFactor == b.metallicFactor && a.roughnessFactor == b.roughnessFactor
		&& a.ior == b.ior && a.wetAmount == b.wetAmount && a.wetThickness == b.wetThickness
		&& a.wetAbsorptionR == b.wetAbsorptionR && a.wetAbsorptionG == b.wetAbsorptionG
		&& a.wetAbsorptionB == b.wetAbsorptionB && a.wetIor == b.wetIor
		&& a.wetRoughness == b.wetRoughness;
}

void expectSameSnapshot(const DerivedSnapshot& a, const DerivedSnapshot& b) {
	CHECK(a.mode == b.mode);
	CHECK(a.cls == b.cls);
	CHECK(a.surf == b.surf);
	CHECK(a.spec == b.spec);
	CHECK(sameExt(a.ext, b.ext));
	CHECK(sameRecord(a.rec, b.rec));
}

}  // namespace

TEST_CASE("防复发：只改材质名/style 显示标签（不改数值参数/显式 render_mode）→ 全部派生结果逐位不变")
{
	// ① 显式 Light：名字故意保留 Foliage/Emissive 子串、style 标签乱换
	{
		const auto base = deriveFor("Foliage_Lamp_Emissive", "vegetation", false, 0.0f,
			RenderMode::Light);
		const auto renamed = deriveFor("Wall_Stone_Plain", "pbr", false, 0.0f,
			RenderMode::Light);
		const auto labelOnly = deriveFor("Foliage_Lamp_Emissive", "light_display_other", false,
			0.0f, RenderMode::Light);
		expectSameSnapshot(base, renamed);
		expectSameSnapshot(base, labelOnly);
		CHECK(base.mode == RenderMode::Light);
		CHECK(base.cls == MaterialClass::Light);
		CHECK(base.surf == SurfaceModel::OpaquePbr);
		CHECK(base.spec == "deferred_geometry_light");
	}
	// ② 无显式 render_mode：unlit 事实（名字/style 不参与判断）
	{
		const auto a = deriveFor("Foliage_Leaves", "vegetation", true, 0.0f, std::nullopt);
		const auto b = deriveFor("Anything_At_All", "pbr", true, 0.0f, std::nullopt);
		expectSameSnapshot(a, b);
		CHECK(a.mode == RenderMode::UnlitEmissive);
		CHECK(a.cls == MaterialClass::Unlit);
		CHECK(a.surf == SurfaceModel::UnlitEmissive);
		CHECK(a.spec == "deferred_geometry");  // deferred 默认表未登记 unlit
	}
	// ③ 无显式 render_mode：transmission 事实（家族透明、模式 TransmissivePbr）
	{
		const auto a = deriveFor("Glass_Window_Emissive", "glass", false, 0.3f, std::nullopt);
		const auto b = deriveFor("M_Any_Name", "wine", false, 0.3f, std::nullopt);
		expectSameSnapshot(a, b);
		CHECK(a.mode == RenderMode::TransmissivePbr);
		CHECK(a.cls == MaterialClass::Pbr);
		CHECK(a.surf == SurfaceModel::TransmissivePbr);
		CHECK(a.spec == "transparent_glass");
	}
}

TEST_CASE("物理参数映射：同一组事实位在不同材质名/标签下得到相同模式；显式覆盖与未知枚举反例")
{
	// 同一组物理参数（unlit/transmission/ior/metallic/roughness）→ 相同 RenderMode/光瓣派生，
	// 不随名字/标签变化（上面的 snapshot 已含 object/rtgi 记录逐位）。
	const auto p1 = deriveFor("Foliage_One", "vegetation", false, 0.0f, std::nullopt);
	const auto p2 = deriveFor("Totally_Different", "glass", false, 0.0f, std::nullopt);
	CHECK(p1.mode == p2.mode);
	CHECK(p1.mode == RenderMode::OpaquePbr);
	CHECK(p1.rec.diffuseR == p2.rec.diffuseR);
	CHECK(p1.rec.specR == p2.rec.specR);
	CHECK(p1.rec.roughness == p2.rec.roughness);

	// 显式数值覆盖：压过 unlit 与 transmission 事实（特殊非物理策略只能显式）
	const auto over = deriveFor("Any", "any", true, 0.8f, RenderMode::WaterBody);
	CHECK(over.mode == RenderMode::WaterBody);
	CHECK(over.surf == SurfaceModel::WaterBody);
	CHECK(over.cls == MaterialClass::Pbr);
}

TEST_CASE("资产边界反例：未知/字符串 render_mode 拒收并点名路径与值；合法数值在 0..18")
{
	TempLua bad("unknown", "return { materials = { { name = \"A\", style = \"pbr\", "
		"render_mode = 99 } } }\n");
	const auto r = loadAssetProfile(bad.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(r.error().message.find("materials[1].render_mode") != std::string::npos);
	CHECK(r.error().message.find("99") != std::string::npos);

	TempLua str("string", "return { materials = { { name = \"A\", style = \"pbr\", "
		"render_mode = \"light\" } } }\n");
	const auto r2 = loadAssetProfile(str.pathStr());
	REQUIRE_FALSE(r2.has_value());
	CHECK(r2.error().message.find("materials[1].render_mode") != std::string::npos);
	CHECK(r2.error().message.find("light") != std::string::npos);

	TempLua ok("ok", "return { materials = { { name = \"A\", style = \"pbr\", "
		"render_mode = 5 } } }\n");
	const auto r3 = loadAssetProfile(ok.pathStr());
	REQUIRE(r3.has_value());
	REQUIRE(r3->has_value());
	REQUIRE(r3->value().materials.size() == 1u);
	CHECK(r3->value().materials[0].renderMode == RenderMode::Light);
}

TEST_CASE("消费点统一：fillObjectMaterialExt / rtgiMaterialRecord 只投影 renderMode（不二次猜测）")
{
	MaterialAsset m;
	m.materialExtensions.transmission = 1.0f;  // 干扰事实
	m.materialClass = MaterialClass::Unlit;    // 干扰 legacy 类别
	m.renderMode = RenderMode::OpaquePbr;      // 唯一真相
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, m);
	CHECK(ext.surfaceModel == 0u);
	const RtgiProbeGridColor rec = rtgiMaterialRecord(m);
	CHECK(rec.surfaceModel == 0u);

	m.renderMode = RenderMode::WaterBody;
	fillObjectMaterialExt(ext, m);
	CHECK(ext.surfaceModel == static_cast<uint32_t>(SurfaceModel::WaterBody));
	CHECK(rtgiMaterialRecord(m).surfaceModel == static_cast<uint32_t>(SurfaceModel::WaterBody));
}

TEST_CASE("源码树护栏：渲染/资产装载代码禁止按材质名/风格字符串/surface_model 匹配决定渲染模式")
{
	const std::filesystem::path root{KDX_MODULE_SRC_DIR};
	REQUIRE(std::filesystem::exists(root));
	// 阳性锚点先自证：读得到目录、剥注释正常、文件数不是 0（否则"零命中"是假绿）
	size_t scanned = 0;
	const std::string modeSrc = stripComments(readFile(root / "base/config/render_mode.cppm"));
	REQUIRE(modeSrc.size() > 2000u);
	CHECK(modeSrc.find("renderModeName") != std::string::npos);
	CHECK(modeSrc.find("renderModeFromName") != std::string::npos);

	// 全文禁用词（代码，不含注释）：旧字符串匹配入口 / 旧字段名 / 旧表名
	const char* forbiddenGlobal[] = {
		"\"Foliage\"", "\"Emissive\"", "surface_model", "classFromStyle",
		"patternStyleForMaterial", "profileStyle", "material_styles", "materialRules",
		"deferredStyleMap", "transparentStyleMap", "materialName.find(",
	};
	// 材质相关文件里额外禁止：把 style/名字与模式词字面量比较
	static constexpr const char* kMaterialFiles[] = {
		"base/config/render_mode.cppm", "base/core/material_lobes.cppm", "base/assets/asset_profile.cppm",
		"base/assets/asset_profile_material.cppm", "base/assets/asset_profile_impl.cppm",
		"base/assets/gltf_loader.cppm", "base/config/scene_config.cppm", "base/config/scene_config_impl.cppm",
		"base/config/scene_config_styles.cppm", "base/config/material_wiring.cppm",
		"base/config/material_wiring_impl.cppm", "gfx/resources/asset_table.cppm",
		"scene/assets/model_importer_impl.cppm", "scene/scene_runtime/render_list_object_tables.cppm",
		"app/runtime/main_assets.cppm",
	};
	const char* forbiddenCompare[] = {
		"== \"unlit\"", "== \"light\"", "== \"vegetation\"", "== \"pbr\"",
		"== \"glass\"", "== \"wine\"", "style ==", "->style ==",
	};
	// 显示名映射只允许出现在唯一映射模块与边界/日志白名单
	const char* displayNameAllowed[] = {
		"base/config/render_mode.cppm", "base/config/material_wiring_impl.cppm",
		"base/config/scene_config_styles.cppm", "app/runtime/main_assets.cppm",
	};
	const auto isAllowedDisplayFile = [&](const std::filesystem::path& p) {
		const std::string rel = std::filesystem::relative(p, root).generic_string();
		for (const char* a : displayNameAllowed)
			if (rel == a)
				return true;
		return false;
	};
	const auto isMaterialFile = [&](const std::filesystem::path& p) {
		const std::string rel = std::filesystem::relative(p, root).generic_string();
		for (const char* a : kMaterialFiles)
			if (rel == a)
				return true;
		return false;
	};

	for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
		if (!e.is_regular_file() || e.path().extension() != ".cppm")
			continue;
		if (e.path().string().find("/generated/") != std::string::npos)
			continue;
		const std::string code = stripComments(readFile(e.path()));
		if (code.empty())
			continue;
		++scanned;
		const std::string rel = std::filesystem::relative(e.path(), root).generic_string();
		for (const char* tok : forbiddenGlobal) {
			INFO(rel << " :: " << tok);
			CHECK_MESSAGE(countOccurrences(code, tok) == 0, rel << " 出现禁用 token " << tok);
		}
		if (isMaterialFile(e.path())) {
			for (const char* tok : forbiddenCompare) {
				INFO(rel << " :: " << tok);
				CHECK_MESSAGE(countOccurrences(code, tok) == 0,
					rel << " 出现字符串模式比较 " << tok);
			}
		}
		if (!isAllowedDisplayFile(e.path())) {
			CHECK_MESSAGE(countOccurrences(code, "renderModeName(") == 0,
				rel << " 不允许调用 renderModeName（显示名映射只准在边界/日志白名单）");
			CHECK_MESSAGE(countOccurrences(code, "renderModeFromName(") == 0,
				rel << " 不允许调用 renderModeFromName（显示名映射只准在边界文件）");
		}
	}
	CHECK(scanned > 100u);  // 扫描面塌了（路径错/递归失效）= 判据不存在，红
}

}  // namespace Knodax
