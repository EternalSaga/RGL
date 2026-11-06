module;
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <ranges>
module render_list:impl;

import render_list;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rllogger;
import material_types_generated;
import lights_types_generated;
import scene_forward_types_generated;  // 前向头 SceneLight（C API 反射生成，替换原 LightDataGpu）
import frame_draw_list;
import scene_data;  // kShadowMapSize（阴影图边长；单向依赖）
import vk_resources;
import environment;  // Environment（irradianceSH，架构债务续账步骤 3）
import env_sh;      // applyShBandGain（债-175 量具：三带增益的**唯一作用点**在下面 fillSceneData
                    // 拷 irradianceSH 那一句。放这儿而不是 Environment 服务里，是为了可热重载
                    // ——见 scene_context.cppm `SceneEnv::shBandGain` 头注释）
import asset_table;
import scene_context;
import camera;
import render_graph;  // shadowAtlasColumns（图集列数，与装饰 extent 同源）
import evssm_shadow;  // kEvssmMipLevels（矩链级数；scene data w 从常量导出，禁双源写死）
import shadow_config;  // shadowConfig() / shadowFormPlan()（阴影形态：画不画图集 + 逐档调参）
import runtime_config;  // SsrTuning / WetTuning（批 15.1 参数面 + 批 15.2A 湿面参数，fill*Params 入参）
import taa_jitter;    // contentShiftPx（内容位移口径唯一出处；批 13.5 起 fillTaaData 要用）
import meshlet_ranges;  // ClusterRangeTable（★1-a1i 簇区间表的 registry ctx，装配层写、本层只搬 span）
import meshlet_lod;     // MeshletShadowLodTable（★18-B2 阴影远级联 LOD 选级表，同为 registry ctx）
import shadow_proxy_types;  // ShadowProxyTable / pinActive（N10 P3 钉段：ctx 读表 + texel 门判据）
import coordinate_rebase;  // toRelative（全仓唯一「绝对 → 相对」换算入口，批 3 契约：减法只此一处）
import meshlet_cull_types_generated;  // kSlotsPerCluster（★1-a2-i 规格常量，反射生成）
import rtgi_tlas_instances;  // collectTlasInstances（RTGI 逐帧 refit 的实例描述；视图与光栅那条刻意不同）

namespace RGL {

namespace {

/** 待落段 draw（段装配前的暂存项）：call = 定稿 draw；distanceSq = 排序距离
 *  （透明段 back-to-front 稳定排序键，距离² 免 sqrt，单调等价）。抬到文件作用域
 *  （而非函数内局部）——阴影投影体采集辅助函数要用它。 */
struct Pending {
	RGL::DrawCall call;
	float distanceSq = 0.0f;
};

/**
 * 簇轴的**生效**对（overlay 采集开 / switch 原位取代生效）——两枚 registry ctx 标记一次读齐
 * （`MeshletOverlayOn` = 债-105 的叠加段自有门，`MeshletSwitchOn` = ★1-a1ii-β-1）。
 * 存在即生效：判定全在装配层（`wireMeshletOverlayActivation` / `wireMeshletSwitch`），本层只读，
 * 而 `collectMeshletOverlay` 是唯一的判点（两条都作为入参交给它，调用点不再各写一遍 `if`）。
 * 抽成 helper 的另一半原因是 `renderListSystem` 的代码行数已顶到 120 行红线。
 * @return {叠加段采集开, 原位取代生效}
 */
std::pair<bool, bool> meshletActivations(const entt::registry& rg) {
	return {rg.ctx().contains<MeshletOverlayOn>(), rg.ctx().contains<MeshletSwitchOn>()};
}

/**
 * opaque 段单条 draw 的构造（★1-a1ii-β-1 原位取代；α 批这里是一段裸的三段字面量）。
 *
 * `meshletInPlace` 生效且本图元是「门开资产」（有簇管线条目 + 本 objectSlot 的 L0 簇数 > 0 +
 * 材质非 blend + **材质非 doubleSided**）时返回**簇路径**的 draw，否则返回旧 mesh draw。
 * 两条分支只差两个字段：管线条目（`meshletPipelineIndex` vs `pipelineIndex`）与
 * task 数（`2 × l0Count` vs `groupCount`）。
 * 🔴 **pushData 与 objectIndex 一 bit 不动**（同一个 DrawArgs 实例 ⟹ shader 读同一套材质 /
 * MVP / ObjectClusterRange 表项），**在段里的位置也不动**（调用点 push_back 的位置不变）。
 *
 * 为什么必须是「原位换 draw 内容」而不是「旧 draw 不画、簇 draw 另开一段」：opaque 段序是
 * GPU culling 候选序对账的 CPU 侧基准——`collectCpuObjectSlots` 逐 draw 从 pushData 里取
 * objectIndex 与 GPU 可见集比多重集，`checkCullAlignment` 比 cullArgs[i] ↔ entries[i]。本函数
 * 只换 draw 的**内容**，段长 / 段内序 / objectIndex 三者不变 ⟹ 两条对账逐条仍成立。
 * ⚠ 这条**不是**靠"非默认 cull 档跑一遍"验的——那些档下 switch 根本不生效（→ wireMeshletSwitch
 * 的 cull 档闸门）。实测口径 = 临时摘掉那道闸门后在 `gpu_lagged` 下开 switch：CPU/GPU 多重集
 * 对账 MISMATCH = 0、alignment VIOLATION = 0；同臂同配置的阳性对照（把门开图元的 draw 整条
 * 不发）必须喊 `reconcile MISMATCH`，实测 gpu-visible=1571/cpu-visible=0 如期喊。
 * blend 判据与 α 的 collectMeshletOverlay 同源（透明段按距离²排序，不参与取代）。
 *
 * @param asset 本图元网格资产（两个管线条目下标 + 旧 task 数都取自它）
 * @param mat   本图元材质（blend = 不参与取代，同 α 判据 2）
 * @param table 簇区间表（nullptr = 门关 = 恒走旧路径）
 * @param objectSlot = MeshRef.objectSlot（表下标 = shader objectIndex）
 * @param pushData 与旧 draw 同一个 DrawArgs 的字节（帧局部存储，规则同 DrawCall::pushData）
 * @param meshletInPlace 原位取代**生效**标记（ctx 里有没有 `MeshletSwitchOn`）
 */
RGL::DrawCall makeOpaqueCall(const RGL::MeshAsset& asset, const RGL::MaterialAsset& mat,
        const ClusterRangeTable* table, uint32_t objectSlot,
        std::span<const std::byte> pushData, bool meshletInPlace) {
    // 🔴 `!mat.doubleSided` 是**正确性闸门**，不是优化：loader 对 doubleSided 材质会
    // `duplicateForDoubleSided` 追加一份绕序翻转 + 法线取反的**背面副本**（gltf_loader_impl.cppm:616），
    // 而 packer 打的是**原始 glb**（不含副本）。实测 bistro：6 个 doubleSided 材质覆盖
    // 279,210 三角，`2,832,120 + 279,210 = 3,111,330` 恰等于 loader 报的去索引三角数（逐位吻合）。
    // ⟹ 簇产物里**根本没有那些背面**，取代它们 = 背面直接消失。当前机位看不见这个洞
    // （position G-buffer 逐位同、β-1 只差 0.045%），但换机位就是洞 ⟹ 不接管，留旧路径。
    // 正解另立批次（产物侧复制副本 / 或 shader 端按 gl_FrontFacing 翻法线 + 不剔背面），
    // 口径 → docs/mdi_plan.md §16。
    if (meshletInPlace && !mat.alphaModeBlend && !mat.doubleSided
        && asset.meshletPipelineIndex != kInvalidPipelineIndex
        && table != nullptr && objectSlot < table->bySlot.size()
        && table->bySlot[objectSlot].l0Count > 0)
        return RGL::DrawCall{asset.meshletPipelineIndex, pushData,
            meshletTaskCount(table->bySlot[objectSlot].l0Count)};
    return RGL::DrawCall{asset.pipelineIndex, pushData, asset.groupCount};
}

}  // namespace

/**
 * 定义（接口声明与「为什么抬成接缝」→ render_list.cppm）。
 * 建逐级光空间体并逐级剔除出阴影 draw（返回体供 fillShadowData 写 scene data）。
 * 抽出来的原因：renderListSystem 的代码行与认知复杂度已顶到阈值，而这块自成一体。
 *
 * Z 界取自**全部候选的世界 AABB** —— 这正是"盒要装得下投影体"落到代码的地方。漏了它
 * 就会退回只按切片球建盒，楼房整批被剔、没人往阴影图里画（实测阴影开关只差 0.016%
 * 像素，等于没开）。无候选时 AABB 退化成一个点：盒只剩受光面那层，但也没有任何 draw
 * 要画，等价于无阴影。
 * @param light 主灯（光空间基）
 * @param slices 各级子视锥包围球（定 XY 半宽）
 * @param cands 投影体候选
 * @param objectSlotCount shadowArgs 分块 stride
 * @param shadowArgs 出参：填 ShadowDrawArgs
 * @param shadowMeshletArgs 出参：填 ShadowMeshletDrawArgs（★18-B2，同分块公式，调用方
 *        循环前已 resize 到位——同 shadowArgs 的 span 悬空红线）
 * @param shadowMeshletPinnedArgs 出参：N10 P3 钉段 draw 的 12B push（必须是另一块存储，
 *        分块公式同上，同样循环前 resize）
 * @param mdi ★M-1b：真 MDI 采集上下文（nullptr = 门关 = emit 走逐条形态，零新命令）。
 *        🔴 默认值只写在接口声明那一份（同一默认实参声明两次是编译错误）
 * @param out 出参：逐级 draw 清单
 * @param origin **本帧渲染原点**（绝对层，调用点传 `RenderOrigin::position`）。唯一去处 =
 *        `buildShadowVolume` 的盒心回减（相对坐标批 5 第 1 刀；逐位 0 = 那个函数走原式早退）。
 *        🔴 **刻意没有默认值**：漏传一处的失效形态是「门关全绿、门开静默错位」，而本函数
 *        只有一个生产调用点，编译器逼一把的成本 = 0（AGENTS 哲学第 4 条）。
 * @return 各级光空间体
 */
std::array<ShadowVolume, kActiveShadowCascades> buildShadowVolumes(const Light& light,
    const std::array<Bounds, kActiveShadowCascades>& slices,
    std::span<const ShadowCandidate> cands, uint32_t objectSlotCount,
    std::vector<RGL::ShadowDrawArgs>& shadowArgs,
    std::vector<RGL::ShadowMeshletDrawArgs>& shadowMeshletArgs,
    std::vector<RGL::ShadowMeshletDrawArgs>& shadowMeshletPinnedArgs,
    std::array<std::vector<RGL::DrawCall>, kActiveShadowCascades>& out,
	const glm::dvec3& origin, const MdiShadowEmitContext* mdi) {
	// 🔴 **初值 = 第一个候选，不是 0**（债-149）。写成 `{0.0f}` 等于让「本帧坐标系的零点」
	// 恒被算进投影体 AABB：场景整个偏到零点一侧时，AABB 多出一条从 0 拉到场景的长尾巴，
	// 而这条尾巴按 `|d·轴|` 折进 `buildShadowVolume` 的 `tMax − tMin`（光空间正交盒深度跨度），
	// 采样端那个 **NDC 域**常数深度偏置（当时的 `kShadowDepthBias`，现已搬到世界光深域
	// ⟶ 见 `kShadowDepthBiasWorld` 与 `shadowDepthBiasNdc`）的世界当量 = `bias × 跨度` 随之线性
	// 膨胀——实测出厂 24 mm → 场景偏 300 m 处 246 mm，超过合成靶上任何一块板能给出的最大遮挡
	// 深度差（228 mm）⟹ **每个片元都判成受光，阴影贡献恰为 0 像素**（整块消失，不是变淡）。
	// 死亡界闭式 = `(h/|d.y| − 1.5·texel·|d.y|)/bias`，实测三条独立自变量（偏移 / bias / 换场景）
	// 全部命中，误差 < 3 %。⚠ 门关态零点 = 世界原点、门开态 = 渲染原点，**两者都不是场景所在的
	// 地方**；出厂场景恰好跨过原点 ⟹ 改动对它是空操作（交付锚逐位不变），所以这条一直没被看见。
	// 🔴 守卫 = `tests/test_shadow_caster_aabb.cppm`（把初值改回 `{0.0f}` 它必红，变异红线 ①）。
	glm::vec3 casterMin{0.0f}, casterMax{0.0f};
	if (!cands.empty()) {
		casterMin = cands[0].center - cands[0].radius;
		casterMax = cands[0].center + cands[0].radius;
		for (const auto& cd : cands.subspan(1)) {
			casterMin = glm::min(casterMin, cd.center - cd.radius);
			casterMax = glm::max(casterMax, cd.center + cd.radius);
		}
	}
	std::array<ShadowVolume, kActiveShadowCascades> volumes{};
	// snap 格 = **实际块边长**（不是图集整幅）：4 级时块 1024，按 2048 网格吸附 = 吸附到
	// 半纹素位置，PCF 抽头随相机跨纹素边界 → 影缘抖动（5a-6 排查时埋的雷，游动修复一并拆）。
	const uint32_t snapGrid = shadowTileSize(shadowAtlasColumns(kActiveShadowCascades));
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c)
		volumes[c] = buildShadowVolume(light, slices[c], casterMin, casterMax, snapGrid, origin);
	emitShadowCasters(cands, volumes, objectSlotCount, shadowArgs, shadowMeshletArgs,
		shadowMeshletPinnedArgs, out, mdi);
	return volumes;
}

