module;
#include <glm/glm.hpp>  // 本单元直接写 glm::vec4 / glm::length_t（import 不带的名字自己 include）
/**
 * render_list:shadow_data —— **阴影参数区填充**（自 :impl 拆出，纯搬移零行为改动；
 * 触发点 = 债-157 后 :impl 实测 508/500 代码行越线，按职责拆不压行数）。
 *
 * ## 本分区的职责（数据流方向划界）
 * 四个函数全是同一条边：**本帧级联几何（ShadowVolume[] + near/far）与阴影形态配置
 * → `SceneFrameData` 的阴影参数区字节**（VP 矩阵、选级 splits、texel 尺寸、逐级 NDC 深度
 * 偏置、PCSS/EVSSM 调参、图集排布）。输入是「本帧已建好的光空间体」与「这一档的调参」，
 * 输出是「采样端每帧读的那块载荷」，**不遍历 entity、不产 draw、不建级联几何**
 * （volumes 由调用方建好传入）。
 *
 * ## 为什么这是一条缝（判据 = 失效形态不同轴，不是文件余量）
 * 本分区出错的样子 = 影子偏置错 / 级间偏置错级 / 图集叠错块 / 软影调参串档，
 * 几何与剔除全对、draw 数一条不少；:impl 其余部分出错的样子 = 画错对象、影子丢失、
 * CPU/GPU 候选序对账 MISMATCH。两条的修复位置与判据互不重叠。
 * 可测接缝（fillShadowData / shadowDepthBiasNdc / shadowTexelSize）的 export 声明
 * 早已在主接口 render_list.cppm，本分区只带定义（定义上再写 export 违反护栏 §1.1）。
 *
 * ## 与主分区 :impl 的关系（单向 import，无环）
 * :impl `import :shadow_data;` 并在 renderListSystem 里调用 fillShadowData；本分区
 * **不** import :impl。与兄弟分区 :mdi 也不相干：:mdi 与本分区都读 `shadowTexelSize`，
 * 但那是主接口的导出声明，不是彼此的私有助手。
 *
 * 🔴 **纯搬移无损**：搬移块（四函数 + 头注释，165 行）逐字节相同；:impl 代码行 508 → 约
 * 408。行为零改动（出厂截图锚读数见交付报告）。
 */
module render_list:shadow_data;

import render_list;      // clang 不给 partition impl unit 隐式 import 主接口
import kdxstd;
import kdxlogger;         // KDXLogger（logShadowGeometry 的 INFO 回显）
import frame_draw_list;  // FrameDrawList / SceneFrameData
import scene_context;    // ShadowVolume / cascadeSplitDistance / forceShadowCascadeSplits
import scene_data;       // kActiveShadowCascades / kShadowMapSize / kShadowDepthBiasWorld / kShadowNormalOffsetScale
import render_graph;     // shadowAtlasColumns / shadowTileSize
import vk_resources;     // kEvssmExponent（EVSSM 常量区 x 的唯一权威源）
import evssm_shadow;     // kEvssmMipLevels（矩链级数；scene data w 从常量导出，禁双源写死）
import shadow_config;    // shadowConfig() / ShadowTuning（按档分立的软影调参）

