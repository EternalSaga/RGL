module;
export module light_predicates;
import kdxglm;

import kdxstd;
import scene_context;         // Light（配置/ECS 灯记录；前向点光存在性判据）
import lights_types_generated;  // GpuLight（唯一灯契约）

/**
 * light_predicates —— 灯数组的纯值判据（kdxbase，零设备）。
 *
 * ## 为什么单独一个模块
 *
 * `restir_init` 的编译期变体要问「命中面直接光灯数组里还有没有有效非灯具灯」，而
 * `render_list`（逐帧 scene data）与 `rtgi_bake`（启动期快照）必须给出**同一个答案**：
 * 两处各写一遍 `params.w > 0.5` / `color > 0` 的判据，迟早漂成两份（一侧把灯具点光
 * 当直接光、另一侧当空数组），症状是阴影/直接光双计或漏计且 VVL 不响。
 */
namespace Knodax {

/**
 * 单个 GpuLight 是否算命中面直接光：非自发光灯具点光（`params.w <= 0.5`）且任一色分量 > 0。
 *
 * `params.w > 0.5` = 自发光图元导出的灯具点光（只服务屏幕直射光，命中面走独立自发光场）。
 * @param g 灯记录（已按渲染/RT 原点写入位置，但与判据无关）
 * @return true = 这盏灯在命中面 `rtgiHitRadiance` 里有非零贡献
 */
export inline bool isDirectHitLight(const GpuLight& g) {
	return g.params.w <= 0.5f && (g.color.x > 0.0f || g.color.y > 0.0f || g.color.z > 0.0f);
}

/**
 * 命中面直接光灯数组是否「没有有效非灯具灯」（空数组 = false）。
 *
 * 空数组走 `rtgiHitRadiance` 的头单灯回落分支（不是"无直接光"）；只有数组非空且全部是
 * 灯具点光/零辐亮度时，整段逐灯读取 + 遮挡射线贡献才严格为 0。
 * @param lights GpuLight 数组（DI 或前向数组，取决于消费者绑定的那枚）
 * @return true = 可以走无直接光特化；false = 仍需完整灯循环
 */
export inline bool hitDirectLightsEmptyOf(std::span<const GpuLight> lights) {
	if (lights.empty())
		return false;
	for (const GpuLight& g : lights)
		if (isDirectHitLight(g))
			return false;
	return true;
}

/**
 * 灯色是否对最终颜色有正贡献（color × intensity 已预乘进 GpuLight::color）。
 * @param color 灯色（可能是 GpuLight 的预乘色，也可能是 SceneLight 头单灯色）
 * @return true = 至少一个通道严格大于 0（全零 / 负值都不驱动着色）
 */
export inline bool lightColorContributes(const glm::vec3& color) {
	return color.x > 0.0f || color.y > 0.0f || color.z > 0.0f;
}

/**
 * 前向灯数组里是否存在**有效定向光**（CSM 阴影因子的唯一消费者）。
 * 判据与 `pbr.shadeLights` 同口径：数组非空时按 `params.y < 0.5` 认定向光，空数组走头单灯回落。
 * 点光不消费 `shadowFactor`，故只有定向光为零环境时 CSM 整段可旁路。
 * @param lights 前向灯数组（GpuLight，color 已预乘 intensity）
 * @param fallbackColor 数组为空时 shader 回落用的头单灯 color（= primary.color * intensity）
 * @return true = 需要 CSM 阴影深度与采样（存在非零定向光）
 */
export inline bool hasEffectiveDirectionalLightOf(std::span<const GpuLight> lights,
	const glm::vec3& fallbackColor) {
	if (lights.empty())
		return lightColorContributes(fallbackColor);
	for (const GpuLight& g : lights)
		if (g.params.y < 0.5f && lightColorContributes({g.color.x, g.color.y, g.color.z}))
			return true;
	return false;
}

/**
 * 前向灯数组里是否存在**有效前向点光**（前向 `point_shadow` pass 的唯一消费者）。
 * @param lights 前向灯数组（GpuLight）
 * @return true = 至少一盏 `params.y >= 0.5` 且 color 非零的点光；false = 点光归 DI / 全零 / 无点光
 */
export inline bool hasEffectiveForwardPointLightOf(std::span<const GpuLight> lights) {
	for (const GpuLight& g : lights)
		if (g.params.y >= 0.5f && lightColorContributes({g.color.x, g.color.y, g.color.z}))
			return true;
	return false;
}

/**
 * 配置/ECS 灯表里是否存在**有效点光**（启动期判据：前向点光阴影 pass 是否值得留）。
 * 与 GpuLight 版同口径：`type != 0` 为点光（0 = 定向），`color * intensity` 至少一通道 > 0。
 * @param lights SceneConfig::lights / ECS Light 列表
 * @return true = 至少一盏有效点光
 */
export inline bool hasEffectivePointLightOf(std::span<const Light> lights) {
	for (const Light& L : lights)
		if (L.type != 0u && lightColorContributes(L.color * L.intensity))
			return true;
	return false;
}

}  // namespace Knodax