/**
 * 定义（接口声明与「为什么抬成接缝」→ render_list.cppm）。级联包围球（自 renderListSystem
 * 抽出 = stylecheck 函数行数预算，纯搬移零行为变化）。
 * 级 0 的近平面用**固定小值**而非量化 near：自适应 near（下限实测 0.05）量化后可能
 * 抬高到 0.125，视深落在 [0.05, 0.125) 的近处片元（选级 = c0）会掉出子视锥 → 出块
 * 全亮旁路 → 脚下没影子。固定 0.02 恒低于任何自适应值，且姿态无关（不引入游动）。
 * nearC/farC **直接传进** frustumBoundingSphere，不从子 proj 反解（2026-09-30 批 12.1
 * 单测抓出）：float32 RH_ZO 透视矩阵在 near/far ≳1e3 时就编不准 far，反解误差被比值
 * 线性放大到超过拟合球的保守余量 → 球装不下子视锥。见 scene_context 4 参重载注释。
 */
std::array<Bounds, kActiveShadowCascades> computeCascadeSpheres(const ViewProjection& viewProj,
	float shadowNear, float shadowFar) {
	static constexpr float kShadowNearFloor = 0.02f;
	std::array<Bounds, kActiveShadowCascades> spheres{};
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
		const float nearC = c == 0 ? kShadowNearFloor
			: cascadeSplitDistance(shadowNear, shadowFar, c - 1u, kActiveShadowCascades);
		const float farC = cascadeSplitDistance(shadowNear, shadowFar, c, kActiveShadowCascades);
		spheres[c] = frustumBoundingSphere(viewProj.view,
			projWithDepthRange(viewProj.proj, nearC, farC), nearC, farC);
	}
	return spheres;
}

/**
 * 定义（接口声明与契约见 render_list.cppm）——簇路径单条 draw 的 task 数（★1-a1ii-β-1 抬出 =
 * **单一真相源**）。恒 L0 档下每簇固定 **2 个任务槽**：乘 2 的口径 → collectMeshletOverlay 注释
 * （去索引发射把每任务三角数压到 85，而 L0 簇中位 121 三角、71.2% 的簇 > 85 ⟹ 每簇 2 槽，
 * 空半区在 shader 内早退）。
 * 🔴 **三个消费者必须同式**——① α 的影子叠加段（collectMeshletOverlay）、② β-1 的原位
 * 取代段（makeOpaqueCall）、③ ★18-B2 阴影段簇路径（emitShadowCasters，入参 = LOD 选级簇数
 * 而非 L0 簇数，§18.6「入参语义从 L0 簇数放宽为本 draw 要画的簇数」）。三处各写一遍
 * `2 * count` 迟早漂成一个只画一半几何（且画面未必看得出来，簇是空间局部的）。
 * 🔴 **债-105 起与 `collectMeshletOverlay` 一起抬成导出接缝**：叠加段的 task 数要在无 GPU 的单测里
 * 钉「同一入口」，留在匿名 namespace 就只能写字面 2（test_shadow_lod_emit 文件头把这条登记成
 * 已知缺口，本批就地还掉）。
 * @param clusterCount 本 draw 要画的簇数（主段 = L0 簇数；阴影段 = LOD 选级簇数；> 0，调用方守）
 */
uint32_t meshletTaskCount(uint32_t clusterCount) {
	// clusterCount 上限实测 682 ⟹ 2× 远小于 maxMeshWorkGroupCount.x = 65535，无回绕风险。
	// 槽数取反射生成的规格常量（meshlet_cull_schema.lua 的 kSlotsPerCluster）而不是写字面量 2：
	// 它与 shader 里的 `cluster = base + (groupID.x >> 1)` / `half = groupID.x & 1` 是**同一个
	// 契约的两端**，CPU 侧改了 shader 不知道 = 一半几何静默不画。
	return kSlotsPerCluster * clusterCount;
}

/**
 * 定义（接口声明与六条判据见 render_list.cppm）——簇化轴 ★1-a1ii-α：簇路径**影子叠加**
 * draw 采集（实体遍历内调用，视锥剔除之后 = 叠加与本体同进同退）。
 * 🔴 **判据全部在这里**（债-105）：本函数是这块逻辑唯一能无 GPU 单测的纯函数，任何一条挪回
 * 调用点（renderListSystem）= 那条判据从此只有代码阅读在担保。编号沿用「四条既有 + 第五枚
 * 叠加段门 + 第六枚 β-1 互斥抑制」，前四条的号**不动**（别处注释按 1..4 引用过它们）。
 * @param asset/mat 本实体资产与材质（判据 1 / 2）
 * @param table 簇区间表（nullptr = 门关 = 判据 3；槽越界那一支也归它）
 * @param objectSlot = MeshRef.objectSlot（表下标 = shader objectIndex）
 * @param overlayActive **第五枚**：叠加段**自己的**档 `meshlet.mode = "overlay"` 的生效标记——ctx 里有没有
 *        `MeshletOverlayOn`（装配层 wireMeshletOverlayActivation 判定一次，本层不重述条件）
 * @param meshletInPlace **第六枚**：β-1 原位取代的生效标记 = 与本体 draw 的互斥抑制（★1-a1ii-β-1
 *        既有那条，原本写在调用点的 `if (!meshletInPlace)` 上，本批把判点搬进函数 = 同一个
 *        `MeshletSwitchOn` 事实不再有两处表达；与 makeOpaqueCall 的入参同源）
 * @param pushData 与本体 draw 同源的 push 字节（帧局部存储，规则同 DrawCall::pushData）
 * @param out 叠加段收集向量（实体迭代序 = 确定性）
 */
void collectMeshletOverlay(const RGL::MeshAsset& asset, const RGL::MaterialAsset& mat,
     const ClusterRangeTable* table, uint32_t objectSlot, bool overlayActive, bool meshletInPlace,
     std::span<const std::byte> pushData, std::vector<RGL::DrawCall>& out) {
     // 判据 5/6 在前（「本段要不要存在」），1-4 在后（「本图元能不能画」）。
     if (!overlayActive || meshletInPlace || asset.meshletPipelineIndex == kInvalidPipelineIndex
         || mat.alphaModeBlend || table == nullptr || objectSlot >= table->bySlot.size())
         return;
     const uint32_t l0Count = table->bySlot[objectSlot].l0Count;
     if (l0Count == 0)
         return;
     out.push_back(RGL::DrawCall{asset.meshletPipelineIndex, pushData, meshletTaskCount(l0Count)});
}

/**
 * 定义（接口声明与契约见 render_list.cppm）。收集阴影投影体候选（实体遍历内调用，只判
 * 材质/门控，不做级联剔除）。
 * 只收**不透明**材质：blend 体投出的影子会看不到遮挡体的背面（收下来只多花一遍光流，
 * 还会在透明体上留不可见的脊影）；MASK 背面本就被 alpha 消掉，不影响。
 * 不过 GPU culling：候选表按**主视棱**建立，用它会漏掉视野外屋顶的投影体。
 * 门控（形态决策表 `drawAtlas`）在**最前**：关时不产出任何 draw——图里的阴影 pass 仍然运行
 * （清深度），但无光栅化开销，且采样端因 enabled=0 直接返回全亮。
 */
void collectShadowCasters(const RGL::MeshAsset& asset, const RGL::MaterialAsset& mat,
    const glm::vec3& worldCenter, float worldRadius, uint32_t objectSlot,
    const MeshletShadowLodTable* lodTable, const ShadowProxyTable* proxyTable, float worldScale,
    std::vector<ShadowCandidate>& out) {
    if (!shadowFormPlan(shadowConfig()).drawAtlas
        || asset.shadowPipelineIndex == kInvalidPipelineIndex || mat.alphaModeBlend)
        return;
    ShadowCandidate cand{worldCenter, worldRadius, objectSlot,
        asset.shadowPipelineIndex, asset.groupCount};
    // 🔴 MASK cutout（2026-11-01）：非 kInvalid = 这条 draw 的 frag 要采 baseColor 的 alpha
    // 后 discard。**判据来源 = 材质**（`mat.alphaModeMask`），载体 = 资产表（烘焙期按材质写回
    // 条目下标），本函数只搬事实。
    cand.maskPipeline = asset.shadowMaskPipelineIndex;
    // ★18-B2 簇路径（c1..c3）可切判据——**五条全满足**（任一不满足 = 候选不可切 = 各级恒
    // 旧路径，与改前逐字节同形）：
    //  1. lodTable 非空（registry ctx 有条目 = 门开 + 设备规格 + 装配层对账通过；门关 =
    //     装配层根本不建，「存在即生效」→ MeshletShadowLodTable 注释）；
    //  2. 资产有阴影簇管线条目（无产物 / 本档关 / 多产物回落 = kInvalid，烘焙期逐 prim 写回，
    //     → bakeShadowMeshletEntries）；
    //  3. 🔴 `!mat.doubleSided` = **正确性闸门**，与 makeOpaqueCall / auditMeshletSwitch /
    //     auditShadowLod **同一条判据、四处必须同步改**：packer 打的是原始 glb，产物里**没有**
    //     loader duplicateForDoubleSided 追加的背面副本（实测 bistro 6 材质 279,210 三角，
    //     docs/mdi_plan.md §16.2）⟹ 切簇路径 = 背面直接消失（阴影版表现 = 背面遮挡不再投影）；
    //  4. 本 objectSlot 的选级簇数 > 0（无簇产物 / 选级表无条目 = 不切，与 ClusterRangeTable
    //     的「全 0 条目 = 天然零 group」同形，count == 0 是合法「不切」不是错误）。
    // blend 已被上方既有守卫挡在门外（与 β-1 同源：透明体不投影）。
    //  5. 🔴 `!mat.alphaModeMask`（2026-11-01）= **正确性闸门**：MASK 材质要靠 frag 采 baseColor
    //     的 alpha 后 discard 才画得对，而簇路径的 mesh 变体**不带纹理**（三个变体都没有
    //     binding 1/2）⟹ 让它走簇路径 = 叶子卡片又变回实心（比走旧路径更糟：四级全错）。
    //     代价 = MASK 图元失去阴影段 LOD（bistro：5 个非 doubleSided MASK 材质 = 104 prim；
    //     植物那 5 个材质本来就是 doubleSided、早已被上一条挡在簇路径外）。
    if (lodTable != nullptr && objectSlot < lodTable->bySlot.size()
        && lodTable->bySlot[objectSlot].count > 0
        && asset.shadowMeshletPipelineIndex != kInvalidPipelineIndex && !mat.doubleSided
        && !mat.alphaModeMask) {
        const auto& lod = lodTable->bySlot[objectSlot];
        cand.meshletPipeline = asset.shadowMeshletPipelineIndex;
        // ★M-1b：真 MDI 条目下标随资产字段搬运——MDI 门未开/载体未建时该字段天然 kInvalid
        // （烘焙与回填补齐同一步，见 main.cppm `wireMeshletMdiShadowActivation`），本层**不**
        // 重述生效条件；emitShadowCasters 只在 ctx 生效标记存在时才读它（两道各自成立）。
        cand.meshletMdiPipeline = asset.shadowMeshletMdiPipelineIndex;
        cand.meshletGroups = lod.count;  // 簇数；×2 换算在 emitShadowCasters（唯一真相源）
        cand.clusterStart = lod.start;
        // N10 P3 钉段（🔴 嵌在本 `if` **内部**是结构性的，不是省事）：钉段 draw 是一条**簇**
        // draw，宿主 = 上面四条判据成立后的 `meshletPipeline`。可切不成立（门关 / doubleSided /
        // 无产物）时根本没有能画簇的条目，钉段无处可发 —— 与其发一条画不出来的 draw，
        // 不如让四字段保持全 0（= 现行为）。
        // ⚠ 由此得出一条**生效前置**：`meshlet.shadow_proxy` 需要 `meshlet.shadow_lod ≥ 0`。
        // 申报在 gate_lint（meshlet.shadow_proxy 规则），不在这里重述配置组合。
        if (proxyTable != nullptr && objectSlot < proxyTable->bySlot.size()) {
            const auto& pin = proxyTable->bySlot[objectSlot];
            cand.pinnedStart = pin.start;
            cand.pinnedCount = pin.count;
            cand.pinnedRadius = pin.radius;
            cand.pinnedWorldScale = worldScale;
        }
    }
    out.push_back(cand);
}

