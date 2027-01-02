module;
#include <doctest/doctest.h>
#include <array>             // std::array（期望表）
#include <cmath>             // std::isfinite / std::isinf
#include <cstdint>
#include <cstdio>            // std::fopen（临时 GLB 落盘）
#include <initializer_list>  // 花括号列表（modules 下不从 import 带进来）
#include <string>
#include <string_view>

// glTF 标准属性/材质元数据回归（P1，docs/编辑器通用设计.md §6）：
// 被测对象 = kdx/base/assets/gltf_loader_impl.cppm 的 TANGENT 读取 + fillTangents（手性），
// kdx/base/assets/gltf_material_parse.cppm 的 textures[]→images[] 间接层 / samplers[] / KHR 扩展。
//
// ## 夹具设计
//
// 全部手构最小 GLB（同 test_gltf_texcoord 做法：12B 头 + JSON chunk + BIN chunk），
// 期望值独立于被测实现：
//   · TANGENT VEC4：顶点 w 取 {−1, +1, −1}，而 UV 三角形 Jacobian 恒为 +1 ⟹ 若实现按 UV
//     覆盖 w，三条断言同时红；xyz 逐位相等（loader 只搬字节，不做算术）。
//   · TANGENT VEC3（历史形态）：w 只能来自 UV Jacobian；同一份 UV 数据 det>0 与 det<0
//     两个夹具分别期望 +1 / −1（钉符号，不只钉"有值"）。
//   · 纹理间接层：textures[0].source = 1 且 textures[1].source = 0（与下标**相反**），
//     材质分别引用 0/1 ⟹ 读到 source 才对，读到下标必红。
//   · sampler：samplers[0] = 缺省 wrap（REPEAT）、samplers[1] = CLAMP_TO_EDGE，
//     textures[0].sampler = 0 / textures[1].sampler = 1；textures[2] 无 sampler
//     ⟹ 规范默认；samplers[2] 是未知 wrap 值 ⟹ 默认 + warn。
//
// ## 变异红线声明（改哪个 → 哪条红）
//
// - readOptionalTangent 只认 VEC3（把 VEC4 分支删掉）→ 「VEC4 手性逐顶点保留」红；
// - fillTangents 改回 `w = uvW`（忽略 bakedW）→ 同一条的 w 断言红；
// - fillTangents 的 `bakedW[src] < 0 ? -1 : 1` 丢掉符号（恒 +1）→ 同一条的 w=−1 顶点红；
// - readOptionalTangent 不校验分量数（VEC2 也当 TANGENT 收下并越界读）→ 「非法 TANGENT
//   类型整体失败」红；
// - texture 下标当 image 下标用（resolveTextureBinding 不查 textures[].source）→
//   「间接层」三条断言红（image 下标恰好互换）；
// - samplerFromGltf 恒返回默认（不读 wrapS/T）→ 「sampler 0/1 映射」红；
// - prefersClampToEdgeSampler 不看"槽实际使用"（texture index < 0 也判）→ 反向用例红；
// - 扩展解析任一字段漏写/写错槽 → 「KHR 扩展全字段」对应断言红；int 字段只认 IsReal →
//   「int 与 float 同读」红。

export module test_gltf_attributes;
import kdxglm;
import kdxxjson;

import kdxstd;
import file_io;
import gltf_loader;  // loadGltfModel / GltfPrimitive / GltfSampler / GltfMaterialExtensions

