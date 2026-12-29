module;
#include <doctest/doctest.h>
#include <array>             // std::array（modules 下不从 import 带进来）
#include <cmath>             // std::abs / std::isfinite
#include <initializer_list>  // 花括号列表（modules 环境坑）
#include <set>
#include <sstream>
#include <string>
#include <vector>

/**
 * test_animation_asset —— 骨骼动画 A 批（docs/骨骼动画_plan.md §3 A）的机器判据。
 *
 * 被测 = gltf_skin（纯函数）+ gltf_loader::loadGltfModel（tinygltf 解析）。
 * 本批没有渲染消费者，所以判据全是**离线值**：骨架/动画/平行 joints+weights 的读数，
 * 以及缺 NORMAL 的面积加权补法线。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *   - synthesizeVertexNormals 改成"展开后按面累加"（共享顶点得面法线）→ 阳性锚第二条红；
 *     该用例同时**独立算出展开版结果并断言两者不相等**，夹具可分辨性自证。
 *   - 只在 NORMAL 缺失时补 → "带 NORMAL 不覆盖"用例红（改成无条件补即红）。
 *   - 权重归一去掉最大项修正 / 零和不失败 / joint 越界不失败 → 反向用例红。
 *   - skinIndex 不校验 / JOINTS_1 不拒绝 → GLB 结构反向用例红。
 *   - Fox.glb 换成 LFS 指针文本 → LFS 用例红并打印取回命令。
 *   - **把 parseAnimationChannel 的未知 path/插值 skip 分支改回 unexpected（整体失败）**
 *     → "兼容性阳性锚"用例必须红（实测红行与回滚 sha 见交付报告）。
 *
 * 变异必须显式建 kdx_tests 目标（tests/ 是 EXCLUDE_FROM_ALL），取构建 RC 后再读输出。
 */
export module test_animation_asset;
import kdxglm;

import kdxstd;
import kdxxjson;   // 夹具 JSON 构造（债-230：禁止手拼文档字面量）
import file_io;
import test_support;
import gltf_loader;

