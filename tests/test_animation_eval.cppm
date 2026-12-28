module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>             // std::cos / std::sin（闭式旋转矩阵的独立来源）
#include <cstring>           // std::memcmp（确定性逐位比较）
#include <initializer_list>  // 花括号列表（modules 环境坑：只 include doctest 不够）

/**
 * test_animation_eval —— 骨骼动画 B 批前置：动画求值纯函数的机器判据。
 *
 * 被测 = kdx/base/animation.cppm（restPose / wrapTime / applyClip / composeJointPalette）。
 * 全部输入 = 合成骨架 + 合成 clip（不依赖 Fox / GLB / tinygltf）；期望值来自**闭式解**
 * （手写的 rotZ / translate 矩阵与四元数三角值），不抄被测实现。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *   - `world·inverseBind` 换成 `inverseBind·world` → 「单关节 90°」红：inverseBind 是
 *     restWorld 的逆，动画后两者不再可交换，错序 matrix 带非零平移列（夹具已自证可分辨）。
 *   - slerp 换成长弧 / 朴素 lerp → 「slerp 最短路径」红：短弧 rotZ(-45°) 与长弧 rotZ(+135°)
 *     差 1.4+，夹具先自证两值可分辨再断言。
 *   - 旋转插值当线性分量平均 / STEP 取右端点 → 采样用例红。
 *   - 未覆盖 path 不保留 rest → 「保留 rest TRS」红。
 *   - CUBICSPLINE 静默当 LINEAR → CUBICSPLINE 用例红（必须返回点名通道的 error）。
 *   - 父链递归不记忆化 / 成环不查 → 环用例红（不 UB，返回错误串）。
 *   - 「全部节点重建」改回「只重建 touched」→ 「跨 clip 状态泄漏」红：clipA 动过的 node0
 *     在 clipB（只动 node1）后必须回到 restLocal，否则卡在上一段姿态。
 *   - `quatXyzw` 去掉归一化 → 「非单位四元数」红：GLM slerp/mat4_cast 假设单位输入；
 *     实测本例 dot>1 走的是近平行 lerp 分支（不是 acos NaN），返回的非单位四元数被
 *     mat4_cast 放成"列长≠1"的缩放矩阵（列长偏 0.216、m00=0.75）。用例钉有限性、
 *     旋转块单位正交与 45° 闭式，两种失效形态都抓得住。
 *
 * 变异必须显式建 kdx_tests 目标（tests/ 是 EXCLUDE_FROM_ALL），取构建 RC 后再读输出。
 */
export module test_animation_eval;

import kdxstd;
import test_support;
import animation;