namespace Knodax {
namespace {

/* ────────────────────────── GLB 手构 ────────────────────────── */

void appendU32(std::string& out, uint32_t v) {
	for (int k = 0; k < 4; ++k)
		out.push_back(static_cast<char>((v >> (8 * k)) & 0xFF));  // 小端（glb 规范）
}
void appendF32(std::string& out, float f) {
	uint32_t u;
	std::memcpy(&u, &f, 4);
	appendU32(out, u);
}

/// 最小 GLB 容器：12B 头 + JSON chunk（空格补 4 对齐）+ BIN chunk（零填充）。
std::string buildGlb(std::string json, std::string bin) {
	while (json.size() % 4 != 0) json.push_back(' ');
	while (bin.size() % 4 != 0) bin.push_back('\0');
	std::string glb;
	appendU32(glb, 0x46546C67u);  // "glTF"
	appendU32(glb, 2u);           // version 2
	appendU32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
	appendU32(glb, static_cast<uint32_t>(json.size()));
	appendU32(glb, 0x4E4F534Au);  // "JSON"
	glb += json;
	appendU32(glb, static_cast<uint32_t>(bin.size()));
	appendU32(glb, 0x004E4942u);  // "BIN\0"
	glb += bin;
	return glb;
}

/// 临时 GLB（构造写盘、析构删除；后缀用时钟计数，同 test_gltf_texcoord 理由）。
class TempGlb {
  public:
	explicit TempGlb(std::string_view bytes)
	: path_(std::filesystem::temp_directory_path()
			/ ("kdx_test_gltf_attr_"
				+ std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
				+ ".glb")) {
		// GLB 是**二进制**容器（JSON chunk 里可能有 NUL 之外的任意字节）：走 writeBytes 的字节口径。
		REQUIRE(Knodax::file_io::writeBytes(path_, std::as_bytes(std::span{bytes})));
	}
	TempGlb(const TempGlb&) = delete;
	TempGlb& operator=(const TempGlb&) = delete;
	~TempGlb() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/* ────────────────────────── TANGENT 夹具 ────────────────────────── */

/// 单三角形（3 顶点，POSITION/NORMAL/TEXCOORD_0/TANGENT + uint32 索引）。
/// @param components TANGENT 分量数（4 = 标准 VEC4，3 = 历史 VEC3，2 = 非法类型）
/// @param flipUv     true = 第三个顶点 v 取负 ⟹ UV Jacobian det < 0（期望 w = −1）
/// @param badAccessor true = TANGENT accessor 指向不存在的 bufferView（坏数据）
/// @param zeroW      true = VEC4 的 w 全写 0（坏手性 ⟹ 应回落 UV Jacobian）
/// @param tangentCount TANGENT accessor 的 count（≠ 顶点数 = 分量数不一致的坏数据）
std::string buildTangentGlb(int components, bool flipUv, bool badAccessor = false,
	bool zeroW = false, int tangentCount = 3) {
	const glm::vec3 pos[3]{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
	const glm::vec3 nrm[3]{{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}};
	const glm::vec2 uv[3]{{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, flipUv ? -1.0f : 1.0f}};
	const glm::vec4 tan[3]{{1.0f, 0.0f, 0.0f, zeroW ? 0.0f : -1.0f},
		{0.0f, 1.0f, 0.0f, zeroW ? 0.0f : 1.0f},
		{1.0f, 0.0f, 0.0f, zeroW ? 0.0f : -1.0f}};
	std::string bin;
	for (const auto& p : pos) for (int k = 0; k < 3; ++k) appendF32(bin, p[k]);
	for (const auto& n : nrm) for (int k = 0; k < 3; ++k) appendF32(bin, n[k]);
	for (const auto& u : uv) for (int k = 0; k < 2; ++k) appendF32(bin, u[k]);
	for (const auto& t : tan) for (int k = 0; k < components; ++k) appendF32(bin, t[k]);
	for (uint32_t i : {0u, 1u, 2u}) appendU32(bin, i);

	const size_t posB = 36, nrmB = 36, uvB = 24, tanB = sizeof(float) * 3 * components, idxB = 12;
	const char* tanType = components == 4 ? "VEC4" : (components == 3 ? "VEC3" : "VEC2");
	// 夹具一律 nlohmann 构造（手拼 JSON 文档已被 source_checks 禁：债-230 / 风格检查 §27）。
	nlohmann::json bufferViews = nlohmann::json::array();
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", 0}, {"byteLength", posB}});
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", posB}, {"byteLength", nrmB}});
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", posB + nrmB}, {"byteLength", uvB}});
	bufferViews.push_back(
		{{"buffer", 0}, {"byteOffset", posB + nrmB + uvB}, {"byteLength", tanB}});
	bufferViews.push_back(
		{{"buffer", 0}, {"byteOffset", posB + nrmB + uvB + tanB}, {"byteLength", idxB}});
	const nlohmann::json doc = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}}})},
		{"meshes", nlohmann::json::array({{{"primitives", nlohmann::json::array({
			{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}, {"TANGENT", 3}}},
			 {"indices", 4}}})}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", std::move(bufferViews)},
		{"accessors", nlohmann::json::array({
			{{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
			{{"bufferView", 1}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
			{{"bufferView", 2}, {"componentType", 5126}, {"count", 3}, {"type", "VEC2"}},
			{{"bufferView", badAccessor ? 99 : 3}, {"componentType", 5126},
				{"count", tangentCount}, {"type", tanType}},
			{{"bufferView", 4}, {"componentType", 5125}, {"count", 3}, {"type", "SCALAR"}},
		})},
	};
	std::string json = doc.dump();
	return buildGlb(json, bin);
}

/* ────────────────────────── 材质/纹理/sampler 夹具 ────────────────────────── */

// 材质 0 = 全字段（纹理 0/1 + 全部 KHR 扩展，float 值 + emissiveStrength）；
// 材质 1 = 只引纹理 2（无 sampler 字段 ⟹ 规范默认 REPEAT）；材质 2 = 越界 texture 下标；
// 材质 3 = 纹理 3（sampler 的 wrap 是未知值）+ int 型扩展值；材质 4 = texture.source 越界。
// 四个 primitive 共用同一组顶点 accessor（POSITION/NORMAL/TEXCOORD_0 + 索引）。
std::string buildMetadataGlb() {
	std::string bin;
	for (const glm::vec3 p : {glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)})
		for (int k = 0; k < 3; ++k) appendF32(bin, p[k]);
	for (int v = 0; v < 3; ++v) for (int k = 0; k < 3; ++k) appendF32(bin, k == 2 ? 1.0f : 0.0f);
	for (int v = 0; v < 3; ++v) for (int k = 0; k < 2; ++k) appendF32(bin, v == k ? 1.0f : 0.0f);
	for (uint32_t i : {0u, 1u, 2u}) appendU32(bin, i);
	// 两张"图"的假字节（no-op image loader：不解码像素，只要求 bufferView 可寻址）
	const size_t image0Off = bin.size();
	for (int k = 0; k < 4; ++k) bin.push_back(static_cast<char>(0x10 + k));
	const size_t image1Off = bin.size();
	for (int k = 0; k < 4; ++k) bin.push_back(static_cast<char>(0x20 + k));
	// TANGENT VEC4（材质 0 带 normalTexture ⟹ loader 要求切线基在场；本夹具只测元数据）
	const size_t tangentOff = bin.size();
	for (int v = 0; v < 3; ++v) {
		appendF32(bin, 1.0f);
		appendF32(bin, 0.0f);
		appendF32(bin, 0.0f);
		appendF32(bin, 1.0f);
	}

	// 夹具一律 nlohmann 构造（手拼 JSON 文档已被 source_checks 禁：债-230 / 风格检查 §27）。
	// 🔴 int 与 float 的区别**不能丢**：材质 3 的扩展值刻意写成整数（1 / 2 / 0），
	// 用来走 extNumber / extVec3 的 IsInt 半边；nlohmann 按字面量记整型，dump 出来仍是整数。
	const nlohmann::json attributes = {
		{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}, {"TANGENT", 4}};
	nlohmann::json primitives = nlohmann::json::array();
	for (int m = 0; m < 5; ++m)
		primitives.push_back({{"attributes", attributes}, {"indices", 3}, {"material", m}});
	nlohmann::json materials = nlohmann::json::array();
	materials.push_back({{"name", "Both"},
		{"emissiveFactor", nlohmann::json::array({0.001, 0.002, 0.003})},
		{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}},
		{"normalTexture", {{"index", 1}}},
		{"emissiveTexture", {{"index", 2}}},
		{"extensions", {
			{"KHR_materials_transmission", {{"transmissionFactor", 0.9}}},
			{"KHR_materials_ior", {{"ior", 1.33}}},
			{"KHR_materials_volume", {{"thicknessFactor", 0.5}, {"attenuationDistance", 2.5},
				{"attenuationColor", nlohmann::json::array({0.9, 0.8, 0.7})}}},
			{"KHR_materials_clearcoat", {{"clearcoatFactor", 0.4},
				{"clearcoatRoughnessFactor", 0.1}}},
			{"KHR_materials_sheen", {
				{"sheenColorFactor", nlohmann::json::array({0.55, 0.38, 0.3})},
				{"sheenRoughnessFactor", 0.7}}},
			{"KHR_materials_emissive_strength", {{"emissiveStrength", 1000.0}}},
		}}});
	materials.push_back({{"name", "Plain"},
		{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 2}}}}}});
	materials.push_back({{"name", "BadTex"},
		{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 99}}}}}});
	materials.push_back({{"name", "OddWrap"},
		{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 3}}}}},
		{"extensions", {
			{"KHR_materials_transmission", {{"transmissionFactor", 1}}},
			{"KHR_materials_ior", {{"ior", 2}}},
			{"KHR_materials_sheen", {{"sheenColorFactor", nlohmann::json::array({1, 0, 0})},
				{"sheenRoughnessFactor", 1}}},
		}}});
	materials.push_back({{"name", "BadSource"},
		{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 4}}}}}});
	const nlohmann::json doc = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}}})},
		{"meshes", nlohmann::json::array({{{"primitives", std::move(primitives)}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", nlohmann::json::array({
			{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}},
			{{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 36}},
			{{"buffer", 0}, {"byteOffset", 72}, {"byteLength", 24}},
			{{"buffer", 0}, {"byteOffset", 96}, {"byteLength", 12}},
			{{"buffer", 0}, {"byteOffset", image0Off}, {"byteLength", 4}},
			{{"buffer", 0}, {"byteOffset", image1Off}, {"byteLength", 4}},
			{{"buffer", 0}, {"byteOffset", tangentOff}, {"byteLength", 48}},
		})},
		{"accessors", nlohmann::json::array({
			{{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
			{{"bufferView", 1}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
			{{"bufferView", 2}, {"componentType", 5126}, {"count", 3}, {"type", "VEC2"}},
			{{"bufferView", 3}, {"componentType", 5125}, {"count", 3}, {"type", "SCALAR"}},
			{{"bufferView", 6}, {"componentType", 5126}, {"count", 3}, {"type", "VEC4"}},
		})},
		{"images", nlohmann::json::array({
			{{"bufferView", 4}, {"mimeType", "image/png"}},
			{{"bufferView", 5}, {"mimeType", "image/png"}},
		})},
		// textures[0].source = 1 且 textures[1].source = 0：与下标**相反**，读到哪个一目了然
		{"samplers", nlohmann::json::array({
			{{"magFilter", 9729}, {"minFilter", 9987}},
			{{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 33071}, {"wrapT", 33071}},
			{{"wrapS", 12345}, {"wrapT", 10497}},
		})},
		{"textures", nlohmann::json::array({
			{{"source", 1}, {"sampler", 0}},
			{{"source", 0}, {"sampler", 1}},
			{{"source", 1}},
			{{"source", 0}, {"sampler", 2}},
			{{"source", 99}, {"sampler", 0}},
		})},
		{"materials", std::move(materials)},
	};
	std::string json = doc.dump();
	return buildGlb(json, bin);
}

/// 索引 quad 夹具：4 个源顶点 + 2 三角形（6 索引）；可选 doubleSided 触发背面副本追加。
std::string buildIndexedQuadGlb(bool doubleSided) {
	const glm::vec3 pos[4]{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
	const glm::vec3 nrm[4]{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
	const glm::vec2 uv[4]{{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	const uint32_t idx[6]{0, 1, 2, 0, 2, 3};
	std::string bin;
	for (const auto& p : pos) for (int k = 0; k < 3; ++k) appendF32(bin, p[k]);
	for (const auto& n : nrm) for (int k = 0; k < 3; ++k) appendF32(bin, n[k]);
	for (const auto& u : uv) for (int k = 0; k < 2; ++k) appendF32(bin, u[k]);
	for (uint32_t i : idx) appendU32(bin, i);
	const nlohmann::json primitive = {
		{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}}},
		{"indices", 3},
		{"material", 0},
	};
	const nlohmann::json json = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}}})},
		{"meshes", nlohmann::json::array({{{"primitives", nlohmann::json::array({primitive})}}})},
		{"materials", nlohmann::json::array({{{"doubleSided", doubleSided}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", nlohmann::json::array({
			{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 48}},
			{{"buffer", 0}, {"byteOffset", 48}, {"byteLength", 48}},
			{{"buffer", 0}, {"byteOffset", 96}, {"byteLength", 32}},
			{{"buffer", 0}, {"byteOffset", 128}, {"byteLength", 24}},
		})},
		{"accessors", nlohmann::json::array({
			{{"bufferView", 0}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}},
			{{"bufferView", 1}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}},
			{{"bufferView", 2}, {"componentType", 5126}, {"count", 4}, {"type", "VEC2"}},
			{{"bufferView", 3}, {"componentType", 5125}, {"count", 6}, {"type", "SCALAR"}},
		})},
	};
	return buildGlb(json.dump(), bin);
}

}  // namespace

