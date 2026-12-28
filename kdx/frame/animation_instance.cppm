module;
#include <entt/entt.hpp>  // 逐实例组件读写（try_get<AnimationState>）——同 rigid_motion 的 GMF 口径
#include <glm/glm.hpp>
#include <fmt/format.h>   // 采样失败的点名串（与搬出前同一份文案，逐字不变）
/**
 * animation_instance —— **逐实例**动画求值接缝（kdxframe，零设备调用、不写 scene data）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `animationSystem`（`ecs:impl`）管的是**一帧一次**的簿记：spin / 灯钟 / 刚性激励 / 速度快照 /
 * 调色板容量与发布顺序。本模块管的是**一实体一次**的求值：这枚实例该播哪个 clip、时间是多少、
 * 采出哪份关节调色板、要不要顺手算 CPU 蒙皮位置。两者失效形态不同轴——
 * 前者错了是"整帧历史/速度错位"，后者错了是"这只箱子半开/主角脚不迈"。
 *
 * 触发点是硬的：搬入逐实例状态之前 `ecs_impl.cppm` 实测 **493/500 代码行**（现算，不是缓存），
 * 加"有组件走实例、没组件走全局"这条分支必然顶破 500。按 `rigid_motion` / `velocity_motion`
 * 的先例拆（那两条也是同一处护栏触发的），**不压行数、不改判据**。
 *
 * ## 全局 / 实例两条路径的唯一分岔在本模块
 * `resolveInstanceAnimation` 只此一处判 `try_get<AnimationState>`：
 * - **缺组件** ⟹ 返回 `{全局 clipName, 全局 time, loop=true}`，调用侧算式与搬出前逐字相同
 *   （旧场景不挂组件 ⟹ 门关与 Fox/出厂/QA 档逐位不变，这是本文件的红线）；
 * - **有组件** ⟹ 实例覆盖 clip / 时间 / loop；帧驱动路径吃 `startStep` 的步号纯函数
 *   （`animation::instanceFrameTime`），dt 路径累加组件自持的 `time`。
 * 时间数学不在这里（住 `kdx/base/animation.cppm` 的 `sampleTime` / `instanceFrameTime` /
 * `animationFinished`，`just test` 直接钉 = tests/test_animation_state.cppm）；本模块只做
 * "读哪个字段、调哪个函数"的取值选择。
 *
 * ## 失败口径逐字搬出
 * clip 找不到 / 采样失败 / 调色板合成失败 = `logger->error` 点名 objectSlot+asset+clip，
 * 该实例退回绑定姿态或不挂蒙皮——文案与搬出前逐字相同（截图与日志对账不许因搬移漂）。
 * 纯搬移的无损性由 `just test` 用例数与 village / mesh_cell 旧锚逐字节不变共同兜。
 */
export module animation_instance;

import kdxstd;
import scene_context;      // SceneAnimation / AnimationState / MeshRef
import animation;          // restPose / applyClip / composeJointPalette / skinPositions + 时间纯函数
import asset_table;        // MeshAsset / ModelSkeletalData（bundle 与骨架的宿主）
import render_list;        // RenderListState（调色板与 CPU position 的发布容器）
import frame_time;         // FrameTime（本帧步号与限幅 dt）
import kdxlogger;

