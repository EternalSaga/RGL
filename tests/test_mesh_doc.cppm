module;
#include <fmt/format.h>  // parsedPropDoc 拼 Lua 字面量（modules 环境坑：不随 import 带进来）
#include <doctest/doctest.h>
#include <entt/entt.hpp>  // entt 非模块化（引擎侧同款 GMF include）
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // glm::translate/scale（哨兵铺值 + 闭式期望）
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_doc —— 网格编辑器最小 doc 的解析契约与 ECS 投影判据（rlgame）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 `parseMeshDoc` 去掉未知键 lint → 「未知键 = Error」那条红。
 *  M2 去掉 `heights.size() == width*height` → 「尺寸不符」那条红。
 *  M3 把 0 格当 scale 0 → 「空格挪到 y=-50、基向量长度 1」那条红。
 *  M4 `applyMeshDoc` 只写 world 不写 absolute → 「absolute 逐位闭式」那条红
 *     （render_list 吃 absolute；只写 world 的假绿正是本文件存在的理由）。
 *  M5 `buildMeshDocRuntime` 不按 objectSlot 排序 → 「升序绑定」那条红。
 *  M6 分组失败时静默挑第一组 → 「失败并带实际分布」那条红。
 *  M7 `cellTransform` 的 y 缩放改成 uniform h → 「足迹不随高度变（x/z 基向量 = 1）」那条红。
 *  M8 `objectSlotForDocId` 越界返回 0（而不是 Error）→ 「越界点名」那条红；返回 id 本身
 *     当槽号 → 「槽号不是下标」那条红（本夹具的槽 42/7 与 id 0/1 刻意不重合）。
 *  M9 `toLuaSource` 的 double 换成 `{:.6f}` → 「保留 double 全精度」那条红
 *     （0.123456789 → 0.123457）；漏写 spacing 一行 → 往返那条红。
 *  M10 props 非空却不查 prop_asset → 「缺池子 = 解析错误」红。
 *  M11 `readDocPropCells` 不排序 / 不去重 → 「乱序被规范化 / 重复 cell 报错」红。
 *  M12 apply 不先把全部道具槽停到地下 → 「闲置槽 y=-50」红（残留幽灵）。
 *  M13 道具位置漏掉 `+0.5*scale.y` → 「闭式 y」红。
 *  M14 超容量时先摆前 K 个再报错 → 「失败且没有任何实体被改」红（阳性锚点）。
 *  M15 `buildMeshDocRuntime` 找不到 propAsset 组时静默跳过 → 「点名实际分布」红。
 *  每条还原后重跑 -tc='editor_channel*,mesh_doc*' 全绿。
 *
 * ## 期望值出处
 * 矩阵闭式 = origin + (index+0.5)*spacing（格子中心）+ 足迹固定 1、y 放大到 h；与 unit box
 * ±0.5 配套 ⇒ 柱底 y=0。哨兵先铺后回读，保证"apply 从未生效"不可能让断言绿。
 * 内核零改动：场景只挂内核现成的 Transform / MeshRef，测试侧不依赖任何作者 id 组件。
 */
export module test_mesh_doc;

import rlstd;
import lua_config;
import vkerror;
import mesh_doc;
import mesh_doc_apply;
import editor_channel;  // ApplyReport（模块类型不可隐式带进来）
import scene_context;   // 内核组件 Transform / MeshRef

