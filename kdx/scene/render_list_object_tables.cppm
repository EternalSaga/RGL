module;
/**
 * render_list:object_tables —— **per-object 表条目的填充与镜像**（自 :impl 拆出，纯搬移 +
 * P2a 新增一枚 fillObjectMaterialExt）。
 *
 * ## 为什么这是一条缝（判据 = 职责边界，不是文件余量）
 * 本分区只回答一件事：**每个 objectSlot 的 per-object 表条目装什么**——从资产（MeshAsset /
 * MaterialAsset）和每帧 state 算出 ObjectDraw / ObjectSkin / ObjectMaterialExt，再把各表与
 * 上一帧快照镜成 `FrameDrawList` 的 span。它不做实体遍历、不做剔除、不拼 draw 段。
 * 失效形态因此不同轴：本分区错了 = 某个对象读到别的材质/错误的扩展参数（画面错而 draw 数
 * 一条不少）；:impl 其余部分错了 = 画错对象、影子丢失、CPU/GPU 候选序对账 MISMATCH。
 * 触发点 = P2a 给 :impl 加材质扩展表填充时它实测 495/500 代码行（现算），按职责拆而非压行数。
 *
 * ## 与主分区 :impl 的关系（单向，无环）
 * :impl `import :object_tables;` 并在实体循环/收尾调用这里；本分区**不** import :impl。
 * 函数从匿名/内部链接改为 module 链接（与 :scene_tail 先例同法：`namespace Knodax` 下的非导出
 * 实体跨分区靠 module 链接可见），公开面零增长（fillObjectMaterialExt 的 `export` 声明在主
 * 接口 render_list.cppm，定义上不重复 export）。
 */
module render_list:object_tables;
import kdxentt;
import kdxglm;

import render_list;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import frame_draw_list;  // FrameDrawList / SceneFrameData（镜像目标）
import scene_forward_types_generated;  // ObjectDraw / ObjectSkin / ObjectMaterialExt
import asset_table;      // MeshAsset / MaterialAsset / roughnessMetallic
import gltf_material;    // normalYSignOf（法线约定 → shader 符号的唯一 C++ 出处）
import render_mode;      // surfaceModelOf（RenderMode → SurfaceModel 派生投影）
import material_lobes;   // WetFilmParams（W-A3a 光瓣数据面）
import scene_context;    // ClusterRangeTable 的宿主 ctx 类型族 / SceneSpin / RtgiTlasSnapshot
import meshlet_ranges;   // ClusterRangeTable
import rtgi_tlas_instances;  // collectTlasInstances
import animation;        // SkinnedPositionBatch