namespace Knodax {
namespace {

constexpr float kEps = 1e-6f;
constexpr float kInvSqrt2 = 0.7071067811865476f;
const glm::vec4 kT0(0.0f, 0.0f, 0.0f, 0.0f);
const glm::vec4 kR0(0.0f, 0.0f, 0.0f, 1.0f);
const glm::vec4 kS0(1.0f, 1.0f, 1.0f, 0.0f);

/** 闭式 rotZ（度）：与实现的 quat→mat4 路径独立，直接写 sin/cos。 */
glm::mat4 matRotZ(float deg) {
	const float r = deg * 3.14159265358979323846f / 180.0f;
	const float c = std::cos(r), s = std::sin(r);
	glm::mat4 m(1.0f);
	m[0][0] = c;  m[1][0] = -s;
	m[0][1] = s;  m[1][1] = c;
	return m;
}

/** 闭式 translate：只写平移列。 */
glm::mat4 matTrans(float x, float y, float z) {
	glm::mat4 m(1.0f);
	m[3][0] = x;  m[3][1] = y;  m[3][2] = z;
	return m;
}

float maxMatDiff(const glm::mat4& a, const glm::mat4& b) {
	float worst = 0.0f;
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			worst = std::max(worst, std::abs(a[c][r] - b[c][r]));
	return worst;
}

void expectMatNear(const glm::mat4& got, const glm::mat4& want, float eps = kEps) {
	const float d = maxMatDiff(got, want);
	INFO("max element diff = ", d, " (tol = ", eps, ")");
	CHECK(d <= eps);
}

bool bitwiseEqual(const glm::mat4& a, const glm::mat4& b) {
	return std::memcmp(&a, &b, sizeof(glm::mat4)) == 0;
}

GltfNodeGraph makeGraph(std::vector<int> parents, std::vector<glm::mat4> locals,
	std::vector<glm::vec4> Ts, std::vector<glm::vec4> Rs, std::vector<glm::vec4> Ss) {
	GltfNodeGraph g;
	g.parents = std::move(parents);
	g.restLocal = std::move(locals);
	g.restTranslation = std::move(Ts);
	g.restRotation = std::move(Rs);
	g.restScale = std::move(Ss);
	g.names.assign(g.parents.size(), "");
	return g;
}

AnimationChannel channel(int node, AnimationPath path, AnimationInterpolation interp,
	std::vector<float> times, std::vector<glm::vec4> values) {
	AnimationChannel ch;
	ch.node = node;
	ch.path = path;
	ch.interpolation = interp;
	ch.times = std::move(times);
	ch.values = std::move(values);
	return ch;
}

AnimationClip clipOf(std::string name, std::vector<AnimationChannel> channels) {
	AnimationClip clip;
	clip.name = std::move(name);
	clip.channels = std::move(channels);
	for (const auto& ch : clip.channels)
		if (!ch.times.empty()) clip.duration = std::max(clip.duration, ch.times.back());
	return clip;
}

/** 单关节骨架：joint 指向 node，inverseBind 直接给定（由测试自己算 restWorld 的逆）。 */
Skeleton singleJoint(int node, glm::mat4 inverseBind) {
	Skeleton skel;
	skel.joints.push_back({node, inverseBind, "joint"});
	skel.skeletonRootNode = node;
	return skel;
}

}  // namespace

TEST_SUITE("animation_eval") {

TEST_CASE("绑定姿态：world·inverseBind 逐元素 = 单位阵（夹点可分辨自证）") {
	// node0 带 30° 旋转、node1 是平移子节：restWorld1 非单位，inverseBind 必须真的被用上。
	const glm::mat4 rest0 = matRotZ(30.0f);
	const glm::mat4 rest1 = matTrans(1.0f, 0.0f, 0.0f);
	auto graph = makeGraph({-1, 0}, {rest0, rest1},
		{kT0, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)},
		{glm::vec4(0.0f, 0.0f, 0.25881904510252074f, 0.9659258262890683f), kR0}, {kS0, kS0});
	const glm::mat4 world1 = rest0 * rest1;
	const glm::mat4 invBind1 = glm::inverse(world1);

	// 锚点回读自证：inverseBind 不等于单位阵（否则下面恒真 = 假绿）。
	INFO("restWorld1 translation = ", world1[3][0], ", inverseBind1 translation = ", invBind1[3][0]);
	CHECK(maxMatDiff(invBind1, glm::mat4(1.0f)) > 0.5f);

	const auto pose = restPose(graph);
	const auto palette = composeJointPalette(graph, singleJoint(1, invBind1), pose);
	REQUIRE(palette.has_value());
	MESSAGE("【读数】绑定姿态 max|P − I| = ", maxMatDiff((*palette)[0], glm::mat4(1.0f)));
	expectMatNear((*palette)[0], glm::mat4(1.0f));
	// 第二关节也过一遍：两枚都严格单位，证明乘序对**所有**关节成立。
	const auto palette2 = composeJointPalette(graph,
		singleJoint(0, glm::inverse(rest0)), pose);
	REQUIRE(palette2.has_value());
	expectMatNear((*palette2)[0], glm::mat4(1.0f));
}

TEST_CASE("单关节 90°：父绕 Z 转 90°，子调色板 = 闭式 rotZ(90°)") {
	// rest: node0 = I, node1 = T(1,0,0)。inverseBind 用 node1 的 restWorld 逆 = T(-1,0,0)。
	auto graph = makeGraph({-1, 0}, {glm::mat4(1.0f), matTrans(1.0f, 0.0f, 0.0f)},
		{kT0, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)}, {kR0, kR0}, {kS0, kS0});
	const glm::mat4 invBind = matTrans(-1.0f, 0.0f, 0.0f);

