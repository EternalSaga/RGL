/**
 * point_evssm_layout —— 点光 EVSSM 面图集的**纯布局数学**（kdxbase，零设备、零 ECS）。
 *
 * ## 为什么是一个独立模块（拆的判据 = 职责边界，不是行数余量）
 * 这里的三个函数是 CPU 数据填充（render_list 的选灯/面矩阵）、shader 契约常量（face atlas
 * 列数/mip 数）与后续 GPU 深度/矩渲染器、单测**共用的同一份算术**。放进 `render_list_*`：
 * 测试要拖进 entt/scene 上下文；放进 `scene_data*`：那族是「字节布局与写端」，不含「投影怎么算」。
 * 它只吃标量与 glm 值、只吐标量/矩阵 ⟹ 归 kdxbase（AGENTS 分层：kdxbase 无设备依赖）。
 *
 * ## 面序约定（与 `PointShadowFaceBlock::viewProj` 的下标一一对应）
 * `0 = +X, 1 = −X, 2 = +Y, 3 = −Y, 4 = +Z, 5 = −Z`（立方体图的常见 face 顺序）。
 * `lookAt(eye, eye + forward, up)` 的 up 必须与 forward 不共线：
 *  · 四个侧面（±X/±Z）用世界 +Y；
 *  · 两极（±Y）用 ∓Z（+Y 面用 −Z、−Y 面用 +Z）——两面彼此不镜像，且都垂直于 forward。
 * 投影 = 90° 竖直 FOV、aspect 1（立方体面是正方形）⟹ 水平 FOV 同为 90°。
 * 本仓启用 `GLM_FORCE_RADIANS` ⟹ `glm::radians()` 是恒等函数，角度换算**手写**
 * （同 camera.cppm 的约定），这里直接取 `glm::half_pi<float>()`。
 *
 * 深度约定 = 本仓的 `GLM_FORCE_DEPTH_ZERO_TO_ONE`（Vulkan z ∈ [0,1]，`composeProj` 同源）。
 */
module;
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>          // glm::half_pi
#include <glm/gtc/matrix_transform.hpp>  // glm::lookAt
export module point_evssm_layout;

import kdxstd;
import camera;  // composeProj（渲染器与编辑器拾取共用的唯一投影构造）

namespace Knodax {

/** 点光 EVSSM 图集的派生布局（一个 tile 网格里的立方体面拼图）。 */
export struct PointEvssmAtlasLayout {
	uint32_t cols = 0;       ///< tile 网格列数 = ceil(sqrt(6·maxLights))（网格是 cols×cols）
	uint32_t atlasSize = 0;  ///< 图集边长（像素）= cols × faceResolution
	uint32_t mipLevels = 0;  ///< 每 tile mip 链级数 = min(8, floor(log2(faceRes)) + 1)
	uint32_t maxMip = 0;     ///< 最大 mip 下标 = mipLevels − 1（0 表示无链）
};

/**
 * 图集布局（确定性整数算术：不漏浮点、不依赖 std 版本）。
 *
 * · `cols` = 最小的 c 使 c² ≥ 6·maxLights（= ceil(sqrt(6·maxLights))；maxLights = 0 → 0）；
 * · `atlasSize` = cols × faceResolution（每面一个 tile，tile 边长 = faceResolution）；
 * · `mipLevels` = min(8, floor(log2(faceResolution)) + 1)（8 级上限与方向光 EVSSM 图集同口径；
 *   faceResolution = 0 → 0 级，调用方本就不该传 0，这里只保证不 UB）。
 * @param maxLights 图集要容纳的点光灯数（预算，通常是 min(policy.evssmMaxLights, 8)）
 * @param faceResolution 单面边长（2 的幂，配置校验在 shadow_config）
 * @return 四元组布局
 */
export [[nodiscard]] PointEvssmAtlasLayout pointEvssmAtlasLayout(uint32_t maxLights,
	uint32_t faceResolution) {
	PointEvssmAtlasLayout out;
	const uint32_t faces = 6u * maxLights;
	while (out.cols * out.cols < faces)
		++out.cols;
	out.atlasSize = out.cols * faceResolution;
	uint32_t levels = 0;
	if (faceResolution > 0) {
		uint32_t res = faceResolution;
		while (res > 1u) {
			res >>= 1u;
			++levels;  // floor(log2(faceResolution))
		}
		++levels;  // + 1 = mip0..maxMip 的级数
	}
	out.mipLevels = std::min(levels, 8u);
	out.maxMip = out.mipLevels > 0 ? out.mipLevels - 1u : 0u;
	return out;
}

/**
 * 立方体单面透视投影的近平移面：`clamp(0.01 × range, 0.02, 0.25)`（米）。
 *
 * 为什么按灯范围比例而不是固定值：范围 100 m 的街灯用 0.02 m 近面 = 前 0.02 m 的遮挡体
 * 全被裁掉（自阴影/接触处漏光），而范围 5 m 的室内灯用 0.25 m 近面 = 半米内的一切都不进深度图。
 * 1% 比例 + [0.02, 0.25] 夹取是 v1 的保守档，Phase 0 标定后可改（纯函数 = 改一处、测试同源）。
 * @param range 灯影响半径（米）
 * @return 近平面（米）
 */
export [[nodiscard]] float pointEvssmNearPlane(float range) {
	return std::clamp(0.01f * range, 0.02f, 0.25f);
}

/**
 * 点光一个立方体面的 view-proj（面序与 up 约定见模块头注释）。
 *
 * 灯位置必须是**渲染相对空间**（shader 的世界坐标同空间；绝对层只在 CPU 与相机/原点相减处）。
 * 透视投影：90° 竖直 FOV、aspect = 1、near = pointEvssmNearPlane(range)、far = range。
 * 退化保护：`range <= near`（极小范围）时 far 抬到 `near × 1.01`，避免 near == far 的奇异
 * 投影（正常灯 range ≫ 0.25 m，不受影响）。
 * @param lightPosRelative 灯位置（渲染相对空间，米）
 * @param range 灯影响半径（米）
 * @param face 面号 0..5（越界按 0 取，稳健；生产端 face 由固定容量循环给）
 * @return 列主序 4×4（proj · view）
 */
export [[nodiscard]] glm::mat4 pointEvssmFaceViewProj(glm::vec3 lightPosRelative, float range,
	uint32_t face) {
	static constexpr glm::vec3 kForward[6] = {
		{1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
		{0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f}};
	static constexpr glm::vec3 kUp[6] = {
		{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f},
		{0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
	const uint32_t f = face < 6u ? face : 0u;
	const float nearPlane = pointEvssmNearPlane(range);
	const float farPlane = std::max(range, nearPlane * 1.01f);
	const glm::mat4 proj = composeProj(glm::half_pi<float>(), 1.0f, nearPlane, farPlane);
	const glm::mat4 view = glm::lookAt(lightPosRelative, lightPosRelative + kForward[f], kUp[f]);
	return proj * view;
}

}  // namespace Knodax
