export module render_graph_compiler;

import kdxstd;
import kdxvk;
import vkerror;
import render_graph;

// 渲染图**编译实现模块**（阶段 4c：图编译器独立共享库 kdxsub_graph_compiler 的主接口）。
//
// ## 缝 = 职责边界 / 目标边界
// 本模块承接原 `render_graph` 主接口里的编译入口（compileRenderGraph / materializeBarrier /
// deferredRenderGraphDesc / buildShadowBasePasses / renderGraphSelfCheck）与六个实现分区
// （:impl / :compute / :precheck / :external / :attachment_spec / :builtin）。命名契约、类型
// 模型、格式词表、buffer/AS 注册表、图事实查询、附件规格工厂仍住契约模块 `render_graph`
// （kdxsub_graph_contracts），执行层经 `import render_graph;` 消费；编译入口只经公共入口
// `graph_compiler`（非编译器目标）或本模块（测试）消费。
//
// 分区（同模块）：
//   :impl           编译主循环（校验 + 布局链推导 + barrier 计划）
//   :compute        compute pass 申报合法性预检
//   :precheck       drawMesh/drawLight/blit 申报合法性预检
//   :external       图外内存/buffer 屏障声明解析
//   :attachment_spec 图属 RT 规格声明合法性
//   :builtin        内建 deferred 图声明、shadow base pass 构造、编译期自检

