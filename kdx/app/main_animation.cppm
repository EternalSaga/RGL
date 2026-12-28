module;
#include <entt/entt.hpp>   // 启动预检遍历的 registry 视图
#include <fmt/format.h>    // 抛错消息的点名拼接
export module main:animation;

import main;  // clang 不给分区 impl 单元隐式 import 主接口——必须显式
import kdxstd;
import runtime_config;  // RuntimeConfig（签名类型；主接口的 import 不向分区传递可见性）
import scene_config;    // SceneConfig（场景名，错误信息点名用）
import scene_context;  // MeshRef（蒙皮实例视图）
import asset_table;    // AssetTable / MeshAsset / ModelSkeletalData
import scene_data;     // kSceneDataJointPaletteCapacity（调色板容量常量唯一真相源）
import kdxlogger;

namespace Knodax {

/**
 * 骨骼动画 B1b/B2：启动期动画预检（门关 = 零开销直接返回，出厂路径逐位不变）。
 *
 * 拆的判据 = 生命周期阶段 + 输入输出类型：本分区只在**实体注册之后、帧循环之前**吃
 * `registry + AssetTable + RuntimeConfig + SceneConfig`，吐「通过 + INFO 日志」或抛异常；
 * 不碰任何 GPU 资源、不构造 ctx、不进帧循环。main:impl 的失效形态是「装配顺序/悬空指针」，
 * 本分区的失效形态是「门开了但少蒙皮 / clip 拼错 / 有蒙皮却没动画」——静默回落会画绑定姿态
 * 而画面"照常显示"，是本项目反复登记的假绿。两类 throw 无一条重合，故独立成分区。
 *
 * 两道预检：
 *   ① 容量（B1b）：实例×关节 ≤ kSceneDataJointPaletteCapacity，超了抛并点名（运行期
 *      animationSystem 再兜一次 logger->error + 整实例退回无蒙皮，但那已经是画面残缺）。
 *   ② clip 存在性（B2）：clipName 非空时每份骨骼 bundle 必须能找到同名 clip；空名 = 取
 *      front() 时 bundle 有 0 段动画即抛。任一失败点名场景 / 资产 / objectSlot / 可用 clip。
 */
export void precheckAnimation(entt::registry& registry, const AssetTable& assets,
	const RuntimeConfig& runtime, const SceneConfig& scene) {
	if (!runtime.animationEnabled)
		return;
	const std::string sceneLabel = scene.sceneProfileName.empty()
		? scene.modelPath : scene.sceneProfileName;

	uint64_t total = 0;
	uint32_t instances = 0;
	registry.view<MeshRef>().each([&](const MeshRef& ref) {
		const auto& asset = assets.get(ref.asset);
		if (asset.skeletalIndex == kInvalidIndex || asset.jointCount == 0 || asset.skinIndex < 0)
			return;  // 非蒙皮实例：两道预检共用同一条守卫
		total += asset.jointCount;
		++instances;

		const auto& bundle = assets.getSkeletalData(asset.skeletalIndex);
		std::string available;
		for (const auto& clip : bundle.animations) {
			if (!available.empty()) available += ", ";
			available += "'" + clip.name + "'";
		}
		bool found = false;
		for (const auto& clip : bundle.animations)
			if (clip.name == runtime.animationClip) { found = true; break; }
		if (!runtime.animationClip.empty() && !found)
			throw std::runtime_error(fmt::format(
				"animation.enabled=true clip 启动预检失败：场景 {} 资产 {} objectSlot {} "
				"找不到 clip '{}'；可用 clip: [{}]",
				sceneLabel, ref.asset, ref.objectSlot, runtime.animationClip, available));
		if (runtime.animationClip.empty() && bundle.animations.empty())
			throw std::runtime_error(fmt::format(
				"animation.enabled=true 但场景 {} 资产 {} objectSlot {} 的蒙皮 bundle 没有任何 clip"
				"（空 clipName = 取第一个；开了播放门却没动画是假绿）",
				sceneLabel, ref.asset, ref.objectSlot));
	});

	if (total > kSceneDataJointPaletteCapacity)
		throw std::runtime_error(fmt::format(
			"animation.enabled=true 关节调色板启动预检失败：场景 {} 个蒙皮实例共需 {} 条 > 容量 {} "
			"(实体×关节数；减实例或扩 kSceneDataJointPaletteCapacity)",
			instances, total, kSceneDataJointPaletteCapacity));
	if (auto* logger = KDXLogger::getInstance()) {
		logger->info("animation 调色板预检：{} 实例 / {} 条关节矩阵 / 容量 {}（B2 clip 播放）",
			instances, total, kSceneDataJointPaletteCapacity);
		logger->info("animation clip 预检：{} 个蒙皮实例 / clip '{}' / {} / frameDriven={}",
			instances, runtime.animationClip,
			runtime.animationFrameDriven ? "帧驱动" : "dt 累积",
			runtime.animationFrameDriven);
	}
}

}  // namespace Knodax
