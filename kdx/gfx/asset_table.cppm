module;
export module asset_table;
import kdxglm;

import kdxstd;
import kdxvk;
import VmaRaii;
import gltf_skin;  // B1a：Skeleton / AnimationClip / GltfNodeGraph（kdxbase 纯值层；只向下 import）
export import gltf_material;  // P1：GltfMaterialExtensions（loader 材质扩展参数的同型载体）；P3：GltfVisibilityMeta 随 MeshAsset 一并导出
export import render_mode;     // MaterialAsset::renderMode 的公开数值通道
export import material_lobes;  // WetFilmParams / SurfaceModel 公开成员类型
import model_types_generated;
import scene_forward_types_generated;  // MaterialClass（反射生成 enum，材质类别字段类型）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor（A3c：静态命中面材质表记录）

namespace Knodax {

// 资产层（ECS 规范 5：entity ↔ primitive ↔ heap slot ↔ 管线条目 ↔ draw-args 五方一致性
// 收敛为本表一处映射）。2026-09-02 拆自 vkresources：纯资产数据结构与
// Resources（Vulkan 初始化层：allocator/heap/scene data）解耦——引用资产的模块
// （model_importer/texture_pool/shader_registry/ecs/main）只依赖本轻量模块 +
// 按需 import vk_resources（GPU 侧操作），不必拖入整个初始化层。

/**
 * 管线表下标的"未设置"值（资产记录的 pipelineIndex 初始值）。真实下标在管线条目创建后写回
 * 资产记录：addModelEntry 返回条目下标、调用方经 bindToAsset 写回；bindPipelineToAsset 按条目名写回。
 */
export inline constexpr uint32_t kInvalidPipelineIndex = std::numeric_limits<uint32_t>::max();

/**
 * 纹理资产 id 的"未设置"值（同 kInvalidPipelineIndex 模式）；批次 2 材质资产的 textureId
 * 用它 = 无纹理 → 白。
 */
export inline constexpr uint32_t kInvalidTextureId = std::numeric_limits<uint32_t>::max();

/**
 * 索引型字段的"未设置"值（骨骼 bundle 下标 MeshAsset::skeletalIndex 用）。与上面两枚 kInvalid*
 * 同语义、不同命名空间：那两枚分别是管线表/纹理表下标，本枚是**骨架/动画 bundle 表**下标。
 */
export inline constexpr uint32_t kInvalidIndex = std::numeric_limits<uint32_t>::max();

/**
 * 骨骼动画 B1a：一份模型级的骨架/动画 bundle（CPU 侧纯数据）。由 GltfModel 的三个字段
 * **值拷贝**而来——不存 GltfModel*（UploadedAssets 是 main 装配层局部，生命周期不可依赖）。
 * 同模型全部 primitive 共享这一份（skeletalIndex 指向它），skinIndex 才是逐 primitive 的
 * "用第几棵骨架"。零骨架模型不建记录（skeletalIndex 保持 kInvalidIndex）。
 */
export struct ModelSkeletalData {
	GltfNodeGraph nodes;
	std::vector<Skeleton> skeletons;
	std::vector<AnimationClip> animations;
};

/**
 * 资产种类（批次 1 引入：白纹理 slot 契约断言只数几何槽）。
 * Phase 4 已归一 push constant（统一 DrawArgs 超集单一布局）：renderListSystem 零 AssetKind
 * 分支，kind 不再参与布局/写入路径选择（历史 64B/96B 双 struct 分支已删）；内建 cube
 * 那一类随 cube 子系统删除，proc_* 预设走的就是 Model。
 */
export enum class AssetKind : uint8_t {
	Model,
};

/**
 * 资产层：每个已上传 primitive 一条记录（GPU 顶点 buffer + heap slot + 三角形数 + 管线条目引用），
 * 以稳定 id（vector 下标，上传顺序分配）索引。registry entity 经 MeshRef{asset}（scene_context.cppm）
 * 引用资产，五方一致性（entity ↔ primitive ↔ heap slot ↔ 管线条目 ↔ draw-args）收敛为本表
 * 一处映射（E1.1）。生命周期：main 装配层持有（架构债务续账 F），
 * buffer 随 SharedAllocator 控制块存活，不再靠 main.cpp 局部变量的隐式 RAII 保证（E1.2/L6）。
 * 顶点 buffer 经 shared_ptr 共享（Phase 4 批次 2 分块拼接：模型 primitive 拼成 16MB 块，
 * 每块一个 buffer + 一个 heap slot，同块内 primitive 共享同一 shared_ptr，末引用析构释放；
 * VmaBuffer 本体 move-only 不可拷贝，故经 shared_ptr 共享所有权）。
 */
export struct MeshAsset {
	AssetKind kind = AssetKind::Model;
	std::shared_ptr<VmaBuffer> vertexBuffer;          // 顶点 buffer（模型 = 拼接 buffer 共享）
	uint32_t heapSlot = 0;                            // 绝对 heap slot（= reservedSlots() + 偏移，见 uploadModelMeshes）
	uint32_t triangleCount = 0;                       // primitive 三角形数
	// 顶点布局两件套（RTGI 批 1）：构建加速结构时 VkAccelerationStructureGeometryTrianglesKHR 的
	// vertexStride / vertexCount 要这两样，而光栅侧不需要（它按 mesh task group / 簇自己算），
	// 所以这两个字段是**光追专用**的旁路信息，光栅路径零消费者。
	// 🔴 值必须来自顶点类型本身（单一来源），不许在本文件写死字节数——抄常数就是抄一份会
	//   静默变错的副本：唯一顶点类型 = ModelVertex，权威 = 反射生成物 model_types_generated
	//   的 static_assert(sizeof(ModelVertex) == 48)；顶点数 = triangleCount * 3（去索引展开的
	//   闭式关系，见 gltf_loader「triangleCount = vertices.size() / 3」，doubleSided 背面副本
	//   复制同时翻倍顶点数与三角形数，关系不破）。
	uint32_t vertexStride = 0;                        // 单个顶点的字节步长（= sizeof(ModelVertex)）
	uint32_t vertexCount = 0;                         // 本资产的顶点数
	// 几何内容哈希（`assetCacheKey` 对 CPU ModelVertex 字节的内容键；0 = 未登记/未知）。
	// 启动期 BLAS 对账/去重用它找重复几何（可共享一枚 BLAS 的候选）；不参与渲染/设备地址。
	uint64_t geometryHash = 0;
	// 光追 BLAS 的拓扑（0 = 与光栅同形，回落 triangleCount / vertexCount）：
	// doubleSided 材质的加载期背面副本只服务光栅 cull-back，ray query 不需要，BLAS 只建前
	// `blasTriangleCount` 个原始三角形（顶点为前 `blasVertexCount` 段）。光栅字段不变。
	uint32_t blasTriangleCount = 0;
	uint32_t blasVertexCount = 0;
	// 索引化 BLAS 源几何（position-only 12B + uint32 索引；buffer 为共享块，offset 为块内字节偏移）：
	// 非空 = `buildSceneBlas` 走索引路径（顶点数/步长/索引数见下列字段；光栅字段完全不变）。
	std::shared_ptr<VmaBuffer> blasVertexBuffer;
	uint32_t blasVertexOffset = 0;
	uint32_t blasVertexStride = 0;
	uint32_t blasIndexedVertexCount = 0;
	std::shared_ptr<VmaBuffer> blasIndexBuffer;
	uint32_t blasIndexOffset = 0;
	uint32_t blasIndexCount = 0;
	uint32_t groupCount = 0;                          // mesh task group 数（上传期按 shader 契约派生，D6：
	                                                 //   model = ceil(triangleCount / kTrianglesPerGroup)；
	                                                 //   0 = 不渲染。renderListSystem 每帧零推导零分支直接取）
	uint32_t pipelineIndex = kInvalidPipelineIndex;   // 管线表下标（ShaderRegistry::addModelEntry / bindPipelineToAsset 写入）
	uint32_t vertexOffset = 0;                        // 拼接顶点 buffer 内 per-primitive 字节偏移（Phase 4 批次 2；
	                                                 //   Phase 7b+ 起进 scene data ObjectDraw 表（model.mesh.slang readObjectDraw
	                                                 //   取 od.vertexOffset 做 Load 前缀，不再走 push constant））
	// 索引 buffer：模型 primitive 一律去索引展开 = nullopt（保留字段供通用 RT 装配路径读取）
	std::optional<VmaBuffer> indexBuffer;
	std::optional<uint32_t> indexHeapSlot;
	// 索引**元素个数**：0 = 去索引展开，与 `indexBuffer.has_value()` 同起同落。
	// 🔴 消费方不许按 `triangleCount * 3` 反推：顶点数由 triangleCount * 3 给出，索引数不是
	//   同一条闭式关系；当前全部资产都去索引，该字段恒 0（通用 RT 装配路径仍读它）。
	uint32_t indexCount = 0;
	// Phase 11 批 11.2：阴影 depth-only 管线条目下标（ShaderRegistry::addShadowEntry 返回，
	// main 经 bindShadowToAsset 写回）。为何单独一个而不复用 pipelineIndex：两者绑的不是同一个
	// 纹理 buffer ——pipelineIndex 指向“读纹理 + 纹理槽”的模型管线，阴影管线只读顶点，
	// 且两者的去重键不同（模型按六元组、阴影按 vertexSlot）。
	// kInvalidPipelineIndex = 未回填（门控不开时 renderListSystem 跳过阴影段）。
	uint32_t shadowPipelineIndex = kInvalidPipelineIndex;
	// 🔴 MASK cutout 的阴影管线条目（ShaderRegistry::addShadowMaskEntry 返回，装配层经
	// bindShadowMaskPipeline 写回）。与上面那条**并存不互斥**：同一条几何的第二种旧-mesh 形态
	// （frag 采 baseColor 的 alpha 后 discard，对应 ALPHA_TEST 变体 SPV）。
	// 为什么另开字段而不是"把 shadowPipelineIndex 换成 mask 版"：非 MASK 材质必须继续吃原版
	// SPV（门关=原版逐位，红线），而 mask 版多了"binding 1 = baseColor 纹理 + binding 2 = sampler"
	// ⟹ 去重键从 vertexSlot 变成 (vertexSlot, baseColor 槽)，两种条目本来就不同。
	// kInvalidPipelineIndex = 非 MASK 材质（或未回填）。
	uint32_t shadowMaskPipelineIndex = kInvalidPipelineIndex;
	// 簇化轴 ★1-a1ii-α：簇路径**影子叠加**管线条目下标（ShaderRegistry::addMeshletEntry 返回，
	// main 经 bindMeshletToAsset 写回）。不复用 pipelineIndex 的理由同 shadowPipelineIndex：
	// mesh 阶段读的是簇 buffer 而非本记录的拼接顶点 buffer，去重键也不同（按纹理集，
	// 簇路径全局只有一份顶点池）。kInvalidPipelineIndex = 未回填（门关 / 无产物 / 多产物
	// 回落），renderListSystem 据此跳过叠加 draw。
	uint32_t meshletPipelineIndex = kInvalidPipelineIndex;
	// 簇化轴 ★18-B1：阴影段**簇路径** depth-only 管线条目下标（ShaderRegistry::addShadowMeshletEntry
	// 返回，装配层经 bindShadowMeshletToAsset 写回）。不复用上面两者的理由各自成立：
	//  · 不复用 shadowPipelineIndex —— 那是"读本记录拼接顶点 buffer"的旧 mesh 管线（去重键 =
	//    vertexSlot），本条读全局簇 buffer、push 多一个 clusterStart（12B ≠ 8B），两者画的
	//    是同一份几何的**两种管线**（c0 走旧的、c1..3 走新的），必须能同时存在；
	//  · 不复用 meshletPipelineIndex —— 那是主 opaque 段的叠加/取代条目（frag 完整光照、
	//    ModelVertexOutput 五字段、烘 binding 21），与本条目的 depth-only 形态无交集。
	// kInvalidPipelineIndex = 未回填（门关 / 本档关 / 无簇产物 / 多产物回落）——批 B2 靠这个
	// 字段判「这个资产能不能走簇路径」，故**没有簇产物的资产必须天然保持 kInvalid**（逐 prim
	// 调用的烘焙形态见 bakeShadowMeshletEntries 注释）。
	uint32_t shadowMeshletPipelineIndex = kInvalidPipelineIndex;
	// ★M-1b：阴影段**真 MDI** 管线条目下标（ShaderRegistry::addShadowMeshletMdiEntry 返回，
	// 装配层经 bindShadowMeshletMdiToAsset 写回）。与上一条**并存不互斥**：同一条几何的第三种
	// 管线（逐条 draw 的簇路径 vs 每级联一次 MDI 的孔洞流行表），门 meshlet.mdi_shadow 决定采哪
	// 条——条目侧两下标各自 kInvalid = 各自不可用（MDI 条目只在行表载体**建成并烘好 binding 34**
	// 后回填，声明/mapping 同向由装配层单点保证 → main.cppm wireMeshletPostRegistration）。
	uint32_t shadowMeshletMdiPipelineIndex = kInvalidPipelineIndex;
	// ── 骨骼动画 B1a：蒙皮资产侧（既有字段全部不动、新字段带默认值 = 老调用点零改动）──
	// skeletalIndex = 本资产所属模型的骨架 bundle 下标（kInvalidIndex = 无骨架模型）；
	// skinIndex = 该模型里第几棵 skeleton（-1 = 非蒙皮 primitive）。同模型全部 primitive
	// 共享同一份 bundle（一次拷贝，逐 primitive 只存下标）。
	uint32_t skeletalIndex = kInvalidIndex;
	int32_t skinIndex = -1;
	// 独立蒙皮顶点流（每顶点 16B SkinVertex = u16vec4 joints + u16vec4 weights），
	// 只为 joints 非空的 primitive 建；GPU 侧经 BDA 读（B1b 才接消费者，**本批不领描述符槽**）。
	// shared_ptr 随 AssetTable 存活（同 vertexBuffer 的所有权纪律）。
	std::shared_ptr<VmaBuffer> skinVertexBuffer;
	uint64_t skinVertexAddress = 0;  // 设备地址（BDA）；0 = 非蒙皮
	uint32_t jointCount = 0;         // 该 primitive 引用 skeleton 的关节数；非蒙皮 = 0
	// ── 骨骼动画 C1：CPU 侧蒙皮输入（**只为蒙皮资产填**，非蒙皮三枚全空）──
	// 为什么 joints/weights 的 CPU 副本留在这里而不是从 GPU 的 `SkinVertex` 流回读：
	//  ① 那条流上传后是 device-local、CPU 侧不可读，回读要新建 staging + 一条拷贝（白付一条
	//     同步边 + 16B/顶点的往返带宽）；
	//  ② loader 本来就有等长同序的平行数组 prim.joints/weights，直接值拷进 shared_ptr 即可，
	//     **不额外向 GPU 重传 16B/顶点**（那条流是光栅蒙皮要用的，不因 C1 多一份）。
	// bindPositions = prim.vertices[].position 的 12B/顶点副本（与 GLB 顶点顺序同），是 CPU
	// 蒙皮（skinPositions）与动态 BLAS 初始绑定姿态的共同输入。shared_ptr<const> = 资产表
	// 持有单一只读副本，生命周期随 AssetTable（与 vertexBuffer 同一条所有权纪律）。
	std::shared_ptr<const std::vector<glm::vec3>> bindPositions;
	std::shared_ptr<const std::vector<glm::u16vec4>> skinJoints;
	std::shared_ptr<const std::vector<glm::u16vec4>> skinWeights;
	// ── P3 主相机剖视/可见性（docs/编辑器通用设计.md §6）──
	// 来自 glb 节点 extras 的中性元数据（hide_group/hide_kind/hideable/cutaway_default_hidden/
	// inward_normal/light_persists）。挂在 per-primitive 的 MeshAsset 而不是按 materialIndex
	// 去重的 MaterialAsset 上：同一材质可能出现在不同隐藏组的节点里。render_list 只按
	// 编辑器/游戏运行时按 SceneVisibilityPolicy 解析成 HiddenObjectSlots 投影给渲染器；
	// render_list 只按该掩码过滤主相机 opaque/transparent 收集；阴影 caster 收集与 TLAS/GI
	// 仍读全部实体（通道分离）。
	GltfVisibilityMeta visibility;
};

/**
 * 纹理资产（Phase 3 → 批次 1 迁入资产表）：GPU image + view + heap 描述符槽 + 描述符指针链。
 * 原 owner = main 局部 TexturePool 对象（UAF 根因：块尾析构第 0 帧前释放纹理 BO，
 * git:docs/archive/heap_texture_research.md §12.6）；现活在 main 装配层持有的 AssetTable，VmaImage
 * 包装体随 AssetTable 存活——所有权规则（§12.7 ①）在此首次落地。
 * viewCreate 必须保留：v341 的 VkImageDescriptorInfoEXT::pView 要 image view 的
 * create info（值拷贝），不是句柄（git:docs/archive/heap_texture_research.md §二 条款表）。
 * 描述符指针链（imageDesc/resourceDesc/dst）折进记录本体：记录活在 std::deque
 *（push_back 元素地址稳定），自/兄弟引用在入表后设置——跨驱动防御稳定存储的单一介质
 *（替代原 TexturePool 的 4 个 deque；本机 RADV 写时即解析，spec 允许驱动延迟解释，
 * 见 git:docs/archive/heap_texture_research.md §12.2）。
 */
export struct TextureAsset {
	VmaImage image;
	vk::ImageViewCreateInfo viewCreate{};  // hpp create info（值保留）：v341 VkImageDescriptorInfoEXT::pView 要它
	vk::raii::ImageView view;
	uint32_t heapSlot = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	// Phase 5.5：mip 级数（2D 路径 = 1+floor(log2(max(w,h))，Phase 8 ③b compute 链；
	// cubemap = 1+log2(size)，sky sampler maxLod 由此派生）
	uint32_t mipLevels = 1;
	// 描述符指针链（自/兄弟引用，入 deque 后设置——元素地址稳定保证指针有效）
	vk::ImageDescriptorInfoEXT imageDesc{};        // pView = &viewCreate，layout = eShaderReadOnlyOptimal
	vk::ResourceDescriptorInfoEXT resourceDesc{};  // type = eSampledImage，data.pImage = &imageDesc
	vk::HostAddressRangeEXT dst{};                 // 描述符写入目标 slot 范围
	// 2026-11-01 M1b 对拍：alpha 直方图（256 桶 = 8 bit alpha 的完整分布，与 cutoff 无关——
	// 同一张图可能被两个不同 cutoff 的材质共用，存单一比例会互相覆盖）。只有 **MASK 材质引用
	// 的纹理**会在上传期扫一遍（其余 valid=false = 没算，不是"全不透明"，两者别混）。
	bool alphaHistValid = false;
	std::array<uint32_t, 256> alphaHist{};
	// 2026-11-01 M1b 自检：alpha 平面（1B/texel，行主序，与 GPU 侧同一份解码结果）。
	// 它是**CPU 侧的独立副本**——判"GPU 接受下来的射线是不是落在了不透明 texel 上"必须
	// 有第二份数据可读，拿 GPU 自己的采样结果去比 GPU 自己的判定是恒真。只有 MASK 材质
	// 引用的纹理填它（10 张 1024² = 10MB，烘焙自检跑完即由 clear 释放）。
	std::vector<uint8_t> alphaPlane{};
};

/**
 * 直方图版本（`textureAlphaBelowFraction` 的纯算术内核，抽出来是为了在单测里能构造输入——
 * `TextureAsset` 带 Vulkan RAII 成员，纯 CPU 测试造不出来）。
 *
 * 判定式与 shader **逐位相同**：`alpha = byte / 255.0f`，`alpha < cutoff` 即拒绝。边界因此
 * 落在 `byte = 127, cutoff = 0.5`（127/255 = 0.498 < 0.5 → 拒绝）与 128（0.502 → 通过）之间；
 * 改成 `<=` 或拿 256 当分母，差异只在软边像素上——正是"看起来对、比例偏一点"的形态。
 * @param hist 256 桶 alpha 直方图 @param cutoff 材质的 alphaCutoff
 * @return 比例 [0,1]；空直方图 = -1（没有像素可比，不是 0）
 */
export [[nodiscard]] float alphaHistBelowFraction(const std::array<uint32_t, 256>& hist,
	float cutoff) {
	uint64_t below = 0;
	uint64_t total = 0;
	for (uint32_t b = 0; b < 256u; ++b) {
		total += hist[b];
		if (static_cast<float>(b) / 255.0f < cutoff)
			below += hist[b];
	}
	if (total == 0u)
		return -1.0f;
	return static_cast<float>(below) / static_cast<float>(total);
}

/**
 * alpha 低于 cutoff 的像素占全图的比例（= 若射线 UV 均匀落在整张图上，该被拒绝的比例）。
 *
 * 为什么需要它：烘焙侧只数得出"拒绝了几次"，判不了"这个比例对不对"——纹理索引写错一位、
 * cutoff 读错字段，拒绝次数照样非零，双向锚（bistro >0 / proc =0）照样绿。把本函数的结果
 * 和 GPU 侧逐材质的拒绝率对起来，才能发现"跑是跑了，读的不是这张图"。
 *
 * 口径与 shader 逐位一致：`alpha = byte / 255.0f`，`alpha < cutoff` = 拒绝（`>=` 通过）。
 * @param tex 纹理资产 @param cutoff 材质的 alphaCutoff
 * @return 比例 [0,1]；**-1 = 本纹理没算过直方图**（不是"全不透明"——调用方必须分开处理）
 */
export [[nodiscard]] float textureAlphaBelowFraction(const TextureAsset& tex, float cutoff) {
	if (!tex.alphaHistValid)
		return -1.0f;
	return alphaHistBelowFraction(tex.alphaHist, cutoff);
}



/**
 * 材质资产（批次 2：MaterialRef 真引用，E5.3 解决）：glTF 材质身份（按 materialIndex 去重，
 * -1 = 无材质 → 默认材质）。纹理→primitive 映射获得数据归属——材质记录引用纹理资产 id
 *（可查询，Phase 5 透明排序 / Phase 7 culling 的材质分类数据基础）；glTF 材质身份不再
 * 导入期丢弃。注意区分：textureId = 材质**引用**的纹理（baseColorTexture，可缺省）；
 * primitive 的**有效**纹理 = 有 uv 且图有内嵌数据 ? material.textureId : 白（hasUv 是
 * per-primitive 网格属性，同材质可因缺 uv 走白——有效选择留在上传返回值，见 model_importer）。
 * GPU 侧仍走 per-primitive 管线 binding mapping 烘焙（行为不变，去重归 Phase 4 ShaderRegistry）。
 */
export struct MaterialAsset {
	glm::vec4 baseColor{1.0f};
	uint32_t textureId = kInvalidTextureId;
	// glTF metallicRoughnessTexture 的纹理资产 id（ORM 约定 R=occlusion/G=roughness/B=metallic）；
	// kInvalidTextureId = 无贴图/无 uv → 命中处按白 (1,1,1) 回落 factor。RTGI 静态材质表用它。
	uint32_t ormTextureId = kInvalidTextureId;
	bool alphaModeBlend = false;  // glTF alphaMode == "BLEND"（Phase 5 透明用，预留）
	// Phase 4 批次 3：材质风格字段（registerScene 金丝雀保证同 materialIndex 一致）
	float metallic = 1.0f;        // pbrMetallicRoughness.metallicFactor（缺省 1.0）
	float roughness = 1.0f;       // pbrMetallicRoughness.roughnessFactor（缺省 1.0）
	bool unlit = false;           // KHR_materials_unlit 扩展存在性（风格 = unlit vs pbr）
	glm::vec3 emissive{0.0f};     // Phase 8 ③：material emissiveFactor（含 strength 预乘；缺省黑 = 不发光）
	bool alphaModeMask = false;   // Phase 8 C1：alphaMode == "MASK"（alpha-test cutout）
	float alphaCutoff = 0.5f;     // Phase 8 C1：MASK 截止（进 ObjectDraw.emissive.w；非 MASK = 0 = 不测）
	bool doubleSided = false;     // Phase 8 C1：doubleSided（背面不剔 + 法线翻向）
	MaterialClass materialClass = MaterialClass::Pbr;  // 材质类别收敛刀 A：含语义的 enum（进 ObjectDraw.materialClass）
	// P1：标准材质扩展参数（与 GltfPrimitive::materialExtensions 同型 ⟹ 装载期金丝雀逐字段对账）
	GltfMaterialExtensions materialExtensions;
	// P1：法线贴图约定（true = 旧 DirectX flip-G；由 sidecar 显式兼容标记写入，不按名字猜）
	bool normalConventionDx = false;
	// 唯一数值渲染模式（装载/资产边界解析一次；sidecar `materials[].render_mode` 显式覆盖
	// 物理事实回落）。MaterialClass / SurfaceModel / ObjectMaterialExt / RTGI 材质表全部从
	// 本字段派生（materialClassOf / surfaceModelOf），不再各自按字符串或 legacy class 猜。
	RenderMode renderMode = RenderMode::OpaquePbr;
	// 可选水膜 overlay（sidecar `materials[].wet_film` 经 GltfPrimitive 投影而来；nullopt = 未声明）。
	std::optional<WetFilmParams> wetFilm;

