module;
export module gltf_material;
import kdxglm;

import kdxstd;

namespace Knodax {

/**
 * glTF 标准材质/节点元数据的**纯值层**（`gltf_loader` 的叶模块，`export import` 回主接口
 * ⟹ 既有 `import gltf_loader;` 的消费者零改动；解析本体在 gltf_material_parse.cppm）。
 *
 * 为什么单独一个模块（拆的判据 = 输入/输出类型 + 失效形态，与 gltf_tangent/gltf_skin 同款）：
 *   - 本模块进出全是 POD/值（enum、vec、定长结构），零 tinygltf、零设备、零 GltfPrimitive；
 *   - `gltf_material_parse` 吃 tinygltf 的 extensions/extras 与 textures/samplers 表；
 *   - `gltf_loader_impl` 把解析结果挂进 GltfPrimitive。
 * 拆的硬触发 = `gltf_loader_impl.cppm` 在 P1 开工前已是 487/500 代码行：纹理间接层 +
 * 材质扩展 + 节点 extras 三块解析若继续压进去必撞红线；纯类型留在本模块也让它们不随
 * tinygltf 重编译。
 *
 * 这里只有**引擎能区分的中性档位**，不是 glTF 枚举的镜像：wrap 只表达"会不会钳边"这个
 * 二选一（外加 MIRRORED_REPEAT 这个真实存在、但引擎按 repeat 处理的档），filter 只表达
 * 最近/线性（mipmap 模式不参与，采样走全局 mip 链）。
 */

/** sampler wrap 模式（glTF 10497/33648/33071 的中性投影；未知值在解析侧 warn 一次并回落 Repeat）。 */
export enum class GltfWrapMode : uint8_t {
	Repeat,        ///< REPEAT（glTF 默认；平铺 UV 越界资产靠它）
	MirroredRepeat,///< MIRRORED_REPEAT（标准值；引擎没有镜像采样需求，按 Repeat 处理）
	ClampToEdge,   ///< CLAMP_TO_EDGE（M_RugKilim 类需要；唯一会切换 sampler 槽的档）
};

/** 过滤模式（magFilter/minFilter 的最近/线性二值投影；mipmap 模式不进本枚举）。 */
export enum class GltfFilter : uint8_t {
	Nearest,
	Linear,  ///< glTF 默认（sampler 缺失或缺键）
};

/**
 * 一个纹理槽的采样状态（缺省 = glTF 规范默认 REPEAT + LINEAR）。
 * `fromSampler` 只用于观测/日志：false = textures[i].sampler 缺省或越界，值是规范默认而非文件写的。
 */
export struct GltfSampler {
	GltfWrapMode wrapS = GltfWrapMode::Repeat;
	GltfWrapMode wrapT = GltfWrapMode::Repeat;
	GltfFilter magFilter = GltfFilter::Linear;
	GltfFilter minFilter = GltfFilter::Linear;
	bool fromSampler = false;
	/** 逐字段相等（资产去重/一致性对账用）。 */
	bool operator==(const GltfSampler&) const = default;
};

/**
 * 纹理槽解析结果：`imageIndex` = 经 `textures[index].source` 解出的**真正 image 下标**
 * （-1 = 无纹理 / 越界，消费方按白纹理处理）；sampler = 该 texture 的采样状态。
 */
export struct GltfTextureBinding {
	int imageIndex = -1;
	GltfSampler sampler;
	/** 逐字段相等（资产去重/一致性对账用）。 */
	bool operator==(const GltfTextureBinding&) const = default;
};

/**
 * KHR 材质扩展的中性载体（GltfPrimitive 与 MaterialAsset 同型嵌入 ⟹ 两侧一致对账）。
 * 缺省值 = 各扩展的规范默认；全默认 = 该材质没有写过任何扩展 = 老场景路径。
 * `emissive_strength` 不在这里：它保持既有语义（strength 在 loader 侧预乘进 emissiveFactor，
 * 见 GltfPrimitive::emissive 注释），不是一个可独立对账的材质参数。
 */
export struct GltfMaterialExtensions {
	float transmission = 0.0f;              ///< KHR_materials_transmission.transmissionFactor
	float ior = 1.5f;                        ///< KHR_materials_ior.ior（规范默认 1.5）
	float volumeThickness = 0.0f;           ///< KHR_materials_volume.thicknessFactor
	float volumeAttenuationDistance = std::numeric_limits<float>::infinity();  ///< attenuationDistance（默认 inf = 不衰减）
	glm::vec3 volumeAttenuationColor{1.0f};  ///< attenuationColor（Beer–Lambert 染色，默认白）
	float clearcoat = 0.0f;                  ///< KHR_materials_clearcoat.clearcoatFactor
	float clearcoatRoughness = 0.0f;        ///< clearcoatRoughnessFactor
	glm::vec3 sheenColor{0.0f};             ///< KHR_materials_sheen.sheenColorFactor（默认黑 = 无 sheen）
	float sheenRoughness = 0.0f;            ///< sheenRoughnessFactor
	/** 逐字段相等（资产去重/一致性对账用）。 */
	bool operator==(const GltfMaterialExtensions&) const = default;
};

/**
 * **透明段材质判据**（P2b，唯一 C++ 出处）：`alphaMode == "BLEND"` **或** 标准透射
 * （`KHR_materials_transmission.transmissionFactor > 0`）。
 *
 * 为什么透射也算透明段：透射材质不写 deferred G-buffer（它要采已着色的背景色再叠反射），
 * 只能走 transparent 的前向着色路；`alphaMode=OPAQUE + transmission>0`（玻璃/灯罩的常见
 * 组合）若留在 opaque 段，就会被当普通不透明 PBR 画成白板。
 *
 * 判据只此一份：`GltfPrimitive::isTransparent()`（装载期）与 `MaterialAsset::isTransparent()`
 * （资产表）都转发到这里，render_list 的分桶/剔除/阴影排除也一律经它——多写一份
 * `blend || transmission` 就会出现「CPU 段与 GPU 候选/阴影/管线不匹配」的半透明体。
 *
 * @param alphaModeBlend glTF alphaMode == "BLEND"
 * @param transmission   transmissionFactor（> 0 = 透射；0 = 无）
 * @return true = 属于透明段材质（远→近排序、不写 G-buffer、不进不透明剔除/阴影）
 */
export constexpr bool isTransparentMaterial(bool alphaModeBlend, float transmission) {
	return alphaModeBlend || transmission > 0.0f;
}

/**
 * 法线贴图 Y 约定 → shader 符号（P2a，唯一 C++ 出处）。
 *
 * `+1` = 标准 glTF/OpenGL `+Y`（缺省）；`−1` = 旧 DirectX 兼容标记
 * （sidecar `asset.normal_convention = "dx"`）。值进 per-object 扩展表
 * `ObjectMaterialExt::normalYSign`，`normalmap.slang::decodeTangentNormal` 按符号选解码分支
 * （shader 不能 import C++，那边是同一判据的第二份拼写，两边必须同值）。
 * @param dx 资产是否登记了 DirectX 兼容标记（`MaterialAsset::normalConventionDx`）
 * @return shader 侧 Y 符号（±1，绝不为 0 —— 0 会被读成"表没写"，诊断时分不开）
 */
export inline constexpr float normalYSignOf(bool dx) {
	return dx ? -1.0f : 1.0f;
}

/**
 * 单个 glTF material 的解析结果（`gltf_material_parse::parseMaterialMetadata` 产物；
 * `gltf_loader` 的 `applyMaterialMetadata` 把它逐字段并进 GltfPrimitive）。
 * 纹理槽已是**解析后的 image 下标 + sampler**，消费方不再碰 `textures[]` 间接层。
 */
export struct GltfMaterialMetadata {
	glm::vec4 baseColor{1.0f};       ///< pbrMetallicRoughness.baseColorFactor（缺省白）
	glm::vec3 emissive{0.0f};        ///< emissiveFactor × KHR_materials_emissive_strength
	float metallic = 1.0f;           ///< pbrMetallicRoughness.metallicFactor（缺省 1.0）
	float roughness = 1.0f;          ///< pbrMetallicRoughness.roughnessFactor（缺省 1.0）
	bool unlit = false;              ///< KHR_materials_unlit 存在性
	bool alphaModeBlend = false;     ///< alphaMode == "BLEND"
	bool alphaModeMask = false;      ///< alphaMode == "MASK"
	float alphaCutoff = 0.5f;        ///< alphaCutoff（缺省 0.5）
	bool doubleSided = false;        ///< doubleSided
	std::string name;               ///< material.name
	GltfTextureBinding baseColorTexture;
	GltfTextureBinding normalTexture;
	GltfTextureBinding metallicRoughnessTexture;
	GltfTextureBinding emissiveTexture;
	GltfMaterialExtensions extensions;
};

/**
 * 节点 `extras` 的可见性元数据（中性资产事实：不引入 CellMap 类型、不认识 `ceiling` 的业务含义）。
 * 默认全空/false = 该节点没登记可见性；渲染器只把它当"可隐藏组 + 主相机隐藏集合"的输入。
 */
export struct GltfVisibilityMeta {
	std::string hideGroup;          ///< extras.hide_group（隐藏组名，空 = 未登记）
	std::string hideKind;           ///< extras.hide_kind（组类别提示，如 ceiling/wall）
	bool hideable = false;          ///< extras.hideable（是否允许被剖视/手动隐藏）
	bool cutawayDefaultHidden = false;  ///< extras.cutaway_default_hidden（默认剖视隐藏）
	bool lightPersists = false;     ///< extras.light_persists（几何隐藏后灯实体保留）
	bool hasInwardNormal = false;    ///< extras.inward_normal 是否存在（且是 3 个数字）
	glm::vec3 inwardNormal{0.0f};    ///< 朝室内的法线（自动剖视选近相机墙面用）
	/** 逐字段相等（资产去重/一致性对账用）。 */
	bool operator==(const GltfVisibilityMeta&) const = default;
};

/**
 * 单位修正合成：实例缩放 × 资产单位修正（批 B 消费点 = entity rootTransform 的 scale 因子）。
 *
 * ## 🔴 恒等早退是结构保证，不是优化
 * `unitScale == 1.0f`（门关态 = 无 sidecar / 键缺失）⟹ **逐位返回 entityScale 本身**，
 * 不走乘法赌 IEEE 语义——与 coordinate_rebase::motionWithOriginShift「恒等早退为什么存在」
 * 同条纪律：门关逐位不变由**结构**保证，不靠「这条浮点表达式恰好舍回原值」那种要逐次重验的
 * 论证（那条先例守的是加法 `x + 0.0f` 洗掉 −0.0f；乘法对 ±0 保号、对 NaN 却可能改 payload，
 * 同族赌注同族不许）。判据 = tests/test_asset_profile.cppm「恒等早退」组（含 −0.0f/0.0f
 * 两枚逐位形态）。
 *
 * @param entityScale entities[].scale（实例缩放，> 0 由 scene_config 保证）
 * @param unitScale   profile.asset.unitScale（> 0 由装载期校验，同 entities.scale 先例）
 * @return 合成缩放（unitScale == 1.0f 时逐位 = entityScale）
 */
export float applyUnitScale(float entityScale, float unitScale) {
	if (unitScale == 1.0f)
		return entityScale;  // 门关：逐位返回入参，不引入任何新舍入
	return entityScale * unitScale;
}

}  // namespace Knodax
