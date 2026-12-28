module;
// main 接口分片（main:contract_assets）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_assets;
import kdxstd;
import asset_profile;
import gltf_loader;
import texture_pool;
import meshlet_asset;

namespace Knodax {


/** Phase 5.5 IBL 风格契约检查（validateEnvironmentContract）已删（2026-10-18 图变体
 *  收敛刀②.2）：它检查的是「styles 表引用 model_pbr_ibl/model_vegetation/model_light
 *  而未启用 environment」，这三条 forward 规格与 styles 表同刀删除；deferred 路的 env
 *  消费在 light 条目侧本就有占位回落（env 未上传 = 槽 0 + mipRange=0 恒不采样），
 *  无「声明未映射」形态可校验。
 */
/** 按 file 去重的已上传模型（instancing：同文件一次解析一次上传，entities 共享资产）。 */
export struct UploadedModel {
	std::string file;
	std::unique_ptr<GltfModel> model;
	std::vector<uint32_t> assetIds;    // per-primitive 网格资产 id
	ModelTextureIds textureIds;        // per-primitive 纹理资产 id 四元组（base/normal/orm/emissive，Phase 8 ③）
	uint32_t instances = 0;            // entities 引用计数（日志）
	/**
	 * 该模型的资产 sidecar（`models/<name>.kdx.lua`，债-161 批 B；nullopt = 无 sidecar = 门关）。
	 * 键与 `file` 一对一（A6），装载点 = `uploadModelFile`（对账 + 风格合并都在那里，失败即拒启动）。
	 * 🔴 **它不是风格的第二份真相**：管线条目吃的是装载期已并进 `GltfPrimitive::style` 的投影，
	 * 本字段现存的消费 = `asset.unitScale`（rootTransform）+ 后续 Phase 的 bounds/pack 对账
	 * （plan §4）。aa_target（内存合成模型）恒 nullopt。
	 */
	std::optional<AssetProfile> profile;

	/**
	 * 该模型的**资产单位修正**（rootTransformOf 的 unitScale 入参）。无 sidecar = 1.0f
	 * ⟹ applyUnitScale 恒等早退 ⟹ 逐位不变。读法收在本函数一处：消费侧（main:scene）不必
	 * import asset_profile 就能拿到那枚数，"profile 缺省语义"因此只有一个拼写处。
	 */
	float unitScale() const { return profile ? profile->asset.unitScale : 1.0f; }
};


/** A0+A1+A2 上传产物（资产数据在 Resources 资产表；GltfModel 活到 C 阶段管线烘焙）。 */
export struct UploadedAssets {
	std::vector<UploadedModel> models;
	std::map<std::string, size_t> modelOf;  // file → models 下标
	// 批 12.6 T4 细线靶**不在此另立字段**：它是内存合成的 GltfModel，走的就是 models
	// 那条去重表（键 = aaTarget::kModelKey），字段化 = 第二份真相。
};


/**
 * 簇产物容器（★0-b2，装配层持有；docs/mdi_plan.md §9 ★0-b2）。
 *
 * 🔴 **为什么不进 UploadedAssets**（ECS 规范 5，"第二份真相"红线）：UploadedAssets 的
 * 语义是"**已上传 GPU** 的东西"，而 ★0-b2 只加载、只校验、只打日志，**什么都没上传**
 * ——放进去会让"uploaded"一词同时指两件事。落点 = 装配层独立持有（main_impl 与
 * AssetTable 同层声明）；解析出的 MeshletAsset 在这里**活着**，★1-a 直接消费本容器，
 * 不再走一遍装配管线。
 * 键 = 模型路径（SceneEntityDesc.file，CWD 相对，与产物路径约定同源）；
 * 值 = 经校验的只读视图（meshlet_asset 读取侧）。门开且加载成功才有条目——
 * 门关 = 空容器零装配（逐位不变构造性成立）。
 */
export struct MeshletAssetStore {
	std::map<std::string, MeshletAsset> byFile;
};


/**
 * P2b：场景是否需要标准透射（任意 primitive 的 `transmissionFactor > 0`）——`material.transmission`
 * 自动激活的唯一判据。判据源 = `UploadedAssets` 的 `GltfPrimitive`（图编译在 C1 之前，材质表
 * 那时还不存在）。不看 `alphaModeBlend`（既有透明路径不需要背景色副本）。定义在 main:assets。
 * @param uploaded 已解析/上传的资产
 * @return true = 图里要插 transmission_copy、领 transmission_color
 */
export bool sceneNeedsTransmission(const UploadedAssets& uploaded);

}  // namespace Knodax