	/**
	 * 透明段材质判据（P2b）：BLEND 或 transmission > 0。判据本体 =
	 * `gltf_material::isTransparentMaterial`（GltfPrimitive 与 MaterialAsset 共用一份）。
	 * 消费者 = render_list 的分桶/剔除/阴影排除与 main 的 GPU 候选表。
	 */
	[[nodiscard]] bool isTransparent() const {
		return isTransparentMaterial(alphaModeBlend, materialExtensions.transmission);
	}
};

/**
 * MaterialAsset → roughnessMetallic vec2（**x=roughness / y=metallic**）——该字段序在
 * C++ 侧的唯一拼写处（债-12 单源化）。shader 侧字段序契约 = ObjectDraw.roughnessMetallic
 * @8（scene.slang，deferred_geometry.frag 按 x=roughness y=metallic 消费）与
 * CullEntry.roughnessMetallic（cull_tables.slang 契约，@52）；两个写端（render_list 写 ObjectDraw、
 * main C3 写 CullEntry）都经本函数，字段序不可能只改一处。
 */
export inline glm::vec2 roughnessMetallic(const MaterialAsset& mat) {
	return {mat.roughness, mat.metallic};
}

/**
 * W-A3c：MaterialAsset → 逐实例静态命中面材质记录（`RtgiProbeGridColor` 扩展字段）。
 *
 * 唯一纯 CPU 派生点（main:rtgi 的 `collectRtgiInstanceMaterials` 只做 registry 遍历与
 * 稠密排布守卫，不再自己抄一份公式）。r/g/b 保留 baseColorFactor（旧 GT 兼容/纹理 tint 的
 * CPU 侧来源）；diffuse/spec/roughness/model/behaviorFlags 由统一 `deriveMaterialLobes`
 * 从 canonical + 显式 SurfaceModel + 资产 wet_film 派生（无纹理 factor-only 参考值）。
 * 债-169 收窄：记录末尾同时携带命中处采纹理后重派生所需的 canonical 因子
 *（metallicFactor / roughnessFactor / ior）与 sanitize 后的资产 wet_film 快照；命中 shader
 * 用 `RtgiProbeGridMask` 里的 baseColor/ORM 纹理 id 采样后经 `rtgi_hit_material.slang`
 * 回到 `deriveMaterialLobes` 单点派生（albedo = baseColorFactor × baseColorTexture.rgb，
 * 与主光栅路径同源）；仍不含 normal/顶点色/空间 wet。
 */
export inline RtgiProbeGridColor rtgiMaterialRecord(const MaterialAsset& mat) {
	const GltfMaterialExtensions& m = mat.materialExtensions;
	CanonicalMaterial canonical;
	canonical.albedo = glm::vec3{mat.baseColor.x, mat.baseColor.y, mat.baseColor.z};
	canonical.metallic = mat.metallic;
	canonical.roughness = mat.roughness;
	canonical.ior = m.ior;
	canonical.transmission = m.transmission;
	canonical.clearcoat = m.clearcoat;
	canonical.clearcoatRoughness = m.clearcoatRoughness;
	canonical.sheenColor = m.sheenColor;
	canonical.sheenRoughness = m.sheenRoughness;
	const SurfaceModel model = surfaceModelOf(mat.renderMode);
	const WetFilmParams wet = sanitizeWetFilm(mat.wetFilm.value_or(WetFilmParams{}));
	const MaterialLobes lobes = deriveMaterialLobes(canonical, model, wet);
	const SurfaceMaterial sm = surfaceMaterialFromLobes(lobes, model);
	return RtgiProbeGridColor{
		.r = mat.baseColor.x,
		.g = mat.baseColor.y,
		.b = mat.baseColor.z,
		.pad = 0.0f,
		.diffuseR = sm.diffuseBase.x,
		.diffuseG = sm.diffuseBase.y,
		.diffuseB = sm.diffuseBase.z,
		.specR = sm.specBase.x,
		.specG = sm.specBase.y,
		.specB = sm.specBase.z,
		.roughness = sm.roughness,
		.transmission = sm.transmission,
		.surfaceModel = sm.surfaceModel,
		.behaviorFlags = sm.behaviorFlags,
		.metallicFactor = mat.metallic,
		.roughnessFactor = mat.roughness,
		.ior = m.ior,
		.wetAmount = wet.amount,
		.wetThickness = wet.thickness,
		.wetAbsorptionR = wet.absorption.x,
		.wetAbsorptionG = wet.absorption.y,
		.wetAbsorptionB = wet.absorption.z,
		.wetIor = wet.ior,
		.wetRoughness = wet.roughness,
	};
}

/** 材质是否透射（RTGI 次级/可见性射线语义；与 shader `materialIsTransmissive` 同口径）。 */
export [[nodiscard]] inline bool materialAssetTransmissive(const MaterialAsset& mat) {
	return surfaceModelOf(mat.renderMode) == SurfaceModel::TransmissivePbr
		|| mat.materialExtensions.transmission > 0.0f;
}

/**
 * 资产表：资产层单一数据源（ECS 规范 5）——mesh / texture / material 三表，均以稳定
 * id（表内下标，注册顺序分配）索引，五方一致性收敛为本表一处映射。生命周期 =
 * main 装配层（架构债务续账 F）。几何槽计数（geometrySlotCount）+
 * expectedGeometrySlot 承载 descriptor heap 几何段布局契约（上传方断言：model_importer）；
 * 白纹理契约由 Resources 纹理段首槽断言。
 */
export class AssetTable {
   public:
	/**
	 * 注册模型 primitive 资产（去索引顶点流，无索引 buffer；上传顺序调用，调用方 =
	 * uploadModelMeshes）→ 资产 id。groupCount 按 model shader 契约派生（D6：
	 * ceil(tri/kTrianglesPerGroup)，0 = 不渲染）。vertexBuffer = 拼接块 buffer 的
	 * shared_ptr（同块内 primitive 共享同一 buffer，Phase 4 批次 2 分块拼接）；
	 * vertexOffset = 本 primitive 在所在块内的字节偏移（进 push constant）；
	 * heapSlot = 本 primitive 所在块的绝对槽（同块 primitive 共享同一槽）。
	 */
	uint32_t addMesh(std::shared_ptr<VmaBuffer> vertexBuffer, uint32_t heapSlot,
		uint32_t triangleCount, uint32_t vertexOffset,
		const GltfVisibilityMeta& visibility = {}) {
		const uint32_t groupCount = (triangleCount + kTrianglesPerGroup - 1) / kTrianglesPerGroup;
		// 🔴 指定初始化（AGENTS 项目哲学 2 / 债-118：位置式聚合初始化让「同类型换序、字段改名、
		// 漏项」三件事全部静默不红，加字段正是最容易错序的时刻）。未列出的字段取默认成员初值。
		meshes.push_back(MeshAsset{
			.kind = AssetKind::Model,
			.vertexBuffer = std::move(vertexBuffer),
			.heapSlot = heapSlot,
			.triangleCount = triangleCount,
			.vertexStride = static_cast<uint32_t>(sizeof(ModelVertex)),  // 48 由反射生成物的 static_assert 保证，本文件不抄这个数
			.vertexCount = triangleCount * 3,  // 去索引展开的闭式关系（见 MeshAsset 顶点布局两件套注释）
			.groupCount = groupCount,
			.pipelineIndex = kInvalidPipelineIndex,
			.vertexOffset = vertexOffset,
			.indexBuffer = std::nullopt,
			.indexHeapSlot = std::nullopt,
			.visibility = visibility,
		});
		return static_cast<uint32_t>(meshes.size() - 1);
	}
	/** @return 按 id 引用的 mesh 资产记录（无界检查，调用方保证 id 有效）。 */
	[[nodiscard]] const MeshAsset& get(uint32_t id) const { return meshes[id]; }

