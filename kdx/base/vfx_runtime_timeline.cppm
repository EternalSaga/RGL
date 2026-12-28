module;
#include <glm/glm.hpp>             // dvec3/dmat3
#include <glm/gtc/quaternion.hpp>  // glm::dquat / mat3_cast

/**
 * vfx_runtime 的**纯数学分区**（`module vfx_runtime:timeline;`）。
 *
 * 拆的判据 = 失效形态：本分区只回答「给定已校验的描述符与时刻，读数是多少」——rate 曲线
 * 积分、burst 跨越计数、发射器仿射合成、overLife LUT 烘焙、枚举映射、种子哈希。它不持有
 * 实例/槽位/表，不碰文件 IO，不认识 GPU 契约的填充顺序。槽位与表填充在 :impl，描述符装载
 * 在接口的成员函数里。
 *
 * 与 `vfx_descriptor` 的关系：曲线求值、时间 clamp/loop、轨迹采样**全部复用**那边的采样器
 * （`vfxSampleTime` / `evalVfxScalar` / `evalVfxVec4` / `sampleVfxTransformTrack` /
 * `sampleVfxBetweenTrack`），本分区只补它没有的两件事：**区间积分**（发射计数）与
 * **锚点合成**（空间换算）。不另写线性插值规则。
 */

module vfx_runtime:timeline;

import vfx_runtime;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import kdxstd;
import vfx_descriptor;
import vfx_particles_types_generated;  // VfxLutKey / 材质与形状常量 / kVfxLutSamples