namespace RGL {
namespace {

LuaTable rootOf(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_mesh_doc");
	if (!loaded.has_value())
		FAIL("装载失败：" << source << " ⟹ " << loaded.error());
	return *loaded;
}

constexpr const char* kGood4x4 = R"(
return {
    width = 4, height = 4,
    origin_x = -2.0, origin_z = -2.0, spacing = 1.0,
    heights = {
        4, 4, 4, 4,
        3, 3, 3, 3,
        2, 2, 2, 2,
        1, 1, 1, 0,
    },
}
)";

MeshDoc goodDoc() {
	auto root = rootOf(kGood4x4);
	auto parsed = parseMeshDoc(root);
	if (!parsed.has_value())
		FAIL("kGood4x4 必须合法：" << parsed.error().message);
	return *parsed;
}

MeshDoc tinyDoc(std::initializer_list<uint32_t> heights) {
	MeshDoc doc;
	doc.width = 2;
	doc.height = 1;
	doc.originX = -1.0;
	doc.originZ = -2.0;
	doc.spacing = 2.0;
	doc.heights.assign(heights.begin(), heights.end());
	return doc;
}

/** 建一枚 primitive：Transform 铺哨兵（阳性锚点），MeshRef 带 asset/slot。 */
entt::entity addCell(entt::registry& rg, uint32_t asset, uint32_t slot) {
	const entt::entity e = rg.create();
	rg.emplace<MeshRef>(e, MeshRef{.asset = asset, .objectSlot = slot});
	auto& tf = rg.emplace<Transform>(e);
	const glm::dmat4 sentinel = glm::translate(glm::dmat4{1.0}, glm::dvec3{999.0, 999.0, 999.0});
	tf.absolute = sentinel;
	tf.world = glm::mat4(sentinel);
	tf.local = tf.world;
	REQUIRE(rg.get<Transform>(e).absolute[3].x == 999.0);  // 锚点先回读自证
	return e;
}

/** 解析一份带道具的 doc：props 以 Lua 字面量给入（测乱序规范化）。 */
MeshDoc parsedPropDoc(std::string_view propsLiteral) {
	auto root = rootOf(fmt::format(
		"return {{ width=4, height=4, origin_x=-2.0, origin_z=-2.0, spacing=1.0,\n"
		"  heights={{4,4,4,4,3,3,3,3,2,2,2,2,1,1,1,0}},\n"
		"  prop_asset=2, props={{{}}} }}", propsLiteral));
	auto parsed = parseMeshDoc(root);
	if (!parsed.has_value())
		FAIL("带道具的 doc 必须合法：" << parsed.error().message);
	return *parsed;
}

/** 建完整池子：ground(99:1) + 地形(7:16) + 道具(2:count)，道具槽带非均匀 scale 哨兵。 */
void addPropPool(entt::registry& rg, uint32_t count) {
	addCell(rg, 99u, 0u);
	for (uint32_t i = 0; i < 16u; ++i)
		addCell(rg, 7u, 16u - i);  // 逆序 slot：绑定必须按 objectSlot 升序
	for (uint32_t i = 0; i < count; ++i) {
		const entt::entity e = addCell(rg, 2u, 100u + i);
		auto& tf = rg.get<Transform>(e);
		const glm::dmat4 m = glm::scale(
			glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, -12.0, 0.0}),
			glm::dvec3{1.5, 2.0, 0.75});
		tf.absolute = m;
		tf.world = glm::mat4(m);
		tf.local = tf.world;
		REQUIRE(glm::length(glm::dvec3(tf.absolute[1])) == 2.0);  // 尺度哨兵回读自证
	}
}

}  // namespace

TEST_CASE("mesh_doc：4×4 正常解析（含空格）——字段逐项闭式、heights 索引 = row*width+col") {
	const MeshDoc doc = goodDoc();
	CHECK(doc.width == 4u);
	CHECK(doc.height == 4u);
	CHECK(doc.originX == -2.0);
	CHECK(doc.originZ == -2.0);
	CHECK(doc.spacing == 1.0);
	REQUIRE(doc.heights.size() == 16u);
	CHECK(doc.heights[0] == 4u);    // row0,col0
	CHECK(doc.heights[3] == 4u);    // row0,col3
	CHECK(doc.heights[15] == 0u);   // row3,col3 = 空格
	CHECK(doc.heights[12] == 1u);   // row3,col0
}

TEST_CASE("mesh_doc：toLuaSource 往返恒等（double 最短往返表示 + 规范格式幂等）") {
	const MeshDoc doc = goodDoc();
	const std::string text = toLuaSource(doc);
	auto parsed = parseMeshDoc(rootOf(text));
	REQUIRE(parsed.has_value());
	CHECK(*parsed == doc);            // 逐字段（含 double 按值）
	CHECK(toLuaSource(*parsed) == text);  // 同内容 → 同字节（幂等，不随调用次数漂）

	MeshDoc changed = doc;
	changed.heights[4] = 1;           // 改一格（row1,col0 原是 3）→ 文本必须变，且再往返仍等
	const std::string changedText = toLuaSource(changed);
	CHECK(changedText != text);
	auto reparsed = parseMeshDoc(rootOf(changedText));
	REQUIRE(reparsed.has_value());
	CHECK(*reparsed == changed);
}

TEST_CASE("mesh_doc：toLuaSource 保留 double 全精度（短表示，不是 %.6f 截断）") {
	MeshDoc doc;
	doc.width = 2;
	doc.height = 1;
	doc.originX = 0.1 + 0.2;   // 0.30000000000000004（%.6f 会写成 0.300000）
	doc.originZ = 0.123456789; // %.6f 会写成 0.123457
	doc.spacing = 1.6000000000000001;
	doc.heights = {2, 0};
	const std::string text = toLuaSource(doc);
	auto parsed = parseMeshDoc(rootOf(text));
	REQUIRE(parsed.has_value());
	CHECK(parsed->originX == doc.originX);  // 逐位：写 6 位小数在这里红
	CHECK(parsed->originZ == doc.originZ);
	CHECK(parsed->spacing == doc.spacing);
	CHECK(*parsed == doc);
}