// ★M-1b（docs/mdi_plan.md §19.2 D4）：真 MDI 阴影段的采集机械室（MdiCascadePlan /
// buildMdiShadowPlans 三段 / makeMdiShadowDrawCall / emitShadowCasters 定义）已拆至
// partition render_list:mdi（文件代码行红线 500；判据与回落规则的权威注释在那份里，本单元
// 只留 system 管道：makeMdiShadowContext 组 ctx、buildShadowVolumes 经接口声明调用导出接缝
// emitShadowCasters）。拆出为纯结构搬运，无行为改动。

/**
 * 定义（接口声明与「为什么收成一条接缝」→ render_list.cppm）。
 *
 * 表达式**逐字**保持 `fillShadowData` 原来那一份（`r * 2.0f / tile`，不是 `2.0f * r / tile`）：
 * 两者对同一组操作数按 IEEE754 恒等，但"逐字同"让「收口没改数值」可以一眼核对，
 * 而不需要读者去论证乘法可交换。
 */
float shadowTexelSize(float xyRadius) {
	return xyRadius * 2.0f / static_cast<float>(
		shadowTileSize(shadowAtlasColumns(kActiveShadowCascades)));
}

/**
 * 定义（接口声明与「为什么在 CPU 侧除 / 为什么除数是级 0 / 为什么退化跨度返回 0」的完整
 * 理由 → render_list.cppm；债-150 的修法本体，2026-10-26）。
 *
 * 数值域：跨度与除法都在 **double** 里做、只在最后收窄回 float。出厂工作点上
 * `kShadowDepthBiasWorld / 级 0 跨度` 按 IEEE754 逐位等于旧的 `0.0015f`（标定就是按这个要求
 * 做的，见 scene_data.cppm 那两枚常数的注释），所以债-150 本体在出厂交付图上是**零像素**改动。
 */
float shadowDepthBiasNdc(std::span<const ShadowVolume> volumes) {
	if (volumes.empty())
		return 0.0f;
	const double span = static_cast<double>(volumes[0].tMax) - static_cast<double>(volumes[0].tMin);
	// 「非正」与「非有限」两条都要判：`!(span > 0)` 已经把 NaN 与 0/负数一起挡掉（NaN 比较恒假），
	// 而 +inf 跨度能通过它、除出 0 偏置（= 不偏置 = 痤疮回来），所以单独再判一次有限。
	if (!(span > 0.0) || !std::isfinite(span))
		return 0.0f;
	return static_cast<float>(static_cast<double>(kShadowDepthBiasWorld) / span);
}

/**
 * 级联几何的只读回显（INFO；**值变了才打**，所以静止机位只有一行、运动时按需刷）。
 *
 * 为什么要有它：诊断「阴影随相机变」的每一次调查都先要这三个数——**每级的光空间半径 r**、
 * **该级正交深度跨度**、以及由跨度换算出的**世界域深度偏置**。它们在别处都没有回显，
 * 只能靠读代码重算一遍，而重算一次就是一次口径分叉（本项目最贵的形态）。
 * 🔴 `biasWorld_c = biasNdc × 该级跨度`：biasNdc 是**按级 0 标定**的单个值，所以除级 0 之外
 * 每一级的物理偏置都与名义值（`kShadowDepthBiasWorld`）不等——这一行就是让那个偏差可见。
 * @param volumes 本帧各级光空间体 @param splits 写进 scene data 的选级分界
 * @param biasNdc 写进 scene data 的 NDC 域偏置 @param near/far 量化后的阴影视锥近远界
 */
static void logShadowGeometry(std::span<const ShadowVolume> volumes, const glm::vec4& splits,
    float biasNdc, float near, float far) {
    auto* logger = RLLogger::getInstance();
    if (!logger || volumes.empty())
        return;
    static std::array<float, 16> last{};
    static bool logged = false;
    std::array<float, 16> cur{};
    cur[0] = near;
    cur[1] = far;
    cur[2] = biasNdc;
    for (size_t c = 0; c < volumes.size() && c < 4; ++c) {
        cur[3 + c] = volumes[c].xyRadius;
        cur[7 + c] = volumes[c].tMax - volumes[c].tMin;
        cur[11 + c] = splits[static_cast<glm::length_t>(c)];
    }
    if (logged && cur == last)
        return;
    last = cur;
    logged = true;
    logger->info("shadow: 级联几何 near={:.4f} far={:.4f} biasNdc={:.6f}（世界域 {:+.3f} mm @级0）",
        near, far, biasNdc, static_cast<double>(biasNdc) * static_cast<double>(cur[7]) * 1000.0);
    for (size_t c = 0; c < volumes.size() && c < 4; ++c) {
        const double span = static_cast<double>(volumes[c].tMax) - volumes[c].tMin;
        logger->info("shadow:   c{} r={:.4f} m 跨度={:.4f} m 偏置世界域 {:+.3f} mm split={:.4f}",
            c, volumes[c].xyRadius, span, static_cast<double>(biasNdc) * span * 1000.0,
            cur[11 + c]);
    }
}

/**
 * 定义（接口声明与 @param 契约见 render_list.cppm；12.3d 接缝 = shadowPassEnabled
 * 显式入参取代内部单例读取，调用点传形态决策表的 `drawAtlas`；forceCascade 同走入参，
 * 判据 = 写进 scene data 的 splits 字节，见下方填写处）。
 */
void fillShadowData(FrameDrawList& out, float shadowNear, float shadowFar,
    std::span<const ShadowVolume> volumes, bool shadowPassEnabled, int forceCascade) {
    // 抽出函数体的原因同 collectShadowCasters / fillLightData：函数代码行阈值按函数
    // extent 计算（内嵌 lambda 也计入），不拆就过阈。
    for (uint32_t c = 0; c < kActiveShadowCascades; ++c)
        out.sceneData.shadowViewProj[c] = volumes[c].viewProj;
    // splits = 每级远截止（采样端拿它选级；末级写 1e9 = “没有更远的级”，下级比较不会被越过）
    // **必须用与 CPU 切片同源的量化 n/f**（renderListSystem 传入）——阈值与内容错位 =
    // 片元选到不覆盖自己的级 → 边界处阴影随相机闪跳。
    // texelSizes = 2·r/块边长，每级各自从自己的球推。
    // params = (depthBias, normalOffsetScale, enabled, shadowFar)；enabled 由形态决策表
    // 驱动（12.3d 起经 shadowPassEnabled 显式传入），shadowFar 供采样端做末级淡出
    // （5a-9，见下方填写处）。
    // atlas = (图集边长, 单块边长, 分块列数, 保留)，采样端把分块 uv 叠图集用。
    const float kNoFar = 1e9f;
    const uint32_t cols = shadowAtlasColumns(kActiveShadowCascades);
    // **未生效的槽也必须写 kNoFar，不能留 0**：采样端选级是三段无条件比较
    // （distSq > splits[i]² 则进第 i+1 级），而 distSq 对任何真实片元都 > 0 —— 留 0 会被
    // 判成"已越过这一级的分界"，把片元一路推到最后一个槽。生效 1 级时若 splits =
    // {1e9, 0, 0, 0}，全场景都会落到 3 号槽，而它的光空间 VP 从未被写过（零矩阵）
    // → clip.w = 0 → 0/0 = NaN → 阴影因子恒 0（实测：整个广场全黑，与机位无关）。
    // 这里让"没生效的级"分界恒为无穷远 = 永远选不中，shader 侧无需知道生效级数。
    glm::vec4 splits{kNoFar, kNoFar, kNoFar, kNoFar};
    glm::vec4 texels{0.0f};
    for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
        splits[c] = c + 1u < kActiveShadowCascades
            ? cascadeSplitDistance(shadowNear, shadowFar, c, kActiveShadowCascades)
            : kNoFar;
        texels[c] = shadowTexelSize(volumes[c].xyRadius);
    }
    // 🔴 诊断键（csm.force_cascade）只覆写**写进 scene data 的那一份** splits：上面整个循环
    // 与 volumes / shadowNear / shadowFar 照常执行 ⟹ 级联几何仍是真实几何，钉级换的只是
    // "片元被允许落在哪一级"（否则测的就不是"同一套级联几何下换采样源"，差分失去意义）。
    // 门关（forceCascade < 0）时该函数**原样返回** ⟹ 本行写出的字节逐位不变（本仓红线，
    // 锚 = just shot 出厂图 sha256；判据本体 → scene_context.cppm forceShadowCascadeSplits）。
    out.sceneData.shadowSplits =
        forceShadowCascadeSplits(splits, kActiveShadowCascades, forceCascade);
    out.sceneData.shadowTexelSizes = texels;
    // params = (depthBias, normalOffsetScale, enabled, shadowFar)。**w 从"预留 0"改为
    // shadowFar**（5a-9）：采样端用它做末级距离淡出（shadow.slang ⑦，Filament 同款），
    // 消掉"超出级联覆盖 → 出块旁路全亮"的硬边。传的是**量化后**的远界，与 splits/切片同源。
    // 🔴 **x 从「NDC 域常数」改为「世界光深常数 ÷ 本帧级 0 跨度」**（债-150，2026-10-26）：
    // 旧写法让偏置的物理当量被光空间盒跨度绑走（出厂 5.85 mm，跨度漂到 164 m 就变 246 mm
    // ⟹ 债-149 那次「阴影整块消失」的放大器）。换算收在 shadowDepthBiasNdc 一处，shader 不动。
    out.sceneData.shadowParams = {shadowDepthBiasNdc(volumes), kShadowNormalOffsetScale,
        shadowPassEnabled ? 1.0f : 0.0f, shadowFar};
    // 列数与图装饰的 extent 同源（shadowAtlasColumns）——两处不同步 = 采样端把块叠到错位置
    out.sceneData.shadowAtlas = {static_cast<float>(kShadowMapSize),
        static_cast<float>(shadowTileSize(cols)), static_cast<float>(cols), 0.0f};
    // ── 软影两区的调参（批 N6b 起**按档分立**，消债-16⑤）────────────────────────
    // 两个区都**照旧无条件写**（与改造前同形）：PCSS 变体只读 pcss 区、EVSSM 变体只读
    // evssm 区，各自看不到对方的值 ⟹ 改一档不串到另一档。改造前两个区共用一套
    // `pcss_*`，"EVSSM 的半影上限"只能借 PCSS 的键名写（docs/shadow_routes_plan.md §2 红线 3）。
    // 出厂 configs/shadow.lua 两块同值（0.53/16/32）⟹ 交付形态下写出的字节与改造前逐位相同。
    // 半影全宽系数取 2·tan(θ/2)（θ = 太阳视直径；小角下 ≈ tanθ，物理定义用半角式）。
    const auto degToHalfRad = [](double degrees) {
        return static_cast<float>(degrees) * 0.01745329252f * 0.5f;
    };
    const ShadowTuning& pcss = shadowConfig().pcss;
    out.sceneData.shadowPcss = {2.0f * std::tan(degToHalfRad(pcss.sunDegrees)),
        static_cast<float>(pcss.searchRadius), static_cast<float>(pcss.maxPenumbra), 0.0f};
    // 批 11.6 EVSSM 参数（只有 -DEVSSM_SOFT 变体读）：x = 半坡 tan(θ/2)（与 pcss 同形状但
    // 各读各的块，EVSSM 消费半坡而非全宽系数）；y/z = 搜索半径/半影上限（图集纹素 mip0 域）；
    // w = 矩链最大 mip（EvssmShadow 8 级链固定 7，docs/evssm_plan.md §3.1）。
    const ShadowTuning& evssm = shadowConfig().evssm;
    const float evssmHalfAngle = degToHalfRad(evssm.sunDegrees);
    out.sceneData.shadowEvssm = {std::tan(evssmHalfAngle),
        static_cast<float>(evssm.searchRadius), static_cast<float>(evssm.maxPenumbra),
        static_cast<float>(RGL::kEvssmMipLevels - 1u)};
    // 核宽下限（批 N6d）走常量区 .z（原留白）：它是**滤波形态参数**而不是逐帧几何，与指数 c
    // 同区同源。0 = 不设下限（= 单纹素比较形态）。⚠ .y（722068）曾为一致性闸门容差，实测
    // 净负作用已删，槽位恒 0 不动布局 —— 理由见 shadow.slang STEP 2.5 权衡表。
    out.sceneData.shadowEvssmConst
        = {kEvssmExponent, 0.0f, static_cast<float>(evssm.minFootprintTexels), 0.0f};
    logShadowGeometry(volumes, out.sceneData.shadowSplits,
        out.sceneData.shadowParams.x, shadowNear, shadowFar);
}

