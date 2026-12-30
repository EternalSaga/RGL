module;

/**
 * 入口模块 main 的分区（`main:scene_cull`）——**GPU 剔除候选表与 GpuCull 分配**这一族：
 * `buildCullCandidates`（registry 三组件 → 候选表）+ `assembleCull`（候选表 → GpuCull +
 * 静态 DGC 门/条目数快照）。
 *
 * ## 这条缝按什么切（判据 = 职责，不是行数）
 * 本单元回答「从 registry 抽数据并把剔除器连同静态 DGC 快照装配好」：输入 = registry 三个
 * 组件 + 资产表 + 此刻管线表条目数，输出 = 候选表 / GpuCull 所有权 / 门快照，失败形态是
 * 「抽错/漏抽」。`main:scene` 的 `assembleBackEnd` 回答「按依赖序装配设备对象」，失效形态
 * 是悬空引用与构造期 throw——两类行混在一起，改装配序的人会误动数据判据，反之亦然（原
 * `buildCullCandidates` 头注释已写明这条判据）。
 * 触发条件 = 阶段 1 接入上采样节点后 `assembleBackEnd` 函数体代码行 105 > 100 且
 * `main_scene.cppm` 贴文件红线，按职责把这一段整体拆出（不压行数、不登记基线）。
 *
 * 🔴 **守卫与迭代序与 render_list 的 CPU 路径完全一致**（同 view、同守卫）——GPU 输出固定槽
 * 非紧凑，重放序与 CPU opaque 段序逐位一致（截图 BIT-IDENTICAL 的前提）。透明段不入候选
 * （CPU 排序路径不受 GPU culling 影响）。这三条是**判据**，搬家时一条都不能变。
 */
module main:scene_cull;

import kdxentt;
import kdxglm;
import kdxstd;
import vk_device;
import vk_resources;
import scene_context;
import scene_data;
import asset_table;
import gpu_cull;
import diagnostics;

namespace Knodax {

/**
 * C3：GPU culling 候选表（candidate = 不透明 primitive）。
 *
 * 守卫与迭代序与 render_list 的 CPU 路径完全一致（同 view、同守卫）：GPU 输出固定槽非紧凑，
 * 重放序与 CPU opaque 段序逐位一致（截图 BIT-IDENTICAL 的前提）。透明段不入候选（CPU 排序
 * 路径不受 GPU culling 影响）。这三条是判据，搬家时一条都不能变。
 * @param assets   资产表（pipelineIndex / groupCount / 材质透明度与颜色来源）
 * @param registry 场景注册表（MeshRef / MaterialRef / CullSphere 三组件）
 * @return 候选表（空 = 无可用不透明 primitive）
 */
std::vector<CullEntry> buildCullCandidates(const AssetTable& assets, entt::registry& registry) {
	std::vector<CullEntry> cullEntries;
	registry.view<MeshRef, MaterialRef, CullSphere>().each(
		[&](const MeshRef& meshRef, const MaterialRef& matRef, const CullSphere& cull) {
			const auto& asset = assets.get(meshRef.asset);
			if (asset.pipelineIndex == kInvalidPipelineIndex)
				return;
			if (asset.groupCount == 0)
				return;
			const auto& mat = assets.getMaterial(matRef.material);
			if (mat.isTransparent())
				return;
			// 🔴 **指定初始化**不是风格选择（债-118 实测教训）：位置聚合初始化与字段名**无关**——
			// CullEntry 现在是反射生成物，改 cull_tables.slang 的字段名会编译失败，但**同类型字段换序**
			// （objectSlot/pipelineIndex/groupCount… 全是 uint32_t）在位置初始化下照样编得过、值静默串位。
			// C++20 要求指定初始化按声明序书写 ⟹ 换序也编不过。两个洞一起堵，本处才是"改布局要编译期
			// 知道"的承重墙（同款理由逐字见 gpu_cull_impl.cppm 的 FanoutPush 注释）。
			cullEntries.push_back(CullEntry{.centerX = cull.center.x, .centerY = cull.center.y, .centerZ = cull.center.z,
				.radius = cull.radius, .objectSlot = meshRef.objectSlot, .pipelineIndex = asset.pipelineIndex,
				.groupCount = asset.groupCount, .totalTriangles = asset.triangleCount, .vertexOffset = asset.vertexOffset,
				.baseColor = mat.baseColor, .roughnessMetallic = roughnessMetallic(mat)});  // 字段序单源 = asset_table::roughnessMetallic
		});
	return cullEntries;
}

/**
 * `assembleCull` 的产物：GpuCull 所有权 + 静态 DGC 门/条目数快照。
 */
struct CullAssembly {
	std::unique_ptr<GpuCull> cull;      ///< GPU 剔除器（Renderer 持裸指针；堆地址跨 move 稳定）
	bool dgcStaticEnabled = false;      ///< 静态 DGC 门（能力 ∧ 诊断门 ∧ 候选非空）
	uint32_t dgcStaticEntryCount = 0;   ///< 候选表之外的条目数快照（sky/light 等加入前）
};

/**
 * 静态 shader DGC 路选路 + GpuCull 分配（从 `assembleBackEnd` 拆出）。
 *
 * 静态 shader DGC 路选路（spike，git:docs/archive/radv_static_dgc_spike.md）：IES 路缺席
 * （非 graphicsIndirect）但全集含 MESH 且 diagnostics.dgcStatic 开 → per-entry 流
 * 随 GpuCull 分配（fanout kernel 输出）。N = 此刻管线表条目数——sky/light 条目在调用方其后
 * 加入、非 candidate，DgcStaticCommands 必须用同一数保证流布局一致。快照与 GpuCull 分配
 * 必须在同一处取（拆开 = 把时序契约撕成两段）。
 * @param device              设备层（DGC 能力位 `getDgcSupport()`）
 * @param resources           资源层（GpuCull 分配的 buffer 槽）
 * @param sceneData           scene data 服务（GpuCull 序列 buffer 子范围）
 * @param assets              资产表（候选表来源）
 * @param registry            场景注册表（候选表来源）
 * @param dgcStaticEntryCount 此刻管线表条目数（调用方在 sky/light 加入前现取）
 * @return GpuCull 所有权 + 静态 DGC 门/条目数快照
 */
CullAssembly assembleCull(DeviceContext& device, Resources& resources,
	SceneDataService& sceneData, const AssetTable& assets, entt::registry& registry,
	uint32_t dgcStaticEntryCount) {
	const std::vector<CullEntry> cullEntries = buildCullCandidates(assets, registry);
	const auto& dgcSup = device.getDgcSupport();
	const bool dgcStaticEnabled = !dgcSup.graphicsIndirect && dgcSup.staticGraphicsIndirect
		&& diagnostics().dgcStatic && !cullEntries.empty();
	auto cull = std::make_unique<GpuCull>(device, resources, sceneData, cullEntries,
		dgcStaticEnabled ? dgcStaticEntryCount : 0u);
	return CullAssembly{.cull = std::move(cull), .dgcStaticEnabled = dgcStaticEnabled,
		.dgcStaticEntryCount = dgcStaticEntryCount};
}

}  // namespace Knodax
