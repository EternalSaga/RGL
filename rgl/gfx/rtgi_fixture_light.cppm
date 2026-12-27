module;
#include <glm/glm.hpp>   // glm::vec3 / dvec3 / mat4（公开签名类型）
export module rtgi_fixture_light;

import rlstd;
import rtgi_emissive_bake;  // RtgiEmissiveTextureView / buildEmissiveSamples 共用同一次面积采样
export import model_types_generated;  // ModelVertex（公开签名类型）

namespace RGL {

/**
 * 一个自发光图元导出的**点光近似**（真实模型灯具 → Light 的单一来源）：
 * `position` = 发光亮度加权质心（绝对层 double，米）；`chroma` = 归一化到单位亮度的色度；
 * `radius` = 亮度加权 RMS 散布（软阴影发光体半径）；`flux` = 总发光亮度面积积分（area ×
 * luminance，线性域）。空/全黑/零面积 = 无有效灯具。
 */
export struct RtgiEmissiveFixtureLight {
	glm::dvec3 position{0.0};
	glm::vec3 chroma{1.0f};
	float radius = 0.0f;
	float flux = 0.0f;
};

/**
 * 从材质 emissive 非零的图元采样出一盏点光（与烘焙共用同一份 emissiveTexture 线性采样）。
 * 灯位/颜色/半径/通量全部来自真实发光几何，不手写合成灯位。
 * @param vertices 去索引展开的 ModelVertex 序列（每 3 个一三角）
 * @param world    primitive 世界矩阵（rootTransform · nodeWorld，绝对层）
 * @param emissive 线性域自发光色 × 强度（已含 KHR_materials_emissive_strength）
 * @param maxSamples 每图元样本数（须 >0）
 * @param texture  可选自发光贴图视图（缺省 = 无纹理）
 * @return 非空 = 有效灯具；空/零面积/全黑 = nullopt
 */
export [[nodiscard]] std::optional<RtgiEmissiveFixtureLight> buildEmissiveFixtureLight(
	std::span<const ModelVertex> vertices, const glm::dmat4& world,
	const glm::vec3& emissive, uint32_t maxSamples,
	const RtgiEmissiveTextureView& texture = {});

}  // namespace RGL