TEST_CASE("mesh_doc：错误路径（未知键 / 尺寸不符 / 缺字段 / 非整数或负高度 / spacing≤0）") {
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1}, bogus=7 }
)"));
		REQUIRE(!bad.has_value());
		CHECK(bad.error().message.find("bogus") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,2,3} }
)"));
		REQUIRE(!bad.has_value());
		CHECK(bad.error().message.find("尺寸") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, heights={1} }
)"));
		REQUIRE(!bad.has_value());
		CHECK(bad.error().message.find("spacing") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, spacing=1.0, heights={-1} }
)"));
		REQUIRE(!bad.has_value());
		CHECK(bad.error().message.find("heights[0]") != std::string::npos);
	}
	CHECK(!parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, spacing=1.0, heights={1.5} }
)")).has_value());
	CHECK(!parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, spacing=0.0, heights={1} }
)")).has_value());
}

TEST_CASE("mesh_doc_apply：按 asset 分组 + objectSlot 升序建绑定（正反两例，失败带分布）") {
	{
		entt::registry rg;
		const entt::entity ground = addCell(rg, 99u, 0u);  // 不同 asset 的单实例
		const entt::entity b2 = addCell(rg, 7u, 2u);
		const entt::entity b1 = addCell(rg, 7u, 1u);
		// 创建序 b2→b1 与 slot 序相反：绑定必须按 slot 升序，不能按 registry 迭代序。
		const auto binding = buildMeshDocRuntime(rg, goodDoc());  // 16 格还差 14 枚
		REQUIRE(!binding.has_value());
		CHECK(binding.error().find("asset=7:2") != std::string::npos);
		CHECK(binding.error().find("asset=99:1") != std::string::npos);
		(void)ground; (void)b1; (void)b2;
	}
	{
		entt::registry rg;
		addCell(rg, 99u, 0u);  // ground
		for (uint32_t i = 0; i < 16u; ++i)
			addCell(rg, 7u, 16u - i);  // 故意逆序 slot
		const auto binding = buildMeshDocRuntime(rg, goodDoc());
		REQUIRE(binding.has_value());
		REQUIRE(binding->cells.size() == 16u);
		CHECK(binding->asset == 7u);
		CHECK(binding->distribution.find("asset=99:1") != std::string::npos);
		for (uint32_t id = 0; id < 16u; ++id)
			CHECK(rg.get<MeshRef>(binding->cells[id]).objectSlot == 1u + id);
	}
}

TEST_CASE("mesh_doc_apply：正常高度投影到 primitive 的 absolute/world/local（闭式 + 哨兵）") {
	entt::registry rg;
	const entt::entity e0 = addCell(rg, 7u, 0u);
	const entt::entity e1 = addCell(rg, 7u, 1u);
	MeshDocRuntime runtime;
	runtime.cells = {e0, e1};
	const ApplyReport report = applyMeshDoc(rg, tinyDoc({3u, 1u}), runtime);
	CHECK(report.ok);
	CHECK(report.failedDocId.empty());

	const auto& tf = rg.get<Transform>(e0);
	// id=0 → row0,col0；x = -1 + 0.5*2 = 0；z = -2 + 0.5*2 = -1；h=3 ⇒ 中心 y=1.5。
	CHECK(tf.absolute[3].x == 0.0);
	CHECK(tf.absolute[3].y == 1.5);
	CHECK(tf.absolute[3].z == -1.0);
	CHECK(glm::length(glm::vec3(tf.absolute[0])) == 1.0);  // 足迹不随高度变
	CHECK(glm::length(glm::vec3(tf.absolute[1])) == 3.0);  // y 基向量 = 高度
	CHECK(glm::length(glm::vec3(tf.absolute[2])) == 1.0);
	CHECK(tf.world == glm::mat4(tf.absolute));  // 派生契约
	CHECK(tf.local == tf.world);
}

