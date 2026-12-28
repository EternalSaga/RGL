module;
#include <glm/glm.hpp>

export module restir_window;

import kdxstd;  // uint32_t 等 STL 类型（GMF 不引 STL 头，纪律见 checks）

/**
 * restir_window —— ReSTIR 时域窗的**运动自适应裁决**（kdxbase，纯值零设备）本仓自定。
 *
 * ## 为什么单独一个模块（拆的判据 = 数据流方向 + 生命周期阶段）
 *
 * 债-215 的 Pareto（docs/在飞帧_plan.md §4.2.7）给出一对互相冲突的读数：
 *  - 把 `rtgi.restir_history` 全局 8→2：狐狸脚下亮环峰值 +21.64%→+3.49%，但 GI 通道
 *    静止帧间闪烁 +16%（本项目专门治过的一条线，不接受）；
 *  - 按重投影位移连续降权（D_disp）：压制强但静止噪声 ×2.10（TAA 抖动进判据）。
 * 本模块把两件事**分开**：① 算出「本帧接收面换没换」的纯几何读数；② 用一条阶跃把
 * 静止/慢速钉回 8、大幅运动降到 2。它不认识 entt / render graph / VkDevice，
 * 输入全是上一帧已经算好的矩阵与一个代表点，输出只有一个 uint32 窗长 ⟹ `just test`
 * 可直接测；写活值的 tick 住 kdxframe 的 `restir_window_tick`，消费活值的节点体住
 * `rtgi_restir_impl`，两处都不在本模块复制判据。
 *
 * ## 阈值推导（设计裁决，不是扫参扫出来的）
 *
 * 判据 = 「亚像素位移无成本，≥1 个全分辨率像素才算换接收面」。
 *  - 下沿 0.5 全像素 = 半个像素 = 抖动幅度（±0.5 px），此处必须仍判静止；
 *  - 上沿 1.0 全像素 = 一个接收面纹素（Pareto 的 D 档同样口径）；
 *  - 两档之间**取阶跃在 1.0 px**，不做 smoothstep（连续降权在静止档会把抖动带进来，
 *    这正是 D_disp ×2.10 的机制）。
 *  - 位移取值用**未抖** proj·view（ViewProjection::projUnjittered / TaaState::
 *    prevProjUnjittered），并把当前代表点先过 `taaMotion`（与 restir_temporal.comp.slang
 *    :384 的重投影逐字同形）——这样静止机位的抖动（±0.5 px）与原点吸附（6.25 cm）
 *    都不进判据：前者矩阵未抖、后者被 motion 精确补偿。出厂锚因此构造性不变。
 *  - 运动量级校核：Pareto 激励 0.167 m/帧、视深 ≈9 m、f≈869 px；本模块取屏幕
 *    NDC x=+0.5 处的代表点（不取画面中心——纯 dolly 正对中心时中心点位移恒 0，
 *    检测器会瞎），该点帧间位移 ≈0.5·(0.167/9)·halfW ≈ 6.5 px @1400 宽，
 *    离 1.0 px 阈值有一档以上余量。敏感度 = 0.5 / 1.0 px 两档实测
 *    （docs/在飞帧_plan.md §4.2.8）。
 *
 * 两档取值 8 / 2 来自 Pareto 表：8 = 出厂窗（静止无偏、帧间闪烁地板）；
 * 2 = 峰值 +3.49%（地板量级）且运动噪声 ×1.03 的拐点。配置 `rtgi.restir_history`
 * 仍是静止档的上限（0 = k4n 对照臂），运动档 = min(静止档, 2)——把用户显式设的
 * 0/1 重新抬高是不合法的。
 */

