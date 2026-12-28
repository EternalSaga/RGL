module;
#include <glm/glm.hpp>   // glm::vec3 / dvec3 / mat4（公开签名类型）
export module rtgi_fixture_light;

import kdxstd;
import rtgi_emissive_bake;  // RtgiEmissiveTextureView / buildEmissiveSamples 共用同一次面积采样
export import model_types_generated;  // ModelVertex（公开签名类型）

namespace Knodax {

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

/**
 * 单盏已导出灯具的（材质名, flux）记录——按材质聚合纯函数的输入。
 * 空材质名由聚合函数归一成占位符 `"<unnamed>"`。
 */
export struct RtgiFixtureFluxRecord {
	std::string_view material;  ///< GltfPrimitive::materialName（可为空）
	float flux = 0.0f;          ///< 该盏灯的通量（area × luminance，线性域）
};

/** 按材质聚合后的一行统计；行序按 totalFlux 降序（平局按材质名字典序，确定性）。 */
export struct RtgiFixtureFluxGroup {
	std::string material;  ///< 材质名；空名归一为 "<unnamed>"
	uint32_t count = 0;    ///< 该材质导出的灯具盏数
	double totalFlux = 0.0;  ///< 该材质总 flux
	double meanFlux = 0.0;   ///< 单盏均值 flux = totalFlux / count
	double share = 0.0;      ///< 占总通量比例 = totalFlux / 全部总通量（总通量 <= 0 时为 0）
};

/**
 * 把逐盏灯具通量按材质名聚合（纯 CPU，零设备；供启动日志与单测共用同一份口径）。
 * 非有限 flux 记录跳过（不污染总量）；空输入返回空表。占比之和在总通量 > 0 时为 1。
 * @param records 每盏成功导出的灯具一条记录
 * @return 按 totalFlux 降序的分组表
 */
export [[nodiscard]] std::vector<RtgiFixtureFluxGroup> aggregateFixtureFluxByMaterial(
	std::span<const RtgiFixtureFluxRecord> records);

/**
 * 把聚合表格式化成多行日志正文（每材质一行：盏数、单盏均值 flux、总 flux、占比%）。
 * @param groups aggregateFixtureFluxByMaterial 的产物（已按总 flux 降序）
 * @return 每行以两空格缩进的可读文本；空表返回空串
 */
export [[nodiscard]] std::string formatFixtureFluxByMaterial(
	std::span<const RtgiFixtureFluxGroup> groups);

}  // namespace Knodax