TEST_CASE("mesh_doc_apply：空格挪到 y=-50 且基向量长度保持 1（不是 scale 0）") {
	entt::registry rg;
	const entt::entity e0 = addCell(rg, 7u, 0u);
	const entt::entity e1 = addCell(rg, 7u, 1u);
	MeshDocRuntime runtime;
	runtime.cells = {e0, e1};
	const ApplyReport report = applyMeshDoc(rg, tinyDoc({3u, 0u}), runtime);
	REQUIRE(report.ok);
	const auto& tf = rg.get<Transform>(e1);
	CHECK(tf.absolute[3].y == -50.0);
	CHECK(glm::length(glm::vec3(tf.absolute[0])) == 1.0);
	CHECK(glm::length(glm::vec3(tf.absolute[1])) == 1.0);
	CHECK(glm::length(glm::vec3(tf.absolute[2])) == 1.0);
	CHECK(tf.world == glm::mat4(tf.absolute));
}

TEST_CASE("mesh_doc_apply：doc id → objectSlot 映射（视图选中集的接缝；越界点名不静默给 0）") {
	entt::registry rg;
	const entt::entity e0 = addCell(rg, 7u, 42u);
	const entt::entity e1 = addCell(rg, 7u, 7u);
	MeshDocRuntime runtime;
	runtime.cells = {e0, e1};

	const auto slot1 = objectSlotForDocId(rg, runtime, 1u);
	REQUIRE(slot1.has_value());
	CHECK(*slot1 == 7u);  // 绑定下标 1 → e1 的槽，不是 1（槽号不是下标）

	const auto out = objectSlotForDocId(rg, runtime, 2u);
	REQUIRE(!out.has_value());
	CHECK(out.error().find("id=2") != std::string::npos);
}

TEST_CASE("mesh_doc_apply：绑定数不符失败并点名（不静默跳过）") {
	entt::registry rg;
	const entt::entity e0 = addCell(rg, 7u, 0u);
	MeshDocRuntime runtime;
	runtime.cells = {e0};  // doc 有 2 格，id=1 找不到对应实例
	const ApplyReport report = applyMeshDoc(rg, tinyDoc({1u, 1u}), runtime);
	CHECK(!report.ok);
	CHECK(report.failedDocId.find("1") != std::string::npos);
	CHECK(!report.reason.empty());
}

TEST_CASE("mesh_doc：道具字段解析（缺省 / 合法 / 乱序规范化 / 缺池 / 重复 / 越界 / 非整数 / 错类型）") {
	{
		const MeshDoc doc = goodDoc();
		CHECK(!doc.propAsset.has_value());
		CHECK(doc.props.empty());
	}
	{
		const MeshDoc doc = parsedPropDoc("12, 5, 10");
		REQUIRE(doc.propAsset.has_value());
		CHECK(*doc.propAsset == 2u);
		CHECK(doc.props == std::vector<uint32_t>{5u, 10u, 12u});  // 乱序被规范化
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=1, height=1, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1}, props={0} }
)"));
		REQUIRE(!bad.has_value());  // M10：props 非空却缺 prop_asset
		CHECK(bad.error().message.find("prop_asset") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}, prop_asset=2, props={5,5} }
)"));
		REQUIRE(!bad.has_value());  // M11：重复 cell
		CHECK(bad.error().message.find("重复") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}, prop_asset=2, props={16} }
)"));
		REQUIRE(!bad.has_value());  // 越界（cell == width*height）
		CHECK(bad.error().message.find("越界") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}, prop_asset=2, props={1.5} }
)"));
		REQUIRE(!bad.has_value());  // 非整数
		CHECK(bad.error().message.find("props[0]") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}, prop_asset="x", props={5} }
)"));
		REQUIRE(!bad.has_value());  // prop_asset 类型错不静默当缺省
		CHECK(bad.error().message.find("prop_asset") != std::string::npos);
	}
	{
		const auto bad = parseMeshDoc(rootOf(R"(
return { width=4, height=4, origin_x=0.0, origin_z=0.0, spacing=1.0,
         heights={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}, prop_asset=2, props=1 }
)"));
		REQUIRE(!bad.has_value());  // props 不是数组
		CHECK(bad.error().message.find("数组") != std::string::npos);
	}
	{
		const MeshDoc doc = parsedPropDoc("");  // prop_asset 有值、props 空 = 合法
		REQUIRE(doc.propAsset.has_value());
		CHECK(doc.props.empty());
	}
}

TEST_CASE("mesh_doc：道具字段 toLuaSource 往返恒等 + 同内容逐字节相同") {
	const MeshDoc doc = parsedPropDoc("12, 5, 10");
	const std::string text = toLuaSource(doc);
	CHECK(text.find("prop_asset = 2,") != std::string::npos);
	CHECK(text.find("props = {5, 10, 12},") != std::string::npos);
	const auto parsed = parseMeshDoc(rootOf(text));
	REQUIRE(parsed.has_value());
	CHECK(*parsed == doc);
	CHECK(toLuaSource(*parsed) == text);  // 规范格式，同内容逐字节相同
	const MeshDoc noProps = goodDoc();
	CHECK(toLuaSource(noProps).find("prop_asset") == std::string::npos);
}

