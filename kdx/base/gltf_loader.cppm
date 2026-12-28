module;
export module gltf_loader;
import kdxglm;

import kdxstd;
import vkerror;
import model_types_generated;
// 标准材质/节点元数据的中性值层（GltfSampler / GltfMaterialExtensions / GltfVisibilityMeta）。
// re-export ⟹ `import gltf_loader;` 的消费者不改一行就看得见这些类型（同 gltf_tangent 先例）；
// 解析本体在 gltf_material_parse.cppm，只有 loader impl 看得见。
export import gltf_material;
// 骨骼动画 A 批：骨架/动画的纯值层（Skeleton / AnimationClip / GltfNodeGraph /
// decodeSkinVertex / synthesizeVertexNormals）。re-export ⟹ `import gltf_loader;` 的
// 既有消费者不改一行就看得见新类型；拆模块理由见 gltf_skin.cppm 头注。
export import gltf_skin;
// 切线数学的纯值层（Frisvad 退化回落 + UV 累加生成，gltf_tangent.cppm）：re-export ⟹
// 既有 `import gltf_loader;` 的消费者（procedural_model / 测试）不改一行就看得见。
export import gltf_tangent;
// 材质数据面公开成员类型：RenderMode（唯一数值渲染模式通道）/ WetFilmParams ⟹ re-export，
// `import gltf_loader;` 的消费者零额外 import（同 gltf_material 先例）。
export import render_mode;
export import material_lobes;