namespace Knodax {
namespace {

namespace fs = std::filesystem;

/** 仅用于读数打印（不参与断言；断言用 name set / duration>0 独立钉）。 */
std::string clipNameList(const std::set<std::string>& names) {
	std::string s;
	for (const auto& n : names) { if (!s.empty()) s += ","; s += n; }
	return s;
}
std::string clipDurationList(const std::vector<AnimationClip>& clips) {
	std::string s;
	for (const auto& c : clips) { if (!s.empty()) s += ","; s += std::to_string(c.duration); }
	return s;
}

void expectVecNear(const glm::vec3& a, const glm::vec3& b, float eps = 1e-5f) {
	INFO("got (" << a.x << ", " << a.y << ", " << a.z << ") want (" <<
		b.x << ", " << b.y << ", " << b.z << ")");
	CHECK(std::abs(a.x - b.x) < eps);
	CHECK(std::abs(a.y - b.y) < eps);
	CHECK(std::abs(a.z - b.z) < eps);
}

void appendU32(std::string& out, uint32_t v) {
	for (int k = 0; k < 4; ++k) out.push_back(static_cast<char>((v >> (8 * k)) & 0xFF));
}
void appendU16(std::string& out, uint16_t v) {
	for (int k = 0; k < 2; ++k) out.push_back(static_cast<char>((v >> (8 * k)) & 0xFF));
}
void appendF32(std::string& out, float f) {
	uint32_t u;
	std::memcpy(&u, &f, 4);
	appendU32(out, u);
}

/** GLB 容器拼装（JSON 0x20 补齐 / BIN 0x00 补齐）。 */
std::string glbFromParts(std::string json, std::string bin) {
	while (json.size() % 4 != 0) json.push_back(' ');
	while (bin.size() % 4 != 0) bin.push_back('\0');
	std::string glb;
	appendU32(glb, 0x46546C67u);  // "glTF"
	appendU32(glb, 2u);
	appendU32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
	appendU32(glb, static_cast<uint32_t>(json.size()));
	appendU32(glb, 0x4E4F534Au);  // "JSON"
	glb += json;
	appendU32(glb, static_cast<uint32_t>(bin.size()));
	appendU32(glb, 0x004E4942u);  // "BIN\0"
	glb += bin;
	return glb;
}

/** 临时 GLB（构造写盘、析构删除；steady_clock 后缀 = 同机并行互不踩踏）。 */
class TempGlb {
  public:
	explicit TempGlb(const std::string& bytes)
	: path_(fs::temp_directory_path() / ("kdx_test_anim_" +
		std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".glb")) {
		// GLB 是**二进制**容器（JSON chunk 里可能有 NUL 之外的任意字节）：走 writeBytes 的字节口径。
		REQUIRE(Knodax::file_io::writeBytes(path_, std::as_bytes(std::span{bytes})));
	}
	TempGlb(const TempGlb&) = delete;
	TempGlb& operator=(const TempGlb&) = delete;
	~TempGlb() { std::error_code ec; fs::remove(path_, ec); }
	std::string path() const { return path_.string(); }
  private:
	fs::path path_;
};

/** 单三角形 GLB（3 源顶点、非索引）；withNormal=false 走 A 批补法线路径。 */
std::string triangleGlb(bool withNormal) {
	const glm::vec3 p[3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	std::string bin;
	for (const auto& v : p) for (int k = 0; k < 3; ++k) appendF32(bin, v[k]);
	if (withNormal)
		for (int i = 0; i < 3; ++i)
			for (int k = 0; k < 3; ++k) appendF32(bin, k == 2 ? 1.0f : 0.0f);
	// 夹具一律 nlohmann 构造（手拼 JSON 文档已被 source_checks 禁：债-230 / 风格检查 §27）。
	nlohmann::json bufferViews = nlohmann::json::array();
	nlohmann::json accessors = nlohmann::json::array();
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}});
	accessors.push_back({{"bufferView", 0}, {"componentType", 5126}, {"count", 3},
		{"type", "VEC3"}});
	nlohmann::json attributes = {{"POSITION", 0}};
	if (withNormal) {
		bufferViews.push_back({{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 36}});
		accessors.push_back({{"bufferView", 1}, {"componentType", 5126}, {"count", 3},
			{"type", "VEC3"}});
		attributes["NORMAL"] = 1;
	}
	const nlohmann::json doc = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}}})},
		{"meshes", nlohmann::json::array({{{"primitives", nlohmann::json::array({
			{{"attributes", attributes}}})}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", std::move(bufferViews)},
		{"accessors", std::move(accessors)},
	};
	std::string json = doc.dump();
	return glbFromParts(json, bin);
}

/**
 * 最小蒙皮 GLB：1 joint / 3 顶点 / 1 skin（identity IBM）。
 * @param skinIndex 节点引用的 skin（=5 → 不存在）
 * @param jointValue JOINTS_0 分量（≥1 → 越界）
 * @param zeroWeights WEIGHTS_0 全 0（→ 和为零）
 * @param extraJoints1 加一条 JOINTS_1（→ >4 influences）
 */
std::string skinnedGlb(int skinIndex, uint16_t jointValue, bool zeroWeights, bool extraJoints1) {
	std::string bin;
	const glm::vec3 p[3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	for (const auto& v : p) for (int k = 0; k < 3; ++k) appendF32(bin, v[k]);         // off 0, len 36
	for (int i = 0; i < 3; ++i) for (int k = 0; k < 4; ++k)
		appendU16(bin, jointValue);                                                     // off 36, len 24
	for (int i = 0; i < 3; ++i) for (int k = 0; k < 4; ++k)
		appendF32(bin, zeroWeights ? 0.0f : 0.25f);                                     // off 60, len 48
	const size_t ibmOff = extraJoints1 ? 132 : 108;
	if (extraJoints1)
		for (int i = 0; i < 3; ++i) for (int k = 0; k < 4; ++k) appendU16(bin, 0);       // off 108, len 24
	const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
	for (float f : identity) appendF32(bin, f);                                          // off ibmOff, len 64

	// 夹具一律 nlohmann 构造（债-230）：字段值与旧手拼版逐字段相同，索引/偏移随参数变。
	nlohmann::json attributes = {{"POSITION", 0}, {"JOINTS_0", 1}, {"WEIGHTS_0", 2}};
	if (extraJoints1)
		attributes["JOINTS_1"] = 3;
	nlohmann::json bufferViews = nlohmann::json::array();
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}});
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 24}});
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", 60}, {"byteLength", 48}});
	if (extraJoints1)
		bufferViews.push_back({{"buffer", 0}, {"byteOffset", 108}, {"byteLength", 24}});
	bufferViews.push_back({{"buffer", 0}, {"byteOffset", ibmOff}, {"byteLength", 64}});
	nlohmann::json accessors = nlohmann::json::array();
	accessors.push_back({{"bufferView", 0}, {"componentType", 5126}, {"count", 3},
		{"type", "VEC3"}});
	accessors.push_back({{"bufferView", 1}, {"componentType", 5123}, {"count", 3},
		{"type", "VEC4"}});
	accessors.push_back({{"bufferView", 2}, {"componentType", 5126}, {"count", 3},
		{"type", "VEC4"}});
	if (extraJoints1)
		accessors.push_back({{"bufferView", 3}, {"componentType", 5123}, {"count", 3},
			{"type", "VEC4"}});
	accessors.push_back({{"bufferView", extraJoints1 ? 4 : 3}, {"componentType", 5126},
		{"count", 1}, {"type", "MAT4"}});
	const nlohmann::json doc = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}, {"skin", skinIndex}}})},
		{"meshes", nlohmann::json::array({{{"primitives", nlohmann::json::array({
			{{"attributes", attributes}}})}}})},
		{"skins", nlohmann::json::array({{{"joints", nlohmann::json::array({0})},
			{"inverseBindMatrices", extraJoints1 ? 4 : 3}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", std::move(bufferViews)},
		{"accessors", std::move(accessors)},
	};
	std::string json = doc.dump();
	return glbFromParts(json, bin);
}

/**
 * 带一段动画的最小 GLB（1 mesh / 1 node / POSITION 单属性）。
 * @param path 被跳过通道的 target.path（"weights" / "pointer" / 合法值）
 * @param interp 被跳过通道所用 sampler 的 interpolation（"BOGUS" → 未知插值）
 * @param withValidChannel 额外加一条合法 translation 通道（验"空 clip 才丢"的反向半边）
 */
std::string animGlb(const std::string& path, const std::string& interp, bool withValidChannel) {
	std::string bin;
	const glm::vec3 p[3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
	for (const auto& v : p) for (int k = 0; k < 3; ++k) appendF32(bin, v[k]);          // 0..36
	for (float f : {0.0f, 1.0f}) appendF32(bin, f);                                    // 36..44 input
	for (float f : {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f}) appendF32(bin, f);             // 44..68 out0
	for (float f : {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f}) appendF32(bin, f);             // 68..92 out1

	// 夹具一律 nlohmann 构造（债-230）：两条 sampler + 一到两条 channel，
	// 被跳过的通道由参数给定 path / interpolation（"BOGUS" 走未知插值那一支）。
	nlohmann::json samplers = nlohmann::json::array();
	samplers.push_back({{"input", 1}, {"output", 2}, {"interpolation", "LINEAR"}});
	samplers.push_back({{"input", 1}, {"output", 3}, {"interpolation", interp}});
	nlohmann::json channels = nlohmann::json::array();
	channels.push_back({{"sampler", 1}, {"target", {{"node", 0}, {"path", path}}}});
	if (withValidChannel)
		channels.push_back({{"sampler", 0}, {"target", {{"node", 0}, {"path", "translation"}}}});
	const nlohmann::json doc = {
		{"asset", {{"version", "2.0"}}},
		{"scene", 0},
		{"scenes", nlohmann::json::array({{{"nodes", nlohmann::json::array({0})}}})},
		{"nodes", nlohmann::json::array({{{"mesh", 0}}})},
		{"meshes", nlohmann::json::array({{{"primitives", nlohmann::json::array({
			{{"attributes", {{"POSITION", 0}}}}})}}})},
		{"animations", nlohmann::json::array({{{"name", "AnimUnderTest"},
			{"samplers", std::move(samplers)},
			{"channels", std::move(channels)}}})},
		{"buffers", nlohmann::json::array({{{"byteLength", bin.size()}}})},
		{"bufferViews", nlohmann::json::array({
			{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}},
			{{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 8}},
			{{"buffer", 0}, {"byteOffset", 44}, {"byteLength", 24}},
			{{"buffer", 0}, {"byteOffset", 68}, {"byteLength", 24}},
		})},
		{"accessors", nlohmann::json::array({
			{{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}},
			{{"bufferView", 1}, {"componentType", 5126}, {"count", 2}, {"type", "SCALAR"}},
			{{"bufferView", 2}, {"componentType", 5126}, {"count", 2}, {"type", "VEC3"}},
			{{"bufferView", 3}, {"componentType", 5126}, {"count", 2}, {"type", "VEC3"}},
		})},
	};
	std::string json = doc.dump();
	return glbFromParts(json, bin);
}

}  // namespace

TEST_SUITE("animation_asset") {

TEST_CASE("补法线阳性锚：共享边两三角形的法线 = 面积加权平均（按源顶点累加，非面法线）") {
	// 4 源顶点 / 2 三角形共享边 (v1,v2)。两三角形**不共面**，才能区分"面积加权平均"与"面法线"。
	const std::vector<glm::vec3> pos = {{0,0,0}, {1,0,0}, {0,1,1}, {-1,1,0}};
	const std::vector<uint32_t> idx = {0, 1, 2, 1, 3, 2};
	const auto out = synthesizeVertexNormals(pos, idx);
	REQUIRE(out.normals.size() == 4);
	CHECK(out.degenerateCount == 0);

	const glm::vec3 crossA = glm::cross(pos[1] - pos[0], pos[2] - pos[0]);  // (0,-1,1)
	const glm::vec3 crossB = glm::cross(pos[3] - pos[1], pos[2] - pos[1]);  // (1,2,-1)
	expectVecNear(out.normals[0], glm::normalize(crossA));  // 孤立：面 A 法线
	expectVecNear(out.normals[3], glm::normalize(crossB));  // 孤立：面 B 法线
	expectVecNear(out.normals[1], glm::normalize(crossA + crossB));  // 共享：面积加权
	expectVecNear(out.normals[2], glm::normalize(crossA + crossB));

	// 🔴 反向用例（夹具可分辨性自证）：若实现改成"展开后原地累加单位面法线"，共享顶点
	// 会得 normalize(nA+nB) ≈ (0.790, 0.212, 0.578)，与期望 (0.707, 0.707, 0) 相差 >0.3。
	// 期望值在此**独立现算**，不取自被测函数；这条断言把"变异必红"钉成机器事实。
	const glm::vec3 expandedModel = glm::normalize(glm::normalize(crossA) + glm::normalize(crossB));
	const float modelGap = glm::length(expandedModel - glm::normalize(crossA + crossB));
	MESSAGE("[读数] 共享顶点法线 = (" << out.normals[1].x << ", " << out.normals[1].y << ", "
		<< out.normals[1].z << ")；面法线模型 = (" << expandedModel.x << ", " << expandedModel.y
		<< ", " << expandedModel.z << ")；两模型差 = " << modelGap
		<< "，退化计数 = " << out.degenerateCount);
	CHECK(modelGap > 0.3f);
	CHECK(glm::length(out.normals[1] - expandedModel) > 0.3f);
}

TEST_CASE("补法线退化回退：零面积三角形不产 NaN，回落到确定单位向量并计数") {
	const std::vector<glm::vec3> pos = {{0,0,0}, {0,0,0}, {1,0,0}, {0,1,0}};
	const std::vector<uint32_t> idx = {0, 1, 2, 0, 3, 2};  // 三角形 0 退化
	const auto out = synthesizeVertexNormals(pos, idx);
	REQUIRE(out.normals.size() == 4);
	CHECK(out.degenerateCount >= 2u);  // 退化三角形 + 只被它引用的顶点 v1
	for (const auto& n : out.normals) {
		CHECK(std::isfinite(n.x)); CHECK(std::isfinite(n.y)); CHECK(std::isfinite(n.z));
	}
	expectVecNear(out.normals[1], glm::vec3(0.0f, 0.0f, 1.0f));  // 确定回落，不是 NaN
}

TEST_CASE("GLB 缺 NORMAL → loader 补法线；带 NORMAL → 原样保留（只在缺失时触发）") {
	const TempGlb missing(triangleGlb(false));
	auto m = loadGltfModel(missing.path());
	REQUIRE(m.has_value());
	REQUIRE(m->primitives.size() == 1);
	const auto& v = m->primitives[0].vertices;
	REQUIRE(v.size() == 3);
	const glm::vec3 faceN = glm::normalize(glm::cross(glm::vec3(1,0,0), glm::vec3(0,1,0)));
	for (const auto& vert : v) expectVecNear(vert.normal, faceN);

	const TempGlb provided(triangleGlb(true));
	auto m2 = loadGltfModel(provided.path());
	REQUIRE(m2.has_value());
	REQUIRE(m2->primitives[0].vertices.size() == 3);
	for (const auto& vert : m2->primitives[0].vertices)
		expectVecNear(vert.normal, glm::vec3(0.0f, 0.0f, 1.0f));  // 现有 NORMAL 没被覆盖
}

TEST_CASE("兼容性阳性锚：未知 path（weights / pointer）只跳过该通道，整份资产照常加载") {
	for (const char* path : {"weights", "pointer"}) {
		const TempGlb file(animGlb(path, "LINEAR", false));
		auto m = loadGltfModel(file.path());
		REQUIRE_MESSAGE(m.has_value(), "path=" << std::string(path) << " 的通道不该把整份资产判失败");
		CHECK(m->animations.empty());            // 整段被跳空 → clip 丢掉
		CHECK(m->skippedAnimationChannels == 1); // 可断言计数（warn 也逐条点名 path/node）
		CHECK(m->droppedAnimationClips == 1);
		MESSAGE("[读数] path='" << std::string(path) << "': load=OK animations=" << m->animations.size()
			<< " skippedChannels=" << m->skippedAnimationChannels
			<< " droppedClips=" << m->droppedAnimationClips);
	}
}

TEST_CASE("兼容性反向半边：未知插值同样跳过；混有合法通道时 clip 保留（空才丢）") {
	{	// 未知插值串：与未知 path 同口径
		const TempGlb file(animGlb("translation", "BOGUS", false));
		auto m = loadGltfModel(file.path());
		REQUIRE(m.has_value());
		CHECK(m->animations.empty());
		CHECK(m->skippedAnimationChannels == 1);
		CHECK(m->droppedAnimationClips == 1);
		MESSAGE("[读数] interpolation='BOGUS': load=OK animations=" << m->animations.size()
			<< " skippedChannels=" << m->skippedAnimationChannels
			<< " droppedClips=" << m->droppedAnimationClips);
	}
	{	// 一条未知 path + 一条合法 translation：clip 必须保留，且只跳一条
		const TempGlb file(animGlb("weights", "LINEAR", true));
		auto m = loadGltfModel(file.path());
		REQUIRE(m.has_value());
		REQUIRE(m->animations.size() == 1);
		CHECK(m->animations[0].channels.size() == 1);
		CHECK(m->skippedAnimationChannels == 1);
		CHECK(m->droppedAnimationClips == 0);
		MESSAGE("[读数] 混合通道: load=OK clips=" << m->animations.size()
			<< " retainedChannels=" << m->animations[0].channels.size()
			<< " skippedChannels=" << m->skippedAnimationChannels
			<< " droppedClips=" << m->droppedAnimationClips);
	}
}

TEST_CASE("Fox 真实资产：24 joints / 3 clips / 1728 顶点平行 joints+weights（LFS 指针先检测）") {
	const fs::path path("assets/Fox.glb");
	REQUIRE_MESSAGE(fs::is_regular_file(path),
		"找不到 assets/Fox.glb——just test 的 CWD 必须是仓库根；缺文件先 git lfs pull --include assets/Fox.glb");
	std::string head(40, '\0');
	Knodax::file_io::Reader raw{path};
	head.resize(raw.readSome(std::as_writable_bytes(std::span{head})));
	REQUIRE_MESSAGE(head.rfind("version https://git-lfs", 0) != 0,
		"assets/Fox.glb 还是 LFS 指针文本（对象没拉下来）：git lfs pull --include assets/Fox.glb");

	auto model = loadGltfModel(path.string());
	REQUIRE_MESSAGE(model.has_value(), "Fox.glb 加载失败（LFS 指针未拉或 loader 回归）");

	REQUIRE(model->skeletons.size() == 1);
	const auto& skel = model->skeletons[0];
	CHECK(skel.joints.size() == 24);
	CHECK(skel.skeletonRootNode == 2);
	for (const auto& j : skel.joints)
		for (int k = 0; k < 4; ++k)
			for (int c = 0; c < 4; ++c) CHECK(std::isfinite(j.inverseBind[k][c]));

	REQUIRE(model->animations.size() == 3);
	CHECK(model->skippedAnimationChannels == 0);  // 负向锚：防止实现变成"逢通道就跳"
	CHECK(model->droppedAnimationClips == 0);
	std::set<std::string> names;
	for (const auto& clip : model->animations) {
		names.insert(clip.name);
		CHECK(clip.duration > 0.0f);
		CHECK(clip.channels.size() == 21);
		for (const auto& ch : clip.channels) {
			CHECK(ch.node >= 0); CHECK(ch.node < 26);
			REQUIRE(ch.times.size() >= 2);
			CHECK(ch.values.size() == ch.times.size());  // Fox 全 LINEAR，非 CUBICSPLINE
			for (size_t i = 1; i < ch.times.size(); ++i) CHECK(ch.times[i] >= ch.times[i - 1]);
		}
	}
	CHECK(names == std::set<std::string>({"Survey", "Walk", "Run"}));
	MESSAGE("[读数] Fox: nodes=" << model->nodes.parents.size()
		<< " skeletons=" << model->skeletons.size()
		<< " joints=" << skel.joints.size()
		<< " skeletonRootNode=" << skel.skeletonRootNode
		<< " clips=" << model->animations.size()
		<< " clipNames={" << clipNameList(names) << "}"
		<< " channels/clip=21"
		<< " durations={" << clipDurationList(model->animations) << "}"
		<< " skippedChannels=" << model->skippedAnimationChannels
		<< " droppedClips=" << model->droppedAnimationClips);

	REQUIRE(model->primitives.size() == 1);
	const auto& prim = model->primitives[0];
	CHECK(prim.skinIndex == 0);
	CHECK(prim.vertices.size() == 1728);
	CHECK(prim.triangleCount == 576);
	CHECK(prim.joints.size() == prim.vertices.size());
	CHECK(prim.weights.size() == prim.vertices.size());
	CHECK(model->nodes.parents.size() == 26);
	uint32_t maxJoint = 0, badWeightSum = 0, nonFiniteNormals = 0;
	float minNLen = 1e9f, maxNLen = 0.0f;
	for (size_t i = 0; i < prim.vertices.size(); ++i) {
		uint32_t sum = 0;
		for (int k = 0; k < 4; ++k) {
			CHECK(prim.joints[i][k] < 24);
			maxJoint = std::max(maxJoint, static_cast<uint32_t>(prim.joints[i][k]));
			sum += prim.weights[i][k];
		}
		if (sum != 65535u) ++badWeightSum;
		const auto& n = prim.vertices[i].normal;
		if (!std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z)) ++nonFiniteNormals;
		minNLen = std::min(minNLen, glm::length(n));
		maxNLen = std::max(maxNLen, glm::length(n));
		CHECK(std::abs(glm::length(n) - 1.0f) < 1e-4f);
	}
	MESSAGE("[读数] Fox primitive: vertices=" << prim.vertices.size()
		<< " triangles=" << prim.triangleCount
		<< " joints/weights 数组各=" << prim.joints.size() << "/" << prim.weights.size()
		<< " skinIndex=" << prim.skinIndex
		<< " 权重和!=65535 的顶点数=" << badWeightSum
		<< " 最大 jointIndex=" << maxJoint
		<< " 法线长度范围=[" << minNLen << ", " << maxNLen << "]"
		<< " 非有限法线数=" << nonFiniteNormals);
	CHECK(badWeightSum == 0u);
	CHECK(nonFiniteNormals == 0u);
}

TEST_CASE("反向用例：纯函数畸形输入必须点名失败（零权重 / 关节越界 / 负值）") {
	const std::array<uint32_t, 4> okJ{{0, 1, 2, 3}};
	const std::array<double, 4> okW{{0.25, 0.25, 0.25, 0.25}};
	auto good = decodeSkinVertex(okJ, okW, 24);
	REQUIRE(good.has_value());
	uint32_t sum = 0;
	for (int k = 0; k < 4; ++k) sum += good->weights[k];
	CHECK(sum == 65535u);  // 正半：四项和恰 65535

	const std::array<uint32_t, 4> badJ{{0, 24, 2, 3}};  // 24 == jointCount → 越界
	auto jErr = decodeSkinVertex(badJ, okW, 24);
	CHECK_FALSE(jErr.has_value());
	CHECK(jErr.error().find("joint index") != std::string::npos);

	const std::array<double, 4> zeroW{{0.0, 0.0, 0.0, 0.0}};
	auto wErr = decodeSkinVertex(okJ, zeroW, 24);
	CHECK_FALSE(wErr.has_value());
	CHECK(wErr.error().find("sum to zero") != std::string::npos);

	const std::array<double, 4> negW{{0.5, -0.5, 1.0, 0.0}};
	CHECK_FALSE(decodeSkinVertex(okJ, negW, 24).has_value());
}

TEST_CASE("反向用例：GLB 结构畸形（无效 skin / JOINTS_1 / 越界关节 / 零权重）整体失败") {
	{   // 合法最小蒙皮 GLB：正半锚点（否则"逢 GLB 必失败"也全绿）
		const TempGlb file(skinnedGlb(0, 0, false, false));
		auto m = loadGltfModel(file.path());
		REQUIRE(m.has_value());
		CHECK(m->skeletons.size() == 1);
		CHECK(m->primitives[0].skinIndex == 0);
		CHECK(m->primitives[0].joints.size() == 3);
	}
	{   // 引用不存在的 skin
		const TempGlb file(skinnedGlb(5, 0, false, false));
		CHECK_FALSE(loadGltfModel(file.path()).has_value());
	}
	{   // >4 influences
		const TempGlb file(skinnedGlb(0, 0, false, true));
		auto m = loadGltfModel(file.path());
		CHECK_FALSE(m.has_value());
		CHECK(m.error().message.find(">4 influences") != std::string::npos);
	}
	{   // joint 越界
		const TempGlb file(skinnedGlb(0, 9, false, false));
		CHECK_FALSE(loadGltfModel(file.path()).has_value());
	}
	{   // 权重全 0
		const TempGlb file(skinnedGlb(0, 0, true, false));
		auto m = loadGltfModel(file.path());
		CHECK_FALSE(m.has_value());
		CHECK(m.error().message.find("sum to zero") != std::string::npos);
	}
}

}  // TEST_SUITE("animation_asset")

}  // namespace Knodax
