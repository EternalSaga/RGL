module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 下不从 import 带进来
#include <entt/entt.hpp>     // entt 非模块化（被测模块同款 GMF include）
#include <glm/glm.hpp>
/**
 * test_sim_hash —— sim_hash 摘要的**无设备判据**（确定性 T1b-2a）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 不抄实现里的 FNV 魔数：只判「同状态同哈希 / 改一个字段就变 / 换插入序不变 /
 * 16 位小写 hex / 整数与 hex 互相对应」。hex ↔ u64 用 `strtoull(..., 16)` 独立解析，
 * 长度与字符集自己写判据（hex 编错位数 / 大写 / 非 hex 字符都红）。
 * 阳性锚点先回读自证：先确认摘要非空、是 16 位 hex、不等于空 registry 的哈希，再跑其余断言；
 * 否则「哈希恒空」和「实现是对的」长得一模一样。
 *
 * ## 变异红线（哪个变异让我红）
 *
 * M1 哈希漏掉函数参数 `stepIndex` → 「改步号哈希变」红；
 *    ctx 三处步号 / spin.angle / animation.time 各有一条独立断言（漏谁谁红）；
 * M2 不排序（按 view 迭代序）→ 「不同插入序同哈希」红；该用例先用 view 回读自证两份
 *    registry 的迭代序**确实不同**，否则用例本身是摆设；
 * M3 哈希漏掉整个 `Transform::absolute` → 首元素用例红；
 * M4 只哈希首元素 `absolute[0][0]`（漏其余 15 个）→ 新加的非首元素 `absolute[3][2]` 用例红；
 * M5 删掉 `range` / `ambient` 哈希 → 两条新灯用例各自红。
 * 格式 / 相机用例：hex 编错位数 / 大写 → 格式用例红；把 Camera 塞进摘要 → 相机用例红。
 */
export module test_sim_hash;

import rlstd;
import sim_hash;          // SimHashDetail / simStateHashU64 / simStateHash
import scene_context;     // Transform / MeshRef / Light / SceneSpin / SceneAnimation / SceneLightClock
import camera;            // Camera（验证表现层不进摘要）

