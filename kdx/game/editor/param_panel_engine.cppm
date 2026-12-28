module;
#include <entt/entt.hpp>  // tick 签名含 entt::registry

/**
 * param_panel_engine —— 渲染参数面板的**引擎线程驱动**（kdxeditor: `game/editor`；零 wx / 零设备）。
 *
 * 每帧帧边界做四件事（`ConfigReloadHook` 末尾挂一次）：
 * 1. 取走 wx 线程提交的参数写请求；
 * 2. 重建 `ParamPage` 列表（`buildDebugParamPages`），把写请求应用到真实回调；
 * 3. 汇总帧率 + profiler 读数；
 * 4. 发布整份 `ParamPanelSnapshot` 到 `ParamBridge`（wx 线程只读快照）。
 *
 * 写冲突 / 线程边界与 `EditorProtocol` 相同：引擎是唯一写者，wx 只提交意图/读快照。
 * 判据 = tests/test_param_bridge.cppm（协议 / 写回）+ 无头探针（页面可见性）。
 */

export module param_panel_engine;

import kdxstd;
import param_bridge;   // ParamBridge / buildParamSnapshot / applyParamWrites
import param_registry; // ParamPage
import param_pages;    // buildDebugParamPages
import asset_table;    // AssetTable（材质写入通道）
import profiler;       // profilerSnapshotNow

namespace Knodax {

/**
 * 参数面板引擎侧状态：每帧发布页与 profiler 细节快照。
 *
 * fps / frameMs / 1% low 的测量与汇总归引擎 owner 的 `FramePerfTracker`，编辑器经 1Hz ticket
 * 查询取回（见 `editor_ticket`）；本类不再自采时钟、不维护第二份滑动窗口，也不在每帧调用
 * 汇总排序。状态槽只保留 profiler 帧窗口细节与页面快照。
 *
 * 生命周期 = 一次编辑器会话；只在引擎线程调用，无锁（bridge 内部自己加锁）。
 */
export class ParamPanelEngine {
  public:
	/**
	 * 帧边界 tick：取写请求 → 建页并应用 → 发布整份快照（含 profiler 细节）。
	 * @param rg 场景 registry（读/写 SceneEnv / Tuning / SelectedObject / DebugPanelState）
	 * @param assets 资产表（材质写入通道）
	 * @param bridge 与 wx 线程共享的参数值通道
	 */
	void tick(entt::registry& rg, Knodax::AssetTable& assets, ParamBridge& bridge) {
		const std::vector<ParamWrite> writes = bridge.takeWrites();
		std::vector<ParamPage> pages = buildDebugParamPages(rg, assets);
		applyParamWrites(pages, writes);  // 回调读实时来源：写后 buildParamSnapshot 立即看到新值

		ParamPerfView perf;
		const ProfilerSnapshot prof = profilerSnapshotNow();
		perf.profilerEnabled = prof.enabled;
		perf.frame = prof.frame;
		perf.sampleFrames = prof.sampleFrames;
		perf.lastFrameMs = prof.lastFrameMs;
		perf.frameAvgMs = prof.frameAvgMs;
		perf.cpuRecordAvgMs = prof.cpuRecordAvgMs;
		perf.gpuFrameAvgMs = prof.gpuFrameAvgMs;
		bridge.publish(buildParamSnapshot(pages, perf));
	}
};

}  // namespace Knodax