/**
 * 定义（接口声明与 @param 契约见 render_list.cppm；12.3d 起导出为接缝，测试栈上
 * registry 直打，不必经完整 renderListSystem）。
 */
Light fillLightData(entt::registry& rg, const glm::dvec3& cameraPosition,
	const glm::dvec3& origin, FrameDrawList& out) {
	// 灯 entity 化（Phase 7，ECS 规范 3）：灯 = entity（Light 组件），画不画 = 实体有无。
	// 收集**不依赖 view 迭代序**（无保证）——按 Light.index 显式落槽：primary = index 0
	//（写 scene data 头 @0 单灯，deferred light/highlight/ssr/shadow 经 readSceneLight 取共享
	// eyePos/ambient）；延迟灯数组按 index 填（≤ kMaxLights，尾区
	// @kSceneDataLightArrayOffset，契约 lights.slang）。lightEntityCount 每帧算（非启动期常量）
	// = 留“运行时增删灯”接缝。
	std::array<Light, kMaxLights> lightSlot{};
	Light primary{};  // 无灯时 = 默认 Light{}（同旧 empty() 分支）
	uint32_t lightEntityCount = 0;
	rg.view<Light>().each([&](const Light& L) {
		++lightEntityCount;
		if (L.index == 0)
			primary = L;
		if (L.index < kMaxLights)
			lightSlot[L.index] = L;
	});
	const uint32_t nLights = std::min(lightEntityCount, kMaxLights);
	// eyePos 是 scene data @12 的 **float 契约**（SceneLight::eyePos，反射生成物钉布局）：
	// 相对坐标批 4 第二刀起落库的是**相机相对渲染原点**的位置——减法只由 toRelative 做
	// （点版重载，double 域先减、一次性收窄，顺序承重的论证在 coordinate_rebase.cppm）。
	// 门关（origin = 0）⟹ 恒等 ⟹ 与旧的 `glm::vec3(camera.position)` 逐位相同。
	// shader 侧它被消费成 `eyePos - P`（light/transparent/highlight/ssr/shadow 五处），
	// P 来自相对空间的 view 重建 ⟹ 两侧必须同空间，这就是本出口存在的理由。
	out.sceneData.light = SceneLight{glm::normalize(primary.direction),
		toRelative(cameraPosition, origin),
		primary.color * primary.intensity, primary.ambient};
	out.sceneData.lightCount = nLights;
	for (uint32_t i = 0; i < nLights; ++i) {
		const Light& L = lightSlot[i];
		GpuLight& G = out.sceneData.lightArray[i];
		G.direction = glm::vec4(glm::normalize(L.direction), 0.0f);  // 方向量平移不变，不减
		// GpuLight.position 是 **float 契约**（布局由反射生成物钉，static_assert 在
		// generated/lights_types_generated.cppm）：Light::position 是绝对层（double），
		// 批 4 第二刀起**先减原点再收窄**落库（与上面的 eyePos 吃**同一个** origin 入参
		// ⟹ 灯这一侧的两个出口结构上同空间）；绝对层不出 GPU。
		G.position = glm::vec4(toRelative(L.position, origin), 0.0f);
		G.color = glm::vec4(L.color * L.intensity, 0.0f);
		G.params = glm::vec4(L.range, static_cast<float>(L.type), 0.0f, 0.0f);
	}
	return primary;
}


/** materialBySlot 哨兵 = 该 objectSlot 本帧无实体（批 10.7 高亮过滤表；被剔对象不在
 *  draw list 里故读不到，留哨兵避免读到上一帧陈值）。 */
constexpr uint32_t kNoMaterial = 0xFFFFFFFFu;

// renderListSystem 定义（2026-09-02 编译提速 A 方案）：帧函数体移出接口 TU，
// BMI 只含声明 + RenderListState；本单元是叶子边。

/** 实现流水（语义/契约见接口声明）：cull 分桶（opaque/transparent，Pending 暂存）
 * → 可见统计 → 段装配（opaque → transparent 稳定排序；skybox 单 draw 已随刀②.2 删除）
 * → scene data 填充 → 写 ctx。 */
/** 批 14.5：填 FSR 的相机输入（执行器侧唯一消费者 = `Renderer::fsrTonemapPassPre`）。
 *
 * near/far 取 `ViewProjection`，**不是** `Camera` 原值：`projectionSystem` 按场景包围球做
 * 自适应 near/far 并把实际生效值写回 ViewProjection（ecs_impl.cppm:349-363），取配置原值
 * 会让 FSR 按错的平面线性化深度。fov 由 proj 矩阵反推（2·atan(1/proj[1][1])，
 * glm::perspective 恒等式）——读的就是本帧真正用了的那个投影，不存在第二套真相源。
 *
 * @param out      本帧绘制列表（写 fsrNear / fsrFar / fsrFovVertical）
 * @param viewProj 本帧实际投影上下文 */
void fillFsrCameraInput(FrameDrawList& out, const ViewProjection& viewProj) {
	out.fsrNear = viewProj.nearPlane;
	out.fsrFar = viewProj.farPlane;
	out.fsrFovVertical = 2.0f * std::atan(1.0f / viewProj.proj[1][1]);
	// 批 14.5 第四批：抖动**取的就是注入投影的那一份**（同一个 ViewProjection 字段，不是
	// 从配置重算）⟹ 「色输入带的抖动」与「申报给 FSR 的抖动」结构上不可能漂移。
	// 门关（TAA 关 + FSR 抖动关）时 taaSystem 不调 applyProjectionJitter ⇒ 本值恒 0。
	out.fsrJitterPx = viewProj.jitterPx;
}

/**
 * 批 12.6 TAA 的 scene data 载荷（尾区 @723456 / @723520 / @723584，生产端在此、
 * 消费端 = taa.frag.slang；字节布局与「两侧口径」见 scene_data.cppm kSceneDataTaa* 注释）。
 *
 * 一句话版：`prevViewProj` = 上一帧**抖动后** proj·view（产出**抖动网格**坐标，
 * 由 taa.frag 减 `prevContentShift` 落回基空间历史网格）；
 * `motion` = prevSpin·inverse(curSpin)
 * （全场景同一旋转 ⇒ 一个 mat4 精确补偿物体运动，spin 关 = 单位阵）；
 * `params` = (feedback, historyValid, **本帧内容位移 c_t** x/y px)，historyValid=0 时
 * taa.frag 直接输出本帧（已 un-jitter 那份）= **逐位旁路**。
 * `skyInvViewProj`（上一行填）与本帧的 prevViewProj 都是**抖动后**口径，只是分别属于
 * 「本帧」与「上一帧」——重建世界坐标的半边是它，投回上一帧的半边是 prevViewProj。
 */

