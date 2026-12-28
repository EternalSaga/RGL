/**
 * scene_data_transmission —— 透射参数区（`TransmissionParamsBlock`）的布局常量（kdxscene）。
 *
 * 为什么单独一模块（判据 = 职责边界，先例 = scene_data_water / scene_data_material）：
 * `scene_data.cppm` 顶在 500 代码行护栏上，而本区的「基址 / 字节数 / 契约 sizeof」是自包含的
 * 几条事实，不碰 `SceneDataService` 的任何私有成员。拆出去 = 主文件只保留
 * 「基址 = 材质扩展表尾按 256 对齐」这一条派生关系与总字节数。
 *
 * ## 这区装什么（P2b）
 * 透明段着色需要的**屏幕尺寸**（`TransmissionParamsBlock::viewport` = width/height/
 * 1/width/1/height），用于 `svPosition.xy → 归一 uv`：采样 `transmission_color`（binding 55）；
 * 点光可见度按像素坐标读 `PointShadowWord` storage buffer（binding 63）。**单一真相源 =
 * registry 的 `RenderExtent`**（与投影/抖动同一个渲染网格口径），由 `renderListSystem` 每帧
 * 填进 `SceneFrameData`；shader 里没有第二份分辨率常量。
 *
 * 基址 = 材质扩展表末端 1396576 按 `kSceneRegionAlign`（256）取整 → **1396736**。
 * `scene_data.cppm` 里有一条 `static_assert` 把它与
 * `alignUp(kSceneDataObjectMaterialExtOffset + kSceneDataObjectMaterialExtBytes, kSceneRegionAlign)`
 * 相连，前区任一容量改动都会同时红。
 *
 * 条目语义 → `scene.slang` 的 `TransmissionParamsBlock` 注释；读取面 = binding 56；
 * 写端 = `vkrenderer:scene_staging` 的整块 memcpy（按生成 struct）。
 */
module;
#include <glm/glm.hpp>  // glm::vec4（transmissionViewportOf 的返回类型；GMF 三方头白名单内）

export module scene_data_transmission;

import kdxstd;
import scene_forward_types_generated;  // TransmissionParamsBlock（区字节数的唯一来源）

namespace Knodax {

/** 透射参数区在 scene data buffer 中的字节偏移（256B 对齐）。 */
export inline constexpr uint32_t kSceneDataTransmissionOffset = 1396736;
/** 区字节数 = 生成 struct 的 sizeof（C++ 侧漂移即编译失败）。 */
export inline constexpr uint32_t kSceneDataTransmissionBytes = sizeof(TransmissionParamsBlock);

/**
 * 渲染 extent → `TransmissionParamsBlock::viewport` = (宽, 高, 1/宽, 1/高)。
 *
 * 唯一公式出处：生产点（render_list:scene_tail 的 fillTuningTail）与单测吃同一份。
 * shader 侧只做 `svPosition.xy × zw`，自己不除——分辨率只有 RenderExtent 一个来源。
 * 0 尺寸按 1 处理（防除零；窗口最小化时 extent 可能是 0，帧本来就不画）。
 * @param width  渲染网格宽（像素）
 * @param height 渲染网格高（像素）
 * @return vec4 viewport（zw 恒为 xy 的倒数）
 */
export glm::vec4 transmissionViewportOf(uint32_t width, uint32_t height) {
	const float w = static_cast<float>(width == 0u ? 1u : width);
	const float h = static_cast<float>(height == 0u ? 1u : height);
	return glm::vec4{w, h, 1.0f / w, 1.0f / h};
}

static_assert(kSceneDataTransmissionBytes == 16,
	"TransmissionParamsBlock must stay 16B (one vec4 viewport)");
static_assert(kSceneDataTransmissionOffset % 256 == 0,
	"transmission params region base must be 256B aligned (subrange descriptor VUID-12350)");

}  // namespace Knodax