	/**
	 * 骨骼动画 B1a：把一份 GltfModel 的骨架/动画 bundle **值拷贝**进资产表（一次/模型），
	 * 返回稳定下标。调用方 = uploadModelMeshes（与 primitive 资产注册同处，保证同模型的
	 * 全部 primitive 都能指向这一份）。零骨架模型不要调（下标保持 kInvalidIndex）。
	 */
	uint32_t addSkeletalData(ModelSkeletalData data) {
		skeletalData.push_back(std::move(data));
		return static_cast<uint32_t>(skeletalData.size() - 1);
	}
	/** @return 骨架 bundle 记录数。 */
	[[nodiscard]] uint32_t skeletalDataSize() const {
		return static_cast<uint32_t>(skeletalData.size());
	}
	/** @return 按 id 引用骨架 bundle（无界检查，调用方保证 id 有效）。 */
	[[nodiscard]] const ModelSkeletalData& getSkeletalData(uint32_t id) const {
		return skeletalData[id];
	}
	/**
	 * 写回蒙皮引用（uploadModelMeshes 上传独立顶点流后调用）。skeletalIndex/skinIndex 对
	 * **每个** primitive 都写（同模型共享 bundle，非蒙皮 primitive 的 skinIndex = -1）；
	 * 另三个只在蒙皮 primitive 上写（非蒙皮保持默认 = 0/nullptr）。
	 */
	void bindSkinToAsset(uint32_t id, uint32_t skeletalIndex, int32_t skinIndex,
		std::shared_ptr<VmaBuffer> skinVertexBuffer, uint64_t skinVertexAddress,
		uint32_t jointCount) {
		MeshAsset& asset = meshes[id];
		asset.skeletalIndex = skeletalIndex;
		asset.skinIndex = skinIndex;
		asset.skinVertexBuffer = std::move(skinVertexBuffer);
		asset.skinVertexAddress = skinVertexAddress;
		asset.jointCount = jointCount;
	}