void fillTaaData(FrameDrawList& out, const ViewProjection& viewProj, const SceneEnv& env,
	const TaaState& taa) {
	// 内容位移口径的唯一出处 = `taa_jitter.cppm::contentShiftPx`（逐轴符号推导 + 实测背书
	// 全在那儿；此处**不再重复推导**，重复的推导必然漂移成两个版本）。
	// 门 `taa.base_space` 关 ⇒ 写 0 ⇒ shader 的 `baseUv` 逐位 = `input.uv`（见下方门注释）。
	const glm::vec2 contentShift
		= env.taaBaseSpace ? contentShiftPx(viewProj.jitterPx) : glm::vec2{0.0f};
	out.sceneData.taaPrevViewProj = taa.payloadPrevViewProj;
	out.sceneData.taaMotion = taa.payloadMotion;
	// zw = **本帧内容位移 c_t**。⚠ 批 13.5 起 taa.frag 真读它做输入侧 un-jitter；
	// 此前这里写的是 jitterPx 而 shader 从不读 = 死载荷（口径差一个 y 轴翻号，读了就错）。
	// x = **本帧权重**（= env.taaFeedback，imgui 滑杆写的就是它；批 13.14b 删掉静态机位
	// 权重提升后没有中间镜像，直接取 env）。⚠ 方向红线：taa.frag: lerp(clipped, cur, x)
	// ⟹ **调小 = 更信历史**，别搞反。
	out.sceneData.taaParams = {env.taaFeedback, taa.historyValid ? 1.0f : 0.0f,
		contentShift.x, contentShift.y};
	// ── 批 13.5 基空间累积（门 `taa.base_space`，**语义已改义**）──
	// 旧义（批 13.2）：在 tonemap 加 `+c_t` 采样偏移把**输出**搬回基空间（只修显示那一半）。
	// 新义（批 13.5）：在 **taa pass 的输入侧**做 un-jitter + 历史 c_{t−1} 修正 ⟹ **累积**
	//   发生在基空间、历史不再每帧被亚像素重采样。tonemap 侧的偏移已删（留着 = 双重 un-jitter）。
	// 门判定**只在这一处**（shader 侧无门逻辑）：门关 ⇒ 两个载荷全写 0 ⇒ `baseUv` 逐位 =
	// `input.uv`、`prevUvBase` 逐位 = `prevUv`（IEEE：`x + 0 = x`、`x − 0 = x`，折成 FMA 亦
	// 成立）⟹ 门关态 = **改前的 `base_space = false` 形态**（输出在抖动空间 + 历史每帧重采样），
	// 是一个**合法的 A/B 对照点**：门开/门关之差 = 本次架构改造的净效果（同构建可测）。
	// 刻意**不**与 historyValid 关联：首帧/跳切那几帧 taa_out 的内容同样已 un-jitter
	// （shader 早退只是「不混历史」，不是「不搬基空间」），下一帧拿它当历史时同样要减
	// c_{t−1}；若此时写 0，同一场画面会一半在基空间一半在抖动空间。
	// TAA 关 / jitter_scale=0 ⇒ jitterPx = 0 ⇒ 门开门关逐位相同（门红线自动成立）。
	const glm::vec2 histShift = env.taaBaseSpace ? taa.payloadPrevContentShift : glm::vec2{0.0f};
	// z = **AO 已由 taa pass 施加**（批 13.6）：tonemap 见 1 就跳过自己的 AO 乘法，见 0 照旧施加。
	// 取 `env.aoAppliedPreTemporal`（= decorateTaaPass **实际**结果），**不是** `env.taaEnabled`（配置键）
	// ——自定义 blit 上屏图配置开了 TAA 也装饰失败，用配置派生就会「taa pass 不存在 + tonemap 又
	// 跳过」= AO 一次都不施加。两个分支位精确（lerp(x,1,1)≡1.0 / lerp(x,1,0)≡x）
	// ⟹ TAA 关时 tonemap 逐位不变（门红线）。本函数**无条件调用**，故门关态也保证写对 0。
	// w = **历史拒收诊断门标志**（`taa.diag_reject`，默认 0 = 今天）：1 ⟹ taa.frag 把逐像素
	// 拒收码写进 taa_out.a（RGB 一个 bit 不动；tonemap 与历史采样都只读 rgb ⟹ 交付图不变）。
	// 本槽位原为保留 0，复用 = **零布局变更**（static_assert 不动）。
	out.sceneData.taaPrevContentShift = {histShift, env.aoAppliedPreTemporal ? 1.0f : 0.0f,
		env.taaDiagReject ? 1.0f : 0.0f};
	// x = **输入侧 un-jitter 的重建核选择**（`taa.input_kernel`，批 13.8；0 = 双线性 = 默认）。
	// 本函数**无条件写**（门关 = 0），shader 侧 `k < 0.5` 走的就是改前那条 `SampleLevel`
	// ⟹ 门关逐位不变（门红线）。为什么是配置直传而不是图形态派生：它不是「有没有这条路」
	// 而是「同一条路用哪个核」，没有第二个真相源可对账（与 z/w 两个标志位性质不同）。
	out.sceneData.taaInputKernel = {env.taaInputKernel, 0.0f, 0.0f, 0.0f};
	// x = **历史裁剪消融门**（`taa.clip_mode`，批 13.11；0 = 现行 = 门关），
	// y = **软裁剪 λ**（`taa.clip_soft`，仅 mode=4 读；无量纲 = 每帧最多搬动 λ 份「到盒边界的距离」）。
	// z = **短窗端点**（臂 10 与臂 13 读，其余臂一个 bit 都不读它）。
	// 🔴 批 13.14b 删 boost 后这里**不能再填 `env.taaFeedback`**：那样它就和 `taaParams.x` 是同一个
	// 数，`feedback = a + (max(z,a) − a)·w ≡ a`（`0·w = 0` 精确）⟹ **臂 10 与臂 8 逐位相同**，
	// 逐像素 α 自适应死掉（债-66）。改填 **1.0** = 「盒判历史不可信（w=1）就这一帧完全丢历史」：
	//   w=0（盒说可信）⟹ α = taaParams.x = 长窗；w=1（盒说不可信）⟹ α = 1 = 无历史。
	// 零新常数，且正是本臂立论的极大端点（「接受域说不可信」应当真的能一票否决）。
	// 臂 13（批 13.15b）复用同一个端点，只是自变量从 `w` 换成 `1 − gate`。
	// ⚠ 代价：臂 10 的 boost 时代读数作废——它本来就欠着 doorframe/wetground/doorpanel 三个机位。
	// 与 input_kernel 同理：配置直传，不是图形态派生。门关（0）⟹ taa.frag 走改前那条硬裁剪，
	// 一个 bit 不动（红线 = `just shot` sha256）。档位语义 → `scene_data.cppm` 同槽注释。
	out.sceneData.taaClipControl = {env.taaClipMode, env.taaClipSoft, 1.0f, 0.0f};
}

/** Phase 15 批 15.1：填 SSR 正向矩阵（scene data 尾区 @723712）。与调用点上一帧
 *  skyInvViewProj **同一表达式**，唯一区别是不取逆——为什么不让 shader 自己求逆、
 *  抖动口径推导全在 scene_data.cppm kSceneDataSsrOffset 注释（重复的推导必然漂移成
 *  两个版本，此处不再重复）。可测接缝声明 → render_list.cppm。 */
void fillSsrViewProj(FrameDrawList& out, const ViewProjection& viewProj) {
	out.sceneData.ssrViewProj = viewProj.proj * viewProj.view;
}

/** Phase 15 批 15.1 参数面：填 SSR 的两个参数子区（scene data @723776 系数
 *  vec4 + @723792 门控 vec4）。
 *  · ssrParams = (SceneBounds.radius, maxDistanceRadii, thicknessPx, biasPx)——x 是尺度锚点
 *    （boundsSystem 每帧聚合），yzw 是 configs/runtime.lua `ssr` 块的三枚系数。ssr_trace.frag
 *    的尺度无关参数由它们导出，锚点选择与系数反推 → scene_data.cppm 该区注释。
 *  · ssrGate   = (roughFull, roughCutoff, blurScale, 0)——与场景尺度无关的门控区间 + 模糊
 *    半径系数（blurScale 批 15.3B 占用 z，消费者 = ssr_apply），故分槽。
 *  两槽**一次填、同源同帧**（拆两个接缝 = 允许"系数新、门控旧"的半帧状态）。
 *  无条件写（同尾区纪律：不按门分支、无消费者不改像素）；CPU 侧**不 clamp 不校验**两条
 *  shader 侧不变式（`bias < thickness` / `roughFull < roughCutoff`），理由 → readSsrBlock。
 *  可测接缝声明 → render_list.cppm。 */
void fillSsrParams(FrameDrawList& out, const SceneBounds& bounds, const SsrTuning& tuning) {
	out.sceneData.ssrParams = {bounds.radius, tuning.maxDistanceRadii, tuning.thicknessPx,
		tuning.biasPx};
	out.sceneData.ssrGate = {tuning.roughFull, tuning.roughCutoff, tuning.blurScale, 0.0f};
}

/** Phase 15 批 15.2 子步 A：填湿面尾区的两个参数子区（scene data @723968 身份调制系数
 *  vec4 + @723984 空间变化 vec4）。
 *  · wetParams  = (strength, dark, roughLo, roughHi)——身份调制系数；湿面**身份**不占参数
 *    （= 1 − smoothstep(ssrGate.x, ssrGate.y, roughness)，与 SSR 门控同区间同源，理由 →
 *    scene_data.cppm 湿面区注释）。
 *  · wetSpatial = (rippleAmp, puddleFreqRadii, 锚定偏移 x, 锚定偏移 z)——空间变化参数，与
 *    身份调制系数语义分组不同，故分槽。zw 自债-152 起占用（此前恒 0 的「保留」位）：
 *    🔴 水洼噪声的自变量本该是**世界** xz，而着色器手里的 P 是相对渲染原点的，原点跟相机走
 *    ⟹ 图案整片随相机滑。zw 送「渲染原点 − 场景锚」这个小偏移，着色器算 (P + zw)·freq。
 *    减法在 double 域做（`wetAnchorOffset`，与 toRelative 同一条「最后一步才收窄」纪律）。
 *  两槽**一次填、同源同帧**是刻意的（拆两个接缝 = 允许"系数新、空间参数旧"的半帧状态）。
 *  无条件写（同尾区纪律：不按门分支、无消费者不改像素）；CPU 侧**不 clamp 不校验**
 *  （`strength = 0` 是合法消融档、`roughLo < roughHi` 是 shader 侧不变式），理由 →
 *  readWetBlock。可测接缝声明 → render_list.cppm。 */
void fillWetParams(FrameDrawList& out, const WetTuning& tuning, const glm::dvec3& origin,
	const glm::dvec3& anchor) {
	out.sceneData.wetParams = {tuning.strength, tuning.dark, tuning.roughLo, tuning.roughHi};
	const glm::dvec2 offset = wetAnchorOffset(origin, anchor);
	out.sceneData.wetSpatial = {tuning.rippleAmp, tuning.puddleFreqRadii,
		static_cast<float>(offset.x), static_cast<float>(offset.y)};
}

void fillRtgiParams(FrameDrawList& out, const RtgiGridTuning& tuning, const glm::dvec3& origin,
	float aoMode, bool directGt) {
	const glm::dvec3 lo = tuning.aabbMin - origin;  // 绝对 → 渲染相对（同 toRelative 那一条减法）
	const glm::dvec3 ext = tuning.aabbMax - tuning.aabbMin;
	out.sceneData.rtgiGrid = {tuning.consume ? 1.0f : 0.0f, static_cast<float>(tuning.res.x),
		static_cast<float>(tuning.res.y), static_cast<float>(tuning.res.z)};
	out.sceneData.rtgiOrigin = {static_cast<float>(lo.x), static_cast<float>(lo.y),
		static_cast<float>(lo.z), 0.0f};
	out.sceneData.rtgiExtent = {static_cast<float>(ext.x), static_cast<float>(ext.y),
		static_cast<float>(ext.z), 0.0f};
	// aoParams：**x = AO 通道**（`SceneEnv::aoMode` = `aoModeSceneValue(AoMode)`，1 = SSAO /
	// 2 = RTAO，决定 shader 侧的**施加点**）；**y = directGt**（🔴 debug-only 门 rtgi.direct_gt）；
	// **z = 实时消费门**（tuning.realtimeConsume = 图事实 rtgiTraceDecorate）；
	// **w = kRtgiSignalScale**（rtgi_signal 的半→全缩放，消费者据此折 uv，不在 shader 里写死）。
	// 默认 1（ssao）/ false / 常量 ⟹ 出厂 bake 逐位不变；z/w 的语义与「为什么复用本 vec4 的保留位」
	// → scene.slang `RtgiParamsBlock::aoParams` 注释。
	out.sceneData.rtgiAoParams = {aoMode, directGt ? 1.0f : 0.0f,
		tuning.realtimeConsume ? 1.0f : 0.0f, kRtgiSignalScale};
	// surfaceParams（阶段 3，表面探针消费）：x = tuning.surfaceConsume（门 + 装表 + 体网格
	// 可消费三件事在装配层收敛成这一枚位，见 RtgiGridTuning::surfaceConsume 注释）；
	// yzw = **渲染原点 − RT 原点**（探针表住 RT 原点空间 ⟹ shader 查询点 P_rt = P + yzw）。
	// 🔴 减法在 double 域做、最后一步才收窄（同上面 lo 那条；两个大数先在 float 里做差 =
	// 远工作点下小偏移被吃光，GI 整体平移而读数"看着像对的"）。门关写 0（不读）——
	// 不是"值无所谓"：门关 = 表根本不存在，rtOrigin 是零值哨兵，算出来的差没有物理含义，
	// 写 0 让「门关路径的 scene data 字节」本身可预测（尾区纪律，同 extent 那条）。
	const glm::dvec3 surfaceShift
		= tuning.surfaceConsume ? origin - tuning.rtOrigin : glm::dvec3{0.0, 0.0, 0.0};
	out.sceneData.rtgiSurfaceParams = {tuning.surfaceConsume ? 1.0f : 0.0f,
		static_cast<float>(surfaceShift.x), static_cast<float>(surfaceShift.y),
		static_cast<float>(surfaceShift.z)};
}

