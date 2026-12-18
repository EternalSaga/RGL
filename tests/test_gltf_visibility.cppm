module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <chrono>            // 临时文件唯一后缀（同 test_gltf_texcoord）
#include <cstdint>
#include <cstdio>            // std::fopen
#include <filesystem>        // 临时 GLB 落盘（AGENTS GMF 例外清单成员）
#include <string>
#include <string_view>

// glTF 节点 extras 可见性元数据回归（P1，docs/室内场景渲染能力与编辑器接入_plan.md §3 R0-5）：
// 被测对象 = rgl/base/gltf_material_parse.cppm 的 parseNodeVisibility + loader 的
// mesh→node 归属。元数据是资产事实（中性），坏类型只回落 + warn，绝不整体失败。
//
// ## 变异红线声明（改哪个 → 哪条红）
//
// - parseNodeVisibility 任一字段漏映射 → 「two_story 风格 extras 全量映射」对应断言红；
// - readStrExtra 不判 IsString（坏类型直接 Get<std::string>）→ 「坏类型不崩」红（或 UB）；
// - readBoolExtra 把非 bool 当 true → 同一用例的 hideable 断言红；
// - readVec3Extra 不看 ArrayLen（[1,2] 也读）→ hasInwardNormal 断言红；
// - meshToNode 改成"最后一个 node 赢"→ 「同 mesh 多 node 只取首个」红；
// - extras 非对象时不清空默认值 → 「extras 是字符串」红。

export module test_gltf_visibility;

import rlstd;
import gltf_loader;  // loadGltfModel / GltfPrimitive::visibility

namespace RGL {
namespace {

void appendU32(std::string& out, uint32_t v) {
	for (int k = 0; k < 4; ++k)
		out.push_back(static_cast<char>((v >> (8 * k)) & 0xFF));
}
void appendF32(std::string& out, float f) {
	uint32_t u;
	std::memcpy(&u, &f, 4);
	appendU32(out, u);
}

/// 最小 GLB：POSITION 一个 accessor 被四个 mesh 共用；节点 extras 是唯一变量。
std::string buildVisibilityGlb() {
	std::string bin;
	for (const glm::vec3 p : {glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)})
		for (int k = 0; k < 3; ++k) appendF32(bin, p[k]);
	std::string json =
		R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2,3,4]}],)";
	// node 0/3 同引用 mesh 0（首个赢）；node 1 的 extras 字段类型全错但 light_persists 合法；
	// node 2 无 extras；node 4 的 extras 整个不是对象。
	json += R"("nodes":[)";
	json += R"({"mesh":0,"name":"interior_ground_floor__ceiling__M_PlasterCream",)";
	json += R"("extras":{"asset":"interior_ground_floor","hide_group":"ceiling",)";
	json += R"("hide_kind":"ceiling","hideable":true,"cutaway_default_hidden":true,)";
	json += R"("inward_normal":[0,-1,0]}},)";
	json += R"({"mesh":1,"name":"pendant","extras":{"hide_group":42,"hideable":"yes",)";
	json += R"("inward_normal":[1,2],"light_persists":true}},)";
	json += R"({"mesh":2,"name":"plain"},)";
	json += R"({"mesh":0,"name":"second_instance","extras":{"hide_group":"wall_n"}},)";
	json += R"({"mesh":3,"name":"legacy_extras","extras":"just a string"}],)";
	json += R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]},)";
	json += R"({"primitives":[{"attributes":{"POSITION":0}}]},)";
	json += R"({"primitives":[{"attributes":{"POSITION":0}}]},)";
	json += R"({"primitives":[{"attributes":{"POSITION":0}}]}],)";
	json += "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}],";
	json += R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],)";
	json += R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}]})";
	while (json.size() % 4 != 0) json.push_back(' ');
	while (bin.size() % 4 != 0) bin.push_back('\0');

	std::string glb;
	appendU32(glb, 0x46546C67u);
	appendU32(glb, 2u);
	appendU32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
	appendU32(glb, static_cast<uint32_t>(json.size()));
	appendU32(glb, 0x4E4F534Au);
	glb += json;
	appendU32(glb, static_cast<uint32_t>(bin.size()));
	appendU32(glb, 0x004E4942u);
	glb += bin;
	return glb;
}

/// 临时 GLB（构造写盘、析构删除；同 test_gltf_attributes）。
class TempGlb {
  public:
	explicit TempGlb(std::string_view bytes)
	: path_(std::filesystem::temp_directory_path()
			/ ("rgl_test_gltf_vis_"
				+ std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
				+ ".glb")) {
		FILE* f = std::fopen(path_.string().c_str(), "wb");
		REQUIRE(f != nullptr);
		REQUIRE(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
		std::fclose(f);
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

}  // namespace

TEST_SUITE("gltf_visibility") {

TEST_CASE("two_story 风格 extras 全量映射（含 int 数组的 inward_normal）") {
	const TempGlb file(buildVisibilityGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	REQUIRE(model->primitives.size() == 4);  // 每 mesh 一个 primitive（同 mesh 多 node 不重复展开）
	const auto& v = model->primitives[0].visibility;
	CHECK(v.hideGroup == "ceiling");
	CHECK(v.hideKind == "ceiling");
	CHECK(v.hideable);
	CHECK(v.cutawayDefaultHidden);
	CHECK_FALSE(v.lightPersists);
	REQUIRE(v.hasInwardNormal);
	CHECK(v.inwardNormal == glm::vec3(0.0f, -1.0f, 0.0f));
}

TEST_CASE("缺 extras = 全默认；extras 不是对象 = 全默认（不崩、不失败）") {
	const TempGlb file(buildVisibilityGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	const auto& none = model->primitives[2].visibility;
	CHECK(none == GltfVisibilityMeta{});  // 无 extras
	const auto& legacy = model->primitives[3].visibility;
	CHECK(legacy == GltfVisibilityMeta{});  // extras 是字符串
}

TEST_CASE("字段类型错：逐个回落默认，同节点的合法字段仍生效（light_persists）") {
	const TempGlb file(buildVisibilityGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	const auto& v = model->primitives[1].visibility;
	CHECK(v.hideGroup.empty());       // 42 不是 string
	CHECK_FALSE(v.hideable);          // "yes" 不是 bool
	CHECK_FALSE(v.hasInwardNormal);   // [1,2] 不是 3 元数组
	CHECK(v.lightPersists);           // 合法字段不受坏邻居牵连
	CHECK(v.inwardNormal == glm::vec3(0.0f));
}

TEST_CASE("同 mesh 多 node 实例化：只取首个引用 node 的 extras（已知限制）") {
	const TempGlb file(buildVisibilityGlb());
	auto model = loadGltfModel(file.pathStr());
	REQUIRE(model.has_value());
	// node 0 先于 node 3 引用 mesh 0：读 node 0 的 ceiling，而不是 node 3 的 wall_n
	CHECK(model->primitives[0].visibility.hideGroup == "ceiling");
}

}  // TEST_SUITE("gltf_visibility")

}  // namespace RGL