	/**
	 * 骨骼动画 C1：写回 CPU 侧蒙皮输入（紧接 `bindSkinToAsset` 之后、只给蒙皮 primitive 调）。
	 * 三枚平行数组必须**等长**（长度 = vertexCount），调用方（model_importer 从 prim 值拷）保证；
	 * 单独成方法而不是给 B1a 那条加形参，是为了让"门关 / 非蒙皮资产"三枚字段保持默认空，
	 * 且既有调用点零改动。
	 */
	void bindSkinCpuData(uint32_t id, std::shared_ptr<const std::vector<glm::vec3>> bindPositions,
		std::shared_ptr<const std::vector<glm::u16vec4>> skinJoints,
		std::shared_ptr<const std::vector<glm::u16vec4>> skinWeights) {
		MeshAsset& asset = meshes[id];
		asset.bindPositions = std::move(bindPositions);
		asset.skinJoints = std::move(skinJoints);
		asset.skinWeights = std::move(skinWeights);
	}

	/** 写回管线条目引用（ShaderRegistry::addModelEntry / bindPipelineToAsset 在创建管线条目后调用）。 */
	void setPipelineIndex(uint32_t id, uint32_t pipelineIndex) { meshes[id].pipelineIndex = pipelineIndex; }
	/** 写回几何内容哈希（model_importer 上传期用 CPU 顶点字节算出的内容键；BLAS 对账/共享用）。 */
	void bindGeometryHash(uint32_t id, uint64_t hash) { meshes[id].geometryHash = hash; }
	/** 写回仅 BLAS 使用的拓扑（doubleSided 背面副本剔除后的正面前缀；0 = 同光栅）。 */
	void bindBlasTopology(uint32_t id, uint32_t triangleCount, uint32_t vertexCount) {
		meshes[id].blasTriangleCount = triangleCount;
		meshes[id].blasVertexCount = vertexCount;
	}
	/** 写回索引化 BLAS 源（model_importer 上传期；buffer 与 offset 同起同落，缺失 = 去索引路径）。 */
	void bindBlasIndexedSource(uint32_t id, std::shared_ptr<VmaBuffer> vertexBuffer,
		uint32_t vertexOffset, uint32_t vertexStride, uint32_t vertexCount,
		std::shared_ptr<VmaBuffer> indexBuffer, uint32_t indexOffset, uint32_t indexCount) {
		MeshAsset& asset = meshes[id];
		asset.blasVertexBuffer = std::move(vertexBuffer);
		asset.blasVertexOffset = vertexOffset;
		asset.blasVertexStride = vertexStride;
		asset.blasIndexedVertexCount = vertexCount;
		asset.blasIndexBuffer = std::move(indexBuffer);
		asset.blasIndexOffset = indexOffset;
		asset.blasIndexCount = indexCount;
	}
	/** 写回阴影管线条目引用（ShaderRegistry::addShadowEntry 后由 bindShadowToAsset 调用）。 */
	void bindShadowPipeline(uint32_t id, uint32_t entryIdx) { meshes[id].shadowPipelineIndex = entryIdx; }
	/** 写回 **MASK cutout** 阴影管线条目引用（addShadowMaskEntry 后调用；非 MASK = 不调用）。 */
	void bindShadowMaskPipeline(uint32_t id, uint32_t entryIdx) {
		meshes[id].shadowMaskPipelineIndex = entryIdx;
	}
	/** 写回簇路径叠加管线条目引用（★1-a1ii-α，ShaderRegistry::addMeshletEntry 后调用）。 */
	void bindMeshletPipeline(uint32_t id, uint32_t entryIdx) { meshes[id].meshletPipelineIndex = entryIdx; }
	/** 写回簇路径**阴影段**管线条目引用（★18-B1，ShaderRegistry::addShadowMeshletEntry 后调用）。 */
	void bindShadowMeshletPipeline(uint32_t id, uint32_t entryIdx) {
		meshes[id].shadowMeshletPipelineIndex = entryIdx;
	}
	/** 写回阴影段**真 MDI** 管线条目引用（★M-1b，addShadowMeshletMdiEntry 后调用）。 */
	void bindShadowMeshletMdiPipeline(uint32_t id, uint32_t entryIdx) {
		meshes[id].shadowMeshletMdiPipelineIndex = entryIdx;
	}
	/** @return mesh 资产记录数（模型 primitive / proc_* 预设同样走模型路）。 */
	[[nodiscard]] uint32_t meshSize() const { return static_cast<uint32_t>(meshes.size()); }
	/**
	 * 几何槽计数（Phase 4 批次 2 分块拼接 = 模型每 16MB 块一个 slot）。
	 * expectedGeometrySlot 几何段契约断言用（texture_pool::ensureWhiteTexture 改按纹理段首槽）。
	 * 计数单位 = 槽（非模型、非 primitive 数）：uploadModelMeshes 每块 +1。
	 */
	uint32_t geometrySlotCount = 0;
	/** @return 几何槽计数（见 geometrySlotCount 注释）。 */
	[[nodiscard]] uint32_t getGeometrySlotCount() const { return geometrySlotCount; }
	/** 几何槽计数 +1（上传方在 allocSlot 成功后调用）。 */
	void incrementGeometrySlotCount() { ++geometrySlotCount; }
	/**
	 * 下一个几何槽的期望绝对槽号（= reservedSlots + HeapSlotGeometryBase + 已占几何槽数）。
	 * 上传方 allocSlot(Geometry) 后比对，违例 = 几何段中间插了别的分配（契约漂移，报
	 * DescriptorSlotOutOfBounds）；白纹理不再借用本断言，改断 Resources 纹理段首槽。
	 * @param reservedSlots descriptor heap 驱动保留槽位数（用户槽自 reservedSlots 起）
	 * @return 下一次几何分配的期望绝对槽号
	 */
	[[nodiscard]] uint32_t expectedGeometrySlot(uint32_t reservedSlots) const {
		return reservedSlots + HeapSlotGeometryBase + geometrySlotCount;
	}