	auto clip = clipOf("rot90", {channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
		{0.0f, 1.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 1.0f, pose).has_value());

	const auto palette = composeJointPalette(graph, singleJoint(1, invBind), pose);
	REQUIRE(palette.has_value());

	glm::mat4 want(1.0f);
	want[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
	want[1] = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
	want[2] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
	want[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
	MESSAGE("【读数】90° palette 旋转块 m00/m01/m10/m11 = ", (*palette)[0][0][0], "/",
		(*palette)[0][0][1], "/", (*palette)[0][1][0], "/", (*palette)[0][1][1],
		" · max|got − closed form| = ", maxMatDiff((*palette)[0], want));
	expectMatNear((*palette)[0], want);

	// 夹具可分辨自证：inverseBind·world（错序）带非零平移列，与 want 差远大于容差。
	const glm::mat4 world1 = matRotZ(90.0f) * matTrans(1.0f, 0.0f, 0.0f);
	const glm::mat4 wrongOrder = invBind * world1;
	INFO("wrong-order max diff = ", maxMatDiff(wrongOrder, want));
	CHECK(maxMatDiff(wrongOrder, want) > 0.5f);
}

TEST_CASE("父链两级：独立手算 world2·inverseBind（不是只测单级）") {
	// node0→node1→node2：rest world2 = T(1,2,0)，inverseBind = T(-1,-2,0)。
	auto graph = makeGraph({-1, 0, 1},
		{glm::mat4(1.0f), matTrans(1.0f, 0.0f, 0.0f), matTrans(0.0f, 2.0f, 0.0f)},
		{kT0, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 2.0f, 0.0f, 0.0f)},
		{kR0, kR0, kR0}, {kS0, kS0, kS0});
	const glm::mat4 invBind = matTrans(-1.0f, -2.0f, 0.0f);

	auto clip = clipOf("chain", {
		channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
			{0.0f, 1.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)}),
		channel(1, AnimationPath::Translation, AnimationInterpolation::Linear,
			{0.0f, 1.0f}, {kT0, glm::vec4(0.0f, 0.0f, 3.0f, 0.0f)}),
	});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 1.0f, pose).has_value());
	const auto palette = composeJointPalette(graph, singleJoint(2, invBind), pose);
	REQUIRE(palette.has_value());

	// world2 = rotZ90·T(0,0,3)·T(0,2,0)，× T(-1,-2,0) = rotZ90·T(-1,0,3)：
	// 旋转列照 rotZ90，平移列 = rotZ90·(-1,0,3) = (0,-1,3)。
	glm::mat4 want(1.0f);
	want[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
	want[1] = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
	want[2] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
	want[3] = glm::vec4(0.0f, -1.0f, 3.0f, 1.0f);
	expectMatNear((*palette)[0], want);
}