TEST_SUITE("gltf_attributes") {

// ═══════════════════════════════════════════════════════════════════════════
// TANGENT：标准 VEC4（w 手性）与历史 VEC3 兼容
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("TANGENT VEC4：xyz 与 w 逐顶点逐位保留（同三角形不同手性，不是按 UV 覆盖）") {
	const TempGlb file(buildTangentGlb(4, /*flipUv=*/false));
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	REQUIRE(model->primitives.size() == 1);
	const auto& v = model->primitives[0].vertices;
	REQUIRE(v.size() == 3);
	// 该三角形 UV Jacobian det > 0（w 应为 +1），而烘焙 w = {−1,+1,−1}：
	// 两条来源同时在场且不同 ⟹ 读到的是烘焙值。逐位相等（loader 不做算术）。
	const float wantXyz[3][3]{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
	const float wantW[3]{-1.0f, 1.0f, -1.0f};
	for (size_t i = 0; i < 3; ++i) {
		INFO("vertex " << i);
		CHECK(v[i].tangent.x == wantXyz[i][0]);
		CHECK(v[i].tangent.y == wantXyz[i][1]);
		CHECK(v[i].tangent.z == wantXyz[i][2]);
		CHECK(v[i].tangent.w == wantW[i]);
	}
}

TEST_CASE("TANGENT VEC3（历史形态）：兼容加载，手性由 UV Jacobian 符号推出（det<0 → w=−1）") {
	// 同一份几何/UV，只翻第三个顶点的 v 符号 ⟹ det 变号。两个夹具分别钉 +1 / −1，
	// 证明 w 不是常数、也不是"有值就算过"。
	for (const bool flip : {false, true}) {
		INFO("flipUv=" << flip);
		const TempGlb file(buildTangentGlb(3, flip));
		auto model = loadGltfModel(file.pathStr());
		REQUIRE(model.has_value());
		const auto& v = model->primitives[0].vertices;
		REQUIRE(v.size() == 3);
		const float wantW = flip ? -1.0f : 1.0f;
		for (size_t i = 0; i < 3; ++i)
			CHECK(v[i].tangent.w == wantW);
	}
}

TEST_CASE("TANGENT VEC4 的 w=0（坏手性）回落 UV Jacobian；xyz 仍保留") {
	const TempGlb file(buildTangentGlb(4, /*flipUv=*/false, /*badAccessor=*/false, /*zeroW=*/true));
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	const auto& v = model->primitives[0].vertices;
	REQUIRE(v.size() == 3);
	for (size_t i = 0; i < 3; ++i) {
		CHECK(v[i].tangent.w == 1.0f);  // UV det > 0 的回落值
		CHECK(std::isfinite(v[i].tangent.x));
	}
}

TEST_CASE("非法 TANGENT 类型（VEC2）/ 坏 accessor / count 与顶点数不一致：整体失败并点名") {
	// 前两条在 TANGENT 读取处点名；count 不一致在通用的属性顶点数校验处点名
	//（它同时守 POSITION/NORMAL/TEXCOORD 的长度契约，消息不专属 TANGENT）。
	struct BadTangent { const char* tag; int components; bool badAccessor; int count; const char* needle; };
	for (const auto& c : {BadTangent{"vec2", 2, false, 3, "TANGENT"},
		BadTangent{"badAcc", 4, true, 3, "TANGENT"},
		BadTangent{"shortCount", 4, false, 2, "vertex counts differ"}}) {
		INFO("tag=" << std::string(c.tag));
		const TempGlb file(buildTangentGlb(c.components, false, c.badAccessor, false, c.count));
		auto model = loadGltfModel(file.pathStr());
		REQUIRE_FALSE(model.has_value());
		CHECK(model.error().message.find(c.needle) != std::string::npos);
	}
}

// ── 索引化 BLAS 源：loader 保留原始 position + 索引，doubleSided 只追加光栅背面副本 ──
//
// 变异红线：删 `out.blasPositions = srcPos` / `out.blasIndices = indices` → 下方
// `blasPositions.size()==4` / `blasIndices == 原始序列` 红；把背面副本也塞进这两枚数组 →
// doubleSided 用例的 6 索引断言红；把「源顶点数 < 展开顶点数」条件删掉（3 顶点 3 索引也保留）→
// 反向用例的 empty 断言红。
TEST_CASE("索引化 BLAS 源：原始顶点/索引同序保留；doubleSided 不复制源、只追加光栅副本") {
	const std::array<uint32_t, 6> wantIdx{0, 1, 2, 0, 2, 3};
	const std::array<glm::vec3, 4> wantPos{
		glm::vec3{0, 0, 0}, glm::vec3{1, 0, 0}, glm::vec3{1, 1, 0}, glm::vec3{0, 1, 0}};
	for (const bool ds : {false, true}) {
		INFO("doubleSided=" << ds);
		const TempGlb file(buildIndexedQuadGlb(ds));
		auto model = loadGltfModel(file.pathStr());
		REQUIRE_MESSAGE(model.has_value(), model.error().message);
		REQUIRE(model->primitives.size() == 1);
		const GltfPrimitive& p = model->primitives[0];
		CHECK(p.triangleCount == (ds ? 4u : 2u));
		CHECK(p.vertices.size() == (ds ? 12u : 6u));
		CHECK(p.frontTriangleCount == (ds ? 2u : 0u));
		REQUIRE(p.blasPositions.size() == 4u);
		REQUIRE(p.blasIndices.size() == 6u);
		for (size_t k = 0; k < wantIdx.size(); ++k)
			CHECK(p.blasIndices[k] == wantIdx[k]);
		for (size_t k = 0; k < wantPos.size(); ++k)
			CHECK(p.blasPositions[k] == wantPos[k]);
		// 展开顶点 k 的 position = 源顶点 blasIndices[k]（两路径三角形序/重心参照一致）
		for (size_t k = 0; k < 6; ++k)
			CHECK(p.vertices[k].position == p.blasPositions[p.blasIndices[k]]);
	}
	// 源顶点数 = 展开顶点数（3 顶点 3 索引）⟹ 索引化无收益，不保留源数组
	const TempGlb tri(buildTangentGlb(4, /*flipUv=*/false));
	auto model = loadGltfModel(tri.pathStr());
	REQUIRE(model.has_value());
	CHECK(model->primitives[0].blasPositions.empty());
	CHECK(model->primitives[0].blasIndices.empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// 纹理间接层 + sampler + 材质扩展
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("textures[]→images[] 间接层：texture 0 读 source=1，texture 1 读 source=0（不是下标）") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE_MESSAGE(model.has_value(), model.error().message);
	REQUIRE(model->primitives.size() == 5);
	const GltfPrimitive& p0 = model->primitives[0];
	// textures[0] = {source:1, sampler:0}、textures[1] = {source:0, sampler:1}
	CHECK(p0.baseColorTextureIndex == 1);
	CHECK(p0.normalTextureIndex == 0);
	CHECK(p0.emissiveTextureIndex == 1);  // textures[2] = {source:1}，无 sampler
	// 反向锚点：下标与 source 在这份夹具里恰好互换，读错了必然相等而非不等
	CHECK(p0.baseColorTextureIndex != 0);
	CHECK(p0.normalTextureIndex != 1);
}

TEST_CASE("sampler 映射：0 = REPEAT 缺省，1 = CLAMP_TO_EDGE；无 sampler = 规范默认；未知值回落") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	const GltfPrimitive& p0 = model->primitives[0];
	CHECK(p0.baseColorSampler.fromSampler);
	CHECK(p0.baseColorSampler.wrapS == GltfWrapMode::Repeat);
	CHECK(p0.baseColorSampler.wrapT == GltfWrapMode::Repeat);
	CHECK(p0.baseColorSampler.magFilter == GltfFilter::Linear);
	CHECK(p0.normalSampler.fromSampler);
	CHECK(p0.normalSampler.wrapS == GltfWrapMode::ClampToEdge);
	CHECK(p0.normalSampler.wrapT == GltfWrapMode::ClampToEdge);
	// textures[2] 没有 sampler 字段 ⟹ 规范默认 REPEAT + LINEAR，且 fromSampler=false（可观测）
	CHECK_FALSE(p0.emissiveSampler.fromSampler);
	CHECK(p0.emissiveSampler.wrapS == GltfWrapMode::Repeat);
	// 材质 1：纹理 2（无 sampler）
	const GltfPrimitive& p1 = model->primitives[1];
	CHECK(p1.baseColorTextureIndex == 1);
	CHECK_FALSE(p1.baseColorSampler.fromSampler);
	CHECK(p1.baseColorSampler.wrapS == GltfWrapMode::Repeat);
	// 材质 3：sampler 2 的 wrapS=12345 是未知值 ⟹ 回落 REPEAT（warn 一次，不影响装载）
	const GltfPrimitive& p3 = model->primitives[3];
	CHECK(p3.baseColorSampler.wrapS == GltfWrapMode::Repeat);
	CHECK(p3.baseColorSampler.wrapT == GltfWrapMode::Repeat);
}

TEST_CASE("prefersClampToEdgeSampler：任一实际使用纹理槽 clamp 即真；无纹理/全 repeat 即假") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	// 材质 0：normal 槽 clamp ⟹ 整个 primitive 选 clamp（单 binding 的已知边界）
	CHECK(prefersClampToEdgeSampler(model->primitives[0]));
	// 材质 1：base 槽 repeat、其余无纹理 ⟹ 不选 clamp
	CHECK_FALSE(prefersClampToEdgeSampler(model->primitives[1]));
	// 材质 3：未知 wrap 回落 REPEAT ⟹ 不选 clamp（未知值不能意外升级成 clamp）
	CHECK_FALSE(prefersClampToEdgeSampler(model->primitives[3]));
	// 合成反向锚点：有 clamp sampler 但纹理槽未使用（index = -1）⟹ 不选 clamp
	GltfPrimitive unused;
	unused.baseColorSampler.wrapS = GltfWrapMode::ClampToEdge;
	CHECK_FALSE(prefersClampToEdgeSampler(unused));
}

TEST_CASE("越界 texture 下标 / 越界 texture.source：不整体失败，纹理槽按无纹理（-1）") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	REQUIRE(model->primitives.size() == 5);
	CHECK(model->primitives[2].baseColorTextureIndex == -1);  // material 2: texture 99
	CHECK(model->primitives[4].baseColorTextureIndex == -1);  // material 4: textures[4].source = 99
	// 同一份资产的合法槽不受牵连（坏一个不毒全文件）
	CHECK(model->primitives[0].baseColorTextureIndex == 1);
}