namespace Knodax {

/**
 * 骨骼动画 B1b：从资产记录 + 本帧调色板起点派生 ObjectSkin 条目（指定初始化，债-118 纪律）。
 * 地址拆 lo/hi 两枚 u32（BDA 64 位，shader 侧重组）；非蒙皮资产地址 0 ⟹ 两枚都 0。
 * 🔴 门关 / 无调色板实例（paletteOffset == kNoPaletteOffset）⟹ jointCount=0 且 offset=0，
 * skinning.slang 第一行早退 ⟹ 画面逐位不变。offset 有效时 jointCount 取资产真实关节数。
 */
ObjectSkin objectSkinOf(const Knodax::MeshAsset& asset, uint32_t paletteOffset) {
	const bool skinned = paletteOffset != Knodax::kNoPaletteOffset;
	return Knodax::ObjectSkin{
		.skinVertexAddressLo = static_cast<uint32_t>(asset.skinVertexAddress),
		.skinVertexAddressHi = static_cast<uint32_t>(asset.skinVertexAddress >> 32),
		.paletteOffset = skinned ? paletteOffset : 0u,
		.jointCount = skinned ? asset.jointCount : 0u,
	};
}

/** 骨骼动画 B1b：本 objectSlot 的调色板起点（animationSystem 本帧写；门关/越界 = 哨兵）。
 *  抽成独立接缝 = objectSkinOf 的入参生产与实体循环解耦，也让 renderListSystem 守 120 行红线。 */
uint32_t paletteOffsetForSlot(const RenderListState& state, uint32_t slot) {
	return slot < state.paletteOffsetBySlot.size()
		? state.paletteOffsetBySlot[slot] : Knodax::kNoPaletteOffset;
}

/**
 * 填本实例的 ObjectDraw 表项（Phase 7b+ 从 push 搬到 per-object 表的那一组字段）。
 * 拆的判据 = 输入输出类型：吃「资产几何 + 材质事实」，吐一条**纯值** ObjectDraw，与
 * renderListSystem 的「世界矩阵 → 剔除 → 段排序」事件流无交集；B2 加动画旁路后该函数
 * 顶到 123/120，抽这段（唯一一处写 ObjectDraw 字段）比压行数更对职责边界。
 */
void fillObjectDraw(ObjectDraw& draw, const Knodax::MeshAsset& asset,
	const Knodax::MaterialAsset& mat) {
	draw.totalTriangles = asset.triangleCount;
	draw.vertexOffset = asset.vertexOffset;  // 拼接 buffer 内块字节偏移（Phase 4 批次 2）
	draw.baseColor = mat.baseColor;
	draw.roughnessMetallic = roughnessMetallic(mat);  // 字段序单源 = asset_table::roughnessMetallic
	// 自发光 xyz=factor；w = MASK alphaCutoff（w>0 且 alpha<w 才丢；非 MASK 写 0 = 恒不测）
	draw.emissive = glm::vec4(mat.emissive, mat.alphaModeMask ? mat.alphaCutoff : 0.0f);
	draw.materialClass = mat.materialClass;  // 材质类别收敛刀 A（逐位不变：class 0 写 Pbr）
}

/**
 * `MaterialAsset` → per-object 材质扩展表条目（定义；完整口径与 @param 契约在主接口
 * render_list.cppm 的声明注释里，此处不抄第二份）。
 */
void fillObjectMaterialExt(ObjectMaterialExt& ext, const MaterialAsset& mat) {
	const GltfMaterialExtensions& m = mat.materialExtensions;
	// W-A3a 光瓣数据面：RenderMode 已在 CPU 装载/资产边界解析一次；这里只做纯投影
	// （surfaceModelOf 映射到 shader 的 SurfaceModel 数值 tag），不再按字符串/legacy class 猜。
	// wet = 可选 overlay，缺省全零：amount = 0 让 applyWetFilmToCanonical 在任何算术前早退。
	const WetFilmParams wet = mat.wetFilm.value_or(WetFilmParams{});
	// 🔴 指定初始化器（AGENTS 哲学 2 / 债-118）：生成 struct 无默认成员初始化器，位置式聚合
	// 初始化在加字段/换序时全部静默。这里逐字段列名，漏一个 = 编译错误而不是读到 0。
	ext = ObjectMaterialExt{
		.transmission = m.transmission,
		.ior = m.ior,
		.thickness = m.volumeThickness,
		.attenuationDistance = m.volumeAttenuationDistance,
		.attenuationColor = glm::vec4(m.volumeAttenuationColor, 0.0f),
		.clearcoat = m.clearcoat,
		.clearcoatRoughness = m.clearcoatRoughness,
		.sheenRoughness = m.sheenRoughness,
		.normalYSign = normalYSignOf(mat.normalConventionDx),
		.sheenColor = glm::vec4(m.sheenColor, 0.0f),
		.surfaceModel = static_cast<uint32_t>(surfaceModelOf(mat.renderMode)),
		.wetAmount = wet.amount,
		.wetThickness = wet.thickness,
		.wetAbsorption = wet.absorption,
		.wetIor = wet.ior,
		.wetRoughness = wet.roughness,
	};
}

/** 定义：同源填材质扩展表 + TLAS 透射标记（声明契约在 render_list.cppm）。 */
void fillObjectMaterialTables(RenderListState& state, uint32_t objectSlot,
	const MaterialAsset& mat) {
	fillObjectMaterialExt(state.materialExts[objectSlot], mat);
	state.transmissiveSlots[objectSlot] = materialAssetTransmissive(mat) ? 1u : 0u;
}

/** 簇化轴 ★1-a1i：把各 **per-objectSlot 表**镜像进本帧 draw list（对象矩阵 / MVP / ObjectDraw
 *  / 材质扩展 / 蒙皮 / 调色板 / 簇区间）。抽出来的理由：renderListSystem 已在 120 行代码红线，
 *  多张表同构（state 或 ctx → span，录制期读取即完成使命），一处镜像比四处散写更难漏掉一张。
 *  前几张的存储住在 `RenderListState`（本 system 每帧填）；
 *  簇区间表是**启动期静态数据**，住在 registry ctx（装配层 `wireClusterRangeTable` 写，
 *  生产者与"为什么走 ctx" → ClusterRangeTable 注释），本层只搬 span。门 `meshlet.assets`
 *  关 = ctx 无该条目 = 空 span ⟹ 执行器把 scene data 该区写成**全 0**（逐位不变）。 */
void mirrorObjectTables(FrameDrawList& out, entt::registry& rg, RenderListState& state) {
	out.sceneData.objectMatrices = std::span<const glm::mat4>{state.matrices};
	out.sceneData.objectMvps = std::span<const glm::mat4>{state.mvps};
	out.sceneData.objectDraws = std::span<const ObjectDraw>{state.draws};
	// P2a：材质扩展表（clearcoat/sheen/法线 Y 约定）与上面三张同构，按 objectSlot 镜像。
	out.sceneData.objectMaterialExts = std::span<const ObjectMaterialExt>{state.materialExts};
	// 骨骼动画 B1b：蒙皮表按 objectSlot 镜像（长度 = 已用槽数，与上面三张表同构）；
	// 调色板 span = animationSystem（animation 相位，早于本 system）本帧填好的那份。
	// 门关 = 空 span ⟹ 写端把整区清 0，画面逐位不变（构造性旁路，不靠"算了但值相同"）。
	out.sceneData.objectSkins = std::span<const ObjectSkin>{state.skins};
	out.sceneData.jointPalettes = std::span<const glm::mat4>{state.jointPalettes};
	// D 批：上一帧三件快照（animationSystem 在 animation 相位清空前换出；门关 = 全空 span）。
	out.sceneData.prevJointPalettes = std::span<const glm::mat4>{state.prevJointPalettes};
	out.sceneData.prevPaletteOffsetBySlot =
		std::span<const uint32_t>{state.prevPaletteOffsetBySlot};
	out.sceneData.prevObjectMatrices = std::span<const glm::mat4>{state.prevMatrices};
	// 债-212：movedSlots 由 animation 相位（physics 之后）算好并镜进来——那一相位此刻
	//   prevAbsoluteMatrices 还装着上一帧的值，先比后换；放到这里再算会把快照覆盖掉恒判 false。
	// 门关 = 空 span ⟹ 执行器零新增 draw（构造性旁路）。
	out.sceneData.movedObjectSlots = std::span<const uint8_t>{state.movedSlots};
	if (const auto* ranges = rg.ctx().find<ClusterRangeTable>(); ranges != nullptr)
		out.sceneData.clusterRanges = std::span<const ObjectClusterRange>{ranges->bySlot};
	// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`）：本帧实例描述 = 启动那份遍历 + **本帧 spin**。
	// 判据读 ctx 的 `refitActive`（装配层与 `Renderer::tlasRefitActive()` 同源同值，见那条注释）；
	// 门关 = 一个字节都不填，`rtgiTlasInstances` 恒空 ⟹ 执行器首行早退（逐位不变的构造性保证）。
	// 🔴 视图与上面光栅那条**刻意不同**（射线打得到 ≠ 画得出来），共用一条就是静默分叉。
	if (const auto* snapshot = rg.ctx().find<RtgiTlasSnapshot>();
		snapshot != nullptr && snapshot->refitActive) {
		out.rtgiTlasInstances = collectTlasInstances(rg, &rg.ctx().get<SceneSpin>().matrix,
			std::span<const uint8_t>{state.transmissiveSlots});
		// C1：CPU 蒙皮结果按帧局部存储镜像成 span（不 resize、不拥有）；门关时 animationSystem
		// 根本不填，这里也走不到，故出厂路径零新增容量与零新增命令。
		out.skinnedPositions = std::span<const SkinnedPositionBatch>{state.skinnedPositions};
	}
}

}  // namespace Knodax