/** 每帧填 SSR + 湿面调参的 scene data 尾区（批 15.1 参数面 + 批 15.2 子步 A 湿面参数）：
 *  两个 fill*Params 各自是**可测接缝**（tests/test_ssr_params / tests/test_wet_params），
 *  本函数只是它们在 renderListSystem 里的**唯一调用点**——该函数已在 120 行代码红线
 *  （每新增一枚调参加一行必破线，main_impl wireSceneSpinContext 同款抽法）。两份调参
 *  都是每帧量、都由 main 启动期灌 ctx（同一 ctx 约定），口径与不变式 → scene_data.cppm
 *  各区注释。
 *  🔴 债-152 起多带两个坐标参数（origin / anchor）走同一条「参数传进来，接缝不自己读别人」
 *  的纪律；两者都**不**在本函数做减法之外的任何加工。 */
void fillTuningTail(FrameDrawList& out, const SceneBounds& bounds, const SsrTuning& ssr,
	const WetTuning& wet, const glm::dvec3& origin, const glm::dvec3& anchor) {
	fillSsrParams(out, bounds, ssr);
	fillWetParams(out, wet, origin, anchor);
}

/** 簇化轴 ★1-a1i：把四张 **per-objectSlot 表**镜像进本帧 draw list（对象矩阵 / MVP / ObjectDraw
 *  / 簇区间）。抽出来的理由 = 上面 fillTuningTail 同一条：renderListSystem 已在 120 行代码红线，
 *  四张表同构（state 或 ctx → span，录制期读取即完成使命），一处镜像比四处散写更难漏掉一张。
 *  前三张的存储住在 `RenderListState`（本 system 每帧填）；第四张是**启动期静态数据**，住在
 *  registry ctx（装配层 `wireClusterRangeTable` 写，生产者与"为什么走 ctx" → ClusterRangeTable
 *  注释），本层只搬 span。门 `meshlet.assets` 关 = ctx 无该条目 = 空 span ⟹ 执行器把 scene data
 *  该区写成**全 0**（逐位不变）。 */
void mirrorObjectTables(FrameDrawList& out, entt::registry& rg, const RenderListState& state) {
	out.sceneData.objectMatrices = std::span<const glm::mat4>{state.matrices};
	out.sceneData.objectMvps = std::span<const glm::mat4>{state.mvps};
	out.sceneData.objectDraws = std::span<const ObjectDraw>{state.draws};
	if (const auto* ranges = rg.ctx().find<ClusterRangeTable>(); ranges != nullptr)
		out.sceneData.clusterRanges = std::span<const ObjectClusterRange>{ranges->bySlot};
	// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`）：本帧实例描述 = 启动那份遍历 + **本帧 spin**。
	// 判据读 ctx 的 `refitActive`（装配层与 `Renderer::tlasRefitActive()` 同源同值，见那条注释）；
	// 门关 = 一个字节都不填，`rtgiTlasInstances` 恒空 ⟹ 执行器首行早退（逐位不变的构造性保证）。
	// 🔴 视图与上面光栅那条**刻意不同**（射线打得到 ≠ 画得出来），共用一条就是静默分叉。
	if (const auto* snapshot = rg.ctx().find<RtgiTlasSnapshot>();
		snapshot != nullptr && snapshot->refitActive)
		out.rtgiTlasInstances = collectTlasInstances(rg, &rg.ctx().get<SceneSpin>().matrix);
}

/**
 * 帧局部 push/matrix 存储的循环前一次性 resize（★M-1b 自 renderListSystem 搬出 = 纯结构
 * 搬运，120 行红线；调用点 = 唯一消费者）。
 *
 * 🔴 **resize-before-loop 红线**（span 悬空 = 帧 0 确定性 UAF）：实体循环内 realloc 会让
 * 先前存入 DrawCall 的 span 悬空（span 活到 drawFrame 录制期读取，
 * vkrenderer drawOne 的 pushData.data()），故**全部**帧局部存储必须在循环之前一次到位。
 * Phase 6 instancing：args/matrices 按**实例矩阵槽**（MeshRef.objectSlot）索引而非资产 id
 * ——同 asset 多实例各持独立变换；容量 = NextObjectSlot.next（main 启动期契约检查
 * ≤ kSceneMatrixCapacity）。门关数组照样 resize（容量只由 objectSlotCount 决定、与门无关，
 * makeMdiShadowContext 才能无条件给 ctx 挂指针）。
 * @param state 每帧状态（被 resize 的存储持有者）
 * @param objectSlotCount 实例矩阵槽总数（NextObjectSlot.next）
 */
void resizeFrameStorage(RenderListState& state, uint32_t objectSlotCount) {
	state.args.resize(objectSlotCount);
	state.matrices.resize(objectSlotCount, glm::mat4(1.0f));
	state.mvps.resize(objectSlotCount, glm::mat4(1.0f));
	state.draws.resize(objectSlotCount);
	// Phase 11 批 11.2：阴影 push 数组（分块号 × objectSlot，见 RenderListState::shadowArgs）
	state.shadowArgs.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
	// 簇化轴 ★18-B2：阴影簇路径 push 数组（ShadowMeshletDrawArgs 12B，同一分块公式）
	state.shadowMeshletArgs.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
	// N10 P3 钉段 draw 的 push 数组（🔴 **独立一块**，与上面同分块公式：同一 (级联, objectSlot)
	// 现在可能有两条 draw，共用槽位会让钉段那条把常规那条的 clusterStart 覆盖掉）
	state.shadowMeshletPinnedArgs.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
	// ★M-1b：MDI push 存储（**每级联 1 槽**，下标 = 分块号，非 objectSlot 分块——一级联一条
	// MDI draw，push 只装 {rowBase, cascade, 0}）
	state.shadowMeshletMdiArgs.resize(kActiveShadowCascades);
	// 批 10.7 高亮过滤表：按 objectSlot 存材质 id（kNoMaterial = 该槽本帧无实体；
	// 视锥剔除后不在 draw list 里故不会被读到，留哨兵免得读到陈值）
	state.materialBySlot.assign(objectSlotCount, kNoMaterial);
}

/**
 * ★M-1b：真 MDI 采集上下文组装（存在即生效同 `meshletActivations`——判定全在装配层
 * `wireMeshletPostRegistration` 第五步，本层只搬事实）。门关（ctx 无 `MeshletMdiShadowActivation`）
 * = nullopt = emitShadowCasters 走逐条形态 = 零新命令（逐位不变的构造性保证）。
 * 抽成 helper 的另一半原因 = §19.7 前置 2：`renderListSystem` 贴 120 行红线，第三枚生效
 * 标记不许直接塞行。frameSlot 由调用方（ecs 帧循环）在 drawFrame **之前**取——slot 只在
 * drawFrame 末尾 advance ⟹ 采集期与录制期同值（执行器 prepareMdiShadowRows 有机器核对，
 * 失配 = 抛，见雷 3 处置）。
 * @return 生效档上下文（指针字段全指 state 帧局部存储）；门关 = nullopt
 */
std::optional<MdiShadowEmitContext> makeMdiShadowContext(const entt::registry& rg,
	RenderListState& state, uint32_t frameSlot) {
	const auto* activation = rg.ctx().find<MeshletMdiShadowActivation>();
	if (activation == nullptr)
		return std::nullopt;
	return MdiShadowEmitContext{
		.sliceRows = activation->sliceRows,
		.slices = activation->slices,
		.frameSlot = frameSlot,
		.rows = &state.mdiRows,
		.segments = &state.mdiSegments,
		.pushArgs = &state.shadowMeshletMdiArgs,
	};
}