TEST_CASE("KHR 扩展全字段（float）：transmission/ior/volume/clearcoat/sheen + emissiveStrength 预乘") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	const auto& e = model->primitives[0].materialExtensions;
	CHECK(e.transmission == doctest::Approx(0.9f));
	CHECK(e.ior == doctest::Approx(1.33f));
	CHECK(e.volumeThickness == doctest::Approx(0.5f));
	CHECK(e.volumeAttenuationDistance == doctest::Approx(2.5f));
	CHECK(e.volumeAttenuationColor == glm::vec3(0.9f, 0.8f, 0.7f));
	CHECK(e.clearcoat == doctest::Approx(0.4f));
	CHECK(e.clearcoatRoughness == doctest::Approx(0.1f));
	CHECK(e.sheenColor == glm::vec3(0.55f, 0.38f, 0.3f));
	CHECK(e.sheenRoughness == doctest::Approx(0.7f));
	// emissive_strength 保持既有语义：emissiveFactor × strength
	CHECK(model->primitives[0].emissive.x == doctest::Approx(1.0f));
	CHECK(model->primitives[0].emissive.y == doctest::Approx(2.0f));
	CHECK(model->primitives[0].emissive.z == doctest::Approx(3.0f));
}

TEST_CASE("KHR 扩展缺省 = 零扩展；int 型数值与 float 同样读入") {
	const TempGlb file(buildMetadataGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	// 材质 1：无 extensions ⟹ 规范默认（ior 1.5、attenuationDistance = inf、颜色白、sheen 黑）
	const auto& d = model->primitives[1].materialExtensions;
	CHECK(d.transmission == 0.0f);
	CHECK(d.ior == 1.5f);
	CHECK(d.volumeThickness == 0.0f);
	CHECK(std::isinf(d.volumeAttenuationDistance));
	CHECK(d.volumeAttenuationColor == glm::vec3(1.0f));
	CHECK(d.clearcoat == 0.0f);
	CHECK(d.sheenColor == glm::vec3(0.0f));
	// 材质 3：JSON 里写的是整数（1 / 2 / [1,0,0]）
	const auto& i = model->primitives[3].materialExtensions;
	CHECK(i.transmission == 1.0f);
	CHECK(i.ior == 2.0f);
	CHECK(i.sheenColor == glm::vec3(1.0f, 0.0f, 0.0f));
	CHECK(i.sheenRoughness == 1.0f);
}

}  // TEST_SUITE("gltf_attributes")

}  // namespace Knodax
