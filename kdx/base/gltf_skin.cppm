module;
#include <stddef.h>  // offsetof 宏（不经 import 传递）
export module gltf_skin;
import kdxglm;

import kdxstd;

namespace Knodax {

/**
 * 骨骼动画 A 批（docs/骨骼动画_plan.md §3 A）。
 *
 * 本模块 = **蒙皮/动画的纯值层**：类型定义 + 两个零依赖纯函数（权重归一化、缺 NORMAL
 * 时的面积加权补法线）。不认识 tinygltf、不认识设备、不认识 ModelVertex ⟹ 进 `just test`
 * 直接测，判据无需构造 GLB（畸形权重/关节越界用纯函数钉，GLB 结构面的反向用例在
 * tests/test_animation_asset.cppm）。
 *
 * 为什么单独一个模块（拆的判据 = 输入/输出类型 + 生命周期阶段）：
 *   - 本模块进出全是 POD/值（node 下标、mat4、vec4、float 数组）；
 *   - `gltf_animation` 才吃 tinygltf 的字节流并产出这些值；
 *   - `gltf_loader` 只把它们挂进 GltfModel。
 * 三者是「字节 → 值 → 资产」三个阶段，混在一处会让纯函数随 tinygltf 一起重编译，
 * 也会把 `gltf_loader_impl.cppm` 顶过 500 行红线（拆前实测 413 代码行）。
 */

/** 一枚关节：下标即 glTF `skin.joints[i]`（也是 JOINTS_0 里的 jointIndex）。 */
export struct GltfJoint {
	int node = -1;                // glTF node 下标
	glm::mat4 inverseBind{1.0f};  // inverseBindMatrices[i]（资产局部空间，列主序）
	std::string name;             // node 名（资产元数据，可能为空）
};

/** 一棵骨架（glTF skin）。B 批采样时：jointWorld · inverseBind → 调色板条目。 */
export struct Skeleton {
	std::vector<GltfJoint> joints;  // 下标 = jointIndex
	int skeletonRootNode = -1;      // skin.skeleton（-1 = glTF 未指定，B 批回落到父链根）
	std::string name;               // skin.name（可能为空）
};

/** 动画通道目标属性。glTF 2.0 core 只有这三种。 */
export enum class AnimationPath { Translation, Rotation, Scale };

/** 插值档：本批只实现 Step/Linear；CUBICSPLINE 解码出来但 B 批采样遇到要报"不支持"。 */
export enum class AnimationInterpolation { Step, Linear, CubicSpline };

/**
 * 一条动画通道（逐 node / 逐 path）：times 单调不减，values 与 times 等长。
 * 口径：**rotation 存 (x, y, z, w)**（glTF quaternion 顺序）；translation/scale 存
 * (x, y, z, 0)——w 恒 0 是"这条是 vec3 通道"的显式标记，别拿它当第 4 个分量用。
 */
export struct AnimationChannel {
	int node = -1;
	AnimationPath path = AnimationPath::Translation;
	AnimationInterpolation interpolation = AnimationInterpolation::Linear;
	std::vector<float> times;
	std::vector<glm::vec4> values;
};

/** 一段动画 clip。duration = 所有通道 times 末值的最大值（>0）。 */
export struct AnimationClip {
	std::string name;
	float duration = 0.0f;
	std::vector<AnimationChannel> channels;
};

/**
 * 全节点图的 rest 形态（B 批采样关节调色板用）：逐 node 的平行数组。
 *
 * 🔴 rest TRS 三数组是**绑定姿态 TRS 的单一来源**（A 批 loader 在装载期从 node 的
 * translation/rotation/scale 原值填入；`matrix` 节点分解一次并 warn）。B 批采样时
 * `applyClip` 用它们重建"通道未覆盖分量"，**不每帧分解 restLocal**——否则分解的
 * ~1e-7 漂移会让绑定姿态的 `world·inverseBind` 不再是严格单位阵。口径与 AnimationChannel
 * 一致：rotation = (x,y,z,w)（glTF 序），translation/scale = (x,y,z,0)（w 恒 0 标记 vec3）。
 * 数组长度 == parents.size()（缺省 = 与 node 数等长的默认值，旧合成图零改动）。
 */
export struct GltfNodeGraph {
	std::vector<int> parents;                  // parent[node]，-1 = 根
	std::vector<glm::mat4> restLocal;          // node.matrix 或 T·R·S（绑定姿态）
	std::vector<std::string> names;            // node 名
	std::vector<glm::vec4> restTranslation;    // (x,y,z,0)
	std::vector<glm::vec4> restRotation;       // (x,y,z,w) glTF 序
	std::vector<glm::vec4> restScale;          // (x,y,z,0)
};

/** 一个去索引顶点的蒙皮数据（joints/weights 与 GltfPrimitive::vertices 等长同序）。 */
export struct SkinVertex {
	glm::u16vec4 joints{0, 0, 0, 0};
	glm::u16vec4 weights{0, 0, 0, 0};
};
// B1a：独立蒙皮顶点流的 GPU 步长（8B joints + 8B weights），上传与 B1b BDA 读取两侧同源。
static_assert(sizeof(SkinVertex) == 16,
	"SkinVertex 步长漂了（独立蒙皮流每顶点 16B，BDA 读取端按此步进）");
static_assert(offsetof(SkinVertex, weights) == 8, "SkinVertex.weights 不在 @8（glm 对齐漂移）");

/**
 * JOINTS_0/WEIGHTS_0 一个元素的解码 + 校验（loader 对**每个源顶点**调用；
 * 直接单测畸形输入，不用手构 GLB）。
 *
 * 口径：
 *   - 权重和必须 > 0 且四项有限、非负，否则点名失败（不静默补 1）；
 *   - 每项 round(w/Σw × 65535)，再把**最大分量**确定性改成 `65535 − 其余三项`，
 *     保证四项和**恰为 65535**（整数归一化，shader 端除 65535）；
 *   - 任一 jointIndex ≥ jointCount = 点名失败（不 clamp、不静默）；
 *   - 只处理 4 影响；JOINTS_1/WEIGHTS_1 由 gltf_animation 明确拒绝，不在这里截断。
 * @return SkinVertex（成功）；std::unexpected(点名原因) 表示整体加载失败
 */
/** 关节下标校验本体（拆出，单独可测）：任一 ≥ jointCount = 点名失败。 */
static std::optional<std::string> validateJointIndices(
	const std::array<uint32_t, 4>& jointIndices, uint32_t jointCount) {
	for (size_t i = 0; i < 4; ++i)
		if (jointIndices[i] >= jointCount)
			return std::string("JOINTS_0 joint index ") + std::to_string(jointIndices[i]) +
				" >= skeleton joint count " + std::to_string(jointCount) +
				" (component " + std::to_string(i) + ")";
	return std::nullopt;
}

/** 确定性修正最大分量：四项和恰 65535（舍入溢出先扣其余里最大项，再修最大项）。 */
static void correctLargestWeight(std::array<uint32_t, 4>& scaled, uint32_t total) {
	uint32_t largest = 0;
	for (size_t i = 1; i < 4; ++i)
		if (scaled[i] > scaled[largest]) largest = static_cast<uint32_t>(i);
	uint32_t others = total - scaled[largest];
	// 舍入最多让四项和超 2（每项 ±0.5）；若真超了，先从"其余里最大的那个"扣掉超出量。
	if (others > 65535u) {
		const uint32_t excess = others - 65535u;
		int second = -1;
		for (size_t i = 0; i < 4; ++i)
			if (i != largest && (second < 0 || scaled[i] > scaled[second]))
				second = static_cast<int>(i);
		scaled[second] -= excess;  // second 是其余里最大项，必然 ≫ 2（excess ≤ 2）
		others = 65535u;
	}
	scaled[largest] = 65535u - others;
}

/** 权重归一本体（拆出，单独可测）：round(w/Σw×65535) + 修最大项到四项和恰 65535。 */
static std::expected<std::array<uint32_t, 4>, std::string> normalizeSkinWeights(
	const std::array<double, 4>& rawWeights) {
	double sum = 0.0;
	for (size_t i = 0; i < 4; ++i) {
		if (!std::isfinite(rawWeights[i]) || rawWeights[i] < 0.0)
			return std::unexpected(std::string("WEIGHTS_0 component ") + std::to_string(i) +
				" is not finite/non-negative");
		sum += rawWeights[i];
	}
	if (!(sum > 0.0))
		return std::unexpected("WEIGHTS_0 all four components sum to zero");
	std::array<uint32_t, 4> scaled{0, 0, 0, 0};
	uint32_t total = 0;
	for (size_t i = 0; i < 4; ++i) {
		const double v = std::round(rawWeights[i] / sum * 65535.0);
		scaled[i] = static_cast<uint32_t>(std::min(65535.0, std::max(0.0, v)));
		total += scaled[i];
	}
	correctLargestWeight(scaled, total);
	return scaled;
}

/**
 * 解码一个蒙皮顶点：校验关节下标与权重，整数归一化到四项和恰 65535。
 * @param jointIndices JOINTS_0 的 4 个分量（源顶点下标）
 * @param rawWeights WEIGHTS_0 的 4 个分量（已按组件类型换算成 [0,1] 浮点）
 * @param jointCount 该 primitive 引用的 skeleton 关节数
 * @return SkinVertex；失败时 message 点名越界分量或零和
 */
export std::expected<SkinVertex, std::string> decodeSkinVertex(
	const std::array<uint32_t, 4>& jointIndices,
	const std::array<double, 4>& rawWeights,
	uint32_t jointCount) {
	if (const auto jointErr = validateJointIndices(jointIndices, jointCount))
		return std::unexpected(*jointErr);
	auto scaled = normalizeSkinWeights(rawWeights);
	if (!scaled) return std::unexpected(scaled.error());
	SkinVertex out;
	for (size_t i = 0; i < 4; ++i) {
		out.joints[i] = static_cast<uint16_t>(jointIndices[i]);
		out.weights[i] = static_cast<uint16_t>((*scaled)[i]);
	}
	return out;
}

/**
 * 缺 NORMAL 时的面积加权顶点法线补全（只按**源顶点下标**累加，发生在去索引展开之前）。
 * 每三角形 `face = cross(p1-p0, p2-p0)` **不归一化**直接加到三个源顶点上 ⟹ 大三角形
 * 权重大；最后才归一化。展开后原地累加只会得到面法线（每个顶点是三角形副本），
 * 测不出"共享顶点被平均"——反向用例见 tests/test_animation_asset.cppm。
 *
 * 退化（face 长度平方 < 1e-24，或源顶点累加为零）不产 NaN：按确定单位向量 (0,0,1)
 * 回落并计入 degenerateCount。
 * @param positions 源顶点位置（逐 vec3，长度 = 源顶点数）
 * @param indices 三角形索引（3×三角形数；越界下标跳过并计入 degenerateCount）
 * @return 每源顶点一枚单位法线（同序）+ 退化计数
 */
export struct SynthesizedNormals {
	std::vector<glm::vec3> normals;
	uint32_t degenerateCount = 0;
};
/**
 * 按源顶点下标累加面积加权面法线并在末了归一化（缺 NORMAL 的补全本体，零依赖可单测）。
 * @param positions 源顶点位置（逐 vec3）
 * @param indices 三角形索引（越界下标跳过并计数）
 * @return 每源顶点一枚单位法线 + 退化计数；退化回落到 (0,0,1)，绝不产 NaN
 */
export SynthesizedNormals synthesizeVertexNormals(const std::vector<glm::vec3>& positions,
	const std::vector<uint32_t>& indices) {
	constexpr float kZeroLengthSq = 1e-24f;
	const glm::vec3 fallback(0.0f, 0.0f, 1.0f);
	SynthesizedNormals out;
	out.normals.assign(positions.size(), glm::vec3(0.0f));
	uint32_t degenerate = 0;
	for (size_t t = 0; t + 2 < indices.size(); t += 3) {
		const uint32_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
		if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
			++degenerate;
			continue;
		}
		const glm::vec3 face = glm::cross(positions[i1] - positions[i0],
			positions[i2] - positions[i0]);
		if (glm::dot(face, face) < kZeroLengthSq) {
			++degenerate;
			continue;
		}
		out.normals[i0] += face;
		out.normals[i1] += face;
		out.normals[i2] += face;
	}
	for (glm::vec3& n : out.normals) {
		if (glm::dot(n, n) < kZeroLengthSq) {
			n = fallback;
			++degenerate;
		} else {
			n = glm::normalize(n);
		}
	}
	out.degenerateCount = degenerate;
	return out;
}

}  // namespace Knodax