void renderListSystem(entt::registry& rg, RGL::Resources&,
	RGL::Environment& envService, const RGL::AssetTable& assets, RenderListState& state,
	uint32_t frameSlot) {
	auto& list = rg.ctx().get<FrameDrawList>();	const auto& viewProj = rg.ctx().get<ViewProjection>();
	const auto& spin = rg.ctx().get<SceneSpin>();
	const auto& camera = rg.ctx().get<Camera>();
	const auto& env = rg.ctx().get<SceneEnv>();  // Phase 5.5（env 参数；天空盒 draw 已随刀②.2 删除）
	const auto& taa = rg.ctx().get<TaaState>();  // 批 12.6（帧间载荷；taaSystem 本帧已算好）
	// 渲染原点（相对坐标批 3；projectionSystem 本帧已写好——批 5 第 1 刀起它是 projection 的
	// 生产者，帧序 projection 排在 renderlist 之前，门关 = 恒 (0,0,0)）。它是**本消费者
	// 自己携带的参数**——传给 toRelative 做减法，不读别人的（→ RenderOrigin 注释）。
	const auto& origin = rg.ctx().get<RenderOrigin>();

	std::vector<Pending> opaque, transparent;
	// Phase 11 批 11.2：阴影 draw 清单。**不经过主视罞剔除**（见下方注释）。
	// ★18-B2：段元素直接用 DrawCall（Pending 的 distanceSq 在阴影路径恒 0 且无人读，
	// 抬接缝时去掉这层壳——emitShadowCasters 是导出接缝，壳留在本 TU 只会让接缝多带类型）。
	std::array<std::vector<RGL::DrawCall>, kActiveShadowCascades> shadowCasters;
	// 簇化轴 ★1-a1ii-α：簇路径影子叠加 draw（独立向量，不进 calls/不参与候选序对账；
	// 发射条件 → collectMeshletOverlay）。簇区间表 = 装配层启动期填的 registry ctx，
	// 门关 = 无该条目 = nullptr = 零 draw。
	std::vector<RGL::DrawCall> meshletPending;
	const auto* clusterTable = rg.ctx().find<ClusterRangeTable>();
	// 簇化轴 ★1-a1ii-β-1：原位取代的**生效**标记（装配层 wireMeshletSwitch 判定后 emplace，
	// 本层只读；不 emplace = 不切 = 逐位不变）。判定只有一处，理由 → MeshletSwitchOn 注释。
	// 簇化轴：两枚 ctx 生效标记一次读齐（overlay = 债-105 的叠加段自有门，出厂关 ⟹ 一条叠加
	// draw 都不采 = 拿回 +1571 draws / +1.59ms；inPlace = ★1-a1ii-β-1 原位取代）。🔴 overlay 的
	// 生效条件**不含** meshlet.assets（同 mdi_shadow 定性）；assets 关时条目没烘，那种孤立组合由
	// 装配层 wireMeshletOverlayActivation 按事实出声，不在这里静默，也不在这里补条件。
	const auto [meshletOverlay, meshletInPlace] = meshletActivations(rg);
	// 簇化轴 ★18-B2：阴影远级联 LOD 选级表（装配层 wireClusterRangeTable 判定后 emplace，
	// 本层只读；不 emplace = 门关 = 候选全部不可切 = 逐位不变，「存在即生效」同 MeshletSwitchOn）
	const auto* shadowLodTable = rg.ctx().find<MeshletShadowLodTable>();
	// N10 P3 阴影代理钉段表（同为 registry ctx，存在即生效）：门关 = 装配层根本不建 = nullptr
	// = 候选的钉段四字段全 0 = **一条 draw 都不多发**（逐位不变的构造性保证，不靠"读了但结果一样"）。
	const auto* shadowProxyTable = rg.ctx().find<ShadowProxyTable>();

	// 循环前一次性 resize（objectSlot 稠密 [0, NextObjectSlot.next)，Phase 6 instancing）：
	// 循环内 resize 触发 realloc 会使先前存入 DrawCall 的 span 悬空（帧 0 确定性 UAF——
	// span 活到 drawFrame 录制期读取，vkrenderer.cppm drawCall 的 pushData.data()）
	// Phase 6 instancing：args/matrices 按**实例矩阵槽**（MeshRef.objectSlot）索引而非
	// 资产 id——同 asset 多实例各持独立变换；容量 = NextObjectSlot.next（main 启动期
	// 契约检查 ≤ kSceneMatrixCapacity）
	const uint32_t objectSlotCount = rg.ctx().get<NextObjectSlot>().next;
	// 循环前一次性 resize 全部帧局部 push/matrix 存储（span 悬空红线 = resize-before-loop，
	// 明细与逐数组口径 → resizeFrameStorage 头注释；★M-1b 起 renderListSystem 贴 120 行红线，
	// 该块整体搬出 = 纯结构搬运零行为改动）。
	resizeFrameStorage(state, objectSlotCount);

	// fresh 提前声明：光空间体要用主灯方向（fillLightData），而灯原本在循环后才取 ——
	// 故把 fillLightData 提到循环前，fresh 也得先于它存在。
	FrameDrawList fresh;
	// 阴影投影体候选（循环内攒，循环后配光空间体再逐级剔除，见 ShadowCandidate 注释）
	std::vector<ShadowCandidate> shadowCandidates;

	// Phase 7 批次 4：CPU frustum culling——视锥 6 面从 proj·view 提取（每帧一次），逐 entity
	// node-local 剔除球经 modelMatrix 变换到世界后测（保守：跨界判可见，绝不误剔）。
	const Frustum frustum = extractFrustum(viewProj.proj * viewProj.view);
	// Phase 11 批 11.2：级联光空间拟合球（每级一个，与对应 VP 同源）。
	// ① 每级的拟合目标 = 该级**子视锥**的精确外接球（闭式解，见 frustumBoundingSphere），
	//   **不是场景包围球**：后者实测半径 116.26（整条运河 + 街景）会把 texel 摊到 0.227
	//   世界单位，比单级视锥算差一个数量级。
	// ② 剔除用它而不用主视锥：投影体可以在当前视野之外（机位后的楼房照出来的阴影落在可见区内）
	//   ——按主视锥剔会漏掉它们，影子就会在场景中"活着"抬头。
	// ③ 切分深度界先**量化**（quantizeShadowDistance）：自适应 near/far 随相机连续变 →
	//   不量化则半径/splits 逐帧连续变 → 光空间投影缩放滑移 = 影子随视角"游动"
	//   （2026-09-29 用户实测：井盖阴影随相机平移时有时无）。fillShadowData 的 splits
	//   用同一对量化值——两处必须同源。⚠ 格距 2026-10-19 从 1/8 改成 2 的幂（债-139：
	//   1/8 格跨档太密 = "飞相机时影子一跳一跳"，实测读数在该函数注释）。
	const float shadowNear = quantizeShadowDistance(viewProj.nearPlane);
	const float shadowFar = quantizeShadowDistance(viewProj.farPlane);
	// 级 0 近平面固定值 / nearC·farC 直传理由 → computeCascadeSpheres 注释
	const auto cascadeSpheres = computeCascadeSpheres(viewProj, shadowNear, shadowFar);
	// Phase 7b：cullArgs 逐 candidate 填充（candidate 序 = main C3 表序——同 view 迭代序 +
	// 同守卫：pipelineIndex 有效 / groupCount>0 / 不透明；透明留 CPU 排序路径不入候选）
	std::vector<RGL::DrawArgs> cullArgs;
	rg.view<RGL::Transform, RGL::MeshRef, RGL::MaterialRef, RGL::CullSphere>().each(
		[&](const RGL::Transform& tf, const RGL::MeshRef& meshRef, const RGL::MaterialRef& matRef,
			const RGL::CullSphere& cull) {
			const auto& asset = assets.get(meshRef.asset);
			if (asset.pipelineIndex == kInvalidPipelineIndex)
				return;  // 资产无管线条目（防御：注册顺序异常，见 registerScene/bindPipelineToAsset）
			if (asset.groupCount == 0)
				return;  // 不渲染（0 三角形）
			const auto& mat = assets.getMaterial(matRef.material);  // 批次 2：材质资产表解析
			const bool candidate = !mat.alphaModeBlend;  // GPU culling 候选 = 不透明（与 main C3 同守卫）
			auto& args = state.args[meshRef.objectSlot];
			// 世界矩阵（无 view/proj）= 全场景旋转 × **本消费者的相对世界矩阵**。
			// 生产式收在 coordinate_rebase.cppm::toRelativeModel（那里写了为什么必须和
			// motionWithOriginShift 同模块、以及门关为什么逐位不变）。
			// 相对世界矩阵经 toRelative 取（批 3 契约：全仓只有那一处做「绝对 − 原点」减法，
			// 🔴 不许在这里自己减 origin.position）。门关 origin = (0,0,0) ⟹ toRelative 恒等
			// （tests/test_coordinate_rebase.cppm 钉逐位）且 tf.world == glm::mat4(tf.absolute)
			// （生产点派生契约）⟹ 本行与旧 `spin.matrix * tf.world` 逐位相同。
			const glm::mat4 modelMatrix =
				toRelativeModel(spin.matrix, tf.absolute, origin.position);
			// 矩阵表先写全量再剔除（Phase 7b）：GPU culling 读同一表（scene data @128），
			// 被剔对象若留陈值（初值恒等）→ GPU 用错矩阵测试（背向机位 MISMATCH 根因）
			state.matrices[meshRef.objectSlot] = modelMatrix;
			// args 剔除测试**前**算（Phase 7b）：被剔候选也要有值（序列 CPU 侧全量装配）；
			// mvp = CPU 位级真相源（GPU 不自算 mvp——FMA 收缩序无跨 CPU/GPU 位级契约）。
			// Phase 7b+（NV DGC 规避）：mvp 写 scene data per-object MVP 表（不再进 DrawArgs），
			// shader readObjectMvp 读同一份值，位级与旧 push 路径一致
			state.mvps[meshRef.objectSlot] = viewProj.proj * viewProj.view * modelMatrix;
			// Phase 7b+（NV DGC 规避）：材质/几何进 per-object 表（不再进 DrawArgs），
			// DrawArgs 仅剩 objectIndex（4B push，绕 NV DGC push 挂死）
			auto& draw = state.draws[meshRef.objectSlot];
			draw.totalTriangles = asset.triangleCount;
			draw.vertexOffset = asset.vertexOffset;  // 拼接 buffer 内块字节偏移（Phase 4 批次 2）
			draw.baseColor = mat.baseColor;
			draw.roughnessMetallic = roughnessMetallic(mat);  // Phase 5 接线（pbr frag 消费；字段序单源 = asset_table::roughnessMetallic）
			// Phase 8 ③：自发光 xyz=factor；Phase 8 C1：w = MASK alphaCutoff（alphaDiscard：
			// w>0 且 alpha<w 才丢；非 MASK 写 0 = 恒不测，逐位不变）
			draw.emissive = glm::vec4(mat.emissive, mat.alphaModeMask ? mat.alphaCutoff : 0.0f);
			args.objectIndex = meshRef.objectSlot;  // bindless 各表下标（实例级，instancing）
			// 批 10.7：高亮过滤键（纯 CPU 侧）。放在剔除测试**之前**——虽然被剔对象不在
			// draw list 里读不到，但保持「表覆盖全部 objectSlot」的不变式，便于反查。
			state.materialBySlot[meshRef.objectSlot] = matRef.material;
			if (candidate)
				cullArgs.push_back(args);
			// 剔除（groupCount 守卫后：只统计真图元）——node-local 球 × modelMatrix → 世界球测 6 面
			const glm::vec3 wc = glm::vec3(modelMatrix * glm::vec4(cull.center, 1.0f));
			const float scale = worldScaleOf(modelMatrix);  // 口径与启动期读数表同源（scene_context）
			const float worldRadius = cull.radius * scale;
			collectShadowCasters(asset, mat, wc, worldRadius, meshRef.objectSlot,
				shadowLodTable, shadowProxyTable, scale, shadowCandidates);
			if (!sphereInFrustum(frustum, wc, worldRadius))
				return;
			auto& bucket = mat.alphaModeBlend ? transparent : opaque;  // MASK 走 opaque（shader 内 discard，Phase 8 C1）
			// world 平移列（无 per-entity 包围盒时的排序代理）；距离在 float 域算（只用于
			// 比距离² 排序，单调等价），绝对层相机位先收窄
			const glm::vec3 d = glm::vec3(tf.world[3]) - glm::vec3(camera.position);
			// 簇化轴 ★1-a1ii-β-1：opaque 段单条 draw 的构造（switch 生效时簇路径**原位**顶掉旧
			// mesh draw，同 objectIndex / 同 pushData / 同段内位置；条件与"为什么原位" → helper）。
			bucket.push_back(Pending{makeOpaqueCall(asset, mat, clusterTable, meshRef.objectSlot,
				std::as_bytes(std::span<const RGL::DrawArgs>{&args, 1}), meshletInPlace),
				glm::dot(d, d)});  // 距离²（免 sqrt，排序单调等价）
			// 簇化轴 ★1-a1ii-α：影子叠加 draw（视锥剔除后 = 与本体同进同退；五条发射条件 +
			// 互斥抑制**全部在 helper 内判**，本行只搬事实 = 债-105 把「条件集中在唯一可单测的
			// 纯函数里」这条做到底：叠加段自己的档（ctx 事实 `meshletOverlay`，配置层 =
			// `meshlet.mode = "overlay"`）与 ★1-a1ii-β-1 既有的取代抑制（取代生效时那批几何已
			// **原位**画过一遍，再叠加 = 同一几何画两遍，
			// 且叠加段在段尾会连带挪动与透明/天空盒的相对序）都在 collectMeshletOverlay 里
			// 判，同一个 `MeshletSwitchOn` 事实不再有两处表达。🔴 债-129 S2 起配置层写不出
			// overlay/switch 同真（mode 三值），本抑制在配置路径上成为**结构性不可达**的保险丝——
			// 判据钉的是 ctx 两标志的语义对（单测直打），故保留；装配层互斥 warn 已随合并删）。
			collectMeshletOverlay(asset, mat, clusterTable, meshRef.objectSlot,
				meshletOverlay, meshletInPlace,
				std::as_bytes(std::span<const RGL::DrawArgs>{&args, 1}), meshletPending);
		});

	// 主灯（阴影矩阵要它的方向）—— 提到此处：光空间体必须在剔除之前成形
	// 相对坐标批 4 第二刀：这里传**绝对层原值 + 本帧原点**，eyePos 的「减原点再收窄」收进
	// fillLightData（与灯位置吃同一个 origin 入参 ⟹ 灯侧两出口结构上同空间；
	// 旧的 `glm::vec3(camera.position)` 是**先收窄**——门关值相同但形态违反本刀契约，已废）。
	const Light primary = fillLightData(rg, camera.position, origin.position, fresh);
	// ★M-1b：MDI 采集上下文（门关 = nullopt = emit 逐条形态；判据与预检见 helper/buildMdiShadowPlans）
	const auto mdiCtx = makeMdiShadowContext(rg, state, frameSlot);
	const std::array<ShadowVolume, kActiveShadowCascades> shadowVolumes = buildShadowVolumes(
		primary, cascadeSpheres, shadowCandidates, objectSlotCount, state.shadowArgs,
		state.shadowMeshletArgs, state.shadowMeshletPinnedArgs, shadowCasters,
		origin.position, mdiCtx ? &*mdiCtx : nullptr);
	// 批 10.7 高亮通道：把 SelectedObject ctx 的选中材质 + 过滤表搬进 draw list（执行器
	// 据此过滤）。entity==null（未选中/已取消）→ hasSelection=false，pass 零 draw。
	if (const auto* sel = rg.ctx().find<SelectedObject>();
		sel && sel->entity != static_cast<entt::entity>(entt::null)) {
		fresh.hasSelection = true;
		fresh.selectedMaterial = sel->materialId;
	}
	fresh.materialBySlot = std::span<const uint32_t>{state.materialBySlot};
	for (const auto& p : opaque)
		fresh.calls.push_back(p.call);
	// Phase 5.5 批次 4 天空盒段（opaque 之后、透明之前的单 draw）已随 forward 绘制机制
	// 删除（2026-10-18 图变体收敛刀②.2，docs/archive/图变体收敛_plan.md §6.2）。
	fresh.transparentStart = static_cast<uint32_t>(fresh.calls.size());
	// 稳定排序：同距离保持实体迭代序（确定性输出，截图可复现）
	std::ranges::stable_sort(transparent,
		[](const Pending& a, const Pending& b) { return a.distanceSq > b.distanceSq; });
	for (const auto& p : transparent)
		fresh.calls.push_back(p.call);
	// Phase 11 批 11.2：阴影段独立向量（不进 calls；见 FrameDrawList::shadowCalls）。顺序
	// = 实体迭代序不变（与 opaque 段同源，保证结构可复现）；不做距离排序
	//（深度测试与光方向无关，排序只多花 O(n log n) 且不改结果）。
	// 逐级拼成一条**级主序**的扁平序列 + 段边界（与 calls/transparentStart 的既有风格同构）：
	// 采样端按段名后缀取子段（FrameDrawList::shadowSegment），故扁平序必须是级主序。
	fresh.shadowBoundaries[0] = 0;
	uint32_t total = 0;
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c)
		total += static_cast<uint32_t>(shadowCasters[c].size());
	fresh.shadowCalls.reserve(total);
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
		for (const auto& call : shadowCasters[c])
			fresh.shadowCalls.push_back(call);
		fresh.shadowBoundaries[c + 1] = static_cast<uint32_t>(fresh.shadowCalls.size());
	}
	// 簇化轴 ★1-a1ii-α：叠加段整体搬入（实体迭代序 = 确定性；执行点 = opaque 段之后，
	// 见 vkrenderer_passrec executePassDraws）。门关 = 空向量。
	fresh.meshletCalls = std::move(meshletPending);
	// ★M-1b：MDI 级联段搬入（rows span 指 state.mdiRows——与 pushData 同一条帧局部生命周期
	// 规则，录制期读取即完成使命；门关 / 回落 = 空向量 = 执行器零 upload 零新命令）。
	fresh.mdiSegments = std::move(state.mdiSegments);

	// scene data（Phase 5 批次 2）：光方向归一化、color×intensity 预乘、eyePos=相机相对渲染
	// 原点的位置（批 4 第二刀，减法在 fillLightData 内）；
	// 对象矩阵表 span 指向 state.matrices（帧局部存储，drawFrame 录制期拷进 staging）
	// Phase 5.5 env 参数（scene data 头 @48）+ 天空盒 clip→world 矩阵（@64，
	// inverse(proj·view) 每帧一次——glm 列主序，shader 端列组合读）
	fresh.sceneData.envParams = {env.intensity, env.mipRange};
	fresh.sceneData.exposure = env.exposure;  // Phase 8 收尾：tonemap 曝光 @56
	fresh.sceneData.aoStrength = env.aoStrength;  // Phase 11 批 11.4：SSAO 强度 @60
	// Phase 8 批次 ④a：漫反射辐照度 SH9（env 加载期算好存 Resources，此处每帧拷入）
	// 🔴 债-175 量具三带增益的**唯一作用点**就在这句里（恒等档 `applyShBandGain` 逐位返回
	// 入参、一次乘法都不做 ⟹ 出厂逐位不变）。刻意放在**每帧拷贝处**而不是装载期，是为了
	// 让它可热重载：`SceneEnv::shBandGain` 改一下、下一帧就生效（实测 0.29s/档 vs 重开进程
	// 12.8s/档）。射程只含漫反射 IBL——天空盒与镜面立方图吃 env cubemap 资产，不经过这里
	// （判据 = tests/test_env_sh_band_gain.cppm 的「接线唯一」源树对账）。
	fresh.sceneData.irradianceSH = applyShBandGain(envService.getIrradianceSH(), env.shBandGain).sh;
	fresh.sceneData.skyInvViewProj = glm::inverse(viewProj.proj * viewProj.view);
	// Phase 15 批 15.1：SSR 正向矩阵 = 上一行**同一表达式不取逆**（接缝可测；口径同源，
	// 抖动后、与 @64 严格互逆；填值表达式只此一处，避免两份口径漂移）
	fillSsrViewProj(fresh, viewProj);
	// Phase 15 批 15.1 收尾 + 批 15.2 子步 A：SSR 尺度锚点（SceneBounds.radius，boundsSystem 本帧已聚合，
	// 与 projectionSystem 的自适应 near/far 同一颗球）与两份调参（SsrTuning/WetTuning 由 main 启动期从
	// configs/runtime.lua 的 ssr/wet 块灌进 registry，每帧量；缺块时 ctx 里就是结构体默认值 = 出厂系数）
	// → fillTuningTail 内两个 fill*Params 各写 scene data 尾区。湿面消费者 = deferred_geometry
	// 湿面 G-buffer 调制（15.2B 接线，默认开）——无条件写；strength=0 消融档实测逐位 = 换锚前旧图。
	// 债-152：湿面图案的世界锚定偏移 = 本帧渲染原点 − 场景锚（两者都是**参数**传进接缝，不在
	// fillWetParams 里自己去读别人的 ctx；与 toRelative 同一条纪律）。WetAnchor 缺 emplace 即抛
	// ——静默按零锚跑 = 远工作点上图案又跟着原点走 = 债-152 复发，且只有图像级判据抓得到。
	fillTuningTail(fresh, rg.ctx().get<SceneBounds>(), rg.ctx().get<SsrTuning>(),
		rg.ctx().get<WetTuning>(), origin.position, rg.ctx().get<WetAnchor>().position);
	// RTGI 网格参数（light.frag 的 GI 项）：绝对 AABB 收窄成**相对渲染原点**再进 scene data。
	// aoMode = AO 通道（施加点的唯一来源，默认 1 = ssao = 出厂逐位不变）；
	// directGt = debug-only 门 rtgi.direct_gt（SceneEnv，默认 false = 出厂逐位不变）。
	fillRtgiParams(fresh, rg.ctx().get<RtgiGridTuning>(), origin.position,
		rg.ctx().get<SceneEnv>().aoMode, rg.ctx().get<SceneEnv>().directGt);
	fillFsrCameraInput(fresh, viewProj);  // 批 14.5：FSR 相机输入
	// 批 12.6 TAA 载荷（三矩阵/参数，细节见 fillTaaData）
	fillTaaData(fresh, viewProj, env, taa);
	fillShadowData(fresh, shadowNear, shadowFar, shadowVolumes,
		shadowFormPlan(shadowConfig()).drawAtlas,
		shadowConfig().csm.forceCascade);  // 诊断键（csm.force_cascade）；-1 = 关 = splits 逐位不变
	// 四张 per-objectSlot 表（矩阵/MVP/ObjectDraw/簇区间）一次镜像，见 mirrorObjectTables。
	// 前三张住在 state（本 system 每帧填），第四张住在 ctx（装配层启动期填）。
	mirrorObjectTables(fresh, rg, state);
	fresh.cullArgs = std::move(cullArgs);

	// Phase 7b：GPU culling 每帧输入（与上方 CPU 剔除同源同值——planes = 同一 frustum
	// 对象，GPU/CPU 对账基准一致）；sequenceCount 由 Renderer 填
	//（= GpuCull::candidateCount，render_list 不感知 GPU 候选表）
	// 🔴 本行是 planes 的**唯一写入点**，也是"生成物无默认成员初始化器"那条前提的兑现处
	//（前提全文 → frame_draw_list 的 CullFrameInput 别名注释）：目标现在是反射生成物的
	// std::array（不再是 C 数组）⟹ 不隐式退化成指针，必须 .data()。
	std::copy(frustum.planes, frustum.planes + 6, fresh.cullInput.planes.data());

	list = std::move(fresh);
}