namespace Knodax {

/**
 * 物化：语义计划 + 执行器解析出的 image/oldLayout → ImageMemoryBarrier2
 *（oldLayout 由执行器按 plan.oldLayoutDiscard 给 eUndefined 或跨帧/帧内追踪值）。
 * @param plan 编译产出的语义 barrier 计划
 * @param image 目标 image 句柄（执行器按 slot 解析）
 * @param oldLayout 旧布局（执行器追踪值或 eUndefined）
 * @return 填好的 vk::ImageMemoryBarrier2（queue family 均 IGNORED）
 */
export vk::ImageMemoryBarrier2 materializeBarrier(const RgBarrierPlan& plan, VkImage image,
	vk::ImageLayout oldLayout);

/**
 * 校验 + 布局链推导 + barrier 计划生成（RgGraphDesc → CompiledRenderGraph）。
 * 失败返回带定位信息的 RenderGraphInvalid Error（名字引用、同 pass 读写冲突、
 * 读先于写、后续使用的写丢 store、swapchain 永不写等，见 impl）。
 *
 * `externalMemoryBarriers` = P3b 的**图外内存屏障声明**：每条把一组全局内存屏障掩码挂到
 * 一个 `beforePass` 锚点上，编译器把 plan 追加进该 pass 的 `RgPassPlan::memoryBarriers`
 * （执行器在图像 barrier 之后、pass 工作之前发）。`beforePass` 必须**恰好命中一个** pass。
 * 与上一条同款默认参数：既有调用点零改动。
 *
 * `externalBufferBarriers` = P3b-BUF 的**图外 buffer 屏障声明**：每条把一条带资源名的
 * buffer 屏障挂到一个 `beforePass` 锚点上，编译器把 plan 追加进该 pass 的
 * `RgPassPlan::bufferBarriers`（执行器在 image / memory barrier 之后物化发射，句柄按名
 * 向 `registerBufferHandle` 的注册表解析）。锚点规则与内存屏障**同一条**（恰好命中一个
 * pass），buffer 名不得为空。默认空 = 既有调用点逐位不变。
 * @param desc 渲染意图声明
 * @param externalMemoryBarriers 图外内存屏障声明（可空）
 * @param externalBufferBarriers 图外 buffer 屏障声明（可空）
 * @return 编译产物；校验失败返回 Error
 */
export [[nodiscard]] std::expected<CompiledRenderGraph, Error> compileRenderGraph(
	const RgGraphDesc& desc,
	std::span<const RgExternalMemoryBarrier> externalMemoryBarriers = {},
	std::span<const RgExternalBufferBarrier> externalBufferBarriers = {});

/**
 * Phase 7 D1（render_graph.lua variant="deferred"）：3-pass deferred 图——geometry pass
 * 把 opaque 段渲入 5 个 G-buffer RT（albedo rgba8_srgb / normal rg16_snorm oct /
 * worldPos rgba32_sfloat / metalRough rgba8_unorm / emissive rgba16_sfloat，显式格式见
 * kGBufferAttachments 词表）+ depth；light pass（drawLight kind）全屏采样 5 RT + 逐灯 GGX
 * 渲入 scene_hdr；
 * tonemap pass（drawLight，Phase 8 批次 ①）ACES 上屏 swapchain（present 由图派生）。
 * 本图为 exclusive 变体。静态单例。
 * @return deferred 图声明（引用）
 */
export const RgGraphDesc& deferredRenderGraphDesc();

/**
 * base 图 finalize（原 `decorateShadowPass`，§7 T10 改名并把定义搬进 `:builtin`）：
 * 追加 `shadow_map`（kind=depthOffscreen，格式 = kShadowMapFormat，边长 = 入参 mapSize）+
 * 每级一个 **depth-only** drawMesh pass（state="shadow"、drawSource="shadow"），插在**图首**
 * ——阴影深度不依赖相机深度，放最前使 barrier 推导最短，且保证它先于任何读阴影图的 pass。
 *
 * 🔴 **这是 base 图的构造，不是特性编辑**：永远没有 plan，也不进 `compileFeatures`。调用点 =
 * 装配层构造 base 图的无条件段（`finalizeBaseGraph`，与 reserved 附件同一段）；catalog 的
 * base 名字表与 builtin selfCheck 吃它当形状源（skill `kdx-render-feature` §0.4 不变量 2）。
 *
 * 阴影段（`drawSource="shadow"`）现在真的有 draw：载体 = `FrameDrawList::shadowCalls`
 * （逐 cascade 分段，边界数组 `shadowBoundaries`、取段 `shadowSegment(c)`；源几何与主视野
 * 不同 ⟹ 独立向量不拼进 calls，见 frame_draw_list.cppm 该字段注释）。
 *
 * 门控在**渲染侧** = `configs/shadow.lua` 的 `mode`（形态表 drawAtlas，唯一真相源见
 * docs/shadow_routes_plan.md）：`mode = "none"` 或无投影体 ⟹ 段内零 draw、只清深度（近乎免费）、
 * 图内全是 1.0 = 无遮挡 ⟹ 采样结果恒为全亮 ⟹ 成片逐位不变（D10 纪律换了落点，没换）。
 * @param desc 图声明（原地修改：追加 attachment + 图首插 pass）
 * @param mapSize 阴影图边长（调用方传入 scene_data::kShadowMapSize —— 图模块不认识 scene
 *        data 契约，故不做隐式依赖；分块 = shadowAtlasColumns / shadowTileSize / shadowTile）
 *        ⚠ 本函数**不校验它**：extent 用这个入参、分块尺寸却用常量 kShadowMapSize 推，
 *        两者只在 mapSize == kShadowMapSize 时自洽（判据 = tests 组 8 的隐式耦合用例）。
 */
export void buildShadowBasePasses(RgGraphDesc& desc, uint32_t mapSize);

/**
 * 编译期自检（无 GPU）：构造合法/非法图样本跑 compileRenderGraph，返回全部
 * 失败描述（空 = 通过）。覆盖：默认/deferred/blit 拓扑、引用不存在、读先于写、
 * 同 pass feedback、DontCare 后使用、缺段名、blit 拓扑错误、swapchain 永不写、
 * 格式词表成员/映射 + 默认图结构断言。main 启动期 debug 日志通道消费。
 * @return 失败描述列表（空 = 全部通过）
 */
export std::vector<std::string> renderGraphSelfCheck();

}  // namespace Knodax