namespace Knodax {
namespace vfxTimeline {

/** 圆周率（本分区自用，不进契约）。 */
inline constexpr double kPi = 3.14159265358979323846;

/**
 * 标量曲线在 `[t0,t1]` 上的**闭式积分**（分段线性 + 端点常量外推）。
 *
 * 口径 = `evalVfxScalar` 的逐点读数对时间的积分：曲线在定义域内分段线性，域外按端点常量
 * （与 `evalVfxScalar` 的端点夹取一致）。逐段用梯形公式求和（线性段上精确）。
 * @param curve 曲线
 * @param t0    区间起点
 * @param t1    区间终点（≤ t0 = 0）
 * @return 积分值
 */
double integrateScalarCurve(const VfxScalarCurve& curve, double t0, double t1) {
	if (!(t1 > t0))
		return 0.0;
	const auto& keys = curve.keys;
	if (keys.empty())
		return 0.0;
	if (keys.size() == 1)
		return keys.front().v * (t1 - t0);
	double total = 0.0;
	double a = t0;
	double b = t1;
	// 前端常量段 [a, front.t)：端点常量外推。
	if (a < keys.front().t) {
		const double end = std::min(b, keys.front().t);
		total += keys.front().v * (end - a);
		a = end;
	}
	// 后端常量段 [back.t, b]。
	if (b > keys.back().t) {
		const double begin = std::max(a, keys.back().t);
		total += keys.back().v * (b - begin);
		b = begin;
	}
	// 中间分段线性（逐段梯形；线性段上梯形 = 精确积分）。
	for (size_t i = 0; i + 1 < keys.size(); ++i) {
		const double segT0 = keys[i].t;
		const double segT1 = keys[i + 1].t;
		const double lo = std::max(a, segT0);
		const double hi = std::min(b, segT1);
		if (!(hi > lo) || !(segT1 > segT0))
			continue;
		const double slope = (keys[i + 1].v - keys[i].v) / (segT1 - segT0);
		const double va = keys[i].v + slope * (lo - segT0);
		const double vb = keys[i].v + slope * (hi - segT0);
		total += 0.5 * (va + vb) * (hi - lo);
	}
	return total;
}

/**
 * 周期性曲线的**原函数**：`F(t) = ∫₀ᵗ f`（loop 模式下 f 以 duration 为周期）。
 * @param curve    曲线
 * @param t        时间（可超过 duration）
 * @param duration 周期
 * @return 累积积分
 */
double periodicAntiderivative(const VfxScalarCurve& curve, double t, double duration) {
	const double full = integrateScalarCurve(curve, 0.0, duration);
	const double cycles = std::floor(t / duration);
	const double rem = t - cycles * duration;
	return cycles * full + integrateScalarCurve(curve, 0.0, rem);
}

/**
 * rate 曲线在一段展示时间窗口上的积分（发射计数用）。
 *
 * oneshot：窗口夹到 `[0,duration]`（端点外无发射）；loop：按周期展开（跨回卷也精确）。
 * @param curve    rate 曲线
 * @param prev     窗口起点（未回卷的展示时间）
 * @param cur      窗口终点
 * @param duration 效果时长
 * @param loop     是否循环
 * @return 该窗口内的期望粒子数（可为小数）
 */
double integrateRateWindow(const VfxScalarCurve& curve, double prev, double cur,
	double duration, bool loop) {
	if (!loop)
		return integrateScalarCurve(curve, prev, std::min(cur, duration));
	if (!(duration > 0.0))
		return integrateScalarCurve(curve, prev, cur);
	return periodicAntiderivative(curve, cur, duration)
		- periodicAntiderivative(curve, prev, duration);
}

/**
 * burst 时间点在窗口 `(prev, cur]` 内被跨越的次数。
 *
 * oneshot：最多 1 次（`at == 0` 在首个窗口也算触发）；loop：`at + k·duration` 的每个
 * occurrence 各算一次（跨多个回卷也正确）。判据用 `ceil` 差分，边界语义 = 左开右闭：
 * 恰好落在窗口端点的 marker 只触发一次（上一帧已触发过的不重复）。
 * @param at       burst 时刻（秒）
 * @param prev     窗口起点（未回卷）
 * @param cur      窗口终点
 * @param duration 效果时长
 * @param loop     是否循环
 * @return 跨越次数
 */
uint64_t countBurstCrossings(double at, double prev, double cur, double duration, bool loop) {
	if (!(cur > prev))
		return 0;
	if (!loop) {
		const double end = std::min(cur, duration);
		const bool crossed = at > prev && at <= end;
		const bool zeroOnFirst = at == 0.0 && prev <= 0.0 && end > 0.0;
		return crossed || zeroOnFirst ? 1u : 0u;
	}
	if (!(duration > 0.0))
		return 0;
	const double n = std::ceil((cur - at) / duration) - std::ceil((prev - at) / duration);
	return n > 0.0 ? static_cast<uint64_t>(n) : 0u;
}

/** 绕 +Y 的朝向四元数（度；与 scene.lua 的 rotation 同约定）。 */
glm::dquat yawQuat(double yawDeg) {
	const double half = yawDeg * kPi / 360.0;
	return glm::dquat{std::cos(half), 0.0, std::sin(half), 0.0};
}

/** 一个发射器本帧的仿射（列 = 基向量 × 缩放；平移 = 渲染原点相对世界位置）。 */
struct EmitterAffine {
	glm::dvec3 c0{1.0, 0.0, 0.0};  ///< 第 0 列（局部 X）
	glm::dvec3 c1{0.0, 1.0, 0.0};  ///< 第 1 列（局部 Y）
	glm::dvec3 c2{0.0, 0.0, 1.0};  ///< 第 2 列（局部 Z）
	glm::dvec3 c3{0.0};           ///< 平移（已减渲染原点）
};

/**
 * 合成一个发射器在展示时刻 `st` 的仿射。
 *
 * caster/target：轨迹给发射器本地 pos/rot/scale，锚点给父空间（原点 + yaw）；
 * 世界 = 锚点平移 + 锚点旋转·本地平移，基 = 锚点旋转·本地旋转（逐列乘 scale）。
 * between：`u` 在 caster→target 的**实际位移**上取点，`offset = {横向, 高度}`（米），
 * yaw = 前向水平角 + 轨迹 `yaw_deg`；基 = 该 yaw 的纯旋转 × scale。
 * @param emitter      发射器描述
 * @param st           已 clamp/loop 的展示时刻
 * @param duration     效果时长
 * @param loop         是否循环
 * @param anchors      锚点（绝对层）
 * @param renderOrigin 渲染原点（绝对层；从平移里减掉）
 * @return 仿射列
 */
EmitterAffine composeEmitterAffine(const VfxEmitter& emitter, double st, double duration,
	bool loop, const VfxAnchors& anchors, const glm::dvec3& renderOrigin) {
	EmitterAffine out;
	const glm::dquat casterYaw = yawQuat(anchors.caster.yawDeg);
	if (emitter.space == VfxSpace::Between) {
		const VfxBetweenSample s = sampleVfxBetweenTrack(emitter.track, st, duration, loop);
		const glm::dvec3 delta = anchors.target.position - anchors.caster.position;
		glm::dvec3 forward{delta.x, 0.0, delta.z};
		if (glm::length(forward) < 1e-9)
			forward = glm::mat3_cast(casterYaw) * glm::dvec3{0.0, 0.0, 1.0};
		forward = glm::normalize(forward);
		const glm::dvec3 right = glm::normalize(glm::cross(glm::dvec3{0.0, 1.0, 0.0}, forward));
		const glm::dvec3 up{0.0, 1.0, 0.0};
		const glm::dvec3 world = anchors.caster.position + delta * s.u
			+ right * s.offset.x + up * s.offset.y;
		const double baseYaw = std::atan2(forward.x, forward.z) * 180.0 / kPi;
		const glm::dmat3 basis = glm::mat3_cast(yawQuat(baseYaw + s.yawDeg));
		out.c0 = basis[0] * s.scale.x;
		out.c1 = basis[1] * s.scale.y;
		out.c2 = basis[2] * s.scale.z;
		out.c3 = world - renderOrigin;
		return out;
	}
	const VfxTransformSample s = sampleVfxTransformTrack(emitter.track, st, duration, loop);
	const VfxAnchor& anchor = emitter.space == VfxSpace::Caster ? anchors.caster : anchors.target;
	const glm::dmat3 anchorBasis = glm::mat3_cast(yawQuat(anchor.yawDeg));
	const glm::dmat3 localBasis = glm::mat3_cast(s.rot);
	const glm::dmat3 basis = anchorBasis * localBasis;
	out.c0 = basis[0] * s.scale.x;
	out.c1 = basis[1] * s.scale.y;
	out.c2 = basis[2] * s.scale.z;
	out.c3 = anchor.position + anchorBasis * s.pos - renderOrigin;
	return out;
}

/**
 * 烘焙一条 overLife 曲线成 `kVfxLutSamples` 个 LUT 键（x = i/(N−1)，段内线性）。
 *
 * 采样规则 = `vfx_descriptor` 的同一份：先 `vfxSampleTime(OverLife, x, …)` 再
 * `evalVfxScalar`/`evalVfxVec4`（overLife 域恒 [0,1]，不另写线性插值）。
 * @param curve 标量曲线
 * @param out   输出数组（长度 kVfxLutSamples）
 */
void bakeScalarCurve(const VfxScalarCurve& curve, VfxLutKey* out) {
	const double denom = static_cast<double>(kVfxLutSamples - 1u);
	for (uint32_t i = 0; i < kVfxLutSamples; ++i) {
		const double x = static_cast<double>(i) / denom;
		const double t = vfxSampleTime(VfxTimeDomain::OverLife, x, 1.0, false);
		out[i].x = static_cast<float>(x);
		out[i].v = glm::vec4{static_cast<float>(evalVfxScalar(curve, t)), 0.0f, 0.0f, 0.0f};
	}
}

/**
 * 烘焙颜色曲线（整个 vec4 进 `VfxLutKey.v`）。
 * @param curve 颜色曲线
 * @param out   输出数组（长度 kVfxLutSamples）
 */
void bakeColorCurve(const VfxVec4Curve& curve, VfxLutKey* out) {
	const double denom = static_cast<double>(kVfxLutSamples - 1u);
	for (uint32_t i = 0; i < kVfxLutSamples; ++i) {
		const double x = static_cast<double>(i) / denom;
		const double t = vfxSampleTime(VfxTimeDomain::OverLife, x, 1.0, false);
		const glm::dvec4 v = evalVfxVec4(curve, t);
		out[i].x = static_cast<float>(x);
		out[i].v = glm::vec4{static_cast<float>(v.x), static_cast<float>(v.y),
			static_cast<float>(v.z), static_cast<float>(v.w)};
	}
}

/**
 * 确定性种子哈希（实例/帧/发射器/命令序号 → 32 位）。
 *
 * 只为「同输入同输出」服务，不是随机数质量声明：shader 侧的 per-particle 随机由它的
 * hashU 链在 GPU 上完成，CPU 只给每批一个稳定种子。
 * @return 确定性 32 位种子
 */
uint32_t seedHash(uint64_t handle, uint32_t frame, uint32_t emitter, uint32_t sequence) {
	uint64_t x = handle * 0x9E3779B97F4A7C15ull;
	x ^= static_cast<uint64_t>(frame) * 0xBF58476D1CE4E5B9ull;
	x ^= static_cast<uint64_t>(emitter) * 0x94D049BB133111EBull;
	x ^= static_cast<uint64_t>(sequence) * 0xD6E8FEB86659FD93ull;
	x ^= x >> 32;
	return static_cast<uint32_t>(x ^ (x >> 16));
}

/**
 * descriptor 材质枚举 → shader `kVfxMaterial*`（穷尽 switch，无 default）。
 *
 * 两侧枚举顺序一一对应（`vfx_descriptor.cppm` 的 VfxMaterial 声明序 = plan §3.3 白名单序），
 * 但不靠顺序：逐项显式映射，任一侧加枚举即编译期 -Wswitch 点名。
 * @param material 描述符材质
 * @return shader 常量
 */
uint32_t materialCode(VfxMaterial material) {
	switch (material) {
	case VfxMaterial::Spark: return kVfxMaterialSpark;
	case VfxMaterial::FireCore: return kVfxMaterialFireCore;
	case VfxMaterial::Ember: return kVfxMaterialEmber;
	case VfxMaterial::Smoke: return kVfxMaterialSmoke;
	case VfxMaterial::FrostMist: return kVfxMaterialFrostMist;
	case VfxMaterial::IceCrystal: return kVfxMaterialIceCrystal;
	}
	return kVfxMaterialSpark;  // 不可达（枚举穷尽）
}

/**
 * descriptor 形状枚举 → shader `kVfxShape*`（`Mesh` 统一映射到首版唯一网格 `proc:shard`
 * 的 `kVfxShapeShard`；描述符解析已保证 mesh 只可能是 `proc:shard`）。
 * @param shape 描述符形状
 * @return shader 常量
 */
uint32_t shapeCode(VfxShape shape) {
	switch (shape) {
	case VfxShape::Billboard: return kVfxShapeBillboard;
	case VfxShape::Mesh: return kVfxShapeShard;
	}
	return kVfxShapeBillboard;  // 不可达（枚举穷尽）
}

}  // namespace vfxTimeline
}  // namespace Knodax