namespace RGL {
namespace {

/** 16 位小写 hex 的格式判据，独立于被测模块的编码过程。 */
bool isLowerHex16(const std::string& s) {
	if (s.size() != 16u)
		return false;
	for (const char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return false;
	}
	return true;
}

/** 变换指纹：absolute 三个不同位置的元素随槽号变，local/world 故意也非默认（不应进摘要）。 */
Transform makeTransform(uint32_t slot) {
	Transform tf;
	tf.absolute = glm::dmat4(1.0);
	tf.absolute[0][0] = 1.0 + static_cast<double>(slot);
	tf.absolute[1][3] = 2.5 + static_cast<double>(slot);
	tf.absolute[3][2] = -3.0 - static_cast<double>(slot);
	tf.local = glm::mat4(2.0f);
	tf.world = glm::mat4(3.0f);
	return tf;
}

/** 灯指纹：所有被纳入的字段都随 index 变且避开退化值。 */
Light makeLight(uint32_t index) {
	return Light{.index = index,
		.direction = glm::vec3{0.25f + 0.1f * static_cast<float>(index), -1.0f, 0.5f},
		.color = glm::vec3{0.9f, 0.8f - 0.05f * static_cast<float>(index), 0.7f},
		.intensity = 2.5f + static_cast<float>(index),
		.ambient = glm::vec3{0.01f, 0.02f, 0.03f},
		.position = glm::dvec3{1.0 + static_cast<double>(index), 2.0,
			3.0 - 0.5 * static_cast<double>(index)},
		.range = 5.0f,
		.type = index % 2u};
}

/** 同一份逻辑数据，插入序由参数给定（objectSlot / Light::index 与插入序刻意错开）。 */
void fillFixture(entt::registry& rg, uint64_t step, const std::vector<uint32_t>& slots,
	const std::vector<uint32_t>& lightIndices, entt::entity* firstObject = nullptr,
	entt::entity* firstLight = nullptr) {
	rg.ctx().emplace<SceneLightClock>().stepIndex = step;
	auto& spin = rg.ctx().emplace<SceneSpin>();
	spin.angle = 0.125f;
	spin.stepIndex = step;
	auto& anim = rg.ctx().emplace<SceneAnimation>();
	anim.time = 0.375f;
	anim.stepIndex = step;
	for (const uint32_t slot : slots) {
		const entt::entity e = rg.create();
		rg.emplace<Transform>(e, makeTransform(slot));
		rg.emplace<MeshRef>(e, MeshRef{.asset = 10u + slot, .objectSlot = slot});
		if (firstObject != nullptr)
			*firstObject = e;
	}
	for (const uint32_t index : lightIndices) {
		const entt::entity e = rg.create();
		rg.emplace<Light>(e, makeLight(index));
		if (firstLight != nullptr)
			*firstLight = e;
	}
}

/** 回读 view 迭代序，给顺序无关用例做前提自检（两次插入序必须真的不同）。 */
std::vector<uint32_t> objectOrder(entt::registry& rg) {
	std::vector<uint32_t> slots;
	for (auto e : rg.view<const MeshRef>())
		slots.push_back(rg.get<const MeshRef>(e).objectSlot);
	return slots;
}

std::vector<uint32_t> lightOrder(entt::registry& rg) {
	std::vector<uint32_t> indices;
	for (auto e : rg.view<const Light>())
		indices.push_back(rg.get<const Light>(e).index);
	return indices;
}

}  // namespace

TEST_CASE("sim_hash：同 fixture 两次同哈希、16 位小写 hex、不等于空 registry（阳性锚点先回读）") {
	entt::registry rg;
	fillFixture(rg, 7u, {2u, 1u, 3u}, {2u, 0u, 1u});
	entt::registry empty;
	const std::string h = simStateHash(rg, 7u);
	const std::string hEmpty = simStateHash(empty, 7u);
	REQUIRE(isLowerHex16(h));
	REQUIRE(isLowerHex16(hEmpty));
	CHECK(h == simStateHash(rg, 7u));
	CHECK(simStateHashU64(rg, 7u) == simStateHashU64(rg, 7u));
	CHECK(h != hEmpty);
	// hex 与整数必须互相对应（strtoull 独立解析，复制实现里的魔数不算期望）
	CHECK(std::strtoull(h.c_str(), nullptr, 16) == simStateHashU64(rg, 7u));
}

TEST_CASE("sim_hash：absolute 首元素与非首元素都承重（改回复原）；local 不进摘要") {
	entt::registry rg;
	entt::entity object = entt::null;
	fillFixture(rg, 7u, {2u, 1u, 3u}, {2u, 0u, 1u}, &object, nullptr);
	const uint64_t base = simStateHashU64(rg, 7u);
	auto& tf = rg.get<Transform>(object);
	const double old = tf.absolute[0][0];
	tf.absolute[0][0] = old + 0.5;
	CHECK(simStateHashU64(rg, 7u) != base);  // M3 红点（整块漏哈希）
	tf.absolute[0][0] = old;
	CHECK(simStateHashU64(rg, 7u) == base);
	// 非首元素：fixture 本来非零（-3-slot），只哈希 [0][0] 的实现在这里会假绿。
	const double oldLate = tf.absolute[3][2];
	CHECK(oldLate != 0.0);  // 前提守卫：元素本身非零，改动才不是「零 → 零」
	tf.absolute[3][2] = oldLate + 0.5;
	CHECK(simStateHashU64(rg, 7u) != base);  // M4 红点
	tf.absolute[3][2] = oldLate;
	CHECK(simStateHashU64(rg, 7u) == base);
	tf.local[0][0] = 99.0f;  // 局部矩阵不是模拟摘要的一部分
	CHECK(simStateHashU64(rg, 7u) == base);
}

TEST_CASE("sim_hash：步号（参数 + 三处 ctx）与动画相位各自承重") {
	entt::registry rg;
	fillFixture(rg, 7u, {2u, 1u, 3u}, {2u, 0u, 1u});
	const uint64_t h10 = simStateHashU64(rg, 10u);
	CHECK(h10 != simStateHashU64(rg, 11u));  // M1 红点
	const uint64_t base = h10;
	auto& clock = rg.ctx().get<SceneLightClock>();
	const uint64_t clockStep = clock.stepIndex;  // fixture 的 7，不是函数参数 10
	clock.stepIndex = 99u;
	CHECK(simStateHashU64(rg, 10u) != base);
	clock.stepIndex = clockStep;
	CHECK(simStateHashU64(rg, 10u) == base);
	auto& spin = rg.ctx().get<SceneSpin>();
	const uint64_t spinStep = spin.stepIndex;
	const float spinAngle = spin.angle;
	spin.stepIndex = 99u;
	CHECK(simStateHashU64(rg, 10u) != base);
	spin.stepIndex = spinStep;
	spin.angle += 0.25f;
	CHECK(simStateHashU64(rg, 10u) != base);
	spin.angle = spinAngle;
	auto& anim = rg.ctx().get<SceneAnimation>();
	const uint64_t animStep = anim.stepIndex;
	const float animTime = anim.time;
	anim.stepIndex = 99u;
	CHECK(simStateHashU64(rg, 10u) != base);
	anim.stepIndex = animStep;
	anim.time += 0.25f;
	CHECK(simStateHashU64(rg, 10u) != base);
	anim.time = animTime;
	CHECK(simStateHashU64(rg, 10u) == base);
}

TEST_CASE("sim_hash：改灯 position / intensity / type / direction / color / range / ambient → 哈希变") {
	entt::registry rg;
	entt::entity light = entt::null;
	fillFixture(rg, 7u, {2u, 1u, 3u}, {2u, 0u, 1u}, nullptr, &light);
	const uint64_t base = simStateHashU64(rg, 7u);
	auto& L = rg.get<Light>(light);
	const glm::dvec3 position = L.position;
	L.position.x += 1.0;
	CHECK(simStateHashU64(rg, 7u) != base);
	L.position = position;
	CHECK(simStateHashU64(rg, 7u) == base);
	const float intensity = L.intensity;
	L.intensity += 1.0f;
	CHECK(simStateHashU64(rg, 7u) != base);
	L.intensity = intensity;
	CHECK(simStateHashU64(rg, 7u) == base);
	const uint32_t type = L.type;
	L.type = 1u - type;
	CHECK(simStateHashU64(rg, 7u) != base);
	L.type = type;
	const float dirX = L.direction.x;
	L.direction.x += 0.5f;
	CHECK(simStateHashU64(rg, 7u) != base);
	L.direction.x = dirX;
	const float colorZ = L.color.z;
	L.color.z += 0.5f;
	CHECK(simStateHashU64(rg, 7u) != base);
	L.color.z = colorZ;
	CHECK(simStateHashU64(rg, 7u) == base);
	const float range = L.range;
	L.range += 2.5f;
	CHECK(simStateHashU64(rg, 7u) != base);  // M5 红点（漏 range）
	L.range = range;
	CHECK(simStateHashU64(rg, 7u) == base);
	const glm::vec3 ambient = L.ambient;
	L.ambient.z += 0.5f;
	CHECK(simStateHashU64(rg, 7u) != base);  // M5 红点（漏 ambient）
	L.ambient = ambient;
	CHECK(simStateHashU64(rg, 7u) == base);
}

TEST_CASE("sim_hash：相同数据不同插入序 → 同哈希（先自证 view 迭代序真的不同）") {
	entt::registry a;
	entt::registry b;
	fillFixture(a, 7u, {3u, 1u, 2u}, {2u, 0u, 1u});
	fillFixture(b, 7u, {1u, 2u, 3u}, {0u, 1u, 2u});
	const auto oa = objectOrder(a);
	const auto ob = objectOrder(b);
	const auto la = lightOrder(a);
	const auto lb = lightOrder(b);
	REQUIRE(oa != ob);  // 前提守卫：迭代序若相同，本用例抓不到 M2
	REQUIRE(la != lb);
	CHECK(simStateHash(a, 7u) == simStateHash(b, 7u));
	CHECK(simStateHashU64(a, 7u) == simStateHashU64(b, 7u));
}

TEST_CASE("sim_hash：空 registry 两次同哈希；缺 SceneLightClock 等价于步号 0") {
	entt::registry a;
	entt::registry b;
	const std::string h = simStateHash(a, 0u);
	REQUIRE(isLowerHex16(h));
	CHECK(h == simStateHash(a, 0u));
	CHECK(h == simStateHash(b, 0u));
	b.ctx().emplace<SceneLightClock>().stepIndex = 0u;
	CHECK(simStateHash(b, 0u) == h);
}

TEST_CASE("sim_hash：相机不进摘要（Context 存在与否 / 位置变化都不改哈希）") {
	entt::registry a;
	entt::registry b;
	fillFixture(a, 7u, {2u, 1u, 3u}, {2u, 0u, 1u});
	fillFixture(b, 7u, {2u, 1u, 3u}, {2u, 0u, 1u});
	const uint64_t base = simStateHashU64(a, 7u);
	CHECK(base == simStateHashU64(b, 7u));
	a.ctx().emplace<Camera>();
	CHECK(simStateHashU64(a, 7u) == base);
	auto& cam = a.ctx().get<Camera>();
	cam.position = glm::dvec3{123.0, 456.0, 789.0};
	cam.target = glm::dvec3{5.0, 6.0, 7.0};
	cam.yaw = 1.25f;
	cam.pitch = -0.5f;
	CHECK(simStateHashU64(a, 7u) == base);
}

}  // namespace RGL