	/**
	 * 放置纹理资产记录（deque：元素地址稳定 = 描述符指针链的稳定存储介质，见 TextureAsset
	 * 注释）→ 入表记录引用。调用方在返回引用上设置自/兄弟引用（imageDesc.pView /
	 * resourceDesc.data.pImage / dst）后写描述符；资产 id 由调用方按 textureSize()-1 派生。
	 * @param asset 待注册的纹理资产记录（GPU image + view + heap slot，按值入表）
	 * @return 入表后的记录引用（地址稳定，随表存活）
	 */
	TextureAsset& emplaceTexture(TextureAsset asset) {
		textures.push_back(std::move(asset));
		return textures.back();
	}
	/** @return 按 id 引用的纹理资产记录（无界检查，调用方保证 id 有效）。 */
	[[nodiscard]] const TextureAsset& getTexture(uint32_t id) const { return textures[id]; }
	/**
	 * M1b：把纹理的 alpha 平面**搬走**（自检的输入；搬走而不是拷 = 那 10MB 不在内存里存两份，
	 * 自检跑完由 `RtgiBakeInput` 带着一起析构）。搬过之后 `alphaPlane` 为空，本函数不可重入。
	 */
	[[nodiscard]] std::vector<uint8_t> takeAlphaPlane(uint32_t id) {
		return std::move(textures[id].alphaPlane);
	}
	/** @return 纹理资产记录数（首条 id 0 按调用序契约 = 白纹理，见 ensureWhiteTexture）。 */
	[[nodiscard]] uint32_t textureSize() const { return static_cast<uint32_t>(textures.size()); }