TEST_CASE("关键帧采样：t=0 / LINEAR 中点 / 末点，平移分量平均 + 旋转四元数闭式") {
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	auto clip = clipOf("sample", {
		channel(0, AnimationPath::Translation, AnimationInterpolation::Linear,
			{0.0f, 1.0f}, {kT0, glm::vec4(2.0f, 0.0f, 0.0f, 0.0f)}),
		channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
			{0.0f, 1.0f, 2.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2),
				glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)}),
	});
	const auto skel = singleJoint(0, glm::mat4(1.0f));

	// t=0：首端点 = T(0)·R(identity) = I。
	auto p0 = restPose(graph);
	REQUIRE(applyClip(clip, 0.0f, p0).has_value());
	const auto pal0 = composeJointPalette(graph, skel, p0);
	REQUIRE(pal0.has_value());
	expectMatNear((*pal0)[0], glm::mat4(1.0f));

	// 中点 t=0.5：translation = (1,0,0)，rotation = slerp(I→rotZ90, 0.5) = rotZ45，
	// 平移列的 x=1；rotZ45 的 [0][0]=cos45=[1][1]，[1][0]=sin45。
	auto pm = restPose(graph);
	REQUIRE(applyClip(clip, 0.5f, pm).has_value());
	const auto palm = composeJointPalette(graph, skel, pm);
	REQUIRE(palm.has_value());
	const float c45 = kInvSqrt2;
	glm::mat4 wantMid(1.0f);
	wantMid[0] = glm::vec4(c45, c45, 0.0f, 0.0f);
	wantMid[1] = glm::vec4(-c45, c45, 0.0f, 0.0f);
	wantMid[3] = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
	expectMatNear((*palm)[0], wantMid);

	// 末点 t=2：rotation 夹到 rotZ180（[0][0]=-1），translation 夹到 (2,0,0)。
	auto p1 = restPose(graph);
	REQUIRE(applyClip(clip, 2.0f, p1).has_value());
	const auto pal1 = composeJointPalette(graph, skel, p1);
	REQUIRE(pal1.has_value());
	glm::mat4 wantEnd = matRotZ(180.0f);
	wantEnd[3] = glm::vec4(2.0f, 0.0f, 0.0f, 1.0f);
	expectMatNear((*pal1)[0], wantEnd);

	// 超出末点继续夹取（t=99 应等于 t=2）。
	auto p2 = restPose(graph);
	REQUIRE(applyClip(clip, 99.0f, p2).has_value());
	const auto pal2 = composeJointPalette(graph, skel, p2);
	REQUIRE(pal2.has_value());
	expectMatNear((*pal2)[0], wantEnd);
}

TEST_CASE("STEP：区间内取左端点，未到下一关键帧不插值") {
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	auto clip = clipOf("step", {
		channel(0, AnimationPath::Translation, AnimationInterpolation::Step,
			{0.0f, 1.0f}, {kT0, glm::vec4(2.0f, 0.0f, 0.0f, 0.0f)}),
		channel(0, AnimationPath::Rotation, AnimationInterpolation::Step,
			{0.0f, 1.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)}),
	});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 0.5f, pose).has_value());
	const auto palette = composeJointPalette(graph, singleJoint(0, glm::mat4(1.0f)), pose);
	REQUIRE(palette.has_value());
	expectMatNear((*palette)[0], glm::mat4(1.0f));  // 左端点 = I，不是 T(1)·rotZ45
}

TEST_CASE("slerp 最短路径：270° 关键帧在中点走 -45° 短弧，不是 +135° 长弧") {
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	// 270° about Z 的 glTF xyzw 四元数：(0,0,sin135°,cos135°) = (0,0,+0.7071,-0.7071)，
	// 与 identity 点积 = -0.7071 < 0 ⟹ 短弧翻符号 = -90°，中点 = rotZ(-45°)。
	auto clip = clipOf("shortarc", {channel(0, AnimationPath::Rotation,
		AnimationInterpolation::Linear, {0.0f, 1.0f},
		{kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, -kInvSqrt2)})});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 0.5f, pose).has_value());
	const auto palette = composeJointPalette(graph, singleJoint(0, glm::mat4(1.0f)), pose);
	REQUIRE(palette.has_value());

	const glm::mat4 shortArc = matRotZ(-45.0f);
	const glm::mat4 longArc = matRotZ(135.0f);
	// 夹具可分辨自证：两条弧不是同一个矩阵。
	INFO("short vs long max diff = ", maxMatDiff(shortArc, longArc));
	CHECK(maxMatDiff(shortArc, longArc) > 1.0f);
	MESSAGE("【读数】slerp 中点 m00/m10 = ", (*palette)[0][0][0], "/", (*palette)[0][1][0],
		" · max|got − shortArc(−45°)| = ", maxMatDiff((*palette)[0], shortArc),
		" · max|got − longArc(+135°)| = ", maxMatDiff((*palette)[0], longArc));
	expectMatNear((*palette)[0], shortArc);
	// 反向用例：长弧实现会落到这里并变红。
	INFO("got vs long arc max diff = ", maxMatDiff((*palette)[0], longArc));
	CHECK(maxMatDiff((*palette)[0], longArc) > 1.0f);
}

