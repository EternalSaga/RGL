module;
#include <entt/entt.hpp>  // tick 签名含 entt::registry

/**
 * param_panel_engine —— 渲染参数面板的**引擎线程驱动**（rleditor: `game/editor`；零 wx / 零设备）。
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

import rlstd;
import param_bridge;   // ParamBridge / buildParamSnapshot / applyParamWrites
import param_registry; // ParamPage
import param_pages;    // buildDebugParamPages
import asset_table;    // AssetTable（材质写入通道）
import profiler;       // profilerSnapshotNow
import timing_util;    // steadyNowNs / toMs

namespace RGL {

/**
 * 参数面板引擎侧状态：帧率窗口平均 + 每帧发布快照。
 *
 * 生命周期 = 一次编辑器会话；只在引擎线程调用，无锁（bridge 内部自己加锁）。
 */
export class ParamPanelEngine {
  public:
	/**
	 * 帧边界 tick：取写请求 → 建页并应用 → 发布整份快照（含性能读数）。
	 * @param rg 场景 registry（读/写 SceneEnv / Tuning / SelectedObject / DebugPanelState）
	 * @param assets 资产表（材质写入通道）
	 * @param bridge 与 wx 线程共享的参数值通道
	 */
	void tick(entt::registry& rg, RGL::AssetTable& assets, ParamBridge& bridge) {
		const std::vector<ParamWrite> writes = bridge.takeWrites();
		std::vector<ParamPage> pages = buildDebugParamPages(rg, assets);
		applyParamWrites(pages, writes);  // 回调读实时来源：写后 buildParamSnapshot 立即看到新值

		const uint64_t nowNs = steadyNowNs();
		float frameMs = 0.0f;
		if (lastFrameNs != 0) {
			frameMs = static_cast<float>(toMs(nowNs - lastFrameNs));
			samples[nextSample] = static_cast<double>(frameMs);
			nextSample = (nextSample + 1) % samples.size();
			if (sampleCount < samples.size())
				++sampleCount;
		}
		lastFrameNs = nowNs;

		ParamPerfView perf;
		perf.frameMs = frameMs;
		if (sampleCount > 0) {
			double sum = 0.0;
			for (size_t i = 0; i < sampleCount; ++i)
				sum += samples[i];
			const double avgMs = sum / static_cast<double>(sampleCount);
			perf.fps = avgMs > 0.0 ? static_cast<float>(1000.0 / avgMs) : 0.0f;
		}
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

  private:
	uint64_t lastFrameNs = 0;                 ///< 上一帧 tick 的 steady 时钟（ns）
	std::array<double, 60> samples{};         ///< 最近 60 帧间隔窗口（ms）
	size_t nextSample = 0;                    ///< 下一个写入槽
	size_t sampleCount = 0;                   ///< 窗口里有效样本数
};

}  // namespace RGL