/**
 * 门开路径的本帧原点吸附粒度 = `rebaseSnapGranularity(本帧四级级联纹素)`（相对坐标批 5 第 1 刀）。
 *
 * ## 为什么住 render_list 而不是 coordinate_rebase（分层，不是随手放）
 * 粒度链的三个环节里 `computeCascadeSpheres` / `shadowTexelSize` 住 rlscene，而
 * `coordinate_rebase` 住 **rlbase** —— 让 rlbase import rlscene 是逆向依赖（`rules_layers.py`
 * 立刻点名）。本函数是「把 rlscene 的级联几何搬到 rlbase 的粒度判据上」的那段**胶水**，
 * 只能住在两侧都够得着的地方；导出成接缝（而不是让 projectionSystem 自己写一遍）的理由 =
 * AGENTS 哲学第 1 条：粒度只有一个来源，测试与生产吃同一个入口。
 *
 * ## 🔴 三个环节一个都不许另推（债-85 ② 的单一来源）
 * `computeCascadeSpheres` → `shadowTexelSize` → `rebaseSnapGranularity` 就是
 * `fillShadowData` 写进 scene data 的那条链（`shadowTexelSizes` 的语义「2·r/块边长，每级各自
 * 从自己的球推」）。另推一份闭式 = 造出第二份会漂的副本。两条路径必须同值由
 * tests/test_render_origin.cppm「两条粒度路径一致」那条钉死。
 *
 * ## 🔴 喂**单位 view**：级联球半径与相机姿态无关（本函数唯一的非显然步）
 * `frustumBoundingSphere` 的半径闭式 `r = √((f−zc)² + rf²)` 的自变量只有 n/f/fov/aspect，
 * **算式里没有 view 这个入参**（view 只用来把球心从视空间搬回世界，半径不参与）。实测凭据两条：
 *  - `tests/test_shadow_geometry.cppm`「frustumBoundingSphere 姿态无关性：只换 view 姿态，
 *    半径必须逐位不变」；
 *  - `tests/test_rebase_consumers.cppm`「texelSizes 整链平移不变：同档 near/far 换任意 view
 *    姿态/位置，texels 与粒度逐位不变」（那条守的是**整条下游链**，含 buildShadowVolume 与
 *    fillShadowData）。
 * 为什么必须显式喂单位阵而不是直接吃入参的 view：调用点 `projectionSystem` 算粒度的时候
 * **本帧 view 还没生成**（view 要吃原点，原点要吃粒度）。留个「读上帧那份」的口子，
 * 就是把帧序循环换成静默错一帧。
 *
 * @param proj 本帧投影矩阵（**只取 fov/aspect 两行**，与 computeCascadeSpheres 同口径）
 * @param nearPlane 本帧实际生效近平面（**未量化**，量化在本函数内做，与 renderListSystem 同源）
 * @param farPlane 本帧实际生效远平面（同上）
 * @return 吸附格距（2 的幂）；级联几何坏了 ⟂ **NaN**（`rebaseSnapGranularity` 的非法输入语义）。
 *         🔴 本函数**不**替调用方处理 NaN —— 响亮失败发生在 projectionSystem（那里才拿得到
 *         「该 throw 还是该早退」的门）。
 */
double rebaseOriginGranularity(const glm::mat4& proj, float nearPlane, float farPlane) {
	// 量化与 renderListSystem / fillShadowData 同源（同一对 quantizeShadowDistance 的产物）
	const float shadowNear = quantizeShadowDistance(nearPlane);
	const float shadowFar = quantizeShadowDistance(farPlane);
	ViewProjection probe;  // view 保持默认单位阵，理由见函数头
	probe.proj = proj;
	probe.nearPlane = nearPlane;
	probe.farPlane = farPlane;
	const auto spheres = computeCascadeSpheres(probe, shadowNear, shadowFar);
	std::array<float, kActiveShadowCascades> texels{};
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c)
		texels[c] = shadowTexelSize(spheres[c].radius);
	return rebaseSnapGranularity(std::span<const float>{texels.data(), texels.size()});
}

}  // namespace RGL
