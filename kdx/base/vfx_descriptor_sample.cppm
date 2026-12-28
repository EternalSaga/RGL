module;
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

/**
 * vfx_descriptor 的采样分区（`module vfx_descriptor:sample;`）。
 *
 * 拆的判据 = 职责边界：本分区只把**已校验的值**映射成任意时刻的读数（时间归一化 /
 * 曲线线性插值 / 四元数最短弧 / yaw 最短路径 / 轨迹逐分量），不读 Lua、不认识 schema、
 * 不产错误串。失效形态也不同轴：解析错 = "数据本身非法"，采样错 = "合法数据的读数漂了"
 * （端点没夹、slerp 走长弧、yaw 绕远路都是这一族，闭式单测直接钉）。
 */
module vfx_descriptor:sample;

import vfx_descriptor;
import kdxstd;

namespace Knodax {

namespace {

/** 四元数长度平方低于此值视为零（与 animation.cppm 的 quatXyzw 同一条兜底）。 */
constexpr double kQuatZeroEpsilon = 1e-24;

/** 归一化四元数；零/非有限输入回落到单位四元数，绝不把 NaN 带进下游。 */
glm::dquat normalizedQuat(const glm::dquat& q) {
	const double len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
	if (!(len2 > kQuatZeroEpsilon) || !std::isfinite(len2))
		return glm::dquat{1.0, 0.0, 0.0, 0.0};
	const double inv = 1.0 / std::sqrt(len2);
	return glm::dquat{q.w * inv, q.x * inv, q.y * inv, q.z * inv};
}

/** 线性插值（不夹 alpha：夹取在时间层已完成）。 */
double lerp(double a, double b, double alpha) { return a + alpha * (b - a); }

/** 在有序 key 里找 `t` 所在段的左端点下标（`t` 落在首 key 前返回 0）。 */
template <typename Key>
size_t segmentIndex(const std::vector<Key>& keys, double t) {
	size_t i = 0;
	while (i + 1 < keys.size() && keys[i + 1].t <= t)
		++i;
	return i;
}

/** 段内参数；零跨度（理论上解析期已拒重复 t）给 0，不除零。 */
template <typename Key>
double segmentAlpha(const Key& a, const Key& b, double t) {
	const double span = b.t - a.t;
	if (!(span > 0.0))
		return 0.0;
	return std::clamp((t - a.t) / span, 0.0, 1.0);
}

}  // namespace

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：时间 clamp/loop/overLife 归一。 */
double vfxSampleTime(VfxTimeDomain domain, double t, double duration, bool loop) {
	if (domain == VfxTimeDomain::OverLife)
		return std::clamp(t, 0.0, 1.0);
	if (!(duration > 0.0))
		return 0.0;
	if (loop) {
		double wrapped = std::fmod(t, duration);
		if (wrapped < 0.0)
			wrapped += duration;
		return wrapped;
	}
	return std::clamp(t, 0.0, duration);
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：标量曲线端点夹取 + 段内线性。 */
double evalVfxScalar(const VfxScalarCurve& curve, double t) {
	const auto& keys = curve.keys;
	if (keys.empty())
		return 0.0;
	if (t <= keys.front().t)
		return keys.front().v;
	if (t >= keys.back().t)
		return keys.back().v;
	const size_t i = segmentIndex(keys, t);
	return lerp(keys[i].v, keys[i + 1].v, segmentAlpha(keys[i], keys[i + 1], t));
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：vec4 曲线逐分量线性。 */
glm::dvec4 evalVfxVec4(const VfxVec4Curve& curve, double t) {
	const auto& keys = curve.keys;
	if (keys.empty())
		return glm::dvec4{0.0};
	if (t <= keys.front().t)
		return keys.front().v;
	if (t >= keys.back().t)
		return keys.back().v;
	const size_t i = segmentIndex(keys, t);
	const double alpha = segmentAlpha(keys[i], keys[i + 1], t);
	return keys[i].v + alpha * (keys[i + 1].v - keys[i].v);
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：归一化 + 最短弧 slerp。 */
glm::dquat vfxSlerp(glm::dquat a, glm::dquat b, double alpha) {
	glm::dquat qa = normalizedQuat(a);
	glm::dquat qb = normalizedQuat(b);
	double dot = qa.w * qb.w + qa.x * qb.x + qa.y * qb.y + qa.z * qb.z;
	if (dot < 0.0) {
		// q 与 -q 是同一旋转：翻一端取最短弧（不翻 = 绕远路 360°-θ）。
		qb = glm::dquat{-qb.w, -qb.x, -qb.y, -qb.z};
		dot = -dot;
	}
	if (dot > 0.9995) {
		// 近平行：slerp 在 sinθ→0 时病态，改线性 + 归一化（与 GLM 同一分支阈值）。
		const glm::dquat lerped{lerp(qa.w, qb.w, alpha), lerp(qa.x, qb.x, alpha),
			lerp(qa.y, qb.y, alpha), lerp(qa.z, qb.z, alpha)};
		return normalizedQuat(lerped);
	}
	const double theta = std::acos(std::clamp(dot, -1.0, 1.0));
	const double sinTheta = std::sin(theta);
	const double wa = std::sin((1.0 - alpha) * theta) / sinTheta;
	const double wb = std::sin(alpha * theta) / sinTheta;
	return glm::dquat{wa * qa.w + wb * qb.w, wa * qa.x + wb * qb.x, wa * qa.y + wb * qb.y,
		wa * qa.z + wb * qb.z};
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：角度最短路径插值。 */
double vfxLerpYawDeg(double a, double b, double alpha) {
	double delta = std::fmod(b - a, 360.0);
	if (delta > 180.0)
		delta -= 360.0;
	if (delta < -180.0)
		delta += 360.0;
	return a + alpha * delta;
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：caster/target 轨迹逐分量采样。 */
VfxTransformSample sampleVfxTransformTrack(const VfxTrack& track, double t, double duration,
	bool loop) {
	VfxTransformSample out;
	const auto& keys = track.transform;
	if (keys.empty())
		return out;
	const double st = vfxSampleTime(VfxTimeDomain::EffectTime, t, duration, loop);
	if (st <= keys.front().t) {
		out.pos = keys.front().pos;
		out.rot = normalizedQuat(keys.front().rot);
		out.scale = keys.front().scale;
		return out;
	}
	if (st >= keys.back().t) {
		out.pos = keys.back().pos;
		out.rot = normalizedQuat(keys.back().rot);
		out.scale = keys.back().scale;
		return out;
	}
	const size_t i = segmentIndex(keys, st);
	const double alpha = segmentAlpha(keys[i], keys[i + 1], st);
	out.pos = keys[i].pos + alpha * (keys[i + 1].pos - keys[i].pos);
	out.rot = vfxSlerp(keys[i].rot, keys[i + 1].rot, alpha);
	out.scale = keys[i].scale + alpha * (keys[i + 1].scale - keys[i].scale);
	return out;
}

/** 接口声明的实现（文档见 vfx_descriptor.cppm）：between 轨迹逐分量采样。 */
VfxBetweenSample sampleVfxBetweenTrack(const VfxTrack& track, double t, double duration,
	bool loop) {
	VfxBetweenSample out;
	const auto& keys = track.between;
	if (keys.empty())
		return out;
	const double st = vfxSampleTime(VfxTimeDomain::EffectTime, t, duration, loop);
	if (st <= keys.front().t) {
		out.u = keys.front().u;
		out.offset = keys.front().offset;
		out.scale = keys.front().scale;
		out.yawDeg = keys.front().yawDeg;
		return out;
	}
	if (st >= keys.back().t) {
		out.u = keys.back().u;
		out.offset = keys.back().offset;
		out.scale = keys.back().scale;
		out.yawDeg = keys.back().yawDeg;
		return out;
	}
	const size_t i = segmentIndex(keys, st);
	const double alpha = segmentAlpha(keys[i], keys[i + 1], st);
	out.u = lerp(keys[i].u, keys[i + 1].u, alpha);
	out.offset = keys[i].offset + alpha * (keys[i + 1].offset - keys[i].offset);
	out.scale = keys[i].scale + alpha * (keys[i + 1].scale - keys[i].scale);
	out.yawDeg = vfxLerpYawDeg(keys[i].yawDeg, keys[i + 1].yawDeg, alpha);
	return out;
}

}  // namespace Knodax
