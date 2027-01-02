export module render_graph_rt_slots;

import kdxstd;
import kdxvk;
import vkerror;
import render_graph;  // 契约主接口：BloomSlots / RtgiStorageTarget / RtgiHistoryTarget / SsgiTemporalSlots
import vk_swapchain;         // Swapchain&（声明签名）
import render_target_cache;  // RenderTargetCache&（声明签名）

// 运行期 RT 槽装配模块（原 render_graph:rtslot 分区，阶段 4c 拆成独立模块，留 kdxscene）：
// 32 个 `ensure*Slot(s)` 入口声明住本接口；实现按职责拆成两个同模块分区：
//   :sampled —— 只走单个 sampled 槽（/ Swapchain extent）的全屏 RT（G-buffer/scene_hdr/AO/
//               TAA/velocity/SSR/VFX/water 历史/阴影图）——共用 ensureSampleSlot 骨架；
//   :storage —— sampled+storage 双槽族（RTGI/ReSTIR/DI/去噪/SSGI/GTAO/bloom/透射/debug +
//               history target）——共用 ensureRtgiStorageTarget / ensureRtgiMomentSlot 骨架。
// 为什么两分区而不一文件：模块接口承载 32 条声明后实现文件超 500 代码行护栏；缝 = 输入输出
// 类型（单 sampled 槽 vs storage 双槽 + history），失效形态不同轴（槽数/规格漂 vs 只少日志）。
// 为什么留 kdxscene：本模块要 `Swapchain&` / `RenderTargetCache&` 这两枚运行期对象，图编译器
// （kdxsub_graph_compiler）不该看见它们。