namespace Knodax {

/** 包围球（center + 半径，保守界）：GltfPrimitive::bounds 为节点局部球，GltfModel::bounds 为世界聚合球。 */
export struct BoundingSphere {
	glm::vec3 center{0.0f};
	float radius{0.0f};
};

/**
 * 轴对齐包围盒（资产空间，double 域）。GltfModel::aabb = 全模型世界顶点（含 nodeWorld、
 * 不含 entity 变换）的精确 min/max；sidecar `asset.aabb` 用同一口径登记并做启动期对账。
 */
export struct Aabb3 {
	glm::dvec3 min{0.0, 0.0, 0.0};
	glm::dvec3 max{0.0, 0.0, 0.0};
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
	/**
	 * 光追 BLAS 只需的“正面三角形数”（0 = 未裁剪，用 `triangleCount`）。
	 * doubleSided 材质在加载期为光栅追加了一整套背面副本（绕序翻转 + 法线取反）——光栅靠它
	 * 在 cull back 下画背面；ray query 没有 cull、`rtgiHitNormal` 会按射线来向翻法向，背面副本
	 * 对 RT 是纯膨胀（bistro-inner 实测 +525,274 三角形）。BLAS 只取前 `frontTriangleCount`
	 * 个原始三角形（顶点也是前 `3×` 段），不改变光栅顶点流/三角形数。
	 */
	uint32_t frontTriangleCount = 0;
	/**
	 * 光追 BLAS 的**索引化源几何**（CPU 侧；为空 = 该图元不提供索引化源，回落去索引顶点块）。
	 * `blasPositions` = glTF 原始顶点下标空间的 position（12B/顶点，只含 POSITION，不含法线/UV/
	 * 切线）；`blasIndices` = 原始 uint32 索引（顺序 = 光栅展开三角形的顺序，故硬件
	 * `primitiveIndex` 与重心仍与光栅 `ModelVertex` 三角一致）。仅在「有索引且源顶点数少于展开
	 * 顶点数」时保留；doubleSided 的背面副本只追加到 `vertices`，不复制到这两枚数组（BLAS 只建
	 * 正面前缀）。
	 */
	std::vector<glm::vec3> blasPositions;
	std::vector<uint32_t> blasIndices;
	glm::mat4 nodeWorld{1.0f};  // 所属 node 世界矩阵（Phase 7：TRS + 父链合成，不烘进顶点；无 node = identity）
	BoundingSphere bounds;       // 节点局部包围球（over raw vertices.position，不含 nodeWorld；剔除时 modelMatrix 再乘）
	glm::vec4 baseColor{1.0f};    // material 的 baseColorFactor
	int baseColorTextureIndex = -1;  // material baseColorTexture 的 **image 下标**（经 textures[].source 解析；-1 = 无纹理 → 白纹理）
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
	std::string materialName;       // material.name（资产官方元数据；仅作 sidecar 精确名查表与显示，不做渲染模式匹配）
	// Phase 4 批次 3：材质风格字段（loader 输出即数据源，风格→管线映射经 scene.lua
	// deferred_styles；原 styles 表随刀②.2 删除）
	float metallic = 1.0f;          // pbrMetallicRoughness.metallicFactor（缺省 1.0）
	float roughness = 1.0f;         // pbrMetallicRoughness.roughnessFactor（缺省 1.0）
	bool unlit = false;             // material.extensions["KHR_materials_unlit"] 存在性
	/**
	 * 材质**显示标签**（sidecar `materials[].style`，人/GUI 看）。
	 * 🔴 只作显示，不参与任何渲染模式分类或管线路由；loader 不填它，唯一写入者 =
	 * `asset_profile::applyProfileStyles`。旧的风格字符串匹配入口已删除，渲染模式只走
	 * `renderMode` 数值通道。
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
	// ─── P1：标准 glTF 元数据（docs/编辑器通用设计.md §6）─────────
	// 全部带默认值 ⟹ 既有构造点零改动（本仓无位置式 GltfPrimitive 聚合初始化）。
	/** 材质 KHR 扩展参数（transmission/ior/volume/clearcoat/sheen；默认 = 零扩展）。
	 *  与 MaterialAsset::materialExtensions 同型：进资产表时逐字段一致对账。 */
	GltfMaterialExtensions materialExtensions;
	/** 法线贴图约定：false = 标准 glTF/OpenGL +Y（默认），true = 旧 DirectX（flip-G）。
	 *  loader 自己不填（默认 false）：唯一写入者 = asset_profile::applyProfileNormalConvention
	 *  （sidecar `asset.normal_convention = "dx"` 显式兼容标记，不按资产名猜）。 */
	bool normalConventionDx = false;
	// 四个纹理槽各自的 sampler（wrap/filter）；texture index = -1 时无意义。缺省 = 规范默认。
	GltfSampler baseColorSampler;
	GltfSampler normalSampler;
	GltfSampler metallicRoughnessSampler;
	GltfSampler emissiveSampler;
	/** 节点 extras 的可见性元数据（hide_group/hide_kind/hideable/cutaway_default_hidden/
	 *  inward_normal/light_persists）。默认空 = 该节点没登记；同 mesh 多 node 实例化时只取
	 *  首个引用该 mesh 的 node（见 gltf_loader_impl 的 buildMeshToNode 已知限制）。 */
	GltfVisibilityMeta visibility;
	// ─── 材质数值通道与显式语义（sidecar `materials[].render_mode` / `wet_film` 的投影落点）───
	// 追加在末尾且带默认值 ⟹ 既有聚合初始化点零改动（同 style 那条纪律）。
	/**
	 * 唯一数值渲染模式（CPU 装载/资产边界解析一次）：loader 按 `resolveRenderMode(unlit,
	 * transmission, nullopt)` 落默认值，sidecar 显式 `render_mode` 在同一装载期覆盖。
	 * 下游 `MaterialClass` / `SurfaceModel` / 管线路由 / ObjectMaterialExt 全部从本字段派生。
	 */
	RenderMode renderMode = RenderMode::OpaquePbr;
	/** 可选水膜 overlay（nullopt = 未声明；声明即五字段全有值，见 asset_profile:material）。 */
	std::optional<WetFilmParams> wetFilm;

