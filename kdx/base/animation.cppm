module;
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // composeLocal：translate / scale
#include <glm/gtc/quaternion.hpp>        // 最短路径 slerp（quatXyzw → mat4_cast）
export module animation;

import kdxstd;
export import gltf_skin;  // 输入类型就住在那里（Skeleton / AnimationClip / GltfNodeGraph）

namespace Knodax {

/**
 * 骨骼动画 B 批前置——**动画求值的纯值层**：clip 采样 → 逐节点局部矩阵 → 关节调色板。
 *
 * 拆的判据 = 数据流方向 + 生命周期阶段：
 *   本模块吃 `GltfNodeGraph`（rest 形态）+ `AnimationClip`（关键帧）+ `AnimPose`（当前局部
 *   矩阵），吐 `mat4[]`（资产局部空间的 jointWorld·inverseBind）。零 tinygltf、零设备、
 *   零 ECS/scene/render ⟹ `just test` 里用合成骨架与闭式解直测。与 A 批三块的缝：
 *   `gltf_animation` = 字节 → 值，`gltf_skin` = 值类型 + 蒙皮顶点纯函数，本模块 = **值 → 值**
 *   （时间轴采样 / 父链合成），下游 `animationSystem`（已落地：`kdx/frame/animation_instance.cppm`
 *   逐实例求值 + `ecs:impl` 帧级簿记）把 mat4[] 写进 scene data 的关节调色板区。
 *
 * 空间口径：全程**资产局部空间**，不吃世界坐标、不需要相机相对坐标
 *（docs/相对坐标地基_plan.md §2.1）；世界矩阵只是"节点相对资产根"的父链合成，
 * 实例矩阵由下游另行相乘，两者不合并。
 *
 * ⚠️ rest TRS 单一来源 = `GltfNodeGraph::{restTranslation,restRotation,restScale}`（loader
 * 装载期填，matrix 节点分解一次并 warn）。`applyClip` 对通道未覆盖的分量直接取 pose 缓存
 * 的 rest TRS，不分解 restLocal——避免 ~1e-7 漂移让绑定姿态调色板不严格等于单位阵。
 */

/**
 * 一帧的姿态：逐 node 的**局部矩阵**（长度 = 节点数），外加 rest TRS 缓存。
 *
 * 为什么缓存 rest TRS 在 pose 里：`applyClip(clip, t, pose)` 的签名没有 GltfNodeGraph
 * 参数（下游每帧只持一个 pose、反复对不同 clip/时间采样），而"未覆盖分量保留 rest"
 * 又必须知道 rest。restPose() 在构造时一次性从 graph 抄进 pose，此后采样零查表。
 */
export struct AnimPose {
	std::vector<glm::mat4> local;         // local[node] = 当前节点局部矩阵（绑定姿态 = graph.restLocal）
	std::vector<glm::vec4> restTranslation;  // (x,y,z,0)，从 GltfNodeGraph 抄
	std::vector<glm::vec4> restRotation;     // (x,y,z,w) glTF 序
	std::vector<glm::vec4> restScale;        // (x,y,z,0)
};

/** 从仿射局部矩阵拆出 TRS（仅用于**hand-built 图缺 rest TRS** 的兜底；真实资产走 loader 单一来源）。 */
static void trsFromMatrix(const glm::mat4& m, glm::vec4& T, glm::vec4& R, glm::vec4& S) {
	T = glm::vec4(m[3][0], m[3][1], m[3][2], 0.0f);
	const glm::vec3 cols[3] = {
		glm::vec3(m[0][0], m[0][1], m[0][2]),
		glm::vec3(m[1][0], m[1][1], m[1][2]),
		glm::vec3(m[2][0], m[2][1], m[2][2])};
	glm::vec3 sv;
	for (int i = 0; i < 3; ++i) {
		sv[i] = glm::length(cols[i]);
		if (!(sv[i] > 1e-12f)) sv[i] = 1.0f;  // 零尺度列：旋转列回落单位向量
	}
	const glm::quat q = glm::quat_cast(glm::mat3(cols[0] / sv[0], cols[1] / sv[1], cols[2] / sv[2]));
	R = glm::vec4(q.x, q.y, q.z, q.w);
	S = glm::vec4(sv, 0.0f);
}

/** 绑定姿态 pose：local = graph.restLocal，rest TRS 从 graph 抄（缺则一次性从矩阵拆）。 */
export AnimPose restPose(const GltfNodeGraph& graph) {
	AnimPose pose;
	pose.local = graph.restLocal;
	const size_t n = graph.parents.size();
	if (pose.local.size() < n) pose.local.resize(n, glm::mat4(1.0f));
	pose.restTranslation = graph.restTranslation;
	pose.restRotation = graph.restRotation;
	pose.restScale = graph.restScale;
	if (pose.restTranslation.size() != n || pose.restRotation.size() != n || pose.restScale.size() != n) {
		pose.restTranslation.resize(n, glm::vec4(0.0f));
		pose.restRotation.resize(n, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		pose.restScale.resize(n, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
		for (size_t i = 0; i < n; ++i)
			trsFromMatrix(pose.local[i], pose.restTranslation[i], pose.restRotation[i], pose.restScale[i]);
	}
	return pose;
}

/**
 * 循环时间：负数与超长都归一到 `[0, duration)`；duration <= 0 返回 0。
 * 用 fmod 而非反复加减，超长输入也 O(1)。夹取（不循环）由采样内部做，循环与否由调用方决定。
 */
export float wrapTime(float t, float duration) {
	if (!(duration > 0.0f)) return 0.0f;
	float r = std::fmod(t, duration);
	if (r < 0.0f) r += duration;
	return r;
}

/**
 * 采样时间：`loop` = 循环归一到 `[0, duration)`；否则**夹到** `[0, duration]`（保留末帧）。
 *
 * 一次性片段（宝箱开/关盖）要的正是"播完停在最后一帧"：回卷会让盖子在采样时刻反复重播，
 * 画面表现成"开箱动画无限循环"。`duration <= 0`（单帧 clip，例：宝箱的 `base`）两条路径
 * 都给 0 —— 与 `wrapTime` 同一条兜底，不引入第二种"没时长"的形态。
 * 拆的判据 = 数据流方向：本函数只做「时间 + 时长 + 一个布尔 → 采样时刻」，不认识 clip、
 * 不认识组件，采样侧（`animation:impl` 的调色板）与单测吃同一个式子。
 * @param t 原始时间（秒，可为负或远超时长）
 * @param duration 片段时长（秒；<=0 = 无时长）
 * @param loop true = 循环；false = 夹取
 * @return 实际采样时刻（秒）
 */
export float sampleTime(float t, float duration, bool loop) {
	if (!(duration > 0.0f)) return 0.0f;
	if (loop) return wrapTime(t, duration);
	return std::clamp(t, 0.0f, duration);
}

/**
 * 逐实例的**帧驱动**时间（`AnimationState::startStep` 的判据本体；同 `frameDrivenSpinAngle`
 * 一家：纯函数、无累加、无墙钟）。
 *
 * 零点 = 本实例换 clip 那一步：`(stepIndex - startStep)` 先算**整数**差再转 float，避免
 * 两个大 float 相减的舍入（步号到 10⁶ 时 `static_cast<float>(stepIndex)` 已经吃不下 1 的
 * ULP，而差值本身还小）。步号回退（`stepIndex < startStep`，只可能是装配/回卷写错）按 0 处理，
 * 不返回负时间——负时间在 `loop=false` 路径会被夹成 0，但那是"猜对了"，不是"算对了"。
 * @param stepIndex 本帧模拟步号
 * @param startStep 本实例当前 clip 的起始步号
 * @param frameSeconds 每步秒数（runtime.animation.frame_seconds）
 * @param speed 时间倍率
 * @return 本实例当前 clip 内的采样时刻（秒，≥0）
 */
export float instanceFrameTime(uint64_t stepIndex, uint64_t startStep, float frameSeconds,
	float speed) {
	const uint64_t elapsed = stepIndex > startStep ? stepIndex - startStep : 0u;
	return static_cast<float>(elapsed) * frameSeconds * speed;
}

/**
 * 一次性片段是否已播完（`AnimationState::finished` 的判据；`loop=true` 恒 false）。
 * 时长 <=0 的 clip（单帧）视作"一帧就完"——它没有任何可播的内容，停在 0 就是终点。
 * @param t 原始时间（秒，未归一）
 * @param duration 片段时长（秒）
 * @param loop 是否循环
 * @return true = 已越过末帧
 */
export bool animationFinished(float t, float duration, bool loop) {
	return !loop && duration > 0.0f && t >= duration;
}

/**
 * glTF (x,y,z,w) → glm::quat(w,x,y,z)，**必返回单位四元数**。
 * GLM 的 slerp / mat4_cast 都假设单位输入：非单位关键帧若直接透传，slerp 的近平行分支
 * 会返回未归一化的插值结果，mat4_cast 再把它缩放成"不是纯旋转"的矩阵（列长≠1）。
 * 零长度（全 0 或非法资产）回落到 identity，绝不把 NaN/非有限值带进调色板。
 */
static glm::quat quatXyzw(const glm::vec4& v) {
	const float len2 = v.x * v.x + v.y * v.y + v.z * v.z + v.w * v.w;
	if (!(len2 > 1e-24f)) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	return glm::normalize(glm::quat(v.w, v.x, v.y, v.z));
}

/** T·R·S，与 loader 的 localTransform 同一乘序（通道重建局部矩阵不能换序）。 */
static glm::mat4 composeLocal(const glm::vec4& T, const glm::vec4& R, const glm::vec4& S) {
	glm::mat4 m(1.0f);
	m = glm::translate(m, glm::vec3(T));
	m = m * glm::mat4_cast(quatXyzw(R));
	m = m * glm::scale(glm::mat4(1.0f), glm::vec3(S));
	return m;
}

/**
 * 单通道在 t 的值：时间端点夹取（不循环）；STEP = 左端点；LINEAR = 端点平均（rotation
 * 走 glm::slerp 的**最短路径**，cosθ<0 时 GLM 自己翻一端的符号，跨 ±π 不翻转；
 * 输入先经 quatXyzw 归一化，非单位关键帧不会污染输出）。
 * CUBICSPLINE 不在这里处理——applyClip 先拦下并点名通道。
 */
static glm::vec4 sampleChannel(const AnimationChannel& ch, float t) {
	const size_t last = ch.times.size() - 1;
	if (t <= ch.times.front()) return ch.values.front();
	if (t >= ch.times[last]) return ch.values[last];
	size_t i = 0;
	while (i + 1 < last && ch.times[i + 1] <= t) ++i;
	if (ch.interpolation == AnimationInterpolation::Step) return ch.values[i];
	const float span = ch.times[i + 1] - ch.times[i];
	const float alpha = span > 0.0f ? (t - ch.times[i]) / span : 0.0f;
	if (ch.path == AnimationPath::Rotation) {
		const glm::quat q = glm::slerp(quatXyzw(ch.values[i]), quatXyzw(ch.values[i + 1]), alpha);
		return glm::vec4(q.x, q.y, q.z, q.w);
	}
	return ch.values[i] + alpha * (ch.values[i + 1] - ch.values[i]);
}

/** 通道 path 的可读名（错误信息点名用）。 */
static const char* pathName(AnimationPath path) {
	switch (path) {
		case AnimationPath::Translation: return "translation";
		case AnimationPath::Rotation: return "rotation";
		case AnimationPath::Scale: return "scale";
	}
	return "?";
}

/** 单通道结构校验（拆出降嵌套）：CUBICSPLINE / node 越界 / times-values 不等，全部点名。 */
static std::optional<std::string> validateChannel(const AnimationChannel& ch, size_t ci, size_t n) {
	const std::string at = std::string("animation channel ") + std::to_string(ci);
	if (ch.interpolation == AnimationInterpolation::CubicSpline)
		return at + " (node " + std::to_string(ch.node) + ", path " + pathName(ch.path) +
			") uses CUBICSPLINE — unsupported in this batch";
	if (ch.node < 0 || static_cast<size_t>(ch.node) >= n)
		return at + " targets node " + std::to_string(ch.node) +
			" out of range [0, " + std::to_string(n) + ")";
	if (ch.times.empty() || ch.times.size() != ch.values.size())
		return at + " has empty/mismatched times and values";
	return std::nullopt;
}

/**
 * 逐通道采样并收集 TRS 覆盖（同一 node 的多条 path 合并到同一组 T/R/S）。
 * 拆的判据 = 数据流方向：`validateChannel`（结构）→ `sampleChannel`（时间轴）→ 写入覆盖表，
 * 与外层 applyClip 的「准备 pose / 重建 local」是三个阶段，各自可独立验错。
 * ⚠️ 不记录 touched：调用方对**全部**节点重建 local，跨 clip 复用 pose 时不会状态泄漏。
 */
static std::optional<std::string> collectOverrides(const AnimationClip& clip, float t, size_t n,
	std::vector<glm::vec4>& T, std::vector<glm::vec4>& R, std::vector<glm::vec4>& S) {
	for (size_t ci = 0; ci < clip.channels.size(); ++ci) {
		const AnimationChannel& ch = clip.channels[ci];
		if (const auto err = validateChannel(ch, ci, n)) return err;
		const glm::vec4 v = sampleChannel(ch, t);
		const size_t ni = static_cast<size_t>(ch.node);
		if (ch.path == AnimationPath::Translation) T[ni] = v;
		else if (ch.path == AnimationPath::Rotation) R[ni] = v;
		else S[ni] = v;
	}
	return std::nullopt;
}

/**
 * 把 clip 在 t 采样进 pose：T/R/S 全部从 pose 缓存的 rest TRS 起，逐通道覆盖后
 * **无条件重建全部 n 个节点的 local**（未覆盖 path = rest 值，直接 composeLocal）。
 * 🔴 不能只重建 touched 节点：B 批 animationSystem 复用同一个 pose 依次采样不同 clip，
 * 只重建 touched 会让上一段动过的关节卡在上一段姿态（跨 clip 状态泄漏，回归用例钉住）。
 * 26 节点 × 一次矩阵合成每帧可忽略，换掉一整类状态泄漏。
 *
 * 失败面（全部点名）：CUBICSPLINE（明确"不支持"，绝不静默当 LINEAR）、通道 node 越界、
 * 通道 times/values 空或长度不等、pose 非 restPose 构造（rest TRS 缓存缺失）。
 */
export std::expected<void, std::string> applyClip(const AnimationClip& clip, float t, AnimPose& pose) {
	const size_t n = pose.local.size();
	if (pose.restTranslation.size() != n || pose.restRotation.size() != n || pose.restScale.size() != n)
		return std::unexpected(std::string("applyClip: pose rest TRS missing/stale — build it with restPose(graph)"));

	std::vector<glm::vec4> T = pose.restTranslation;
	std::vector<glm::vec4> R = pose.restRotation;
	std::vector<glm::vec4> S = pose.restScale;
	if (const auto err = collectOverrides(clip, t, n, T, R, S))
		return std::unexpected(*err);
	for (size_t i = 0; i < n; ++i)
		pose.local[i] = composeLocal(T[i], R[i], S[i]);
	return {};
}

/**
 * 从 start 沿父链上行，把路径压进 stack，直到根(-1) / 已完成节点 / 发现环。
 * 拆的判据 = 数据流方向：本函数只做**向上遍历 + 结构校验**（父下标越界 / 成环），
 * 不写任何世界矩阵；回代在 unwindStack。state = 0 未访问 / 1 当前栈 / 2 已完成。
 * @return 错误串（点名越界父或环节点）；成功时 stack = [start, parent, ..., 顶端祖先]
 */
static std::optional<std::string> ascendToRoot(const GltfNodeGraph& graph, int start,
	std::vector<uint8_t>& state, std::vector<int>& stack) {
	const int n = static_cast<int>(graph.parents.size());
	int cur = start;
	while (cur >= 0 && state[cur] == 0) {
		const int p = graph.parents[cur];
		if (p < -1 || p >= n)
			return std::string("node ") + std::to_string(cur) +
				" has out-of-range parent " + std::to_string(p);
		state[cur] = 1;
		stack.push_back(cur);
		cur = p;
	}
	if (cur >= 0 && state[cur] == 1)
		return std::string("node parent chain cycle detected at node ") + std::to_string(cur);
	return std::nullopt;
}

/** 自顶向下回代 world 矩阵（stack.back() 是最靠近根的祖先，其父的 world 已就绪）。 */
static void unwindStack(const GltfNodeGraph& graph, const AnimPose& pose,
	std::vector<int>& stack, std::vector<glm::mat4>& world, std::vector<uint8_t>& state) {
	while (!stack.empty()) {
		const int node = stack.back();
		stack.pop_back();
		const int p = graph.parents[node];
		world[node] = (p == -1 ? glm::mat4(1.0f) : world[p]) * pose.local[node];
		state[node] = 2;
	}
}

/** 全节点 world = 父链迭代 + 记忆化（每节点一次，O(n) 无递归）；任一节点环/越界即报错。 */
static std::optional<std::string> computeNodeWorlds(const GltfNodeGraph& graph,
	const AnimPose& pose, std::vector<glm::mat4>& world) {
	const size_t n = graph.parents.size();
	std::vector<uint8_t> state(n, 0);
	std::vector<int> stack;
	stack.reserve(n);
	for (size_t root = 0; root < n; ++root) {
		if (state[root]) continue;
		stack.clear();
		if (const auto err = ascendToRoot(graph, static_cast<int>(root), state, stack)) return err;
		unwindStack(graph, pose, stack, world, state);
	}
	return std::nullopt;
}

/**
 * 关节调色板：`palette[j] = world(joint.node) · inverseBind[j]`（资产局部空间）。
 * 三段职责 = 「算 world」（computeNodeWorlds）→ 「映射到 joint」（本函数），
 * 中间不夹任何关节逻辑；乘序写死 world·inverseBind（换序 = 变异红线）。
 *
 * 失败面（点名且两两不同，便于归因）：pose.local 长度不足、父下标越界、父链成环、
 * joint.node 越界——畸形资产返回错误字符串，绝不 UB。
 */
export std::expected<std::vector<glm::mat4>, std::string> composeJointPalette(
	const GltfNodeGraph& graph, const Skeleton& skeleton, const AnimPose& pose) {
	const size_t n = graph.parents.size();
	if (pose.local.size() < n)
		return std::unexpected(std::string("composeJointPalette: pose local count ") +
			std::to_string(pose.local.size()) + " < node count " + std::to_string(n));

	std::vector<glm::mat4> world(n, glm::mat4(1.0f));
	if (const auto err = computeNodeWorlds(graph, pose, world)) return std::unexpected(*err);

	std::vector<glm::mat4> palette(skeleton.joints.size());
	for (size_t j = 0; j < skeleton.joints.size(); ++j) {
		const int node = skeleton.joints[j].node;
		if (node < 0 || node >= static_cast<int>(n))
			return std::unexpected(std::string("skeleton joint ") + std::to_string(j) +
				" references node " + std::to_string(node) + " out of range [0, " +
				std::to_string(n) + ")");
		palette[j] = world[node] * skeleton.joints[j].inverseBind;
	}
	return palette;
}

/**
 * 骨骼动画 C1：本帧一个**蒙皮实例**的 CPU 侧顶点位置（光追动态 BLAS 的唯一输入）。
 *
 * 拆的判据 = 数据流方向 + 生命周期阶段：本函数吃「本帧调色板（composeJointPalette 的产物，
 * 资产局部空间）+ 绑定姿态位置 + 逐顶点 joints/weights（loader 平行数组的 CPU 副本）」，吐
 * **position-only** 的新顶点数组；零设备、零 ECS、零 scene data ⟹ `just test` 里能用闭式直接验。
 * 与 GPU 蒙皮（skinning.slang 的 skinVertex）是**同一公式的第二份实现**（C1 定稿接受的代价，
 * docs/骨骼动画_plan.md §3 C1）：palette 由同一处 `composeJointPalette` 产出，防漂移网 =
 * 本模块单测 + 「绑定姿态 palette=I ⟹ skinned ≡ bindPositions」恒等关系。
 *
 * 🔴 只算 position：法线/切线仍由 mesh shader 在光栅侧算，RT 的 BLAS 只需要 float3。
 * 权重整数归一化（loader 端四项和恰 65535），这里逐项除 65535；零权重项直接跳过（少一次
 * 矩阵乘，且 j=0 权重 0 时不必让 joint 0 合法）。joint 下标越界 = 该骨贡献丢弃，不 UB。
 *
 * @param palette  资产局部空间 `jointWorld·inverseBind`（长度 = jointCount）
 * @param bindPositions 绑定姿态位置（长度 = vertexCount，12B/顶点，与 BLAS 顶点格式同形）
 * @param joints   逐顶点 4 骨下标（与 bindPositions 等长同序）
 * @param weights  逐顶点 4 骨整数权重（与 bindPositions 等长同序）
 * @return 蒙皮后位置；任一平行数组长度不等 = 空（调用方据此整实例退回绑定姿态）
 */
export std::vector<glm::vec3> skinPositions(const std::vector<glm::mat4>& palette,
	const std::vector<glm::vec3>& bindPositions, const std::vector<glm::u16vec4>& joints,
	const std::vector<glm::u16vec4>& weights) {
	if (bindPositions.empty())
		return {};
	if (joints.size() != bindPositions.size() || weights.size() != bindPositions.size())
		return {};
	std::vector<glm::vec3> out(bindPositions.size());
	for (size_t v = 0; v < bindPositions.size(); ++v) {
		glm::vec3 p(0.0f);
		const auto& j = joints[v];
		const auto& w = weights[v];
		for (uint32_t k = 0; k < 4u; ++k) {
			if (w[k] == 0u || j[k] >= palette.size())
				continue;
			p += (static_cast<float>(w[k]) / 65535.0f)
				* glm::vec3(palette[j[k]] * glm::vec4(bindPositions[v], 1.0f));
		}
		out[v] = p;
	}
	return out;
}

/**
 * 一帧里一枚蒙皮实例的 CPU 蒙皮结果（objectSlot → positions）。
 *
 * 为什么带 objectSlot 而不是按数组下标隐式对齐：`RenderListState` 按 slot 稀疏持有（多数实例
 * 无蒙皮），而 `FrameDrawList` 只持 span 不持 owning；显式 slot 让执行器能直接定位动态 BLAS，
 * 也让「稀疏」这件事在数据形态上可读，不靠 "第 0 枚就是 slot 0" 这种隐含约定。
 */
export struct SkinnedPositionBatch {
	uint32_t objectSlot = 0;
	std::vector<glm::vec3> positions;
};

}  // namespace Knodax
