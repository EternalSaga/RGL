module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>  // GMF 头不经 import 传递（glm 住在 restir_window 的 GMF 里）

export module restir_window_tick;

import rlstd;
import ecs;            // RenderExtent（全分辨率判据口径）
import scene_context;  // ViewProjection / TaaState / SceneBounds / RenderOrigin
import restir_window;  // reprojectionDisplacementPx / selectRestirHistoryWindow / RestirHistoryLive
import coordinate_rebase;  // toRelative（绝对 → 渲染相对的唯一换算入口，不在这里重写减法）
import diagnostics;    // frameStats 门（每 60 帧一行读数）
import rllogger;

namespace RGL {

/**
 * 帧循环侧的**唯一**位移生产点：systems 链跑完之后、drawFrame 之前调用一次，
 * 把本帧重投影位移写进 `RestirHistoryLive::reprojectionPx`。节点体只读这个数，
 * 不再自己读 ECS / 矩阵（单一真相源 = 这一处）。
 *
 * 拆的判据 = 数据流方向与生命周期阶段：本函数活在帧循环（能同时看到本帧
 * ViewProjection 与 TaaState 的 prev* 簿记），而调用点在 `rtgi_restir_impl` 的节点体
 * 活在录制期（零 entt、只读载体）。把它塞回节点体就会让渲染器反过来读 ECS，
 * 正是本刀明令禁止的那条边。
 *
 * 口径：用未抖矩阵（projUnjittered / prevProjUnjittered）避开 TAA 抖动；
 * 代表点先过 payloadMotion（含渲染原点跳变补偿）再投 prevVP，与 shader 的
 * `restir_temporal.comp.slang:384` 逐字同形。静止机位两个矩阵逐位相同 ⟹
 * 位移恒 0 ⟹ 选静止档 ⟹ push 与改前逐位相同。
 *
 * @param rg      registry（读 ViewProjection / TaaState / SceneBounds / RenderOrigin /
 *                RenderExtent / RestirHistoryLive）
 * @param frame   帧号（只用于诊断日志；frame 0 的 prev* 是单位阵，强制位移 0）
 * @param diag    是否打诊断（= diagnostics.frame_stats > 0；每 60 帧一行）
 */
export void updateRestirWindowLive(entt::registry& rg, uint64_t frame, bool diag) {
	auto* holder = rg.ctx().find<std::shared_ptr<RestirHistoryLive>>();
	if (holder == nullptr || *holder == nullptr)
		return;  // 门关/未装配 = 零写入；节点体也不会在门关时注册
	RestirHistoryLive& live = **holder;
	if (frame == 0u) {
		live.reprojectionPx = 0.0f;  // 首帧没有上一帧簿记（shader 侧 historyValid=0 兜底）
		return;
	}
	const auto& vp = rg.ctx().get<ViewProjection>();
	const auto& taa = rg.ctx().get<TaaState>();
	const auto& bounds = rg.ctx().get<SceneBounds>();
	const auto& origin = rg.ctx().get<RenderOrigin>();
	const auto& extent = rg.ctx().get<RenderExtent>();

	// SceneBounds::center 是绝对层，view/proj 吃的是渲染相对空间（cameraView 的口径）；
	// 换算走 coordinate_rebase::toRelative —— 全仓唯一的「绝对 → 相对」入口，
	// 不在这里写第二份减法（原点跳变帧的第二份减法就是债-215 那类偏置的温床）。
	const glm::vec3 centerRel = toRelative(glm::dvec3(bounds.center), origin.position);
	const glm::mat4 curVP = vp.projUnjittered * vp.view;
	const glm::mat4 prevVP = taa.prevProjUnjittered * taa.prevView;
	live.reprojectionPx = reprojectionDisplacementPx(curVP, prevVP, taa.payloadMotion,
		vp.view, vp.projUnjittered[0][0], centerRel,
		glm::vec2{static_cast<float>(extent.width), static_cast<float>(extent.height)});

	if (diag && frame % 60u == 0u) {
		if (auto* logger = RLLogger::getInstance())
			logger->info("restir window: frame {} reproj={:.4f}px sel={} (static {} / motion {} @ {:.2f}px)",
				frame, live.reprojectionPx,
				selectRestirHistoryWindow(live.reprojectionPx, live.tuning),
				live.tuning.staticWindow, live.tuning.motionWindow, live.tuning.thresholdPx);
	}
}

}  // namespace RGL