TEST_CASE("未覆盖 path 保留 rest：只有 translation 通道时 rest 旋转不丢") {
	// rest node0 = rotZ30（R = (0,0,0.5,0.866)，T=0，S=1）。
	auto graph = makeGraph({-1}, {matRotZ(30.0f)}, {kT0},
		{glm::vec4(0.0f, 0.0f, 0.25881904510252074f, 0.9659258262890683f)}, {kS0});
	auto clip = clipOf("transonly", {channel(0, AnimationPath::Translation,
		AnimationInterpolation::Linear, {0.0f, 1.0f},
		{kT0, glm::vec4(5.0f, 0.0f, 0.0f, 0.0f)})});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 1.0f, pose).has_value());
	const auto palette = composeJointPalette(graph, singleJoint(0, glm::mat4(1.0f)), pose);
	REQUIRE(palette.has_value());

	glm::mat4 want = matRotZ(30.0f);
	want[3] = glm::vec4(5.0f, 0.0f, 0.0f, 1.0f);
	expectMatNear((*palette)[0], want);
	// 独立锚：若实现丢掉 rest 旋转会变成纯 T(5,0,0)，与本期望差 ≥ 0.5。
	CHECK(maxMatDiff((*palette)[0], matTrans(5.0f, 0.0f, 0.0f)) > 0.4f);
}

TEST_CASE("wrapTime：负数 / 超长归一到 [0,duration)，duration<=0 返回 0") {
	CHECK(std::abs(wrapTime(-0.1f, 1.0f) - 0.9f) <= kEps);
	CHECK(std::abs(wrapTime(2.5f, 1.0f) - 0.5f) <= kEps);
	CHECK(std::abs(wrapTime(0.3f, 1.0f) - 0.3f) <= kEps);
	CHECK(std::abs(wrapTime(-0.1f, 2.0f) - 1.9f) <= kEps);
	CHECK(wrapTime(5.0f, 0.0f) == 0.0f);
	CHECK(wrapTime(-1.0f, -2.0f) == 0.0f);
	CHECK(std::abs(wrapTime(1.0f, 1.0f)) <= kEps);  // 整周期回到 0
}