	/**
	 * 透明段材质判据（P2b）：BLEND 或 transmission > 0。判据本体 =
	 * `gltf_material::isTransparentMaterial`（GltfPrimitive 与 MaterialAsset 共用一份）。
	 * 消费者 = render_list 分桶/剔除/阴影排除、管线族路由（resolvePipelineSpecName）、
	 * 透明段支持的装配期对账（validateBlendSupport）。
	 */
	[[nodiscard]] bool isTransparent() const {
		return isTransparentMaterial(alphaModeBlend, materialExtensions.transmission);
	}
};

/**
 * 把 glTF material 的解析结果（`gltf_material_parse::parseMaterialMetadata`）并进图元：
 * 基础 PBR 字段 + 四个纹理槽（**image 下标**，已过 `textures[].source` 间接层）及其 sampler +
 * KHR 扩展参数。materialIndex 不在这里写（它标识"来源 material"，由调用方设置）。
 * 拆成独立纯函数的判据 = 它只做值投影（GltfMaterialMetadata → GltfPrimitive），
 * 解析（tinygltf 侧）与投影（本函数）分属两个模块、两种失效形态。
 * @param prim 输出图元（覆盖材质相关字段）
 * @param meta 解析结果
 */
export void applyMaterialMetadata(GltfPrimitive& prim, const GltfMaterialMetadata& meta) {
	prim.baseColor = meta.baseColor;
	prim.materialName = meta.name;
	prim.metallic = meta.metallic;
	prim.roughness = meta.roughness;
	prim.unlit = meta.unlit;
	prim.alphaModeBlend = meta.alphaModeBlend;
	prim.alphaModeMask = meta.alphaModeMask;
	prim.alphaCutoff = meta.alphaCutoff;
	prim.doubleSided = meta.doubleSided;
	prim.emissive = meta.emissive;
	prim.baseColorTextureIndex = meta.baseColorTexture.imageIndex;
	prim.baseColorSampler = meta.baseColorTexture.sampler;
	prim.normalTextureIndex = meta.normalTexture.imageIndex;
	prim.normalSampler = meta.normalTexture.sampler;
	prim.metallicRoughnessTextureIndex = meta.metallicRoughnessTexture.imageIndex;
	prim.metallicRoughnessSampler = meta.metallicRoughnessTexture.sampler;
	prim.emissiveTextureIndex = meta.emissiveTexture.imageIndex;
	prim.emissiveSampler = meta.emissiveTexture.sampler;
	prim.materialExtensions = meta.extensions;
	// 唯一数值渲染模式在资产装载边界解析一次：物理/资产事实位（unlit / transmission）→ 默认模式。
	// 特殊策略（Vegetation/Light/WaterBody/proc_*）由 sidecar 显式数值 render_mode 覆盖（同一合并点）。
	prim.renderMode = resolveRenderMode(meta.unlit, meta.extensions.transmission, std::nullopt);
}

/**
 * 采样器槽选择规则（纯函数，供 main 的管线条目烘焙与叠加条目共用；单测
 * tests/test_gltf_attributes.cppm）：
 * 引擎每个管线条目只有**一个** sampler binding（binding 2），因此只要该 primitive
 * **实际使用**的任一纹理槽要求 CLAMP_TO_EDGE，就整个 primitive 选 clamp 槽。
 * 已知边界（v1）：同一材质里 REPEAT 与 CLAMP_TO_EDGE 混用时无法逐槽区分，
 * 非 clamp 槽也会被 clamp 采样（平铺 UV 越界的部分会被钳成边缘纹素）。
 * texture index = -1（无纹理 → 白纹理）的槽不参与判定：没有采样就没有 wrap 语义。
 * @param prim 已解析的图元（纹理下标 + sampler 由 loader 填）
 * @return true = 应使用 clamp sampler 槽
 */
export bool prefersClampToEdgeSampler(const GltfPrimitive& prim) {
	auto clamps = [](int textureIndex, const GltfSampler& s) {
		return textureIndex >= 0 && (s.wrapS == GltfWrapMode::ClampToEdge
			|| s.wrapT == GltfWrapMode::ClampToEdge);
	};
	return clamps(prim.baseColorTextureIndex, prim.baseColorSampler)
		|| clamps(prim.normalTextureIndex, prim.normalSampler)
		|| clamps(prim.metallicRoughnessTextureIndex, prim.metallicRoughnessSampler)
		|| clamps(prim.emissiveTextureIndex, prim.emissiveSampler);
}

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
	/** 全模型世界顶点精确 AABB（含 nodeWorld、不含 entity 变换；空模型 = nullopt）。 */
	std::optional<Aabb3> aabb;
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
 * （D9，缺失 → 白纹理）；缺 TANGENT → 按 UV 累加生成（材质有 normalTexture 却缺
 * TANGENT = 整体失败点名）；去索引展开 + baseColorFactor/baseColorTexture/alphaMode +
 * 纹理源数据 bufferData/images + A 批的骨架/动画/平行 joints+weights）。
 * 节点世界矩阵经层级 TRS + 父链合成（nodeWorld；环防御 = 残留退化 local + warn）。
 * 实现体在 gltf_loader_impl.cppm（tinygltf 解析 + accessor 读取 helper）。
 * @param path 文件路径（.gltf / .glb）
 * @return 解析好的 GltfModel；任一 primitive 缺必需属性/数据畸形 → 整体失败
 *         （返回 GltfLoadFailed，不带部分结果）
 */
export [[nodiscard]] std::expected<GltfModel, Error> loadGltfModel(const std::string& path);

}  // namespace Knodax