	/**
	 * 注册材质（批次 2：MaterialRef{material} 真引用；registerScene 按 glTF materialIndex
	 * 去重注册）。find-or-add（Phase 6 instancing）：材质是纯值数据，字段全等 = 同一资产——
	 * 同文件多 entity 重复 registerScene 时返回既有 id（纹理 id 本身经 loadEmbedded 去重，
	 * 参与比较稳定）。线性扫描，材质数量级（十~百）可忽略。
	 * @return 材质资产 id（全等既有则返回既有，否则新增）。
	 */
	uint32_t addMaterial(const MaterialAsset& material) {
		for (uint32_t i = 0; i < materials.size(); ++i)
			if (materials[i].baseColor == material.baseColor &&
				materials[i].textureId == material.textureId &&
				materials[i].alphaModeBlend == material.alphaModeBlend &&
				materials[i].metallic == material.metallic &&
				materials[i].roughness == material.roughness &&
				materials[i].unlit == material.unlit &&
				materials[i].emissive == material.emissive &&
				materials[i].alphaModeMask == material.alphaModeMask &&
				materials[i].alphaCutoff == material.alphaCutoff &&
				materials[i].doubleSided == material.doubleSided &&
				materials[i].materialClass == material.materialClass &&
				materials[i].materialExtensions == material.materialExtensions &&
				materials[i].normalConventionDx == material.normalConventionDx &&
				// 数值渲染模式 / 水膜也参与值去重（否则两份只差 render_mode/wet_film
				// 的材质会被静默合并，后登记的那份声明丢失）
				materials[i].renderMode == material.renderMode &&
				materials[i].wetFilm == material.wetFilm)
				return i;
		materials.push_back(material);
		return static_cast<uint32_t>(materials.size() - 1);
	}
	/** @return 按 id 引用的材质资产记录（无界检查，调用方保证 id 有效）。 */
	[[nodiscard]] const MaterialAsset& getMaterial(uint32_t id) const { return materials[id]; }
	/**
	 * 可变材质访问（Phase 10 批 10.2c 调试面板写入通道；无界检查同 getMaterial）。
	 * **调试语义注意**：材质 = find-or-add 值去重——改后与别的材质值全等也不会重新
	 * 归并（表内多一条，渲染正确性不受影响）；无回滚——编辑仅本会话有效（重启回
	 * config 值）。每帧 renderListSystem 读本表写 ObjectDraw 表 = 编辑下一帧生效。
	 */
	MaterialAsset& getMaterialMut(uint32_t id) { return materials[id]; }
	/** @return 材质资产记录数。 */
	[[nodiscard]] uint32_t materialSize() const { return static_cast<uint32_t>(materials.size()); }

   private:
	std::vector<MeshAsset> meshes;
	std::deque<TextureAsset> textures;
	std::vector<MaterialAsset> materials;
	std::vector<ModelSkeletalData> skeletalData;  // B1a：模型级骨架/动画 bundle（值拷贝，非 GltfModel*）
};

}  // namespace Knodax