TEST_CASE("mesh_doc_apply：道具按 props 升序放前 K 槽，其余停 y=-50（闭式位置 + 保留 scale）") {
	entt::registry rg;
	addPropPool(rg, 20u);
	const MeshDoc doc = parsedPropDoc("12, 5, 10");  // 解析已规范化为 5,10,12
	const auto bound = buildMeshDocRuntime(rg, doc);
	REQUIRE(bound.has_value());
	REQUIRE(bound->propSlots.size() == 20u);
	const ApplyReport report = applyMeshDoc(rg, doc, *bound);
	REQUIRE(report.ok);
	// cell5=(1,1) h3 → (-0.5, 3+1, -0.5)；cell10=(2,2) h2 → (0.5, 3, 0.5)；
	// cell12=(3,0) h1 → (-1.5, 2, 1.5)。半高 = 0.5*scale.y = 1.0。
	const double expected[3][3] = {{-0.5, 4.0, -0.5}, {0.5, 3.0, 0.5}, {-1.5, 2.0, 1.5}};
	for (size_t i = 0; i < 3; ++i) {
		const auto& tf = rg.get<Transform>(bound->propSlots[i]);
		CHECK(tf.absolute[3].x == expected[i][0]);  // M13：漏半高在这里红（y）
		CHECK(tf.absolute[3].y == expected[i][1]);
		CHECK(tf.absolute[3].z == expected[i][2]);
		CHECK(glm::length(glm::dvec3(tf.absolute[0])) == 1.5);  // 保留场景 scale
		CHECK(glm::length(glm::dvec3(tf.absolute[1])) == 2.0);
		CHECK(glm::length(glm::dvec3(tf.absolute[2])) == 0.75);
		CHECK(tf.world == glm::mat4(tf.absolute));
	}
	for (size_t i = 3; i < 20; ++i) {  // M12：不先全停 → 闲置槽残留旧位置，红
		const auto& tf = rg.get<Transform>(bound->propSlots[i]);
		CHECK(tf.absolute[3].x == -1.5);
		CHECK(tf.absolute[3].y == -50.0);
		CHECK(tf.absolute[3].z == -1.5);
	}
}

TEST_CASE("mesh_doc_apply：道具超容量 = 失败且没有任何实体被改（阳性锚点先记录）") {
	entt::registry rg;
	const entt::entity t0 = addCell(rg, 7u, 0u);
	const entt::entity t1 = addCell(rg, 7u, 1u);
	const entt::entity p0 = addCell(rg, 2u, 100u);  // 道具池容量 = 1
	MeshDoc doc = tinyDoc({1u, 1u});
	doc.propAsset = 2u;
	doc.props = {0u, 1u};  // 2 > 1
	MeshDocRuntime runtime;
	runtime.cells = {t0, t1};
	runtime.propAsset = 2u;
	runtime.propSlots = {p0};
	runtime.propScales = {glm::dvec3{1.0, 1.0, 1.0}};
	std::vector<glm::dmat4> before;
	for (const entt::entity e : runtime.cells)
		before.push_back(rg.get<Transform>(e).absolute);
	for (const entt::entity e : runtime.propSlots)
		before.push_back(rg.get<Transform>(e).absolute);
	const ApplyReport report = applyMeshDoc(rg, doc, runtime);
	REQUIRE(!report.ok);  // M14：先摆前 1 个再报错 → 这里或下面的逐位比较红
	CHECK(report.reason.find("超过池子容量") != std::string::npos);
	size_t k = 0;
	for (const entt::entity e : runtime.cells)
		CHECK(rg.get<Transform>(e).absolute == before[k++]);
	for (const entt::entity e : runtime.propSlots)
		CHECK(rg.get<Transform>(e).absolute == before[k++]);
}

TEST_CASE("mesh_doc_apply：道具池 asset 找不到 = 绑定失败并点名实际分布") {
	entt::registry rg;
	addPropPool(rg, 20u);
	MeshDoc doc = goodDoc();
	doc.propAsset = 42u;  // 场景里没有这个 asset
	doc.props = {5u};
	const auto bound = buildMeshDocRuntime(rg, doc);
	REQUIRE(!bound.has_value());  // M15：静默跳过道具绑定 → 这里红
	CHECK(bound.error().find("asset=42") != std::string::npos);
	CHECK(bound.error().find("asset=2:20") != std::string::npos);
	CHECK(bound.error().find("asset=7:16") != std::string::npos);
}

}  // namespace RGL
