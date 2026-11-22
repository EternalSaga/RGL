module;
#include <glm/glm.hpp>
export module gltf_loader;

import rlstd;
import vkerror;
import model_types_generated;
// 骨骼动画 A 批：骨架/动画的纯值层（Skeleton / AnimationClip / GltfNodeGraph /
// decodeSkinVertex / synthesizeVertexNormals）。re-export ⟹ `import gltf_loader;` 的
// 既有消费者不改一行就看得见新类型；拆模块理由见 gltf_skin.cppm 头注。
export import gltf_skin;

namespace RGL {

/** 包围球（center + 半径，保守界）：GltfPrimitive::bounds 为节点局部球，GltfModel::bounds 为世界聚合球。 */
export struct BoundingSphere {
	glm::vec3 center{0.0f};
	float radius{0.0f};
};

/**
 * 去索引展开后的 primitive：vertices 按 ModelVertex packed 布局（**48B**：position@0 / normal@12
 * / uv@24 / tangent@32；model_schema.lua 的 vertexLayouts 是契约 source of truth，
 * 尺寸由生成物里的 `static_assert(sizeof(ModelVertex) == 48)` 守着——注释漂了不影响构建）；
 * triangleCount = vertices.size() / 3。
 * 每个 glTF primitive 展开为一个实例（loadGltfModel 逐 primitive 产出）。
 */
export struct GltfPrimitive {
	std::vector<ModelVertex> vertices;
	uint32_t triangleCount = 0;
	glm::mat4 nodeWorld{1.0f};  // 所属 node 世界矩阵（Phase 7：TRS + 父链合成，不烘进顶点；无 node = identity）
	BoundingSphere bounds;       // 节点局部包围球（over raw vertices.position，不含 nodeWorld；剔除时 modelMatrix 再乘）
	glm::vec4 baseColor{1.0f};    // material 的 baseColorFactor
	int baseColorTextureIndex = -1;  // material baseColorTexture 的 image 下标（-1 = 无纹理 → 白纹理）
	int normalTextureIndex = -1;              // material normalTexture 的 image 下标（-1 = 无 → 中性法线纹理）
	int metallicRoughnessTextureIndex = -1;   // pbrMetallicRoughness.metallicRoughnessTexture 的 image 下标
	                                       //（glTF ORM 约定 R=Occlusion/G=Roughness/B=Metalness；-1 = 无 → 白纹理）
	glm::vec3 emissive{0.0f};    // material emissiveFactor × KHR_materials_emissive_strength
	                              //（Phase 8 ③ 自发光；strength 扩展 CPU 端预乘，缺省黑 = 不发光）
	int emissiveTextureIndex = -1;  // material emissiveTexture 的 image 下标（-1 = 无 → 白纹理）
	bool hasUv = true;               // TEXCOORD_0 缺失（glTF 中可选）→ uv 填 0 + 白纹理（D9）
	bool alphaModeBlend = false;    // material alphaMode == "BLEND"（Phase 5 透明用，预留）
	bool alphaModeMask = false;     // material alphaMode == "MASK"（Phase 8 C1：alpha-test cutout）
	float alphaCutoff = 0.5f;       // material alphaCutoff（仅 MASK 消费；glTF 缺省 0.5）
	bool doubleSided = false;       // material doubleSided（Phase 8 C2：加载期背面副本复制，见 loader）
 	int materialIndex = -1;         // glTF materials 数组下标（-1 = 无材质）——批次 2 材质资产去重键
 	std::string materialName;       // material.name（资产官方元数据；植被路由判据「Foliage」前缀）
	// Phase 4 批次 3：材质风格字段（loader 输出即数据源，风格→管线映射经 scene.lua
	// deferred_styles；原 styles 表随刀②.2 删除）
	float metallic = 1.0f;          // pbrMetallicRoughness.metallicFactor（缺省 1.0）
	float roughness = 1.0f;         // pbrMetallicRoughness.roughnessFactor（缺省 1.0）
	bool unlit = false;             // material.extensions["KHR_materials_unlit"] 存在性
	/**
	 * 材质**风格键**（"light" / "vegetation" / …，进 deferred_styles 查表）——
	 * 🔴 **loader 自己不填它**：本字段是资产 sidecar（`models/<name>.rgl.lua` 的 materials 段）
	 * 在装载期的**合并落点**（债-161 批 B，唯一写入者 = `asset_profile::applyProfileStyles`）。
	 * 为什么住 GltfPrimitive 而不是 MaterialAsset：风格在 **C1 烘管线条目**时就要用，而材质资产
	 * 要到 C2 `registerScene` 才进表（同 `alphaModeBlend` 那条时序契约，见
	 * `main_assets.cppm::validateBlendSupport` 头注释「判据源只能是 GltfPrimitive」）——
	 * 挂 MaterialAsset 会让 C1 拿不到登记，回落面重新变成「按名字猜」。
	 * nullopt = 未登记（门关态 / 本资产没这条登记）⟹ 查序走 pattern 回落（退役中的兼容层）。
	 * 追加在**末尾**且带默认值 ⟹ 既有聚合初始化点不到它（同 PipelineSpec::taskSpv 那条纪律）。
	 */
	std::optional<std::string> style;
	// ─── 骨骼动画 A 批（docs/骨骼动画_plan.md §3 A）───────────────────────────
	/**
	 * 蒙皮平行数组：与 `vertices` **等长同序**（去索引展开后的顺序），A 批**不进**
	 * ModelVertex（stride 仍 48B、渲染路径零改动）。非蒙皮 primitive 两数组**为空**
	 *（口径选"空"而不是"全 0/满权重"：让"有没有蒙皮"靠 skinIndex 与数组非空直接可读，
	 * 也避免 1600+ 顶点的无谓分配）。doubleSided 背面副本会同步复制两份数组。
	 */
	std::vector<glm::u16vec4> joints;
	std::vector<glm::u16vec4> weights;  // 整数归一化：四项和恰 65535（loader 端归一，shader 端除）
	int skinIndex = -1;                 // 所属 glTF skin 下标（-1 = 无蒙皮；越界 = 整体失败）
};

/**
 * 纹理源数据（Phase 3）：span 指向 GltfModel::bufferData（自 tinygltf buffer 0 move 而来，
 * GltfModel 存活期内有效）；外部多 buffer 的 .gltf 不支持（data 为空 span）。
 */
export struct GltfImage {
	std::span<const uint8_t> data;
	std::string mimeType;
};

/**
 * glTF 模型（loadGltfModel 产物）：primitives = 全部 mesh 的逐 primitive 去索引展开；
 * bounds = 全模型世界聚合包围球（自适应空间范围用，ecs.cppm 的 renderSystem）。
 * bufferData/images 为纹理源数据（Phase 3）：buffer 0 原始数据（move 自 tinygltf，零拷贝），
 * images 的 span 以此为宿主；几何数据已拷入 vertices，此处仅为纹理解码保留。
 */
export struct GltfModel {
	std::vector<GltfPrimitive> primitives;
	BoundingSphere bounds;  // 自适应空间范围用（ecs.cppm 的 renderSystem）
	std::vector<uint8_t> bufferData;
	std::vector<GltfImage> images;
	// 骨骼动画 A 批：节点图 + 骨架 + 动画（B 批采样用；本批零消费者 ⟹ 出厂锚不变）。
	GltfNodeGraph nodes;
	std::vector<Skeleton> skeletons;
	std::vector<AnimationClip> animations;
	/**
	 * 兼容性计数：未知 path（`weights` / `pointer` / …）或未知插值串而被**跳过**的动画通道条数，
	 * 以及整段被跳空而**丢掉**的 clip 数。A 批之前 loader 完全忽略 animations，这类资产必须
	 * 仍能进场景；两个计数让"跳没跳 / 跳了几条"在 `just test` 里可直接断言（不是只看日志）。
	 * skin / 通道结构畸形仍是整体失败，不计入这里。
	 */
	uint32_t skippedAnimationChannels = 0;
	uint32_t droppedAnimationClips = 0;
};

/**
 * 加载 glTF / glTF-Binary：每个 mesh 的每个 primitive 展开为一个 GltfPrimitive
 *（POSITION 必需；NORMAL 缺失 → 按源顶点面积加权补全并日志点名；TEXCOORD_0 可选
 * （D9，缺失 → 白纹理）+ 去索引展开 + baseColorFactor/baseColorTexture/alphaMode +
 * 纹理源数据 bufferData/images + A 批的骨架/动画/平行 joints+weights）。
 * 节点世界矩阵经层级 TRS + 父链合成（nodeWorld；环防御 = 残留退化 local + warn）。
 * 实现体在 gltf_loader_impl.cppm（tinygltf 解析 + accessor 读取 helper）。
 * @param path 文件路径（.gltf / .glb）
 * @return 解析好的 GltfModel；任一 primitive 缺必需属性/数据畸形 → 整体失败
 *         （返回 GltfLoadFailed，不带部分结果）
 */
/**
 * Frisvad 2012 解析正交基切线（无 TANGENT 属性资产的兜底；与 bistro_pack.py 的
 * degenerate 分支同式）：返回单位 tangent ⟂ 单位 n。
 * 式 = `a = 1/(1 + n.z)`，t = (1 − n.x²·a, −n.x·n.y·a, −n.x)——**构造即单位长**
 * （10⁵ 随机球面样本数值验证 worst |dot(n,t)| = 2e-14、worst |len−1| = 7e-13，
 * 轴向精确）。奇点在 n.z = −1，由 guard 显式回落 (0,−1,0)。
 * ⚠️ 两个已证伪的"记忆公式"（都别再抄回去，单测会红）：
 * ① `1/(1 − n.z)`（2026-10-01 前的仓库原式）——奇点搬到 +1 而 guard 守的是 −1 →
 *   法线恰 (0,0,1) 的顶点得 **NaN 切线** → shader TBN 0×NaN 污染 → 受光面整面纯黑
 *   （黑面 bug，git:调试历史 2026-10-01）；
 * ② `-1/(n.z + 1)`——NaN 安全但**正交性错**（n=(1,0,0) 处 dot=0.89，靠 shader 端
 *   Gram-Schmidt 兜住才不会出事，不满足本函数自身的 ⟂ 契约）。
 * 导出供单测钉住（tests/test_frisvad_tangent.cppm，变异红线：改回任一旧式必红）。
 */
export inline glm::vec3 frisvadTangent(const glm::vec3& n) {
	if (n.z < -0.9999999f)
		return glm::vec3(0.0f, -1.0f, 0.0f);
	const float a = 1.0f / (1.0f + n.z);
	const float b = -n.x * n.y * a;
	return glm::normalize(glm::vec3(1.0f - n.x * n.x * a, b, -n.x));
}

/**
 * 加载 glTF / glTF-Binary：每个 mesh 的每个 primitive 展开为一个 GltfPrimitive
 *（POSITION 必需；NORMAL 缺失 → 按源顶点面积加权补全并日志点名；TEXCOORD_0 可选
 * （D9，缺失 → 白纹理）+ 去索引展开 + baseColorFactor/baseColorTexture/alphaMode +
 * 纹理源数据 bufferData/images + A 批的骨架/动画/平行 joints+weights）。
 * 节点世界矩阵经层级 TRS + 父链合成（nodeWorld；环防御 = 残留退化 local + warn）。
 * 实现体在 gltf_loader_impl.cppm（tinygltf 解析 + accessor 读取 helper）。
 * @param path 文件路径（.gltf / .glb）
 * @return 解析好的 GltfModel；任一 primitive 缺必需属性/数据畸形 → 整体失败
 *         （返回 GltfLoadFailed，不带部分结果）
 */
export [[nodiscard]] std::expected<GltfModel, Error> loadGltfModel(const std::string& path);

}  // namespace RGL