namespace Knodax {

/** 一枚实例本帧的动画取值（解析结果；`time` 是**未归一**的原始时间，归一在采样处按 loop 做）。 */
export struct InstanceAnim {
	std::string_view clipName;    ///< 交给 pickAnimationClip（空 = 该 bundle 的第一个 clip）
	float time = 0.0f;            ///< 原始采样时间（秒）
	bool loop = true;             ///< false = 一次性片段（夹到末帧）
	AnimationState* state = nullptr;  ///< 本实例组件（nullptr = 走全局，无状态可写）
};

/**
 * clip 解析（空名 = 第一个；按名字找不到 = nullptr，由调用方点名）。
 * 拆的判据 = 数据流方向：本函数只做「名字 → 指针」的结构选择，不采样、不写 scene data。
 */
export const AnimationClip* pickAnimationClip(const ModelSkeletalData& bundle,
	std::string_view clipName) {
	if (clipName.empty())
		return bundle.animations.empty() ? nullptr : &bundle.animations.front();
	for (const auto& candidate : bundle.animations)
		if (std::string_view{candidate.name} == clipName)
			return &candidate;
	return nullptr;
}

/**
 * 全局动画时钟推进一步（`frameDriven` = 步号纯函数 / 否则 dt 累积 × speed）。
 * 一帧一次，**不在**实体循环里——每条蒙皮实例都推一次会让 dt 路径的时间随实例数漂。
 */
export void advanceAnimationClock(SceneAnimation& anim, const Knodax::FrameTime& ft) {
	if (anim.frameDriven) {
		anim.stepIndex = ft.stepIndex;
		anim.time = static_cast<float>(anim.stepIndex) * anim.frameSeconds;
		return;
	}
	anim.time += ft.dtSeconds * anim.speed;
}

/**
 * 解析一枚实例本帧该播什么（唯一的全局/实例分岔点，契约见本文件头）。
 * dt 路径会在**有组件**时累加组件自持的 `time`（帧驱动路径不改组件，纯读步号）。
 */
export InstanceAnim resolveInstanceAnimation(entt::registry& rg, entt::entity e,
	const SceneAnimation& anim, const Knodax::FrameTime& ft) {
	auto* st = rg.try_get<AnimationState>(e);
	if (st == nullptr)
		return InstanceAnim{.clipName = anim.clipName, .time = anim.time, .loop = true};
	if (!anim.frameDriven)
		st->time += ft.dtSeconds * st->speed;
	const float time = anim.frameDriven
		? instanceFrameTime(ft.stepIndex, st->startStep, anim.frameSeconds, st->speed)
		: st->time;
	return InstanceAnim{.clipName = st->clipName, .time = time, .loop = st->loop, .state = st};
}

/** 一次性片段（loop=false）越过末帧 ⟹ 组件 `finished=true`；走全局的实例无事可做。 */
export void markInstanceFinished(const InstanceAnim& ia, const AnimationClip& clip) {
	if (ia.state != nullptr)
		ia.state->finished = animationFinished(ia.time, clip.duration, ia.loop);
}

/**
 * 单实例采样 + 调色板合成（纯计算 + 点名日志，不写 scene data）。
 * 拆的判据 = 生命周期阶段：「时间 t/clip → 姿态 → 调色板」是求值阶段，调用方的容量检查与
 * 写表是发布阶段；两阶段失败形态不同（前者是坏资产，后者是容量溢出）。采样错一律退回
 * rest（不崩、不半蒙皮），applyClip 本身先校验后写 local 故失败时 pose 仍可复用，这里仍
 * 显式重建一份，让「退回 rest」成为可见的单一出口。
 * @param loop true = 循环归一；false = 夹到 duration 保留末帧（一次性片段）
 */
export std::optional<std::vector<glm::mat4>> sampleInstancePalette(
	const ModelSkeletalData& bundle, const Skeleton& skeleton, const AnimationClip& clip,
	float animTime, bool loop, uint32_t objectSlot, uint32_t assetId, KDXLogger* logger) {
	AnimPose pose = restPose(bundle.nodes);
	const float t = sampleTime(animTime, clip.duration, loop);
	if (const auto err = applyClip(clip, t, pose); !err.has_value()) {
		if (logger) logger->error("animation: objectSlot {} asset {} clip '{}' t={} 采样失败：{}；"
			"退回绑定姿态", objectSlot, assetId, clip.name, t, err.error());
		pose = restPose(bundle.nodes);
	}
	auto palette = composeJointPalette(bundle.nodes, skeleton, pose);
	if (!palette) {
		if (logger) logger->error("animation: objectSlot {} 调色板合成失败: {}",
			objectSlot, palette.error());
		return std::nullopt;
	}
	return std::move(*palette);
}

/**
 * 骨骼动画 C1：把一枚蒙皮实例的 CPU position-only 结果发布进 `RenderListState`。
 * 拆的判据 = 数据流方向 + 生命周期阶段：调色板已合成之后，"要不要给光追算 position / 长度
 * 失配怎么出声"是发布阶段的一件事，与采样/容量检查各自可独立验错；抽出来也让
 * `animationSystem` 的实体循环 lambda 不撞 15 认知复杂度红线。
 */
export void appendCpuSkinPositions(uint32_t objectSlot, uint32_t assetId,
	const Knodax::MeshAsset& asset, const std::vector<glm::mat4>& palette, bool needed,
	Knodax::RenderListState& state, KDXLogger* logger) {
	if (!needed || !asset.bindPositions || !asset.skinJoints || !asset.skinWeights)
		return;
	auto positions = skinPositions(palette, *asset.bindPositions, *asset.skinJoints,
		*asset.skinWeights);
	if (positions.size() != asset.vertexCount) {
		if (logger)
			logger->error("animation: objectSlot {} asset {} CPU 蒙皮输入长度失配"
				"（绑定 {} / joints {} / weights {} / 期望 {}）——该实例不更新动态 BLAS",
				objectSlot, assetId, asset.bindPositions->size(),
				asset.skinJoints->size(), asset.skinWeights->size(), asset.vertexCount);
		return;
	}
	state.skinnedPositions.push_back(Knodax::SkinnedPositionBatch{
		.objectSlot = objectSlot, .positions = std::move(positions)});
}

}  // namespace Knodax