namespace Knodax {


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
 * 定义（接口声明与「为什么在 CPU 侧除 / 为什么逐级 / 为什么退化跨度返回 0」的完整
 * 理由 → render_list.cppm；债-150 立世界域换算，债-157 把单值改成逐级）。
 *
 * 数值域：跨度与除法都在 **double** 里做、只在最后收窄回 float。逐级独立：
 * `out[c] = kShadowDepthBiasWorld / span_c` ⟹ `out[c] × span_c` 恒等于世界常数
 * （除 float 舍入）。出厂工作点上级 0 的商按 IEEE754 逐位等于旧的 `0.0015f`
 * （标定就是按这个要求做的，见 scene_data.cppm 那两枚常数的注释），所以级 0 的
 * 世界当量在债-157 前后不变。未给到的级与退化跨度（非正 / 非有限）留 0。
 */
glm::vec4 shadowDepthBiasNdc(std::span<const ShadowVolume> volumes) {
	glm::vec4 out{0.0f};
	const std::size_t n = std::min<std::size_t>(volumes.size(), kSceneShadowCascadeCount);
	for (std::size_t c = 0; c < n; ++c) {
		const double span
			= static_cast<double>(volumes[c].tMax) - static_cast<double>(volumes[c].tMin);
		// 「非正」与「非有限」两条都要判：`!(span > 0)` 已经把 NaN 与 0/负数一起挡掉（NaN 比较
		// 恒假），而 +inf 跨度能通过它、除出 0 偏置（= 不偏置 = 痤疮回来），所以单独再判有限。
		if (!(span > 0.0) || !std::isfinite(span))
			continue;
		out[static_cast<glm::length_t>(c)]
			= static_cast<float>(static_cast<double>(kShadowDepthBiasWorld) / span);
	}
	return out;
}

/**
 * 级联几何的只读回显（INFO；**值变了才打**，所以静止机位只有一行、运动时按需刷）。
 *
 * 为什么要有它：诊断「阴影随相机变」的每一次调查都先要这三个数——**每级的光空间半径 r**、
 * **该级正交深度跨度**、以及由跨度换算出的**世界域深度偏置**。它们在别处都没有回显，
 * 只能靠读代码重算一遍，而重算一次就是一次口径分叉（本项目最贵的形态）。
 * 🔴 债-157 起偏置逐级：`biasWorld_c = biasNdc[c] × 该级跨度`，每一级都应回到同一个
 * 世界常数（`kShadowDepthBiasWorld`）；逐级行同时打 NDC 值，级间不同量是预期的。
 * @param volumes 本帧各级光空间体 @param splits 写进 scene data 的选级分界
 * @param biasNdc 写进 scene data 的逐级 NDC 域偏置 @param near/far 量化后的阴影视锥近远界
 */
static void logShadowGeometry(std::span<const ShadowVolume> volumes, const glm::vec4& splits,
    const glm::vec4& biasNdc, float near, float far) {
    auto* logger = KDXLogger::getInstance();
    if (!logger || volumes.empty())
        return;
    static std::array<float, 16> last{};
    static bool logged = false;
    std::array<float, 16> cur{};
    cur[0] = near;
    cur[1] = far;
    cur[2] = biasNdc[0];
    for (size_t c = 0; c < volumes.size() && c < 4; ++c) {
        cur[3 + c] = volumes[c].xyRadius;
        cur[7 + c] = volumes[c].tMax - volumes[c].tMin;
        cur[11 + c] = splits[static_cast<glm::length_t>(c)];
    }
    if (logged && cur == last)
        return;
    last = cur;
    logged = true;
    logger->info("shadow: 级联几何 near={:.4f} far={:.4f} biasNdc(c0)={:.6f}（世界域 {:+.3f} mm @级0）",
        near, far, biasNdc[0],
        static_cast<double>(biasNdc[0]) * static_cast<double>(cur[7]) * 1000.0);
    for (size_t c = 0; c < volumes.size() && c < 4; ++c) {
        const double span = static_cast<double>(volumes[c].tMax) - volumes[c].tMin;
        logger->info("shadow:   c{} r={:.4f} m 跨度={:.4f} m 偏置NDC={:.6f} 世界域 {:+.3f} mm split={:.4f}",
            c, volumes[c].xyRadius, span, biasNdc[static_cast<glm::length_t>(c)],
            static_cast<double>(biasNdc[static_cast<glm::length_t>(c)]) * span * 1000.0,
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
    // params = (normalOffsetScale, enabled, shadowFar, 保留)；enabled 由形态决策表
    // 驱动（12.3d 起经 shadowPassEnabled 显式传入），shadowFar 供采样端做末级淡出
    // （5a-9，见下方填写处）。depthBias 逐级单独填（见下方）。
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
    // params = (normalOffsetScale, enabled, shadowFar, 保留)。**shadowFar 从 w 移到 z**
    //（5a-9 引入时在 w；债-157 把 x 让给 normalOffsetScale 后顺移）：采样端用它做末级
    // 距离淡出（shadow.slang ⑦，Filament 同款），消掉"超出级联覆盖 → 出块旁路全亮"的硬边。
    // 传的是**量化后**的远界，与 splits/切片同源。
    // 🔴 **depthBias 逐级 = 世界光深常数 ÷ 该级跨度**（债-157；债-150 先把它搬进世界域）：
    // 单值写法只钉住级 0，级 1..3 的物理当量 = W × D_c/D_0，shadowFar 换档时远级当量跟着漂。
    // 换算收在 shadowDepthBiasNdc 一处，shader 按当前 cascade 取本级。
    out.sceneData.shadowParams = {kShadowNormalOffsetScale,
        shadowPassEnabled ? 1.0f : 0.0f, shadowFar, 0.0f};
    out.sceneData.shadowDepthBias = shadowDepthBiasNdc(volumes);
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
        static_cast<float>(Knodax::kEvssmMipLevels - 1u)};
    // 核宽下限（批 N6d）走常量区 .z（原留白）：它是**滤波形态参数**而不是逐帧几何，与指数 c
    // 同区同源。0 = 不设下限（= 单纹素比较形态）。⚠ .y（722068）曾为一致性闸门容差，实测
    // 净负作用已删，槽位恒 0 不动布局 —— 理由见 shadow.slang STEP 2.5 权衡表。
    out.sceneData.shadowEvssmConst
        = {kEvssmExponent, 0.0f, static_cast<float>(evssm.minFootprintTexels), 0.0f};
    logShadowGeometry(volumes, out.sceneData.shadowSplits,
        out.sceneData.shadowDepthBias, shadowNear, shadowFar);
}

}  // namespace Knodax