namespace Knodax {

/**
 * Phase 7 D1（架构债务续账步骤 2 自 Resources 搬入本模块——kGBufferAttachments 契约表
 * 的装配函数留在契约表本家）：确保 deferred G-buffer 5 个 offscreen RT 并返回其
 * SAMPLED_IMAGE 堆槽（[0]albedo [1]normal [2]position [3]metalrough [4]emissive）。
 * 名字/格式 = kGBufferAttachments 单一真相源（与 deferredRenderGraphDesc 共享）；
 * drawFrame 图循环对同名同格式 ensure 命中复用、堆槽跨 resize 复用，light 管线 baked
 * 有效。extent = 当前 swapchain。**调用序契约**：仍在装配后期、Renderer 前调用；RT
 * 采样槽走运行时段，不再插入几何/纹理契约段。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return 5 个 heap 槽（kGBufferAttachments 序）；Error = RT 创建 / 槽分配失败
 */
export std::expected<std::array<uint32_t, 5>, Error> ensureDeferredGBufferSlots(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 8 批次 ①（架构债务续账步骤 2 自 Resources 搬入本模块）：确保 HDR 累加链
 * scene_hdr RT（名字/格式 = kSceneHdrName/kSceneHdrFormat 单一真相源，rgba16_sfloat
 * offscreen）并返回其 SAMPLED_IMAGE 堆槽（addTonemapEntry 烘焙 binding 4；tonemap pass
 * 采样）。调用时序同 ensureDeferredGBufferSlots——几何/纹理/env（deferred 还有
 * G-buffer）槽之后、Renderer 之前；drawFrame 图循环对同名同格式命中复用、堆槽跨
 * resize 不变。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return scene_hdr 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSceneHdrSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 水面 v0（2026-12-09）：确保 `water_out` RT（名字/格式 = kWaterOutName/kWaterOutFormat 单一
 * 真相源，rgba16_sfloat offscreen、storageImage=true）并返回 **sampled + storage 双槽**。
 * 消费者 = WaterPass（storage 槽烘进 compute mapping）+ tonemap（sampled 槽由图附件表解析）+
 * planWater（图声明）。调用时序 = `assembleHdrAoChain` 之后、WaterPass 构造之前；门关
 * （water.enabled=false）时**不调用**（图里没有 water pass，不领 RT）。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureWaterOutSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * VFX 合成图 `vfx_out`（见 kVfxOutName）：确保 RT（名字/格式 = kVfxOutName/kVfxOutFormat
 * 单一真相源，rgba16_sfloat offscreen、**非 storageImage**）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 消费者 = `tonemap_vfx` 变体条目（sampled 槽烘进 binding）+ plan（图声明：blit 写 /
 * graphics 写 / tonemap 采样读）。执行器 `ensureOffscreenAttachments` 之后按同名命中复用，
 * 所以这里先 ensure 的规格必须与图附件声明一致（默认 offscreen 档、全分辨率）。
 * 调用时序 = `assembleHdrAoChain` 内、`addTonemapEntry("tonemap_vfx")` 之前；门关
 * （图里没有 vfx pass）时**不调用**（不领 RT）。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽缺失
 */
export std::expected<uint32_t, Error> ensureVfxOutSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * 水面跨帧历史附件 `water_hist`（见 kWaterHistName）：全分辨率 rgba16_sfloat、默认 sampled
 * 规格（history=true、无 storage；写者是帧末 `water_commit` blit）。返回 SAMPLED_IMAGE 堆槽。
 * 消费者 = WaterPass 构造期烘 `g_waterHist` binding；调用时序与 ensureWaterOutSlot 同段。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽缺失
 */
export std::expected<uint32_t, Error> ensureWaterHistorySlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * HDR bloom（G1）：确保四张 RT（名字/格式 = `kBloom*Name` / `kBloomFormat` 单一真相源，
 * rgba16_sfloat offscreen、storageImage=true）并返回 **sampled + storage 双槽** 四枚。
 *
 * 消费者 = BloomPass 四个节点体（storage 槽烘进 compute mapping）+ `tonemap_bloom` 变体条目
 * （`out` 的 sampled 槽）+ planBloom（图声明）。调用时序 = `assembleHdrAoChain` 内、
 * `addTonemapEntry("tonemap_bloom")` 之前；门关（bloom.enabled=false）时**不调用**。
 * 🔴 规格必须与执行器逐帧 `ensureOffscreenAttachments` 对 storageImage 附件的那份逐项一致
 * （sampled 在前、storage 由 ensure 归一化追加），否则 `checkSpec` 当场报漂移。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率；1/4 档由本函数按 `kBloomScale` 算）
 * @return 四张图的 sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<BloomSlots, Error> ensureBloomSlots(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * 标准透射（P2b）：确保 `transmission_color` RT（名字/格式 = kTransmissionColorName/
 * kTransmissionColorFormat 单一真相源，rgba16_sfloat offscreen、storageImage=true）并返回
 * **sampled + storage 双槽**。
 *
 * 消费者 = TransmissionCopyPass（storage 槽烘进 compute mapping）+ 透明段材质条目
 * （sampled 槽烘进 binding 55）+ planMaterialTransmission（图声明）。
 * 🔴 调用时序 = **C1 烘焙之前**（`wirePreBakeConsumerSlots`）：槽号一经烘进 mapping 即终身
 * 有效，晚领不报错、只是条目指到另一张图。规格必须与执行器逐帧 `ensureOffscreenAttachments`
 * 对 storageImage 附件的那份逐项一致（sampled 在前、storage 由 ensure 归一化追加），否则
 * `checkSpec` 当场报漂移。
 * 特性关（场景无 transmission>0）= **不调用**：不建 RT、不多领槽、默认场景逐位不变。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureTransmissionColorSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * A3d-1 材质标定 debug 视图：确保 `material_debug` RT（名字/格式 = kMaterialDebugAttachmentName/
 * kMaterialDebugFormat 单一真相源，rgba16_sfloat offscreen、storageImage=true）并返回
 * **sampled + storage 双槽**。消费者 = MaterialDebugPass（storage 槽烘进 compute mapping）+
 * planMaterialDebug（图声明）。门关（`material_debug = "off"`）= 不调用：不建 RT、不领槽。
 * @param rts RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureMaterialDebugSlot(
	RenderTargetCache& rts, vk::Extent2D renderExtent);

/**
 * Phase 11 批 11.4：确保 SSAO 遮蔽量 RT（名字/格式 = kAoName/kAoFormat 单一真相源，
 * r8_unorm offscreen）并返回其 SAMPLED_IMAGE 堆槽（addTonemapEntry 烘焙 binding 6）。
 * 调用时序同 ensureSceneHdrSlot（其后），且**必须早于** addTonemapEntry。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return ao RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureAoSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 债-178：确保接触阴影可见度 RT（名字/格式 = `kContactShadowName` / `kContactShadowFormat`
 * 单一真相源，r8_unorm offscreen，**渲染分辨率**）并返回其 SAMPLED_IMAGE 堆槽
 * （`addLightEntry` 烘 binding 17、`addContactShadowEntry` 写的那张图的采样侧）。
 * 调用时序同 `ensureAoSlot`，且**必须早于**两个 add*Entry（槽号一经烘进管线 binding 即终身
 * 有效，resize 换图只重写描述符内容）。
 *
 * 🔴 **门关不调用**（门 = configs/shadow.lua 顶层 `contact_shadow`，默认 false）：
 * 门关 = 不建附件、不建槽、图里没有这条 pass（**结构性**逐位不变，不是"有但旁路"），
 * 而 `light.frag` 的 binding 17 由调用点指向 1×1 白纹理（恒 1.0 = IEEE 精确旁路）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return contact_shadow RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureContactShadowSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 前向点光硬阴影：确保 `point_shadow` 旧 RGBA8 可见度 RT（名字/格式 = `kPointShadowName` /
 * `kPointShadowFormat` 单一真相源，offscreen，**渲染分辨率**）并返回其 SAMPLED_IMAGE 堆槽
 * （`addPointShadowEntry` 写那张图；P2-I I1 起真实消费走 binding 63 可见度 storage buffer，
 * 本槽仅保留旧图形态/条目映射兼容）。调用时序同 `ensureContactShadowSlot`，且**必须早于**
 * `addLightEntry`（槽号一经烘进 mapping 即终身有效，resize 换图只重写描述符内容）。门关
 * 不调用（门关 = 不建附件/槽，header `pointShadowWords = 0` 精确旁路）。
 * @return point_shadow RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensurePointShadowSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 批 12.6 TAA：确保 taa_out / taa_hist 两块 RT（格式 = kTaaFormat 契约常量单一真相源，
 * rgba16_sfloat offscreen）并各领 SAMPLED_IMAGE 堆槽。
 * 调用时序同 ensureSceneHdrSlot，且**必须早于** addTaaEntry——槽号一经烘进管线 binding
 * 即终身有效，resize 换图只重写描述符内容（RenderTargetCache::ensure）。
 * 仅 TAA 开启时调用（门默认关 = 不领槽 = 堆槽布局与基线零差异）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent）
 * @return {taa_out 槽, taa_hist 槽}（addTaaEntry 的 binding 4/5）；Error = 建图失败
 */
export std::expected<std::array<uint32_t, 2>, Error> ensureTaaSlots(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * 批 14.5 第三批：确保 AO 施加专用 pass 的 RT（名字/格式 = `kAoAppliedName` /
 * `kAoAppliedFormat` 单一真相源，rgba16_sfloat offscreen，**渲染分辨率**——它是时域滤波器的
 * 输入，必须与 scene_hdr / taa_out 同尺寸）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 `ensureTaaSlots`，且**必须早于** `addAoApplyEntry`。仅
 * `CompiledGraphResult::aoApplyDecorated` 为真时调用（门关 = 不领槽 = 堆槽布局与基线零差异）。
 * @return ao_applied RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureAoAppliedSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 15 批 15.1 前半：确保 SSR apply pass 的 RT（名字/格式 = `kSsrAppliedName` /
 * `kSsrAppliedFormat` 单一真相源，rgba16_sfloat offscreen，**渲染分辨率**——它的消费者
 * （tonemap / taa / ao_apply / FSR）都在渲染网格上工作）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 `ensureAoAppliedSlot`，且**必须早于** `addSsrApplyEntry`。仅
 * `CompiledGraphResult::ssrDecorated` 为真时调用（门关 = 不领槽 = 堆槽布局与基线零差异）。
 * @return ssr_applied RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSsrAppliedSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 15 批 15.3 子步 B：确保 SSR trace pass 的 RT（名字/格式/缩放 = `kSsrTraceName` /
 * `kSsrTraceFormat` / `kSsrTraceScale` 单一真相源，rgba16_sfloat offscreen，**半渲染分辨率**
 * ——march 本体跑在半分辨率网格上，成本随像素数走）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * extent 计算与执行器逐帧装配共用 `scaleRtExtent`（两处各写一份 floor = 每帧重建 RT）。
 * 调用时序同 `ensureSsrAppliedSlot`，且**必须早于** `addSsrTraceEntry`（槽号烘进 binding）。
 * 仅 `CompiledGraphResult::ssrDecorated` 为真时调用（门关 = 不领槽 = 零差异）。
 * @return ssr_trace RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureSsrTraceSlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * GTAO（`ao.gtao`，docs/ssgi_gtao_plan.md 阶段 2）：确保半分辨率 `gtao_raw` RT
 * （名字/格式/缩放 = `kGtaoRawName` / `kAoFormat`（r8_unorm）/ `kGtaoScale`，
 * storageImage=true）并返回 **sampled + storage 双槽**。
 *
 * 规格必须与 `planGtao` 的图附件声明逐项一致（执行器逐帧 `ensureOffscreenAttachments`
 * 从图声明派生；两侧漂了 `checkSpec` 当场报漂移/每帧重建）。extent 口径 = `scaleRtExtent`
 * （与执行器逐帧装配同一个函数）。
 * 消费者 = `GtaoTraceBody`（storage 槽写 `g_aoOut`）+ `addGtaoUpsampleEntry`（sampled 槽烘
 * `gtaoRawTex`）。仅在 `gtaoDecorated` 为真时调用（门关 = 不领 RT、不领槽）。
 * @param rtCache RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `scaleRtExtent(..., kGtaoScale)` 现算）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureGtaoRawSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * SSGI（`gi.ssgi`，docs/ssgi_gtao_plan.md 阶段 3）：确保半分辨率 `ssgi_raw` RT
 * （名字/格式/缩放 = `kSsgiRawName` / `kSsgiRawFormat`（rgba16_sfloat）/ `kSsgiScale`，
 * storageImage=true）并返回 **sampled + storage 双槽**。
 *
 * 规格必须与 `planSsgi` 的图附件声明逐项一致（执行器逐帧 `ensureOffscreenAttachments`
 * 从图声明派生；两侧漂了 `checkSpec` 当场报漂移/每帧重建）。extent 口径 = `scaleRtExtent`
 * （与执行器逐帧装配同一个函数）。
 * 消费者 = `SsgiTraceBody`（storage 槽写 `g_ssgiOut`）+ `addSsgiApplyEntry`（sampled 槽烘
 * `ssgiRawTex`）。仅在 `ssgiDecorated` 为真时调用（门关 = 不领 RT、不领槽）。
 * @param rtCache RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `scaleRtExtent(..., kSsgiScale)` 现算）
 * @return sampled/storage 槽 + generation；Error = RT 创建 / 槽缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureSsgiRawSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * SSGI 阶段 4（批 4B）：确保时域/空间滤波链的五张半分辨率 `rgba16_sfloat` 附件：
 *  - `ssgi_temp` / `ssgi_guide` / `ssgi_filtered`：storage 双槽（compute 写）；
 *  - `ssgi_hist` / `ssgi_guide_hist`：history 单采样槽 + generation（帧末 commit blit 写）。
 * 规格必须与 `planSsgi` 的图附件声明逐项一致（storageImage / history 位），extent 口径 =
 * `scaleRtExtent(renderExtent, kSsgiScale)`（与 `ensureSsgiRawSlot` 同一口径）。
 * @param rtCache RT 缓存
 * @param renderExtent 本帧渲染网格（全分辨率；半分辨率由 `kSsgiScale` 现算）
 * @return 五张槽 + history generation；Error = RT 创建 / 槽缺失
 */
export std::expected<SsgiTemporalSlots, Error> ensureSsgiTemporalSlots(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * ReSTIR DI 的直出图 `rtgi_di_out`（full-res RGBA16F，compute 写）。
 * 与全分辨率 storage 图同规格（不 scale），无门关占位：
 * 本图只在 `rtgi.di` 门开且 pass 落图时申报，调用方只有 `RtgiDiFinal` 一个。
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiOutSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * ReSTIR DI 的 **full-res storage 图**通用 ensure（`rtgi_di_out` / reservoir / 表面历史共用）。
 * 与 `ensureRtgiDiOutSlot` 同规格（全分辨率、不 scale），格式名由调用方给（out/surf = signal、
 * reservoir = moment）。名字/格式必须与图侧附件行同值（否则执行器逐帧按图重建 ⟹ generation 漂）。
 * @param attName    附件名（吃 contracts 的 `kRtgiDi*Name`）
 * @param formatName 格式名（`kRtgiSignalFormat` / `kRtgiMomentFormat`）
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiStorageSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * ReSTIR DI 的**跨帧历史**附件（`rtgi_di_hist_res0/1` / `rtgi_di_surf_hist0/1`）：采样槽 +
 * generation。规格 = 默认 sampled 档（无 storage；写者是帧末 commit blit），逐字同
 * `ensureRtgiHistoryTarget`，只是把格式名解析收在本侧（不把它散到节点体）。
 * @param attName    附件名（吃 contracts 的 `kRtgiDiHist*Name` / `kRtgiDiSurfHist*Name`）
 * @param formatName 格式名（reservoir = `kRtgiMomentFormat`；surf = `kRtgiSignalFormat`）
 */
export std::expected<RtgiHistoryTarget, Error> ensureRtgiDiHistorySlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * 实时 RTGI 去噪第一刀：取 à-trous **中间图**（`rtgi_atrous_a` / `rtgi_atrous_b`）的
 * **SAMPLED_IMAGE** 堆槽（下一轮的 `g_prev` 与上一轮的输出写槽）。
 *
 * 与共享 storage 图同规格（共用 `rtgiStorageSpec`），**按名参数化**：A/B 是**同一条
 * 契约的三个实例中的两个**（同格式、同缩放、同 storage+sampled 双 view，只有链上位置不同），
 * 与 signal/accum 那条「两条同值契约不合并」不冲突——那条的判据是「各自还要一份名字/格式
 * 常量」，这里格式与缩放**就是**共用的 `kRtgiSignalFormat`/`kRtgiSignalScale`，只有名字进来。
 * @param name 附件名（`kRtgiAtrousAName` / `kRtgiAtrousBName`；调用方只有装饰器拆出的节点体，
 *             门关 = 构造首行早退，无占位需求）
 * @return 该图的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiAtrousSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view name);

/**
 * 实时 RTGI：取 `rtgi_diffuse`（第 3 轮 à-trous 输出，**半分辨率链内部数据**）的
 * **SAMPLED_IMAGE** 堆槽——`rtgi_upsample` 的 `g_diffuse` 输入。
 *
 * 与 `ensureRtgiAtrousSlot` 同规格（同一契约的第三个实例）。全分辨率联合双边上采样那一刀
 * （§6 刀 7）之后消费者 binding 52 改指 `rtgi_diffuse_full`，本图退为链内部：只有 upsample
 * 读它，所以**没有 enabled 形参**（门关 = 所有调用方首行早退；占位描述符的需求跟着 binding 52
 * 挪到 `ensureRtgiDiffuseFullSlot`）。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return `rtgi_diffuse` 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 全分辨率联合双边上采样（§6 刀 7）：取 `rtgi_diffuse_full`（= 消费者 binding 52 的
 * **稳定名**）的 **SAMPLED_IMAGE** 堆槽。
 *
 * ## 两档
 *
 *  - `enabled = true`：全分辨率（跟随渲染网格）、`storageImage=true` + 一个全图 SAMPLED_IMAGE
 *    项（与 `rtgiStorageSpec` 同规格，extent 不同）；
 *  - `enabled = false`：ensure 一枚 1×1 `rtgi_diffuse_full_fallback`（默认 sampled 规格）并返回
 *    它的槽——binding 52 恒声明 ⟹ 恒要合法描述符（mapping 必须存在、内容门关不被观测；
 *    这条占位从前两代 `rtgi_accum_fallback` / 半分辨率 `rtgi_diffuse` 关档分支一路继承过来，
 *    消费者换指哪张图，占位就跟到哪儿）。
 *
 * 🔴 **调用时序 = `bakePipelineEntries` 之前**（transparent 条目要烘 binding 52，mapping 烘后
 * 不能换槽），且**必须早于** `addLightEntry`。resize 不换槽，启动期取一次终身有效。
 * @param rtCache     RT 缓存（ensure / heapSlot）
 * @param renderExtent 当前**渲染**网格（本图是全分辨率 ⟹ 直接用它，不再 scale）
 * @param enabled     实时链是否真的落图（= 图事实 `rtgiTraceDecorated`，不是配置意图）
 * @return binding 52 的 SAMPLED_IMAGE 堆槽；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseFullSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled);

/**
 * 实时 RTGI 的探针先验（history-fix）：`rtgi_fixed`（一阶矩，rgba16f）的采样 + storage 槽。
 * 与 `ensureRtgiAtrousSlot` 同一规格（同格式同缩放同 storage+sampled），第三个实例直接复用。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiFixedSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 的探针先验（history-fix）：`rtgi_fixed2`（二阶矩，rgba32f）的采样 + storage 槽。
 * 与二阶矩图同规格（同 `kRtgiMomentFormat`、同半分辨率），只有名字不同。
 * @param rtCache RT 缓存
 * @param renderExtent 当前**渲染**网格
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiFixed2Slot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent);

/**
 * 实时 RTGI 的**跨帧历史**附件（`rtgi_hist` / `rtgi_hist2`）：取采样槽 + 当前 generation。
 * 规格 = 默认 sampled 档（aspect eColor + 一个全图 SAMPLED_IMAGE 项，**无 storage**）——
 * 写者是帧末 commit/commit2 blit，不是 compute。调用方按名传（各历史的规格只差名字与格式，格式由调用方给）。
 * @param rtCache RT 缓存
 * @param name    附件名
 * @param extent  该附件 extent（半分辨率，由 `resolvedRtExtent` 算）
 * @param format  该附件格式
 * @return 采样槽 + generation；Error = RT 创建 / 无采样描述符
 */
export std::expected<RtgiHistoryTarget, Error> ensureRtgiHistoryTarget(
	RenderTargetCache& rtCache, std::string_view name, vk::Extent2D extent,
	vk::Format format);

/**
 * ReSTIR GI 第 1 段（门 `rtgi.realtime`）的三张 reservoir 图：采样 + storage 槽 + generation。
 *
 * 就是 `ensureRtgiMomentSlot` 的**按名参数化薄壳**（同 `kRtgiMomentFormat`、同半分辨率、同
 * `rtgiStorageSpec`）。开这一个函数的理由不是新规格，是**格式名解析要收在 rtslot 这一侧**
 * （`resolveRgFormat` 散到第二个模块 = 两份格式真相源）。
 *
 * 🔴 三张图**必须全领到**：少一张 = 节点体拿 0 号槽烘 shader object，而"0 号槽恰好是别的图"
 * 时 VVL 不响、画面只是某个通道错。调用点因此是一个循环 + 一个失败出口，不是三段独立判空。
 * @param rtCache      RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
 * @param attName      附件名（吃 `kRestirReservoirNames`，不写字面量）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRestirStorageSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName);

/**
 * denoise 形状去噪尾（门 `rtgi.denoise_shape`）的**二阶矩档**附件：采样 + storage 槽 + generation。
 *
 * 与 `ensureRestirStorageSlot` 逐字同型——也是 `ensureRtgiMomentSlot` 的按名参数化薄壳
 * （同 `kRtgiMomentFormat`、同半分辨率、同 `rtgiStorageSpec`），**没有新规格**。
 *
 * 为什么不直接复用那个名字更长的（它功能完全相同）：那条链的接口注释钉的是
 * `kRestirScale == kRtgiSignalScale` 这条**它自己的**同值不变式，而本尾的缩放常量本来就是
 * `kRtgiSignalScale` 本体、不需要那条对账；更要紧的是**归属**——从去噪节点体里调一个叫
 * `ensureRestir*` 的函数，会让"这张 RT 属于哪条链"在代码里说不清，而排查 RT 漂移时那正是
 * 第一个要问的问题。多一个三行薄壳换一条清楚的归属，比省三行值。
 *
 * 🔴 用途只有三处，且都必须与图声明**同格式**（执行器 `ensureOffscreenAttachments` 的规格
 * 是从图上的 `att.format` 派生的，两侧不一致 `checkSpec` 的项数/规格对账当场报漂移）：
 *  ① `rtgi_denoise_accum2`（temporal 的第二条输出，storageImage=true）；
 *  ② à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` / 门开 `rtgi_denoise_accum2`）——两档同格式
 *    正是本刀把 accum2 从 rgba16f 改回 rgba32f 的**推论**，节点体因此只需按名领一次槽。
 *  ③ `rtgi_fixed_variance`（P2a 分通道档里 resolve 的第四条输出，同格式同缩放）——它顶掉的
 *    正是 ② 门关档那张 `rtgi_fixed2`，所以复用同一个规格是**构造性**的而不是顺手。
 * @param rtCache      RT 缓存（ensure / heapSlot / storageSlot）
 * @param renderExtent 当前**渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸）
 * @param attName      附件名（吃 `kRtgiDenoiseAccum2Name` / `kRtgiFixed2Name`，不写字面量）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseMomentSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName);

/**
 * 去噪尾的**半分辨率 aux 图**（viewZ / normal+roughness / YCoCg / 去噪输出）的采样 + storage
 * 槽 + generation。与 `ensureRtgiDenoiseMomentSlot` 同型，只是格式名由调用方给（`kRtgiDenoise*Format`）。
 *
 * 🔴 格式名必须与图侧附件表的行同值：执行器逐帧装配吃 `att.format`，本函数吃调用方传的
 * `formatName`；两侧漂了 = 启动期按 A 建、逐帧按 B 重建 ⟹ generation 每帧变 ⟹ 历史/AI 判据
 * 恒失效。调用点因此**只准**传 contracts 里的 `kRtgiDenoise*Format`，不写字面量。
 * @param rtCache      RT 缓存
 * @param renderExtent 当前渲染网格（半分辨率由 `resolvedRtExtent` 现算）
 * @param attName      附件名（吃 contracts 里的 `kRtgiDenoise*Name`）
 * @param formatName   格式名（吃 contracts 里的 `kRtgiDenoise*Format`）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 描述符缺失
 */
export std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseAuxSlot(
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
	std::string_view formatName);

/**
 * Phase 14 批 14.4：确保逐像素速度场 RT（名字/格式 = kVelocityName/kVelocityFormat
 * 单一真相源，rgba16_sfloat offscreen）并返回其 SAMPLED_IMAGE 堆槽。
 *
 * 调用时序同 ensureTaaSlots，且**必须早于** addVelocityEntry——堆槽号一经烘进管线 binding
 * 即终身有效（`RenderTargetCache` 跨 resize 复用槽号）。
 * 仅速度场开启时调用（门默认关 = 不领槽 = 堆槽布局与基线零差异）。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param swapchain 交换链层（extent = **渲染**分辨率，批 14.3 起 ≠ 后缓冲）
 * @return velocity RT 的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureVelocitySlot(
	RenderTargetCache& rts, Swapchain& swapchain);

/**
 * Phase 11 批 11.2：阴影图 RT（d32_sfloat depthOffscreen，aspect = eDepth）并返回其
 * SAMPLED_IMAGE 堆槽。extent = 2·mapSize（候逇 4 级 2×2 图集，切到 4 级时不需重建描述绑定）。
 *
 * **为何启动期必须建（而不是由 drawFrame 的 ensureOffscreenAttachments 顺手建）**：光照管线条目
 * 在启动期就把这个堆槽烘进 binding mapping，而堆槽号是 drawFrame 里首次 ensure 时才分配的——
 * 推荐顺序是先建实现。这与 ensureAoSlot / ensureSceneHdrSlot 同轴（启动期先领槽，每帧
 * ensure 命中缓存复用）。
 *
 * 消费方 = deferred light 条目（含 IZB/PCSS/EVSSM 变体）的 binding 12/13（forward 模型条目
 * 已随刀②.2 删除），与 shadow.slang 的声明成对。
 * @param rts RT 缓存（ensure/heapSlot）
 * @param mapSize 单块边长（图集整幅 = 2·mapSize）
 * @return 阴影图的 SAMPLED_IMAGE heap 槽；Error = RT 创建 / 槽分配失败
 */
export std::expected<uint32_t, Error> ensureShadowMapSlot(RenderTargetCache& rts, uint32_t mapSize);

}  // namespace Knodax