TEST_CASE("CUBICSPLINE：applyClip 返回错误且点名通道（不静默当 LINEAR）") {
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	auto clip = clipOf("cubic", {channel(3, AnimationPath::Rotation,
		AnimationInterpolation::CubicSpline, {0.0f, 1.0f},
		{kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	auto pose = restPose(graph);
	const auto result = applyClip(clip, 0.5f, pose);
	REQUIRE_FALSE(result.has_value());
	const std::string& msg = result.error();
	INFO("error = ", msg);
	CHECK(msg.find("CUBICSPLINE") != std::string::npos);
	CHECK(msg.find("channel 0") != std::string::npos);
	CHECK(msg.find("rotation") != std::string::npos);
	CHECK(msg.find("node 3") != std::string::npos);
	// pose 不应被部分改写。
	expectMatNear(pose.local[0], glm::mat4(1.0f));
}

TEST_CASE("确定性：同一输入跑两次，调色板逐位相同") {
	auto graph = makeGraph({-1, 0}, {matRotZ(10.0f), matTrans(2.0f, 0.0f, 0.0f)},
		{kT0, glm::vec4(2.0f, 0.0f, 0.0f, 0.0f)},
		{glm::vec4(0.0f, 0.0f, std::sin(5.0f * 3.14159265f / 180.0f),
			std::cos(5.0f * 3.14159265f / 180.0f)), kR0}, {kS0, kS0});
	auto clip = clipOf("det", {channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
		{0.0f, 1.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	const auto skel = singleJoint(1, glm::inverse(matRotZ(10.0f) * matTrans(2.0f, 0.0f, 0.0f)));

	auto a = restPose(graph);
	auto b = restPose(graph);
	REQUIRE(applyClip(clip, 0.37f, a).has_value());
	REQUIRE(applyClip(clip, 0.37f, b).has_value());
	const auto pa = composeJointPalette(graph, skel, a);
	const auto pb = composeJointPalette(graph, skel, b);
	REQUIRE(pa.has_value());
	REQUIRE(pb.has_value());
	REQUIRE(bitwiseEqual((*pa)[0], (*pb)[0]));
}

TEST_CASE("畸形：joint.node 越界 / 父链成环 → 两条不同点名错误（不 UB）") {
	auto graph = makeGraph({-1, 0}, {glm::mat4(1.0f), glm::mat4(1.0f)},
		{kT0, kT0}, {kR0, kR0}, {kS0, kS0});
	const auto pose = restPose(graph);

	Skeleton badJoint = singleJoint(99, glm::mat4(1.0f));
	const auto r1 = composeJointPalette(graph, badJoint, pose);
	REQUIRE_FALSE(r1.has_value());
	CHECK(r1.error().find("joint 0") != std::string::npos);
	CHECK(r1.error().find("node 99") != std::string::npos);

	auto cyclic = graph;
	cyclic.parents[0] = 1;
	cyclic.parents[1] = 0;
	const auto r2 = composeJointPalette(cyclic, singleJoint(0, glm::mat4(1.0f)), pose);
	REQUIRE_FALSE(r2.has_value());
	CHECK(r2.error().find("cycle") != std::string::npos);

	INFO("joint error = ", r1.error(), " | cycle error = ", r2.error());
	CHECK(r1.error() != r2.error());  // 可归因，不是同一个兜底串

	// 父下标越界也点名（第三条，区别于成环）。
	auto badParent = graph;
	badParent.parents[1] = 77;
	const auto r3 = composeJointPalette(badParent, singleJoint(1, glm::mat4(1.0f)), pose);
	REQUIRE_FALSE(r3.has_value());
	CHECK(r3.error().find("parent 77") != std::string::npos);
}

TEST_CASE("跨 clip 状态泄漏：同一 pose 依次采样不同 clip，上一段动过的关节回到 rest") {
	auto graph = makeGraph({-1, 0},
		{matRotZ(30.0f), matTrans(1.0f, 0.0f, 0.0f)},
		{kT0, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)},
		{glm::vec4(0.0f, 0.0f, 0.25881904510252074f, 0.9659258262890683f), kR0}, {kS0, kS0});
	auto clipA = clipOf("A", {channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
		{0.0f, 1.0f}, {kR0, glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	auto clipB = clipOf("B", {channel(1, AnimationPath::Translation, AnimationInterpolation::Linear,
		{0.0f, 1.0f}, {kT0, glm::vec4(5.0f, 0.0f, 0.0f, 0.0f)})});

	auto pose = restPose(graph);
	REQUIRE(applyClip(clipA, 1.0f, pose).has_value());
	// 锚点自证：clipA 确实把 node0 从 rest 改成了 rotZ(90°)（差 ≥0.4）。
	INFO("clipA 后 node0 max|local − restLocal| = ", maxMatDiff(pose.local[0], graph.restLocal[0]));
	CHECK(maxMatDiff(pose.local[0], graph.restLocal[0]) > 0.4f);

	REQUIRE(applyClip(clipB, 1.0f, pose).has_value());
	MESSAGE("【读数】clipB 后 node0 max|local − restLocal| = ",
		maxMatDiff(pose.local[0], graph.restLocal[0]));
	expectMatNear(pose.local[0], graph.restLocal[0]);  // 泄漏红行：当前实现卡在 rotZ(90°)
	expectMatNear(pose.local[1], matTrans(5.0f, 0.0f, 0.0f));  // clipB 本身确实生效
}

TEST_CASE("非单位四元数：归一化后采样有限、旋转块单位正交、45° 闭式") {
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	// 首关键帧 (0,0,0,2) = 非单位（方向同 identity，长度 2）。实测机制（不是 acos NaN）：
	// dot = 2·0.7071 > 0.9995 落进 GLM slerp 的近平行 lerp 分支，返回的是**未归一化**的
	// 插值四元数，mat4_cast 再把它缩放成列长≠1 的矩阵。归一化在 quatXyzw 里做，
	// 这条用例钉的是"输出必须是纯旋转"（列长 1 + 正交），不钉具体 NaN 形态。
	auto clip = clipOf("nonunit", {channel(0, AnimationPath::Rotation, AnimationInterpolation::Linear,
		{0.0f, 1.0f}, {glm::vec4(0.0f, 0.0f, 0.0f, 2.0f),
			glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 0.5f, pose).has_value());
	const glm::mat4& m = pose.local[0];
	MESSAGE("【读数】非单位输入中点 m00/m10 = ", m[0][0], "/", m[1][0]);
	bool finite = true;
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			finite = finite && std::isfinite(m[c][r]);
	INFO("16 个元素全有限 = ", finite);
	REQUIRE(finite);
	// 旋转块三列单位长 + 两两正交（mat4_cast 对非单位四元数会缩放，等价于检查长度=1）。
	for (int c = 0; c < 3; ++c) {
		const float len2 = m[c][0] * m[c][0] + m[c][1] * m[c][1] + m[c][2] * m[c][2];
		CHECK(std::abs(std::sqrt(len2) - 1.0f) <= 1e-5f);
	}
	CHECK(std::abs(m[0][0] * m[1][0] + m[0][1] * m[1][1] + m[0][2] * m[1][2]) <= 1e-5f);
	// 归一化后首帧 = identity，末帧 = rotZ(90°)，中点闭式 = rotZ(45°)。
	const glm::mat4 want = matRotZ(45.0f);
	MESSAGE("【读数】max|got − rotZ(45°)| = ", maxMatDiff(m, want));
	expectMatNear(m, want);
}

// ── C1：CPU position-only 蒙皮（光追动态 BLAS 的输入）─────────────────────────
// 期望值全是闭式（手写 rotZ / translate 直接作用在点上），不抄被测加权公式。

TEST_CASE("C1 skinPositions: 单骨 90° 旋转 / 平移闭式") {
	const std::vector<glm::vec3> bindPositions = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
		{0.0f, 0.0f, 1.0f}};
	std::vector<glm::u16vec4> joints(3, glm::u16vec4(0));
	std::vector<glm::u16vec4> weights(3, glm::u16vec4(65535, 0, 0, 0));

	const auto rotated = skinPositions({matRotZ(90.0f)}, bindPositions, joints, weights);
	REQUIRE(rotated.size() == 3u);
	// rotZ(90°): (1,0,0)→(0,1,0)、(0,1,0)→(-1,0,0)、(0,0,1) 不动。
	const std::vector<glm::vec3> wantRot = {{0.0f, 1.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
		{0.0f, 0.0f, 1.0f}};
	for (size_t i = 0; i < 3u; ++i) {
		MESSAGE("【读数】rotZ90 顶点 ", i, " got=", rotated[i].x, ",", rotated[i].y, ",",
			rotated[i].z, " want=", wantRot[i].x, ",", wantRot[i].y, ",", wantRot[i].z);
		CHECK(glm::length(rotated[i] - wantRot[i]) <= kEps);
	}

	const auto moved = skinPositions({matTrans(2.0f, 3.0f, 4.0f)}, bindPositions, joints, weights);
	REQUIRE(moved.size() == 3u);
	const glm::vec3 shift(2.0f, 3.0f, 4.0f);
	for (size_t i = 0; i < 3u; ++i)
		CHECK(glm::length(moved[i] - (bindPositions[i] + shift)) <= kEps);
}

TEST_CASE("C1 skinPositions: 绑定姿态 palette=I 恒等 + 与 composeJointPalette 同一份") {
	// 一个节点 / 一根骨骼 / inverseBind=I：clip rotZ(90°) 后 composeJointPalette 的 palette
	// 必须逐元素等于手写 rotZ(90°)，于是 skinPositions 的结果必须逐顶点等于闭式旋转。
	auto graph = makeGraph({-1}, {glm::mat4(1.0f)}, {kT0}, {kR0}, {kS0});
	Skeleton skel;
	skel.joints.push_back(GltfJoint{.node = 0, .inverseBind = glm::mat4(1.0f),
		.name = "root"});
	auto clip = clipOf("rot", {channel(0, AnimationPath::Rotation,
		AnimationInterpolation::Linear, {0.0f}, {glm::vec4(0.0f, 0.0f, kInvSqrt2, kInvSqrt2)})});
	auto pose = restPose(graph);
	REQUIRE(applyClip(clip, 0.0f, pose).has_value());
	auto palette = composeJointPalette(graph, skel, pose);
	REQUIRE(palette.has_value());
	MESSAGE("【读数】composeJointPalette vs rotZ(90°) max差 = ",
		maxMatDiff(palette->front(), matRotZ(90.0f)));
	expectMatNear(palette->front(), matRotZ(90.0f));

	const std::vector<glm::vec3> bindPositions = {{1.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f}};
	const std::vector<glm::u16vec4> js(2, glm::u16vec4(0));
	const std::vector<glm::u16vec4> ws(2, glm::u16vec4(65535, 0, 0, 0));
	// 同一 palette：palette=I（rest）⟹ 逐位回到绑定姿态。
	const auto rest = skinPositions({glm::mat4(1.0f)}, bindPositions, js, ws);
	REQUIRE(rest.size() == bindPositions.size());
	for (size_t i = 0; i < bindPositions.size(); ++i)
		CHECK(rest[i] == bindPositions[i]);  // 严格逐位，不是近似
	// 同一 palette：clip 那份 ⟹ 闭式 rotZ。
	const auto animated = skinPositions(*palette, bindPositions, js, ws);
	CHECK(glm::length(animated[0] - glm::vec3(0.0f, 1.0f, 0.0f)) <= kEps);
	CHECK(glm::length(animated[1] - glm::vec3(-2.0f, 0.0f, 0.0f)) <= kEps);
}

TEST_CASE("C1 skinPositions: 非蒙皮空输入 / 平行数组长度不符 = 空") {
	const std::vector<glm::u16vec4> js(1, glm::u16vec4(0));
	const std::vector<glm::u16vec4> ws(1, glm::u16vec4(65535, 0, 0, 0));
	CHECK(skinPositions({}, {}, {}, {}).empty());
	CHECK(skinPositions({glm::mat4(1.0f)}, {}, js, ws).empty());
	CHECK(skinPositions({glm::mat4(1.0f)}, {{1.0f, 2.0f, 3.0f}}, {}, {}).empty());
	// 权重全 0 / joint 越界：该顶点收成零向量（不 UB、不读越界调色板）。
	const auto zero = skinPositions({glm::mat4(1.0f)}, {{1.0f, 2.0f, 3.0f}},
		{glm::u16vec4(9, 9, 9, 9)}, {glm::u16vec4(0, 0, 0, 0)});
	REQUIRE(zero.size() == 1u);
	CHECK(zero[0] == glm::vec3(0.0f));
}

}  // TEST_SUITE("animation_eval")
}  // namespace Knodax