namespace Knodax {

/** 静止/慢速档 = 出厂 `rtgi.restir_history` 默认值（规格 §5.2 的时域窗长）。 */
export inline constexpr uint32_t kRestirWindowStatic = 8u;
/** 大幅运动档 = Pareto rh2 拐点（峰值 +3.49% / 亮区 +0.26%）。 */
export inline constexpr uint32_t kRestirWindowMotion = 2u;
/** 阶跃阈值：1 个全分辨率像素 = 一个接收面纹素（推导见文件头）。 */
export inline constexpr float kRestirWindowThresholdPx = 1.0f;

/**
 * 窗长的运行期裁决参数。静止档来自配置（不是硬编码 8），运动档由它派生，
 * 因此 `rtgi.restir_history=0` 的 k4n 对照臂不会被自适应逻辑偷偷复活历史。
 */
export struct RestirWindowTuning {
	uint32_t staticWindow = kRestirWindowStatic;
	uint32_t motionWindow = kRestirWindowMotion;
	float thresholdPx = kRestirWindowThresholdPx;
};

/**
 * 单一真相源载体：帧循环每帧写 `reprojectionPx`（全分辨率像素），
 * `RtgiRestirTemporal::record` 每帧读它选窗。两者都不各自算一遍位移；
 * 装配层 emplace 一次 shared_ptr 进 registry ctx，再把同一个指针交给节点体
 * （与 `RtgiDenoiseLive` 同型：配置/帧循环写，节点体只读）。
 */
export struct RestirHistoryLive {
	float reprojectionPx = 0.0f;
	RestirWindowTuning tuning{};
};

/**
 * 世界点（**渲染相对空间**，与 `ViewProjection::view` 同口径）→ 全分辨率像素坐标，
 * y 向下（与 shader 的 `uv = 0.5 − ndc·0.5` 同式）。w≤0 的点返回 (0,0) 由调用方
 * 用判据挡掉（代表点按构造在相机前方，正常不会命中）。
 */
export inline glm::vec2 projectWorldToPixel(const glm::mat4& vp, const glm::vec3& world,
	glm::vec2 fullExtent) {
	const glm::vec4 clip = vp * glm::vec4(world, 1.0f);
	if (!(clip.w > 0.0f))
		return glm::vec2{0.0f};
	const float invW = 1.0f / clip.w;
	return glm::vec2{(clip.x * invW * 0.5f + 0.5f) * fullExtent.x,
		(0.5f - clip.y * invW * 0.5f) * fullExtent.y};
}

/**
 * 本帧重投影屏幕位移（全分辨率像素）的**唯一算式**。
 *
 * 🔴 **与 shader 的重投影不是同一条公式，刻意的**（重投影阶段 B 的裁决，V24）：
 * 本函数是 CPU 侧的**预算窗口近似**——未抖矩阵 + 代表点，只回答「这一帧算不算大运动」；
 * shader（`restir_temporal.comp.slang`）吃的是**抖动后**的 `prevViewProj` 做逐像素重投影。
 * 两者不能合并（一个要稳定判档、一个要逐像素正确），也不能互相校验数值；名字各带
 * `Displacement` / `prevViewProj` 就是为了不再被读成同一个量。本裁决不改公式。
 *
 * @param curVP      本帧未抖 proj·view（渲染相对空间 → clip）
 * @param prevVP     上一帧未抖 proj·view（= TaaState::prevProjUnjittered * prevView）
 * @param motion     本帧 TAA payloadMotion（当前渲染空间 → 上一帧渲染空间，含 ΔO 补偿）
 * @param curView    本帧 view（取相机右向量用，mat 的前三行第一列）
 * @param proj00     本帧未抖投影的 [0][0]（f/aspect，NDC/视深单位）
 * @param centerRel  场景包围球中心的**渲染相对空间**坐标（= toRelative(center, origin)）
 * @param fullExtent 全分辨率渲染网格（像素）
 *
 * 代表点 = centerRel + right · (0.5 · depth / proj00)，即当前帧屏幕 NDC x=+0.5、
 * 与中心同视深的那个点。取画面中心在纯 dolly 下位移恒 0，会把运动漏判成静止。
 */
export inline float reprojectionDisplacementPx(const glm::mat4& curVP, const glm::mat4& prevVP,
	const glm::mat4& motion, const glm::mat4& curView, float proj00,
	const glm::vec3& centerRel, glm::vec2 fullExtent) {
	const float depth = -(curView * glm::vec4(centerRel, 1.0f)).z;
	if (!(depth > 0.0f) || !(proj00 > 0.0f))
		return 0.0f;
	const glm::vec3 right{curView[0][0], curView[1][0], curView[2][0]};
	const glm::vec3 representative = centerRel + right * (0.5f * depth / proj00);
	const glm::vec2 curPx = projectWorldToPixel(curVP, representative, fullExtent);
	// 与 restir_temporal.comp.slang:384 逐字同形：先 motion 投到上一帧渲染空间，再 prevVP。
	const glm::vec4 inPrev = motion * glm::vec4(representative, 1.0f);
	const glm::vec2 prevPx = projectWorldToPixel(prevVP, glm::vec3(inPrev), fullExtent);
	return glm::length(curPx - prevPx);
}

/** 阶跃选窗：位移 < 阈值取静止档（含 0 → 8），否则取运动档。 */
export inline uint32_t selectRestirHistoryWindow(float displacementPx,
	const RestirWindowTuning& tuning) {
	return displacementPx < tuning.thresholdPx ? tuning.staticWindow : tuning.motionWindow;
}

}  // namespace Knodax
