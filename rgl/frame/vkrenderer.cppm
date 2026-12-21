module;

export module vk_renderer;

import rlstd;
import rlvk;
import rllogger;

import vulkan_utils;
import vulkan_window;
import vk_device;
import vk_swapchain;
import vk_resources;
import scene_data;  // SceneDataService（架构债务续账步骤 1：scene data buffer 移出内核）
import environment;  // Environment（架构债务续账步骤 3：env 单例移出内核，经访问器给 ecs）
import render_target_cache;  // RenderTargetCache/RtAttachment（架构债务续账步骤 2：RT 缓存移出内核）
import VmaRaii;
import shader_registry;  // Phase 4 批次 2：管线表迁出（PipelineEntry/ShaderRegistry，零 entt）
import shader;
import state_kit;  // Phase 10 批次 0 手术 1：pass 状态表迁出 Renderer（增改集中一处）
import gpu_cull;  // Phase 7b：GPU culling 子系统（culling compute + 读回；main 先于 Renderer 构造）
export import frame_capture;  // 手术 2：帧内回读捕获器；FrameCapture 出现在本类公开返回类型
	//（同 frame_draw_list 先例 export import，消费方只 import vk_renderer 即可见全类型）
import cull_driver;  // 手术 3：culling 帧编舞（④c 提交时序 + 双路 + 对账）迁出本类
import frame_session;  // 手术 4：帧生命周期会话（同步对象/命令缓冲/acquire/submit/present/重建）
import vk_indirect_commands;  // Phase 7b：DGC 命令生成（NVIDIA 路；main 按能力位条件构造）
import picking;  // Phase 10 批 10.5：GPU id 点选服务（main 门控构造，Renderer 只挂指针）
import izb_shadow;  // 批 11.3-1d：FTIZB 硬阴影 IZB 数据层（门控构造；门关 = 指针恒空）
import evssm_shadow;  // 批 11.6d-2：EVSSM 矩图数据层（同门控模式；门关 = 指针恒空）
import point_evssm_shadow;  // I2 Phase 3b：点光 EVSSM 矩链（同门控模式；门关 = 指针恒空）
import vkerror;
import diagnostics;  // no_present 诊断单例（configs/diagnostics.lua）
import fsr_upscaler;   // 批 14.5：FSR 3.1.4 upscaler（图外 compute，门控构造）
import meshlet_cull_service;  // ★1-a2-i：逐簇视锥剔除（图外 compute，装配后挂裸指针）
import offgraph_contract;  // 批次 B1：图外工作申报面（挂点/相位表；零设备调用，判据在 tests/）
import offgraph_sync;      // 批次 B1b：图外同步发射账（barrier 由 usage 词表物化 + 帧末次数对账）
import dynamic_render_graph;  // B2-4③′（D5 第一刀）：脏驱动的图派生件（安全点重编译 + 按名结转）
import pending_evictions;     // B2-4③′ 债-124：RT 退役台账（frames-in-flight 到期销毁）
import meshlet_shadow_args;   // ★M-1b：真 MDI 行表载体（upload + 间接 buffer，装配后挂裸指针）
import rt_assembly;            // RTGI 动态 TLAS：RtAssembly（逐帧 refit 的服务，装配后挂裸指针）
import mdi_rows;              // ★M-1b：kMdiShadowRowStride（drawMeshTasksIndirectEXT 的 stride 唯一真相源）
import compute_registry;      // compute pass 档第一刀：图内 compute 节点的**节点体**注册表（main 先于 Renderer 构造）

// 绘制契约（DrawCall/SceneFrameData/FrameDrawList）拆出为独立模块——本模块 export import
// 保持 Renderer::drawFrame 接口类型对外可见（2026-09-02 拆分）
export import frame_draw_list;

// Phase 6：渲染图类型（RgGraphDesc/CompiledRenderGraph/RgBarrierPlan…）经构造参数
// 进入本类公开接口——同 frame_draw_list 先例 export import，main 无需单独 import
export import render_graph;

namespace RGL {

/**
 * attachment slot → 句柄/视图解析 + barrier 物化（**定义在 `:passrec` 分区**，模块内链接，
 * 不 export）。此处前置声明只服务 `Renderer::recordPassLoop` 的引用参数（手术 7：pass 循环
 * 摘出为私有方法，声明在主接口、参数吃这个解析器）；外部模块 import vk_renderer 也拿不到
 * 它的定义——私有方法的参数不需要完整类型。
 */
struct SlotResolver;

/**
 * Renderer：每帧"录制 → 提交 → 显示"的驱动器 + 每帧同步状态的持有者。
 *
 * 渲染流程（一次 drawFrame(list) 调用，逐步骤注释见函数体内 ①~⑮）：
 *   等待上一帧同 slot 完全结束（双 fence）并重置
 *   → acquireNextImage 获取后缓冲（信号 imageAvailable 信号量）
 *   → 录制命令缓冲：descriptor heap barrier + scene staging 拷贝/绑定（数据通路
 *     固定段，Phase 6 起不入图）→ 逐 pass 循环（编译图 CompiledRenderGraph）：
 *     attachment barrier（布局链推导产物物化）→ beginRendering（逐 pass 附件）
 *     → applyDynamicState(pass.state) → 段内逐 draw → endRendering
 *   → swapchain PresentSrc barrier（图 presentTransition）
 *   → queueSubmit（waitStage = 图派生的 swapchain 首用阶段）
 *   → presentKHR（pNext 挂 SwapchainPresentFenceInfoEXT 信号 present fence）
 *   → currentFrame = (currentFrame + 1) % MAX_FRAMES_IN_FLIGHT
 *
 * 绘制内容 = 渲染 system 产出的 FrameDrawList（本类是盲执行器，不认识具体场景资产，
 * 见 DrawCall/FrameDrawList 注释）；帧拓扑 = 构造传入的编译图（Phase 6：barrier 与
 * 布局转换由 render_graph 编译器从 pass 声明推导，执行器不再手写；现内建图 =
 * deferred geometry→light + ao + tonemap；forward 三段直渲已随刀②.2 删除）。核心现代特性：
 * Dynamic Rendering（无 RenderPass）+
 * ShaderObject（无 PipelineLayout，bindShadersEXT + 动态状态）+ DescriptorHeap
 *（vkCmdBindResourceHeapEXT 取代 descriptor set，使用规范见 docs/DESCRIPTOR_HEAP_SPEC.md）。
 */
export class Renderer;

export class Renderer {
   public:
	/**
	 * 构建执行器（main.cpp 初始化层构造顺序末站：ShaderRegistry→Renderer）。
	 * 成员初始化列表顺序必须与下方声明顺序一致（RAII 规则：vk::raii::* 直接成员只能在
	 * 初始化列表初始化）。管线表不再是 Renderer 成员（Phase 4 批次 2：迁出至 ShaderRegistry，
	 * Vulkan 层零 entt）——registry 在 main 先于 Renderer 构造（需 descriptor heap +
	 * 资产表），Renderer 持引用；条目全按需建（画不画 = 场景实体有无，数据驱动；旧内建
	 * 几何的专属条目已随该子系统删除）。模型管线条目不在构造期建（批次 3：
	 * 管线表与场景内容解耦，E1.3）——
	 * 资产上传期经 ShaderRegistry::addModelEntry 动态加入（按 (风格, 顶点 slot, 纹理 slot)
	 * 组合去重，同组合共享一条，Phase 4 验收 392 primitive → 12 条）。
	 * renderGraph（Phase 6）：编译图由 main 启动期 compileRenderGraph 产出（批次 3 前 =
	 * defaultRenderGraph()）——构造期校验执行器可解析性（validateRenderGraphForExecutor：
	 * swapchain/depth 各恰一次 / state 与 drawSource 名字 / blit 两端齐 / drawLight state
	 * 必 "light"），不可解析 = 启动 fail-fast，录制期零图错误。
	 * graphDesc（B2-4③′，D5 第一刀）：图描述本体 move 进本类的 DynamicRenderGraph——
	 * 图自此是**脏驱动派生件**：资源事实在运行期变（IZB 首建 / extent 漂移）→ 标脏 →
	 * 下个安全点（beginFrame 围栏后、任何录制前）重编译，逐 slot 跨帧表按名结转。
	 * renderGraph 仍是首编译产物（main 已校验过，本类不重复首编译）；重编译次数出厂档
	 * 判据 = 0（日志 "DynamicGraph: recompiled" 打点，IZB 开档 = 1）。
	 * @param vkDevice 设备层（队列 / 命令池 / fence 等待 / 能力探测）
	 * @param vkSwapchain 交换链层（acquire / recreate / extent）
	 * @param vkResources 资源层（descriptor heap / 深度图 / offscreen RT）
	 * @param sceneData scene data 服务（staging 拷贝目标 buffer，架构债务续账步骤 1）
	 * @param env 环境服务（ecs renderListSystem 经 getEnvironmentRef 读，架构债务续账步骤 3）
	 * @param rtCache offscreen RT 缓存（drawFrame 每帧 ensure，架构债务续账步骤 2）
	 * @param shaderRegistry 管线表（条目查找 + bindShaders；main 先于 Renderer 构造）
	 * @param computeRegistry compute 条注册表（compute pass 档第一刀；main 先于 Renderer 构造，
	 *   构造期核对「图里有 compute pass 而表内无条目 = 装配错，抛」，同 drawLight 缺管线条目
	 *   的口径）
	 * @param offGraphSync 图外同步发射账（由装配层持有：部分发射点在本类构造之前，见成员注释）
	 * @param renderGraph 编译渲染图（首编译产物；重编译经 graph 派生后按名结转替换）
	 * @param graphDesc 图描述（move 进 DynamicRenderGraph；重编译的真相源）
	 * @param gpuCull GPU culling 子系统（Phase 7b；main 先于 Renderer 构造。inactive
	 *   （候选表空）时 drawFrame 全路径不碰 culling = 行为中性）
	 * @param dgc DGC 命令生成子系统（Phase 7b NVIDIA 路；main 仅 graphicsIndirect=true
	 *   时构造，否则 null → 看 dgcStatic / 读回重放）
	 * @param dgcStatic 静态 shader DGC 路（RADV spike，git:docs/archive/radv_static_dgc_spike.md；
	 *   main 按 staticGraphicsIndirect + diagnostics.dgcStatic 条件构造，null = 关）
	 * @param highlightPlan 批 B2-5：highlight 装饰**实际落图的那张申报单**（门没开 / 图形态
	 *   不支持 = `applicable = false`，本参数整体空转）。非空即登记为「可动态撤回」——
	 *   原值只在装饰前问得到，所以必须由装配层带进来，不能在 Renderer 里重算。
	 * @param featureOffGraphWork S4a：特性目录声明的图外工作（编译产物带出）；S4b-1 起是四项
	 *   （含 rtgi_tlas_refit）。S4b-3b 起 meshlet_cull 已纳图，不再有引擎-owned 合并项——
	 *   本表即 kOffGraphWorkCount 项，相位/门位机制不变。
	 */
	Renderer(RGL::DeviceContext& vkDevice, RGL::Swapchain& vkSwapchain, RGL::Resources& vkResources,
		RGL::SceneDataService& sceneData, RGL::Environment& env, RGL::RenderTargetCache& rtCache,
		RGL::ShaderRegistry& shaderRegistry, RGL::ComputeRegistry& computeRegistry,
		RGL::OffGraphSync& offGraphSync,
		RGL::CompiledRenderGraph renderGraph,
		RGL::RgGraphDesc graphDesc,
		RGL::GpuCull* gpuCull, RGL::DgcCommands* dgc, RGL::DgcStaticCommands* dgcStatic = nullptr,
		bool fsrEnabled = false, bool fsrTemporal = false,
		RGL::RgHighlightPlan highlightPlan = {},
		std::vector<RgOffGraphWorkDecl> featureOffGraphWork = {}, bool rtgiDi = false,
		bool velocityObjectMotion = false);
	/** @return 交换链层引用（extent / recreate / 后缓冲）。 */
	RGL::Swapchain& getSwapchainRef() const { return *swapchain; }
	/** @return 资源层引用（深度图 / descriptor heap / RT 缓存）。 */
	RGL::Resources& getResourcesRef() const { return *resources; }
	/** @return 环境服务引用（ecs renderListSystem 每帧读 irradianceSH，架构债务续账步骤 3）。 */
	RGL::Environment& getEnvironmentRef() const { return *env; }
	/**
	 * 帧循环侧（ecs texel 金丝雀）用的只读访问器（截图路径已改帧内回读，不再需要
	 * 管线/状态访问器——2026-09-08 离屏重渲器退役）。
	 * @return 设备层引用（队列 / 命令池 / fence）
	 */
	RGL::DeviceContext& getDeviceContextRef() const { return vkDevice; }
	/** @return 图形命令池 const 引用（ecs 金丝雀录制路径）。 */
	const vk::raii::CommandPool& getGraphicsCommandPoolRef() const { return graphicsCommandPool; }
	/** 等待 GPU 空闲（resize / 重建 swapchain 前调用，确保旧资源不再被使用）。 */
	void waitForIdle() { vkDevice.getDevice().waitIdle(); }
	/**
	 * 渲染一帧：整体流程见类头注释；绘制内容 = 渲染 system 产出的 FrameDrawList
	 *（盲执行器，不认识具体场景资产）；失败（device lost / fence 等待 / acquire /
	 * submit / RT 创建等）时返回错误。
	 * @param list 每帧绘制列表（calls + 段边界 + scene data，见 FrameDrawList）
	 * @return void；失败 → Error
	 */
	[[nodiscard]] std::expected<void, Error> drawFrame(const FrameDrawList& list);

	// ===== 帧内捕获（2026-09-10 Phase 10 批次 0 手术 2：状态与实现迁 frame_capture
	// 模块 FrameCapturer，此处保留原签名转发——RPC/ecs 消费面零改动）=====
	/** 截图落盘侧消费的类型别名（原 Renderer 嵌套类型；定义见 frame_capture）。 */
	using FrameCapture = RGL::FrameCapture;
	/**
	 * drawFrame 前调用：请求本帧回读捕获（转发 FrameCapturer::request）。
	 * @param gbufChannel -1 = swapchain 后缓冲；>=0 = G-buffer 通道号（RPC `/shot` 的 gbuf）
	 */
	void requestFrameCapture(int gbufChannel = -1) { capturer.request(gbufChannel); }
	/**
	 * drawFrame 前调用：请求**按附件名**回读（转发 FrameCapturer::requestAttachment）。
	 * Phase 12 批 12.2 为 QA 层加的出口——目前唯一消费方是 `object_id` 全分辨率
	 * dump（picking 的 1-texel 回读不够图像断言用）。与 requestFrameCapture(int)
	 * 互斥且覆盖：谁后调谁生效。
	 * @param name 编译后图里的附件名（如 `kObjectIdAttachmentName`）
	 */
	void requestFrameCapture(std::string_view name) { capturer.requestAttachment(name); }
	/**
	 * drawFrame 后调用（fence 已在收口阶段等待）。
	 * @return 本帧捕获产物；空 = 本帧无捕获产物
	 */
	std::optional<FrameCapture> takeFrameCapture() { return capturer.take(); }
	/**
	 * drawFrame 前调用：请求**同一帧**回读一组具名附件（原始字节，不经 8-bit 转换）。
	 * 转发 FrameCapturer::requestRawAttachments；与上面两个单附件请求互斥。
	 * @param names 附件名列表（顺序 = 产物顺序；唯一名单 = raw_image::kRawReadbackCandidates，
	 *   即固定三项 + 末尾的条件追加项；不在图里的条件项由 capture 层过滤掉）
	 */
	void requestRawFrameCapture(std::span<const std::string_view> names) {
		capturer.requestRawAttachments(names);
	}
	/**
	 * 本帧是否已产出原始多附件回读。
	 * @return true = takeRawFrameCapture 可取
	 */
	[[nodiscard]] bool hasRawFrameCapture() const { return capturer.hasRawCapture(); }
	/**
	 * 取走原始多附件回读（取走即清）。
	 * @return 各附件产物（顺序 = 请求顺序）；空 = 无产物
	 */
	std::optional<std::vector<FrameCapture>> takeRawFrameCapture() {
		return capturer.takeRawCapture();
	}
	/**
	 * 本帧是否已产出捕获（acquire 超时跳帧时请求保持 pending，据此决定重试而非误读空）。
	 * @return true = 捕获产物就绪（takeFrameCapture 可取）
	 */
	[[nodiscard]] bool hasFrameCapture() const { return capturer.has(); }

	/**
	 * 捕获请求是否**注定失败**（转发 `FrameCapturer::hasFailure`，动机见其注释）。
	 *
	 * 消费方（RPC `/shot`、`/shotburst`）必须在「没产物就下帧重试」之前先问这个：
	 * 只问 `hasFrameCapture()` 的循环在「回读源永不存在」时不会结束，于是跨帧响应
	 * 句柄永不复位 ⟹ 之后每个截图请求都吃 409，**一次拼错附件名就把端点打死到重启**。
	 * @return true = 有失败待取（此时 hasFrameCapture() 恒 false）
	 */
	[[nodiscard]] bool hasFrameCaptureFailure() const { return capturer.hasFailure(); }

	/**
	 * 取走捕获失败（取后即清，一条失败只兑现一个请求）。
	 * @return 失败（类别 + 原因）；空 = 无失败。类别决定回哪个状态码，见
	 *   `rpcStatusForCaptureFailure`（消费方**不许**解析 message 猜类别）
	 */
	std::optional<CaptureFailure> takeFrameCaptureFailure() { return capturer.takeFailure(); }

	/**
	 * 帧末扩展段 hook（Phase 10 调试层：imgui 面板；main 装配，缺省空）。
	 * 调用点 = drawFrame ⑪.5 帧内捕获之后、⑫ presentTransition barrier 之前，
	 * 参数 = 录制中的命令缓冲 + swapchain extent + 本帧后缓冲 view。
	 * **契约**：调用 hook 前执行器已把 swapchain 推进到 COLOR_ATTACHMENT_OPTIMAL
	 * （含布局追踪表更新）；hook 内以 beginRendering(load) 叠加绘制、结束回
	 * 非渲染态即可——presentTransition barrier 的 oldLayout 派生自追踪表自动衔接。
	 * 空 hook = 零调用零 barrier（正常路径逐位不变）。返回值当前仅留观测语义。
	 */
	void setFrameEndHook(std::function<bool(vk::raii::CommandBuffer&, vk::Extent2D, vk::ImageView)> hook) {
		frameEndHook = std::move(hook);
	}

	/**
	 * picking 服务挂点（Phase 10 批 10.5，D3；main 门控装配 = diagnostics.picking，
	 * 缺省 nullptr = 零开销）。非空时执行器：picking pass 走克隆管线重放分支
	 *（executePassDraws）+ 帧末 record（capturer.record 后）+ submit 后 collect。
	 * 生命周期 = 装配方（main）持有，须活过 Renderer。
	 * @param svc 服务指针（nullptr = 解除）
	 */
	void setPickingService(PickingService* svc) { pickingService = svc; }

	/**
	 * 簇化轴 ★0.5-b2：共面双臂的叠加段深度比较覆写（main 在 assembleBackEnd 之后装配，
	 * 接线 = `wireMeshletOverlayDepthCompare`；同 setPickingService 的「装配后挂」惯例）。
	 *
	 * 🔴 nullopt（默认 = coplanar off / 门关）⟹ `executeMeshletOverlay` **一条
	 * setDepthCompareOp 都不发** ⟹ 门关与 off 档的动态状态序列逐 bit 不变（A1 判据的
	 * 构造性保证）。eEqual/eNotEqual = 只作用叠加那批 draw（loop 前 set、loop 后复原
	 * pass 原值），pass 与旧路径的状态不许动。
	 * @param compareOp nullopt = off；否则 = 叠加 draw 携带的深度比较
	 */
	void setMeshletOverlayDepthCompareOp(std::optional<vk::CompareOp> compareOp) {
		meshletOverlayDepthCompareOp = compareOp;
	}

	/**
	 * 簇化轴 ★1-a2-i：逐簇视锥剔除服务（main 在 assembleBackEnd 之后装配，接线 =
	 * `wireMeshletCull`；同 setMeshletOverlayDepthCompareOp 的「装配后挂」惯例）。
	 *
	 * 🔴 nullptr（默认 = 门关 / 服务未装配）⟹ 帧首与图首**一条命令都不发**（连 barrier 都不发）。
	 * 「门关逐位不变」的构造性保证在这里：判据是「有没有这个指针」，不是「dispatch 了但标志
	 * 全是 1」。S4b-3b 起门开时 compute dispatch 由**图首 cull pass 的节点体**在 pass 循环内
	 * 录（见 `MeshletCullBody`）；本指针只供帧末发射账读 itemCount，不再触发帧首录制。
	 * @param service 剔除服务（装配层持有所有权；本类只持裸指针，声明序保证它比 Renderer 长寿）
	 */
	void setMeshletCullService(MeshletCullService* service) {
		meshletCull = service;
		// B2-4④′ / S4b-3b：服务在场 = 「标志表被图内 mesh draw 读」成为事实 → 把这份共享
		// 声明进图（消费者声明 + 附件↔边对账；终图已含 cull pass 时生产者由 plan 声明，
		// 见 syncMeshletGraphAttachments）。门关（nullptr）= 零声明零日志，图里永远没有
		// 这个附件（逐位不变的构造性保证）。
		if (service)
			syncMeshletGraphAttachments();
	}

	/**
	 * 簇化轴 ★M-1b：真 MDI 行表载体（main 在 assembleBackEnd 之后挂，同 setMeshletCullService
	 * 的「装配后挂」惯例；所有权在装配层 meshletAssembly，声明序先于 Renderer）。
	 *
	 * 🔴 本指针**不是**生效档判据：mdi_shadow=false 的出厂态载体照建、指针照挂（宿主条件见
	 * `wireMeshletShadowArgs`），生效与否的唯一事实 = `FrameDrawList::mdiSegments` 是否非空
	 * （产地 = 采集侧读 registry ctx 的 `MeshletMdiShadowActivation`）。空段 ⟹
	 * `prepareMdiShadowRows` 首行早退 = 零 upload 零 barrier 零新命令（逐位不变的构造性保证）。
	 * @param service 行表载体（nullptr = 宿主条件不成立；此时采集侧必零段，指针无人解引用）
	 */

	void setMeshletShadowArgsService(MeshletShadowArgsService* service) {
		mdiShadowArgs = service;
	}

	/**
	 * RTGI **逐帧 refit TLAS** 服务（门 `rtgi.dynamic_tlas`；main 在 `assembleBackEnd` 之后挂，
	 * 同 setMeshletCullService 的「装配后挂」惯例；所有权在装配层的 `RtAssembly`，本类只持裸指针）。
	 *
	 * 🔴 nullptr（默认 = 门关 / 未装配）⟹ 帧首**一条命令都不发、一块显存都不分配**（连实例数组的
	 * 第二帧槽 buffer 都不建）。"门关逐位不变"的构造性保证在这里：判据是**有没有这个指针**，
	 * 逐字照 `setMeshletCullService` 的口径。
	 *
	 * 🔴 本指针是**执行器侧**的门位。采集侧（`mirrorObjectTables` 要不要每帧现扫实例描述）读不到它
	 * （ECS 规范 4：渲染 system 不认识执行器），读的是 registry ctx 里 `RtgiTlasSnapshot::refitActive`
	 * ——两格由装配层 `wireRtgiDynamicTlas` **相邻两行**从同一个 bool 写，全仓只有那一个判据点。
	 * 别处再写第三份（直接读配置 / 再挂个 ctx）就是给"门开着而没人扫"或"扫了而没人消费"留口子。
	 * @param assembly 装配表（nullptr = 门关）
	 */
	void setTlasRefitService(RtAssembly* assembly) { tlasRefit = assembly; }

	/**
	 * 骨骼动画 C1：动态 BLAS 服务（同 `setTlasRefitService` 的「装配后挂裸指针」惯例）。
	 * 非空 ⟺ 启动期真的建出了动态 BLAS（动画门 ∧ RTGI 门 ∧ dynamic_tlas 全开）；nullptr =
	 * 出厂态 ⟹ `recordSkinnedBlasUpdate` 首行早退，零命令零分配。
	 * 同时作为 `OffGraphSync` 的新门 `skinnedBlas` 的执行器侧判据（帧末对账读同一枚指针）。
	 */
	void setSkinnedBlasService(RtAssembly* assembly) { skinnedBlas = assembly; }

	/**
	 * D 批（债-35 ②）：上一帧动画历史 buffer 的执行器侧**裸指针门**（同 setSkinnedBlasService
	 * 惯例）。非空 ⟺ 装配层在 `velocity.object_motion = true` 时真的领了槽、建了 buffer；nullptr
	 * = 出厂态 ⟹ `createSceneStaging` 不建历史 staging、`writeVelocityHistoryIfEnabled` 首行早退、
	 * `recordFixedDataPath` 的 copy 也不发 ⟹ 门关零分配零命令逐位不变。
	 * 采集侧（`animationSystem` 的快照）读同一份 RuntimeConfig 位经 SceneAnimation ctx 传下去，
	 * 两格由装配层相邻两行写（同 RtgiTlasSnapshot::refitActive 的单一判据点纪律）。
	 * @param service 资源层（nullptr = 门关）
	 */
	void setVelocityHistoryService(RGL::Resources* service) { velocityHistory = service; }

	/**
	 * device-lost 时 dump 阴影 MDI 条目**全部** heap 槽的内容（债-140 夜间批）。
	 *
	 * 🔴 为什么值得在崩溃路径上做：devcoredump 只给"fault @ VA 0x0"，**从不说是哪条 binding**
	 * 触发的。描述符堆是 host 可见映射，device lost 之后 CPU 照样读得到 ⟹ 这是我们能拿到的、
	 * 最接近"GPU 当时看到什么"的东西。零描述符（基址 0）若在这里现形，就是 fault@0 的正面证据。
	 */
	void logMdiEntrySlotsOnLost() const {
		if (mdiShadowArgs == nullptr)
			return;  // 门关 / 载体未建 = 没有槽可 dump（不编造"全零"的假现场）
		if (auto* logger = RLLogger::getInstance())
			logger->error("device fault: 阴影 MDI 条目 heap 槽现场（device-lost 时刻，逐条 binding）——{}",
			    mdiShadowArgs->describeEntrySlots());
	}

	/**
	 * ★M-1b：本帧录制槽号（ecs 帧循环在 drawFrame **之前**调，传给 `renderListSystem` 做
	 * MDI 同源 pair 的一半输入）。slot 只在 drawFrame 末尾 advance（FrameSession::advance）
	 * ⟹ 采集期与录制期取到同一个数；执行器 `prepareMdiShadowRows` 逐段核对失配即抛。
	 * @return 本帧槽（< FrameSession::kFramesInFlight）
	 */
	[[nodiscard]] uint32_t currentFrameSlot() const { return session.currentFrameSlot(); }

	/**
	 * 编译渲染图只读访问（Phase 10 批 10.5：PickingService 构造需附件表定位 object_id
	 * slot；同 getSwapchainRef 惯例）。
	 * @return 图 const 引用
	 */
	[[nodiscard]] const RGL::CompiledRenderGraph& getRenderGraphRef() const { return renderGraph; }

	/**
	 * 图声明面只读访问（能力观测批 1：`/state` 能力段取脏位；同 getRenderGraphRef 惯例）。
	 * ⚠ 名单类内容**不从这条访问取**——能力段吃的是 getRenderGraphRef() 的编译产物，
	 * 这里只问「声明侧有没有变更还没落图」（`git:docs/archive/能力观测_plan.md` §3.1）。
	 * @return DynamicRenderGraph const 引用
	 */
	[[nodiscard]] const RGL::DynamicRenderGraph& dynamicGraphRef() const { return graph; }

	/**
	 * 提交一份**已经编译、已经过 service 侧检查**的图（S5b-2 commit 的唯一入口）。
	 * 渲染线程/安全点调用；不写描述符、不 waitIdle、不碰 in-flight（resident 前提）。
	 *
	 * 与 `recompileGraphIfNeeded` 共用同一份 plan/apply：全部可失败检查（附件 slot 稳定 /
	 * 相位表重建 / 条目在场与能力 / desc↔编译图同源）先跑完，任一失败返回 Error 且
	 * **零成员改动**；全过才不可失败地换图、按名结转布局与 generation、换相位表。
	 * @param desc  新图声明（与 graph 同源；move 进 DynamicRenderGraph，不置脏）
	 * @param graph 新编译图（move 进执行器）
	 */
	[[nodiscard]] std::expected<void, Error> commitGraph(RGL::RgGraphDesc desc,
		RGL::CompiledRenderGraph graph);

	/**
	 * RT 缓存只读访问（能力观测批 1：能力段按图逐个问 `isBuilt`；同惯例）。
	 * 方向约束：调用方**遍历编译图的附件来问缓存**，缓存不反向提供名单（§3.3）。
	 * @return RenderTargetCache const 引用
	 */
	[[nodiscard]] const RGL::RenderTargetCache& getRtCacheRef() const { return *rtCache; }

	// ── FSR 生效侧快照（能力观测批 2：`/state` 的 fsr 段）──────────────────────────
	// 申报侧（gateOpen / temporalConfig）不住这里——那是配置事实，住 SceneEnv；
	// 这里四条全是**执行侧现状**：context 建没建、时域跑没跑、vendor 实收的两个尺寸。
	// 「申报 vs 生效」的差正是这批判据要抓的窗口，两侧各只有一处来源。
	/** @return FSR context 真的构造了（门关 / 设备轴降级 = false；口径 = `fsr` 指针非空） */
	[[nodiscard]] bool fsrUsable() const { return fsr != nullptr; }
	/** @return vendor 时域累积历史真的在跑（= fsrUsable() && 互斥裁决后的 temporal） */
	[[nodiscard]] bool fsrTemporalEffective() const { return fsr != nullptr && fsrTemporal; }
	/** @return FsrUpscaler 构造/重建时实收的渲染分辨率（未构造 = {}，调用方先问 fsrUsable()） */
	[[nodiscard]] vk::Extent2D fsrRenderExtent() const {
		return fsr ? fsr->getRenderExtent() : vk::Extent2D {};
	}
	/** @return FsrUpscaler 构造/重建时实收的上屏分辨率（口径同 fsrRenderExtent） */
	[[nodiscard]] vk::Extent2D fsrUpscaleExtent() const {
		return fsr ? fsr->getUpscaleExtent() : vk::Extent2D {};
	}

	// ── 批次 B2-5：pass 级动态开关（D5 收官一刀；定案 → docs/compute_调研.md §6 D5）─────
	/**
	 * 收单「把这个 pass 插上 / 拔掉」（B2-5；RPC 帧边界调，**不改图**）。
	 *
	 * 为什么是收单而不是直接改：改图是**复合事务**（pass 进出 + 挂在它上面的图外申报 +
	 * 相位表重推），必须整体落在安全点（围栏后、录制前），否则就是「半张图 + 旧相位表」
	 * 那种录制期才炸的形态。收单让调用方（HTTP 线程 / 帧边界钩子）与生效点解耦，
	 * 延迟 ≤1 帧（宪法口径：正确性 + ≤1 帧延迟，逐帧切换是**测试模态**不是 SLA）。
	 *
	 * 幂等：同一意图重复收单 = 最后一次说了算；意图与现状相同时 `applyPassToggles` 空转。
	 * @param passName 可开关的 pass 名（必须是装配期登记过的那一个，否则出声）
	 * @param on       true = 在场；false = 撤回
	 */
	void requestPassToggle(std::string_view passName, bool on) {
		pendingPassToggle = PassToggleRequest { .passName = std::string { passName }, .on = on };
	}

	/**
	 * 一笔 pass 开关**复合事务的执行结果**（能力观测批 4：`/decorate` 探针要拿真实成败定案，
	 * 而事务在安全点跑、收单在帧边界，两者跨一帧——结果必须有个地方放）。
	 *
	 * 纯观测面：`applyPassToggles` 每次**真正执行**事务（幂等空转不算）就覆盖写这一格，
	 * 不改变事务的任何行为；读侧 = `takePassToggleOutcome`（消费式，RPC 帧边界取走）。
	 * 单格 = 与 `pendingPassToggle` 同口径（一帧一个意图），探针在收单前先取走陈旧格，
	 * 结算时读到的只可能是本帧这一笔（passName 再核对一次，防并发 `/decorate` 的张冠李戴）。
	 */
	struct PassToggleOutcome {
		std::string passName;  ///< 事务目标 pass 名（归因用）
		bool success = false;  ///< 事务是否成功
		std::string error;     ///< 失败时 = Error::describe() 原文（探针整段进 reason，不解析归类）
	};

	/**
	 * 取走最近一次事务结果（消费式：读完清空；渲染线程帧边界调，与写入方同线程零锁）。
	 * @return 空 = 自上次取走后没有事务执行过
	 */
	std::optional<PassToggleOutcome> takePassToggleOutcome() {
		auto out = std::move(pendingPassToggleOutcome);
		pendingPassToggleOutcome.reset();
		return out;
	}

	/**
	 * @return 是否已有一格开关意图在途（未过安全点）。`/decorate` 探针收单前查它：
	 *         单意图槽被占 = 会话状态冲突（409），不是能力事实——两个意图挤一格，
	 *         后写的赢，先收的那个会被静默丢掉，探针不假装那是一次尝试。
	 */
	[[nodiscard]] bool hasPendingPassToggle() const { return pendingPassToggle.has_value(); }

	/**
	 * pass 开关的观测面（RPC `/state` 的 graph 段；判据「开关真的发生了」读这里，
	 * 而不是数截图——highlight 无选中时零 draw，画面本来就不该变）。
	 */
	struct GraphStatus {
		uint32_t passCount = 0;             ///< 当前 desc 里的 pass 数（插拔的直接读数）
		std::vector<std::string> dynamicPasses;  ///< 在册可开关的 pass 名（含已撤回的）
		std::vector<std::string> presentPasses;  ///< 当前在场的 pass 名（顺序 = 执行序）
		uint32_t recompiles = 0;            ///< 累计重编译次数（出厂档判据 = 0）
		uint64_t lastRecompileNs = 0;       ///< 最近一次重编译耗时（ns；0 = 还没重编译过）
	};

	/**
	 * @return pass 开关观测面快照（现取，不存第二份真相源）
	 */
	[[nodiscard]] GraphStatus graphStatus() const;

   private:
	/**
	 * scene data staging ring（Phase 5 批次 2，全项目首个每帧动态 GPU 数据）：
	 * ×FrameSession::kFramesInFlight 常驻映射 host buffer。写安全 = 帧 slot 复用规则——
	 * drawFrame ① 已 wait 本 currentFrame slot 的 inFlight fence（f-2 帧命令跑完）
	 * 才写本 slot staging；录制期 vkCmdCopyBuffer 拷进 scene data device buffer
	 *（命令流内天然有序），描述符静态指向该 buffer 永不改动。
	 * @param vkResources 资源层（VMA 分配器）
	 */
	void createSceneStaging(RGL::Resources& vkResources);
	/**
	 * Phase 7 D3 改：多灯数组（运行期容量，P2-I I1 起迁出 scene data 到独立 storage buffer，
	 * `fillLightData` 按灯实体数/最大下标分配；不再有 8 槽截断）。
	 * ③.5 scene data 上传（Phase 5 批次 2）：CPU 写 staging[frameSlot] 头 144B（光参数@0 /
	 * env@48 / skyInvViewProj@64 / 灯元数据@128）+ 对象矩阵表 @128 区起（无尾区灯数组）。
	 * 本 slot fence 已在 ① wait（f-2 帧命令跑完，staging 不再被读），写安全；录制期
	 * vkCmdCopyBuffer 拷进 device buffer。容量契约（objectMatrices ≤ kSceneMatrixCapacity）
	 * 由 main 启动期检查，此处防御性再校验；前向灯 staging 超运行期容量在
	 * `updateForwardLightBuffer` 显式报错（不截断）。
	 * @param list 每帧绘制列表（sceneData：light/envParams/skyInvViewProj/objectMatrices/灯数组）
	 * @param frameSlot 本帧 staging slot 下标
	 * @return void；超容量 → Error（Phase 5/7 契约，main 启动检查被绕过的兜底）
	 */
	[[nodiscard]] std::expected<void, Error> writeSceneStaging(const FrameDrawList& list,
		uint32_t frameSlot);
	/**
	 * ReSTIR DI Stage 2：门 `rtgi.di` 开时把本帧 `diLightArray` 写进独立灯 buffer（门关 =
	 * 首行早退，零字段/零分配）。从 `writeSceneStaging` 单独提出来是**职责切分**（staging
	 * 写 scene data，本方法写 DI buffer），同时避免 staging 函数的认知复杂度撞 15 红线。
	 * @param list 每帧绘制列表（灯表来源）
	 * @param frameSlot 本帧槽（DI staging ring 索引；device buffer 的写入在 recordFixedDataPath）
	 */
	[[nodiscard]] std::expected<void, Error> updateDiLightsIfEnabled(const FrameDrawList& list,
		uint32_t frameSlot);
	/**
	 * D 批：门开时把 `prevJointPalettes` / `prevPaletteOffsetBySlot` / `prevObjectMatrices` 写进
	 * 本帧槽历史 staging（前两件按本帧 ObjectSkin.paletteOffset 重排，保证 shader 用同一下标读
	 * 两帧）。门关 = `velocityHistory == nullptr` 首行早退、零分配零命令。device buffer 由
	 * recordFixedDataPath 的 vkCmdCopyBuffer 写（同 DI 灯）。
	 */
	[[nodiscard]] std::expected<void, Error> writeVelocityHistoryIfEnabled(const FrameDrawList& list,
		uint32_t frameSlot);
	/**
	 * ④⑥⑥.5⑦ 数据通路固定段（Phase 6 起不入图——非 attachment 状态同步）：heap barrier
	 *（host write → resource/sampler heap read；eHost stage 不能在 render pass 内，故必须在
	 * beginRendering 之前）→ scene staging → device buffer 拷贝 + Transfer 写→图形 shader 读
	 * barrier → resource heap / sampler heap 绑定。手术 6：块体自 drawFrame 摘出，命令流
	 * 逐条不变。
	 * @param cmd 本帧命令缓冲（录制期）
	 * @param list 每帧绘制列表（★M-1b：尾部 host 上传 MDI 行表的数据源，门关 = 空段早退）
	 * @param frameSlot 本帧 staging slot（scene staging 拷贝源 + 行表轮转槽）
	 */
	void recordFixedDataPath(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		uint32_t frameSlot);
	/**
	 * ⑤ pass 循环（compute pass 档第一刀把 blit/compute 两分支加进循环后，drawFrame 本体
	 * 顶破 100 代码行 / 认知复杂度 15 两条红线；手术 7：块体提为私有方法，**命令流逐条
	 * 不变**，口径同本文件手术 5/6 的「块体提为方法」）。执行序 = 图线性序：attachment
	 * barrier → 非渲染分支（blit 整幅拷贝 / compute 节点体，录完 continue）→ beginRendering
	 * → applyDynamicState → 段内逐 draw → endRendering。
	 * @param cmd 本帧命令缓冲（录制期）
	 * @param list 每帧绘制列表（pass 体内 draw 分发与图外 sandwich 钩子的数据源）
	 * @param frameSlot 本帧 slot（executePassDraws 的 cull 重放 args 索引）
	 * @param slots 附件 slot 解析器（drawFrame 构造：pass 循环与 ⑫ 帧末 present barrier
	 *        共用同一个解析器 = 同一份布局追踪消费，手术 7 定形时留在 drawFrame）
	 */
	void recordPassLoop(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		uint32_t frameSlot, SlotResolver& slots);
	/**
	 * 绑定 resource heap + sampler heap 到命令缓冲（坑 9：与 classic descriptor set 互斥）。
	 *
	 * 两个调用者：① `recordFixedDataPath`（每帧一次，pass 循环之前）；② FSR dispatch
	 * 之后——vendor 的 VK 后端用 `vkCmdBindDescriptorSets`，那会把 CB 切回 classic 模式并
	 * **作废** heap 绑定（docs/DESCRIPTOR_HEAP_SPEC.md §坑 9 的新实例），不重绑则同帧其后
	 * 每个 mesh draw 都报「heap was not bound」。
	 */
	void bindDescriptorHeaps(vk::raii::CommandBuffer& cmd) const;
	/**
	 * offscreen attachment RT 幂等 ensure（批次 4）：逐 offscreen 附件 resolveRgFormat +
	 * RenderTargetCache::ensure（extent 随 swapchain resize 重建，重建含 waitIdle，录制期调用安全）。
	 * generation 变化（新图布局 Undefined）→ 重置 attachmentLayouts[slot]，防下帧首 barrier
	 * oldLayout 失配。手术 6：块体自 drawFrame 摘出（rtGenerations 归本函数局部）。
	 * B2-4③′ 债-124：extent 漂移 → `RenderTargetCache::retire`（发现帧 + frames-in-flight
	 * 到期销毁 + 还槽）；到期收割也跑在本函数（安全点内）。
	 * @param extent 当前 swapchain extent
	 * @param frame 当前帧号（退役 due 计算与收割；= session.frameNumber()）
	 * @param offscreenRt 出参：按图 slot 填 RT 指针（非 offscreen 槽留 null），大小 = 附件数
	 * @return void；RenderTargetCache::ensure 失败 → Error
	 */
	[[nodiscard]] std::expected<void, Error> ensureOffscreenAttachments(vk::Extent2D extent,
		uint64_t frame, std::vector<RtAttachment*>& offscreenRt);
	/**
	 * 安全点重编译（B2-4③′，D5 第一刀；drawFrame 在 beginFrame 之后、任何录制之前调）。
	 * 不脏 = 零成本空转。脏 = 重编译 + **全部可失败步骤先跑完**（编译 / slot 稳定核对 /
	 * 相位表重建 / drawLight 管线条目核对），任一失败**旧图旧表原样、脏位保留**（下帧
	 * 重试）；全过才换图 + 按名结转 attachmentLayouts / rtGenerations + 重建 OffGraphSchedule。
	 * slot 稳定核对 = 「附件只准追加在末尾」的机器守卫：旧名在新图里的 slot 必须不变
	 *（FrameCapturer / PickingService 构造期缓存 slot，中段插入 = 它们读错附件）。
	 * 失败**内部出声**（error 日志）后返回——本帧继续用旧图、脏位保留下帧重试；
	 * drawFrame 调用点零分支（认知复杂度红线：安全点若逼调用点写 if，红线记账就转嫁给 drawFrame）。
	 */
	void recompileGraphIfNeeded();

	/**
	 * 换图的**可失败半笔**（`commitGraph` 与 `recompileGraphIfNeeded` 共用一条检查路径）：
	 * ① 旧附件名逐个同 slot；② 相位表对新图重建；③ 条目在场/能力核对。
	 * 全在副本上推演，失败只返回 Error、不动任何成员（旧图/旧表/旧相位原样）。
	 * ④ desc↔编译图同源核对是 commit 路径独有的前置（recompile 的图本就出自 desc）。
	 */
	struct GraphSwapPlan {
		RGL::CompiledRenderGraph graph;        ///< 通过全部检查的新编译图
		OffGraphSchedule schedule;             ///< 对新图重建的相位表
		std::vector<std::string> oldNames;     ///< 旧图附件名（slot 序）
		std::vector<vk::ImageLayout> oldLayouts;  ///< 旧布局表的副本（失败不动成员）
		std::vector<uint64_t> oldGens;         ///< 旧 RT generation 表的副本
		std::vector<std::string> newNames;     ///< 新图附件名（slot 序）
	};
	/** @param fresh 已编译的新图（commit 传入或 `graph.recompile()` 产出）；@return plan 或首条 Error */
	[[nodiscard]] std::expected<GraphSwapPlan, Error> planGraphSwap(
		RGL::CompiledRenderGraph fresh) const;

	/** 换图的**不可失败半笔**：换图 + 按名结转 + 换相位表（plan 全过后调用）。 */
	void applyGraphSwap(GraphSwapPlan&& plan);

	/**
	 * 「图与条目错配」的核对档位（drawLight → ShaderRegistry 固定全屏表、compute →
	 * ComputeRegistry；compute pass 档第一刀与 drawLight 收成**同一条**判据函数，两处调用点
	 * （ctor / 安全点重编译）不再各抄两遍——抄四遍的历史就在本文件）。
	 */
	enum class GraphEntryGapKind : uint8_t {
		drawLightEntry,     ///< drawLight pass 缺全屏管线条目
		computeEntry,       ///< compute pass 缺 ComputeEntry
		bodyOwnedDispatch,  ///< bodyOwned pass 的注册 body 未声明 ownsDispatch()==true
	};
	/** 首条错配的载体：kind 决定消息分派，state 点名出错的 pass（消息逐字钉在 entryGapMessage）。 */
	struct GraphEntryGap {
		GraphEntryGapKind kind = GraphEntryGapKind::drawLightEntry;  ///< 缺口档位（消息分派用）
		std::string state;  ///< 缺席/错配条目的 state 名（消息点名用）
	};
	/**
	 * 逐 pass 找第一枚「图与条目错配」的缺口（词表合法性归 validateRenderGraphForExecutor，
	 * 本函数只问**条目是否在场、能力是否匹配**——两问不同轴，见 ctor 内注释）。
	 * bodyOwned 档额外核 `ownsDispatch()`：判据与执行器兜底共用 `bodyOwnsDispatchFor`，
	 * 在构造期/安全点就出声，不等到帧内 dispatch 0 组（判据退化修复）。
	 * @param passes 编译图 pass 序列（首编译产物或重编译新图）
	 * @return nullopt = 全在场且能力匹配；否则首条缺口
	 */
	[[nodiscard]] std::optional<GraphEntryGap> findMissingGraphEntry(
		const std::vector<RgPassPlan>& passes) const;

	/**
	 * 单 pass 的缺口（findMissingGraphEntry 的循环体；拆出来只为认知复杂度红线，
	 * 判据一条没挪）：drawLight 查 `entryState`（空则 state），compute 查注册表 + bodyOwned。
	 * @param pass 编译图 pass
	 * @return nullopt = 本 pass 条目在场且能力匹配
	 */
	[[nodiscard]] std::optional<GraphEntryGap> missingEntryForPass(
		const RgPassPlan& pass) const;
	/**
	 * 构造期 / 安全点重编译共用的缺口消息（按 kind 穷尽分派、无 default；旧两档正文逐字不动）。
	 * 收成成员是为了能读私有的 GraphEntryGap / GraphEntryGapKind，两处调用点不再各抄一段三元式。
	 * @param gap 缺口（kind + state）
	 * @param recompile true = 重编译口径（dynamic graph: ...）；false = 构造期（Renderer: ...）
	 */
	[[nodiscard]] static std::string entryGapMessage(const GraphEntryGap& gap, bool recompile);
	/**
	 * IZB buffer 附件的图侧同步（B2-4③′ 迁入；izbPreFrame 构造/重建后调）：
	 * 注册 head/nodes 字节（同名替换 = extent 漂移的正常路径）→ 写上界对账
	 *（失败 = throw，变异现场 fail-fast）→ declareBufferProductions("light", …)
	 *（幂等 + 试编译 fail-fast；首建标脏，下个安全点重编译吃到，延迟 ≤1 帧合规）。
	 */
	void syncIzbGraphAttachments();
	/**
	 * meshlet 可见标志表附件的图侧同步（B2-4④′；setMeshletCullService 挂服务后调）：
	 * declareBufferProductions(**图首 pass**, {meshletVisibleFlags}) →
	 * declareBufferConsumptions(**首个 drawSource=opaque 的 drawMesh pass**, 同)。
	 * 🔴 生产者锚点 = 图首 pass 的理由：cull dispatch 录在帧首 prologue（所有 pass 之前），
	 * 图能表达的最强事实就是「先于一切消费者」；shadow 级 0 由 buildShadowBasePasses **无条件**
	 * 前插 = 任何图形态的 pass 0，且 shadow_meshlet.mesh.slang 不声明 binding 21（不读标志）
	 * ⟹ 同 pass 无读写 feedback。消费者锚点判据用 drawSource 而不是 pass 名：deferred 的
	 * 主 opaque 段叫 "geometry"（drawSource 仍是 "opaque"）；
	 * meshlet.mode = "switch" 档只替换主 opaque 段 ⟹ 消费者就是它。失败 = throw（装配期路径，
	 * 同 syncIzbGraphAttachments 写上界对账的 fail-fast 口径；对账缺边红在声明现场）。
	 */
	void syncMeshletGraphAttachments();
	/**
	 * pass draw 三路分发（手术 6：自 drawFrame pass 循环摘出）：drawLight 固定全屏单 group
	 *（无 push constant，条目按 pass.state 名解析）/ opaque 段 GPU culling（DGC execute 或
	 * 读回重放，能力位自动切换）/ 普通段逐 draw（segmentRange + drawOne）。
	 * @param cmd 本帧命令缓冲（录制期）
	 * @param pass 编译 pass 计划（kind/drawSource/state/colors）
	 * @param list 每帧绘制列表（calls + 段边界）
	 * @param frameSlot 本帧 slot（cull 重放 args 索引）
	 */
	void executePassDraws(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const FrameDrawList& list, uint32_t frameSlot);
	/**
	 * 图内 compute 节点的录制（compute pass 档第一刀；drawFrame pass 循环在
	 * `emitBarriers` 之后、`beginPassRendering` 之前调，录完 continue——与 blit 分支同形）。
	 * 做四件事：按 state 名取节点体 → 按 `RgPassPlan::computeDispatch` 定组数 → 注入帧上下文
	 * → `record`。三档由编译器透传的显式档位分派，**不按字段反推**：
	 *  - imageExtent：按 sizeFrom slot 的 extent 算逐轴组数（口径 = `computeDispatchGroups`，
	 *    唯一落点不在这里抄）；
	 *  - explicitGroups：直接用 `RgPassPlan::computeGroups`，sizeExtent 只是 renderExtent；
	 *  - bodyOwned：传 `{0,0,0}` 占位，组数由节点体定；`body->ownsDispatch()` 必须为 true，
	 *    否则 throw 点名 pass/state（构造期已用同一判据核过一次）。
	 * 🔴 条目缺失 = **到这里为止都不可达**（构造期与安全点重编译各核对一次，缺条目当场
	 * throw/重编译失败出声）；这里仍留一条 throw 兜底：nullptr 解引用是 UB，而 throw 点名
	 * state——「不可达」是论证不是护栏，护栏写出来比论证便宜。
	 * @param cmd 本帧命令缓冲（录制期，任何 render pass 之外）
	 * @param pass 编译 pass 计划（computeWorkgroup/computeSizeSource/computeGroups 已由编译器透传）
	 * @param list 本帧绘制列表（在 `record` 前经 `setFrameContext` 注入节点体；bodyOwned 用）
	 * @param sizeExtent 旧档 = sizeFrom 附件自己的 extent（半分辨率 RT 的 dispatch 天然跟随）；
	 *                   显式档 / bodyOwned = renderExtent（**不是** dispatch 来源）
	 * @param renderExtent 本帧渲染网格（节点体做半→全纹素换算/uv 归一化的基准；resize 后每帧变）
	 */
	void recordComputePass(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const FrameDrawList& list, vk::Extent2D sizeExtent, vk::Extent2D renderExtent) const;
	/**
	 * 簇化轴 ★1-a1ii-α：影子叠加段盲执行（executePassDraws 通用分支在 opaque 段之后
	 * 调用；口径全在调用点注释）。空向量 = 零 draw 零开销。
	 *
	 * ★0.5-b2 共面双臂：若 `meshletOverlayDepthCompareOp` 有值（coplanar = equal/ne），
	 * **loop 前** set 该比较、**loop 后**复原 `passDepthCompareOp`——状态窗口恰好盖住叠加
	 * 那几条 draw。nullopt（off/门关）= 两条 set 都不发 = 动态状态序列逐 bit 不变（A1
	 * 构造性保证）。
	 * @param passDepthCompareOp 本 pass 段首 applyDynamicState 用的深度比较（复原目标）
	 */
	void executeMeshletOverlay(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		vk::CompareOp passDepthCompareOp);
	/**
	 * picking 回读录制（Phase 10 批 10.5）：drawFrame ⑪.5 之后调用——服务未挂 =
	 * 零调用；否则 PickingService::record（object_id RT 请求像素 1-texel → staging）。
	 * @param cmd 本帧命令缓冲（录制期）
	 */
	void pickingRecord(vk::raii::CommandBuffer& cmd);
	/**
	 * 单个 mesh draw：push DrawArgs（pushDataEXT）→ bindShaders → drawMeshTasksEXT。
	 * ★M-1b：`call.drawCount > 1` 是唯一判据走 MDI 分支（此时 groupCount 被忽略，GPU 逐行
	 * 读行表里的 groupCountX，含 gcX=0 空转行）——push/bind 两条命令与逐条形态**同一个函数
	 * 同一条路**（argsSize 12B 不变 = D1 的复用块理由），只差第三条换成
	 * `drawMeshTasksIndirectEXT(buffer, call.argsOffset, call.drawCount, kMdiShadowRowStride)`
	 * （经唯一具名入口 `recordMeshTasksIndirectEXT`，参数序红线 → 其定义注释）。
	 * 🔴 本分支要求行表已落 GPU：段级 upload 在 `prepareMdiShadowRows`（pass 循环之前，
	 * 一次逐段），缺位 = 读到陈旧行 = 静默错影子，所以那里对 upload 失败**抛**（雷 3）。
	 * @param cmd 本帧命令缓冲（录制期）
	 * @param call 绘制条目（pipeline / pushData / groupCount；★M-1b + argsOffset / drawCount）
	 */
	void drawOne(vk::raii::CommandBuffer& cmd, const DrawCall& call);
	/**
	 * ★M-1b：录制期把 `list.mdiSegments` 的 CPU 行表逐段写进载体本帧槽（host memcpy+flush，
	 * 无命令流；ring×2 的写安全 = 只写 frameSlot——beginFrame 已等完本槽 fence）。
	 * 首行判空早退（门关/回落 = 零新命令 = 逐位不变构造性保证）。
	 * 🔴 fail-fast（雷 3 定案：采集期预检全数拦下后，这里任何一条不过 = 接线 bug，静默
	 * 继续 = GPU 拿陈旧行表照常画，本项目反复堵的「错了不报错只图像错」形态）：
	 *  · 段非空但服务未挂 → throw；
	 *  · MDI DrawCall 条数 ≠ 段数 → throw（行表与 draw 分家 = A5 读数会骗人）；
	 *  · 段自带 frameSlot ≠ 本帧槽 → throw（写错槽 = 踩在途帧）；
	 *  · upload 返回错误串 → throw（原样带出四道前置的名字）。
	 * @param list 每帧绘制列表（mdiSegments）
	 * @param frameSlot 本帧录制槽（drawFrame ① 取的同一个数）
	 */
	void prepareMdiShadowRows(const FrameDrawList& list, uint32_t frameSlot);
	/**
	 * 克隆管线重放（Phase 10 批 10.5 picking / 10.7 highlight 共用）：逐 opaque 段 draw
	 * 换用指定用途的克隆管线重录（不走 cull/DGC——可见性由 depth 测试保证）。
	 * @param purpose 克隆用途（picking = 整段重放；highlight = 按 objectSlot 集合过滤）
	 * @param slotFilter 空 span = 不过滤（picking）；非空 = 只重放 objectSlot ∈ 集合的
	 *   draw（判据 = highlightMatches；选中实体及其子树由 render_list 展开）
	 * @param includeTransparent true = picking 也重放透明段（P3：主相机全段身份输出——opaque 先写、
	 *   透明段按远→近后写且深度只测不写，前方透明面覆盖背景 id；隐藏组已由 render_list 挡在
	 *   calls 之外）。highlight 保持 false（高亮只针对 opaque 选择集）。
	 */
	void replayClonedPass(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		ClonePurpose purpose, std::span<const uint32_t> slotFilter,
		bool includeTransparent = false);
	/**
	 * D 批（债-35 ②）：蒙皮速度 prepass 的克隆重放。逐 opaque 段 draw，只重放
	 * `objectSkins[objectIndex].jointCount > 0` 的蒙皮实例（非动画对象**零 draw** ⟹ 逐字节不变），
	 * 用 velocitySkinned 克隆管线（含 binding 60/61 历史 buffer）。门关 = 本函数不被调用。
	 */
	void replayVelocitySkinnedPass(vk::raii::CommandBuffer& cmd, const FrameDrawList& list);
	/**
	 * ⑪.6 帧末扩展段（drawFrame 仅 hook 非空时调用；契约见 setFrameEndHook）：
	 * swapchain 任意帧末布局（直渲 = CAO / blit 变体 = TransferDst / 捕获帧 = TransferSrc）
	 * 推进到 COLOR_ATTACHMENT_OPTIMAL（含追踪表更新）→ 调 hook 叠加 UI。
	 * 图内无 swapchain 附件（纯离屏图）= 早退不调 hook。
	 * @param cmd 录制中的命令缓冲
	 * @param swapchainImage 本帧后缓冲（布局 barrier 目标）
	 * @param swapchainView 本帧后缓冲 view（hook 参数）
	 * @param swapchainExtent **后缓冲** extent（批 14.3 起不再等于渲染 extent）——imgui
	 *   的像素空间就是后缓冲像素，传渲染 extent 会让 UI 随 renderScale 一起缩。
	 */
	void emitFrameEndOverlay(vk::raii::CommandBuffer& cmd, VkImage swapchainImage,
		vk::ImageView swapchainView, vk::Extent2D swapchainExtent);
	/** 批 11.3-1d IZB 帧首段（drawFrame 调用）：收割上帧 dump + 帧计数 + 门开时
	 *  构造/重建 IzbShadow（deferred 判据 + extent 漂移重建前 waitIdle）。门关 =
	 *  仅剩一次布尔判断（izbShadow 恒空）。 */
	void izbPreFrame();
	/** 批 11.3-1d：pass 循环头部的 IZB sandwich——仅 deferred light pass
	 *  （drawLight "light"）且 izbShadow 非空时录 create+prime（深度已由 geometry
	 *  pass 写完；layout 进出同值 = 追踪表零漂移）。其余 pass 零命令。 */
	void izbLightPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const FrameDrawList& list);
	/** 批 11.6d-2 EVSSM 帧首段（drawFrame 调用，与 izbPreFrame 同位）：门开时构造
	 *  EvssmShadow（需 deferred light pass + 阴影图 RT 已在 + shadow.lua 的 mode=="evssm"）。
	 *  门关 = 一次布尔判断零分配（evssmShadow 恒空 = 逐位红线）。
	 *  ⚠️ 仅 deferred：消费点在 deferred light pass；非 deferred 图形态由 gate_lint 启动期
	 *  error（2026-10-02 从本处 warn-once 迁走），运行期早退保留。 */
	void evssmPreFrame();
	/** 批 11.6d-2：pass 循环头部 EVSSM sandwich（与 izbLightPassPre 同位）——仅
	 *  deferred light pass 录矩派生 + 7 级 mip 链（图外 compute，其余 pass 零命令）。 */
	void evssmLightPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass);
	/**
	 * I2 Phase 3b：点光 EVSSM 帧首段（与 evssmPreFrame 同位、紧跟其后）——`point_shadows`
	 * 为 evssm/hybrid、且编译图里有 `point_shadow` pass 时，领点光矩图采样槽并懒构造
	 * `PointEvssmShadow`（RT 图集/矩图 + compute shader object）。其余档 = 一次谓词判断
	 * 零分配（`pointEvssmShadow` 恒空 = 逐位红线，同 evssmShadow）。
	 */
	void pointEvssmPreFrame();
	/**
	 * P2-I I1 / I2 Phase 3b：`point_shadow` pass 前的图外工作 + 点光可见度 buffer 同步。
	 *  - 点光 EVSSM 在场且 `pass.state == "point_shadow"`：先录 `PointEvssmShadow::recordFrame`
	 *    （面深度图集 → 矩链，见其接口注释）；
	 *  - 随后（原行为）发点光可见度 SSBO 的「旧读者 → 本帧写」WAR；`light` pass 前发
	 *    「写 → 读者」RAW（light 与随后的 transparent 同读）。门关/未激活 = 零命令。
	 * @param cmd 本帧命令缓冲
	 * @param pass 当前 pass 计划
	 * @param list 本帧绘制列表（点光 face 段与 face 数据块）
	 */
	void pointShadowPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const FrameDrawList& list);
	/** 批 14.5 FSR 帧首段（与 evssmPreFrame 同位、同在其**之后**，让首帧懒构造的显存
	 *  被 `logFirstFrameMemory` 计入）。门开且图里两个输入附件齐备时构造 FsrUpscaler；
	 *  渲染网格变化 ⟹ 重建（vendor 内部共享图按 maxRenderSize 定尺寸，**时域历史全丢**）。
	 *  构造**不在这里**（在 Renderer ctor，理由见 `initFsr`）；门关 = 一次指针判空。 */
	void fsrPreFrame();
	/** 批 14.5：领 FSR 输出采样槽 + 现查三个输入附件 slot + 构造 FsrUpscaler。
	 *  Renderer ctor 在 fsrEnabled 时调用（**不懒**，理由见 `FsrUpscaler` 接口注释），
	 *  渲染网格变化后的重建也走它（重写同槽）。前置不满足即抛——见函数内注释。 */
	void initFsr();
	/**
	 * 批 14.5：pass 循环头部 FSR sandwich（与 izbLightPassPre 同位）——仅 tonemap pass
	 *  之前录一段图外 compute（vendor 内部一次录完全部 pass）。其余 pass 零命令。
	 *
	 * 本批 FSR 输出**尚无消费者**（接 tonemap 色输入是下一批），所以门开也画面逐位不变；
	 * 活性判据 = 故意申报错的 depth state，VVL 必须响（见 docs/phase14_plan.md 14.5 判据）。
	 *
	 * @param colorImage    tonemap 当前采的那张色图（taa_out / scene_hdr），SRO
	 * @param velocityImage 速度场 RT（挂点处通常还在 CAO，本函数负责转 SRO 并同步追踪表）
	 */
	void fsrTonemapPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const FrameDrawList& list);
	// S4b-3b：recordMeshletCullDispatch 已退役——剔除现在是图首 bodyOwned compute pass，
	// dispatch 由 MeshletCullBody 在 pass 循环内调用 MeshletCullService::recordDispatch 录制。
	// 图外申报 kWorkMeshletCull 同步退役（kOffGraphWorkCount 5→4），但 OffGraphSync 的四条
	// meshlet buffer/依赖边**保留**（B1b 的发射账不依赖工作项覆盖，见 offGraphEndFrame）。
	/**
	 * RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`；定义在 :offgraph）。
	 *
	 * 位置契约 = 与 `recordMeshletCullDispatch` **同相位**（帧首段、heap 已绑定、pass 循环之前、
	 * 任何 render pass 之外）——🔴 必须在 `rtgi_trace` 之前：那条 compute pass 追的就是本帧这次
	 * 构建的结果，排在它后面就是"这一帧追的是上一帧的世界"，而画面照样是满的（慢一帧的 GI 在
	 * 时域累积里会被当成合法历史，比黑屏难发现一个量级）。
	 *
	 * 门关 = `tlasRefit` 恒 nullptr ⟹ 本函数一次指针判空、**零命令零分配**（逐字照
	 * `recordMeshletCullDispatch` 的口径；四枚截图锚的前提）。
	 *
	 * @param cmd 本帧主命令缓冲（录制期）
	 * @param list 每帧绘制列表（`rtgiTlasInstances` = 本帧实例描述，由帧循环侧现扫填好）
	 * @param frameSlot 帧槽（`session.currentFrameSlot()`——实例数组与 scratch 都按它分块）
	 */
	void recordTlasUpdate(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		uint32_t frameSlot);
	/**
	 * 骨骼动画 C1：逐帧 CPU 写 position ring + `mode=eUpdate` 动态 BLAS refit（定义在 :offgraph）。
	 * 位置契约 = `recordTlasUpdate` **之前**（同帧首段、任何 render pass 之外）：
	 * 先 refit 动态 BLAS，再 build TLAS（后者的 `tlasScratchPriorToBuild` 顺带把两者排序）。
	 * 门关 = `skinnedBlas` 恒 nullptr ⟹ 一次指针判空、零命令零分配。
	 */
	void recordSkinnedBlasUpdate(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
		uint32_t frameSlot);
	// ── 批次 B1：图外工作申报面（定案与批次 → `docs/compute_调研.md` §6/§7）──────────
	/**
	 * 图外工作申报表（引擎-owned 一项 + 特性目录四项；实现在 `:offgraph`）。
	 *
	 * 它替代的是原先散在 C++ 里的两类东西：① 挂点判据（`pass.kind == drawLight &&
	 * pass.state == "light"` 这类字符串比较）；② 只活在注释里的位置契约
	 * （`recordMeshletCullDispatch` 声明上那三条硬约束）。
	 *
	 * 🔴 **新增图外录制点必须在这里挂号**：没挂号的 `offGraphEnter` 会报「未申报」，
	 * 挂号了却没录的会在帧末报「静默旁路」。
	 * S4b-1：引擎-owned 只剩 meshlet_cull，特性-owned 四项由构造参数 featureOffGraphWork
	 * 提供（含 S4b-1 归位的 rtgi_tlas_refit）；返回顺序 = 引擎项 + 特性项（= 帧末门位数组序）。
	 * @param featureWork 特性目录按序声明的四项
	 */
	static std::vector<RgOffGraphWorkDecl> offGraphWorkDecls(
		const std::vector<RgOffGraphWorkDecl>& featureWork);
	/**
	 * 图外工作开录：查位置契约（当前相位是否 = 申报相位）。
	 *
	 * 违规**只出声不改行为**（同 `layoutDrift` 的 A 档口径：护栏不改变交付路径的命令流）。
	 * 必须在门判据**之后**调用——门关 = 零命令，也就零申报。
	 * @param name 申报名（须出现在 `offGraphWorkDecls()` 里）
	 */
	void offGraphEnter(std::string_view name);
	/**
	 * 帧末覆盖对账：推进到帧末相位 + 核对「门开着 ⟺ 本帧录过」。
	 *
	 * 两个方向都要（缺一半就是摆设）：门开着没录 = 挂点被静默删掉；门关着却录了 = 破
	 * 「门关零命令」这条逐位不变红线。门位在**帧末**求值（IZB / EVSSM 首帧懒构造）。
	 *
	 * @param list 本帧的 draw list——同步边的 `izbMaskSegment` 门要**关于输入**判 shadow0 段
	 *        是否为空（读"刚才调过 `beginMaskPass` 没有"会让那条断言自证）
	 */
	void offGraphEndFrame(const FrameDrawList& list);
	/**
	 * 单条图外工作的**门位**（帧末覆盖对账的输入；B2-5 起按名字求值）。
	 *
	 * 为什么从「一个 `std::array<bool, N>` 按下标写死」改成按名字问：申报面能撤回之后，
	 * 在场项的**位序**会随插拔变，而下标形态的门位数组隐含「第 i 个门 = 第 i 条申报」——
	 * 两者一旦错位，覆盖对账就指错工作项（报「meshlet_cull 静默旁路」而真凶是别的项）。
	 * 按名字问还白送一条判据：**在册却没有门位规则 = 出声**（新增图外工作只挂号不加门位，
	 * 原先会静默不参与对账）。
	 *
	 * 🔴 三条判据都必须关于**门与输入**，不许写成「刚才 enter 过没有」——后者让断言自证。
	 * @param name 申报名
	 * @param list 本帧 draw list（IZB mask 段那道边要它；本函数不用，签名与调用点对齐）
	 * @return 门是否开着；nullopt = 这个名字没有门位规则（调用方出声）
	 */
	std::optional<bool> offGraphGateActive(std::string_view name, const FrameDrawList& list);
	/**
	 * 消费在途的 pass 开关意图（B2-5 **复合事务**；drawFrame 在 `recompileGraphIfNeeded`
	 * **之前**调，两者落在同一个安全点内）。
	 *
	 * 一笔事务做三件事，顺序是**先做可失败的**：
	 *  ① 撤 / 插 pass 本体（`withdrawPass` / `declarePass` / `redeclarePass`，各有试编译
	 *     fail-fast）——失败就整笔不生效，图与册子都不动；
	 *  ② 跟着撤 / 复挂在它上面的**图外申报**（`OffGraphWorkTable`，按锚点解析）——不可失败，
	 *     但必须在 ① 之前问锚点（pass 还在的时候才问得出它排第几）；
	 *  ③ 门位与相位表不需要在这里动：它们都是**派生件**，前者帧末按在册项现求，后者由紧随
	 *     其后的 `recompileGraphIfNeeded` 对着新图重建。
	 *
	 * 失败**内部出声**（error 日志）后继续跑下一格意图：本帧用旧图，不留半态。
	 */
	void applyPassToggles();
	/**
	 * 构造期登记 highlight 的装饰申报单（图里有 → `adoptPass`；没有 → 只留首插配方）。
	 * @param highlightPlan 装配层算好的装饰计划（纯函数产物，门关档时 applicable=false）
	 */
	void registerHighlightRecipe(const RgHighlightPlan& highlightPlan);
	/**
	 * `applyPassToggles` 的**撤出半笔**（拆出来只为认知复杂度红线，判据一条没挪）。
	 * @param passName 即将离场的 pass 名
	 * @return 空值 = 申报与 pass 都已离场；失败带 Error（此时申报已被反向补偿回原状）
	 */
	std::expected<void, Error> withdrawPassTransaction(std::string_view passName);
	/**
	 * `applyPassToggles` 的**进场半笔**（同上）。
	 * @param passName 即将进场的 pass 名
	 * @return 空值 = pass 与挂在它上面的申报都已就位
	 */
	std::expected<void, Error> restorePassTransaction(std::string_view passName);
	/** FSR 挂点要的两个图属输入（色 + 速度场）；任一解析不到时整体为 nullopt。 */
	struct FsrInputs {
		vk::Image color = {};     ///< 图属色输入（tonemap 的上游 RT）
		vk::Image velocity = {};  ///< 图属速度场输入（挂点处需转布局的那张）
	};
	/**
	 * FSR 挂点要的两个图属输入（挂点与帧末门判据**共用同一个表达式**，防两处漂）。
	 *
	 * 取不到 = 装配错（`ensureOffscreenAttachments` 在 pass 循环之前跑完，正常路径必已存在）
	 * ⟹ 不录。把它单独成函数是为了让帧末覆盖对账能问「这帧到底该不该录」，而不是把
	 * 「没录」误判成静默旁路。
	 * @return 两个 VkImage；任一解析不到 = nullopt
	 */
	std::optional<FsrInputs> fsrInputs();
	/**
	 * 申报表项数（= `offGraphWorkDecls(featureWork)` 合并后的长度 = `offGraphEndFrame` 门位数组的长度）。
	 *
	 * 三处之一改动而另两处没跟上 ⟹ 构造期 throw（不是每帧一条 error，也不是静默漏对账）。
	 */
	// S4b-3b：meshlet_cull 纳图后引擎-owned 申报归零，合并表只剩目录四项（izb/evssm/fsr/tlas）。
	static constexpr uint32_t kOffGraphWorkCount = 4;
	/**
	 * 相位表（构造期对着**编译图**建，锚点解析不到即 throw）。
	 *
	 * 编译图构造完就不再变 ⟹ 锚点与图的错配没有「运行期才知道」的理由。
	 * ⚠ B2-5 起它**会**变：安全点重编译时对着新图重建（pass 进出 ⇒ 相位 2+2i 全体挪位）。
	 * ⚠ 债-128 起「解析不到」分两档：`mayBeAbsent` 锚点命中 0 = 不 throw，该项标成
	 * 不可调度（启动期 warn 打点）；其余锚点命中 0 / 命中多个仍 throw。
	 */
	OffGraphSchedule offGraph;
	/**
	 * 图外工作**在册表**（B2-5）：规范序的申报 + 在场位。
	 *
	 * 为什么从 static 函数变成成员：`offGraphWorkDecls()` 那份静态表是「申报集编译期定死」的
	 * 载体，而 pass 能进出图之后，挂在某个 pass 上的申报必须跟着进出（否则安全点会拿旧锚点
	 * 建表，报一句「命中 0 个 pass」把「事务没做全」伪装成「装配错」）。静态表保留为
	 * **构造输入**（规范序的唯一出处），在册表是它的运行期投影。
	 */
	OffGraphWorkTable offGraphWorks;
	/**
	 * 装配期登记的「可开关 pass 名单」（B2-5）：pass 名 → 从**无到有**时用的申报单。
	 *
	 * 为什么需要第二张表：启动期装饰已把 pass 插进 desc 的，走 `adoptPass`（登记即可撤）；
	 * 而门没开、图里根本没有它的，收到 `on` 时得知道**怎么把它造出来**。两种来源共用
	 * `applyPassToggles` 这一条事务路径，差别只在"从哪张单子拿申报"。
	 */
	std::vector<RgPassDeclaration> passRecipes;
	/** 在途的开关意图（B2-5；单格 = 最后一次收单说了算，同 FrameCapturer 的 request 口径）。 */
	struct PassToggleRequest {
		std::string passName;  ///< 目标 pass 名
		bool on = true;        ///< 期望状态
	};
	std::optional<PassToggleRequest> pendingPassToggle;
	/** 最近一次事务结果（能力观测批 4，纯观测；口径见 PassToggleOutcome 注释）。 */
	std::optional<PassToggleOutcome> pendingPassToggleOutcome;
	/**
	 * 图外同步发射账（批次 B1b → `docs/compute_调研.md` §7.2）：图外模块经它**申报即发射**
	 * （barrier 参数由 usage 词表物化，模块不写 mask 字面量），帧末 `offGraphEndFrame` 对账
	 * 实发次数 vs 应发次数。
	 *
	 * 🔴 本成员从**值**改成**引用**，所有权上移到 `RenderBackEnd::sync`。理由不是
	 * 风格：装配期就要发申报的边，而本类那时还没构造 ⟹ 值成员尚不存在。与
	 * `computeRegistry` 同一条先例（那张表也是「main 先于 Renderer 构造 + Renderer 持引用」）。
	 * 只有一个实例这件事是判据的一部分：两个实例 = 帧末对账读的是另一本账。
	 */
	OffGraphSync& offGraphSync;
	/**
	 * P3b 第一半：本帧执行器实际发出的**图内存屏障**条数（`RgPassPlan::memoryBarriers`
	 * 逐条计数）。帧末 `checkAsWriteEmission` 用它判「图计划真的发了」：AS build→ray query
	 * 那条的发射权已从 `RtAssembly` 切给图/执行器，`OffGraphSync` 的发射账再也看不到它，
	 * 覆盖判据的这一半必须由执行器自己的读数供给。每帧由 `recordPassLoop` 首行清零、逐 pass 累加。
	 */
	uint32_t graphMemoryBarrierEmissions = 0;
	/** 批 9.5 补：首帧补打一次显存统计（`vma[first_frame]`）。动机 = IzbShadow /
	 *  EvssmShadow 均首帧懒构造，而 `logStartupBaseline` 在帧循环之前 ⟹ `vma[startup]`
	 *  不含这两个模块的资源（实测开/关 EVSSM 档的 startup 统计逐字节相同）。
	 *  进程内只打一次（`vmaCalculateStatistics` 遍历全分配，有开销）。 */
	void logFirstFrameMemory();
	/** 批 11.3-1d 后半：光空间 mask pass（零附件 G×G + izb_mask 态 + shadow0 段
	 *  重放，push 尾缀 gridDim；shadow0 段空 = warn-once 跳过）。 */
	void replayIzbMaskSegment(vk::raii::CommandBuffer& cmd, const FrameDrawList& list);
	/**
	 * IZB mask 重放的**单条 draw**（`replayIzbMaskSegment` 的循环体；拆出来 = 那个函数的
	 * 认知复杂度红线）。只认旧形态（8B `ShadowDrawArgs` push + 按 vertexSlot 换 mask 条目）；
	 * 12B 的簇 draw 返回 false（调用方负责出声一次）。
	 * @param cmd 命令缓冲 @param call 源 draw @param gridDim IZB 光空间网格边长
	 * @return true = 真的画了一条（计数 / 读数用）
	 */
	bool replayOneIzbMaskDraw(vk::raii::CommandBuffer& cmd, const DrawCall& call, uint32_t gridDim);
	/**
	 * 「shadow0 段里出现了非旧形态（12B 簇 draw）⟹ IZB mask 覆盖不到它」的 warn-once。
	 * 单独成函数 = 主循环的认知复杂度红线；语义见函数体注释。
	 * @param call 没被重放的那条 draw
	 */
	void warnIzbClusterSegmentOnce(const DrawCall& call);
	/**
	 * 本帧是否是 izb 的 dump 帧（`shadow.lua` 的 `izb.dump_frame`：第 N 帧起每 30 帧转一次）。
	 *
	 * 抽成一处是因为它有**两个消费者**：`izbLightPassPre`（决定要不要录 dump 拷贝）与帧末
	 * 同步对账（`izbDump` 门的启用位）。两处各写一遍表达式 = 门位算错时护栏**假阳性**，
	 * 而假阳性的护栏三个月后只会被关掉（`docs/compute_调研.md` §7.5 第 1 条）。
	 */
	bool izbDumpDue() const;
	// recreateSwapchainAndDepth（swapchain+depth 重建）已随手术 4 迁 FrameSession。
	/** ReSTIR DI 门（`rtgi.di`）：true = 每帧把 `FrameDrawList::diLightArray` 写进独立灯 buffer。
	 *  buffer 的分配/槽由装配层在门开时完成（`Resources::ensureDiLightSlot`）；本类只负责每帧
	 *  update。门关 = `writeSceneStaging` 完全不碰 DI 状态。 */
	bool rtgiDi = false;
	/** 门开时首帧 DI 灯表日志只打一次（容量/槽在 `ensureDiLightSlot` 打，count 在这里打）。 */
	bool diLightsLogged = false;
	RGL::DeviceContext& vkDevice;  // 设备层引用（队列 / 命令池 / fence 等待 / 能力探测）
	RGL::Swapchain* swapchain;      // 交换链层（main 持有，析构序在 Renderer 之后）
	RGL::Resources* resources;      // 资源层（main 持有，析构序在 Renderer 之后）
	RGL::SceneDataService* sceneData;  // scene data 服务（main 持有，架构债务续账步骤 1 拆自内核）
	RGL::Environment* env;  // 环境服务（main 持有，架构债务续账步骤 3 拆自内核；ecs 经访问器读）
	RGL::RenderTargetCache* rtCache;  // offscreen RT 缓存（main 持有，架构债务续账步骤 2 拆自内核）
	// 管线表（Phase 4 批次 2：迁出至 ShaderRegistry，零 entt；main 先于 Renderer 构造并持引用，
	// 析构序 Renderer 先于 registry 安全）
	RGL::ShaderRegistry& registry;
	// compute 条注册表（compute pass 档第一刀）：图定节点位置、节点体在这里按 state 名取
	// （ComputePassBody::record）。同 registry 的生命周期契约：main 先于 Renderer 构造、
	// 持引用；构造期 + 安全点重编译核对「图里有 compute pass 而表内无条目」= 装配错出声。
	RGL::ComputeRegistry& computeRegistry;
	// Phase 6：编译渲染图（构造传入，main 启动期 compileRenderGraph 产出）
	// B2-4③′（D5 第一刀）起它不再是「之后不变」：安全点重编译成功后被整体替换，
	// 逐 slot 跨帧表按名结转（FrameCapturer/PickingService 持本成员引用——替换是
	// **原地赋值**不换对象地址，引用恒有效）。
	RGL::CompiledRenderGraph renderGraph;
	// B2-4③′：脏驱动的图派生件（desc 真相源 + 脏位 + 重编译计数；声明在 renderGraph
	// 之后 = 初始化列表顺序，构造只吃 desc 不碰 renderGraph）。
	RGL::DynamicRenderGraph graph;
	// Phase 7b：GPU culling 子系统（main 持有，构造序先于 Renderer → 析构序其后安全）；
	// Phase 10 批次 0 手术 3：④c 提交时序 + opaque 段双路 + 对账全迁 CullDriver
	//（本类构造期以 main 传入的裸指针建 driver；inactive = 全路径不碰 culling 语义不变）
	RGL::CullDriver cullDriver;
	// attachment 真实布局追踪（按图 slot 索引，跨帧持久）：帧首 barrier 的 oldLayout
	// 来源（plan.oldLayoutDiscard=false 者用本值；swapchain/depth 走帧首丢弃规则
	// 不查询）；录制期随每条物化 barrier 更新为 plan.newLayout。
	//（Phase 4 前 DIAG RGL_OFFSCREEN 的 offscreenLayout 单变量泛化为逐 slot 表）
	std::vector<vk::ImageLayout> attachmentLayouts;
	/**
	 * 图外编舞用的**永久布局转换**原子原语：发一条 `pipelineBarrier2` + 写
	 * `attachmentLayouts[slot]` + 返回实际写入的布局，三者由同一个局部量产出、不可分割。
	 *
	 * 为什么必须是**一个**函数而不是「调用方自己发 barrier 再自己写表」：barrier 的
	 * `newLayout` 与写进表的值一旦是两个独立字面量，表就可能与真实布局脱钩，而**读表的护栏
	 * 随之退化成同义反复**（恒真）。velocity 那条护栏在批 14.4b 之前就是这个形态，镜像探针
	 * 实测恒假 → 见 `fsrTonemapPassPre` 的注释。
	 *
	 * 语义细则（改动前逐条读）：
	 * - **同布局早退**：`attachmentLayouts[slot] == newLayout` 时一条命令都不发、直接返回该
	 *   布局。⚠ 这条判据**不许改宽也不许改窄**——它决定「是否发 barrier」，而 barrier 除了
	 *   布局转换还建执行依赖；放宽 = 少一条同步（UB），改窄 = 每帧多发转换。
	 * - `oldLayout` 取转换前的 `attachmentLayouts[slot]`。
	 *
	 * 适用边界（本原语**只**服务永久转换）：
	 * - 永久转换 = 转换后一直保持、下帧的 barrier 该拿它当 `oldLayout` ⟹ **必须写表**。
	 * - **临时 sandwich 一律不得用它**：IZB 的深度 sandwich（`DSO → SRO → compute → 还原
	 *   DSO`）靠的正是「**不写表** + 返回值与表对账」——一旦它改成写表，表就自洽 ⟹ 那条
	 *   漂移护栏永远为真 = 假护栏。它的写法见 `rgl/izb_shadow_impl.cppm` 的 `recordFrame`。
	 * - 目前**只有一个用户**（FSR 的 velocity 转换）。第二个用户出现时再议要不要推广，
	 *   **不要**顺手把 IZB 接上（见上一条）。
	 *
	 * @param cmd       录制中的命令缓冲
	 * @param slot      图附件 slot（`attachmentLayouts` 的下标）
	 * @param image     该附件的 VkImage（表只记布局、不持句柄，故须由调用方给）
	 * @param newLayout 目标布局（永久转换的落点）
	 * @param aspect    subresourceRange 的 aspect（图属附件均为单 mip 单层）
	 * @return 实际写入表与 barrier 的那个布局（同布局早退时 = 原值）
	 */
	vk::ImageLayout transitionAndTrack(vk::raii::CommandBuffer& cmd, size_t slot,
		vk::Image image, vk::ImageLayout newLayout, vk::ImageAspectFlags aspect,
		vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
		vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess);
	// 批 12.6 T4：RT generation 的**跨帧**快照（按图 slot 索引，与 attachmentLayouts 同
	// 生命周期）。⚠ **必须是成员，不能是 ensureOffscreenAttachments 的局部量**：局部量每帧
	// 归零，而 RT 首建即 generation=1（`ensure` 的早退只挡「尺寸/格式没变」，首建必走
	// generation+1），于是 `generation != 0` **恒真** ⟹ 每帧把每个 offscreen 附件的追踪布局
	// 抹成 eUndefined = 每帧声明「内容可丢弃」。本帧先写后读的 RT 无感（那正是帧首丢弃的
	// 语义），但**跨帧历史会在被读到之前销毁**——批 12.6 T4 实测：taa_hist 每帧
	// `Undefined -> ShaderReadOnlyOptimal`，TAA 历史恒黑、时域滤波名存实亡。
	std::vector<uint64_t> rtGenerations;
	// 帧内捕获（Phase 10 批次 0 手术 2）：请求状态 + 回读缓冲 + record/collect 三步曲
	// 全迁 RGL::FrameCapturer（frame_capture 模块，构造期自图定位 swapchain slot）。
	// 声明位置 = 原 capture 成员块（attachmentLayouts 之后、stateKit 之前），
	// ctor 初始化列表顺序与之对应（-Wreorder 同步）。
	RGL::FrameCapturer capturer;
	// 帧末扩展段 hook（Phase 10 批 10.1，setFrameEndHook 装配；空 = drawFrame 零调用。
	// 不列 ctor 初始化列表——默认空 std::function，无初始化顺序约束）
	std::function<bool(vk::raii::CommandBuffer&, vk::Extent2D, vk::ImageView)> frameEndHook;
	// picking 服务（Phase 10 批 10.5，setPickingService 装配；nullptr = 零开销）。
	// 非空 = 执行器 picking pass 走克隆管线重放 + 帧末 record + submit 后 collect。
	PickingService* pickingService = nullptr;
	// 簇化轴 ★0.5-b2：共面双臂的叠加段深度比较覆写（setMeshletOverlayDepthCompareOp 装配；
	// nullopt = 默认 = coplanar off/门关 = executeMeshletOverlay 零 set = 动态状态序列
	// 逐 bit 不变，A1 判据的构造性保证）。
	std::optional<vk::CompareOp> meshletOverlayDepthCompareOp;
	// 簇化轴 ★1-a2-i：逐簇视锥剔除服务（setMeshletCullService 装配；**门关 = 恒 nullptr，
	// 帧首零命令逐位不变**，同 pickingService 的「装配后挂裸指针」惯例）。所有权在装配层
	// （main 的 unique_ptr，声明序在 backEnd 之前 = 析构序在其后，AGENTS 生命周期红线）。
	MeshletCullService* meshletCull = nullptr;
	// 簇化轴 ★M-1b：真 MDI 行表载体（setMeshletShadowArgsService 装配；裸指针，所有权在
	// 装配层 meshletAssembly，声明序先于本类 = 长寿契约同族）。⚠ 非生效档判据（出厂态也
	// 挂得上）；生效判据唯一 = FrameDrawList::mdiSegments 非空（prepareMdiShadowRows 首行）。
	MeshletShadowArgsService* mdiShadowArgs = nullptr;
	// RTGI 逐帧 refit 的装配表（setTlasRefitService 装配；**门关 = 恒 nullptr，帧首零命令零分配**，
	// 同 meshletCull 的「装配后挂裸指针」惯例）。所有权在装配层（main 的 `RtAssembly rtAssembly`，
	// 声明序在 backEnd 之前 = 析构序在其后，AGENTS 生命周期红线：它持有 TLAS 句柄，而描述符里
	// 烘着它的设备地址，比 Renderer 先毁 = 帧循环读到已销毁的 AS）。
	RtAssembly* tlasRefit = nullptr;
	// 骨骼动画 C1：动态 BLAS 的同一枚装配表（setSkinnedBlasService 装配；Nullable = 门关 =
	// 帧首零命令）。与 tlasRefit 分开持指针是为了让 OffGraphSync 的 skinnedBlas 门有独立的
	// 在场判据，而不是「refit 开着但本帧没有蒙皮实例」时也假报应发 barrier。
	RtAssembly* skinnedBlas = nullptr;
	/** C1：首帧一次性打动态 BLAS 的发射账读数（只读诊断位，不参与任何门判定）。 */
	bool skinnedBlasFirstLogged = false;
	// edS3：depth clip enable 动态状态能力门 + 四段 RenderState 值集合 + 状态名解析
	//（Phase 10 批次 0 手术 1：状态表迁出至 StateKit——pass.state 词表与状态值的唯一
	// 持有者；Phase 10 阴影新增状态集中改该模块一处）
	RGL::StateKit stateKit;
	// 帧生命周期会话（Phase 10 批次 0 手术 4：①②③/⑬⑭⑮ + 四套同步对象 + 每帧命令
	// 缓冲 + swapchain/depth 重建迁 FrameSession；本类录制期经 commandBuffer()/
	// currentInFlightFence()/currentFrameSlot()/imageIndex() 消费）。声明序在 stateKit 后
	// （ctor 初始化列表同序：session 依赖 vkDevice/swapchain/resources，均在更前）。
	RGL::FrameSession session;
	const vk::raii::CommandPool& graphicsCommandPool;  // 图形命令池（DeviceContext 持有，金丝雀录制路径用）
	// Phase 7 D1 / Phase 8 批次 ①泛化：drawLight pass 的 state 名 → 固定全屏管线条目下标
	//（词表 = pass_vocabulary kFullscreenPassStates，构造期从 registry 取；
	// 图含对应 state 的 drawLight pass 而表内无条目 = 配置错误，构造期抛）
	std::map<std::string, uint32_t> fullscreenPipelineIdx;
	// descriptor heap 的 GPU 地址（VmaDescriptorHeap 管理的"描述符槽位数组"，
	// 对齐细节见 VmaBuffer.cppm）
	vk::DeviceAddress heapAddress = 0;
	// 批 11.3-1d：FTIZB 硬阴影 IZB 数据层（门 = shadowFormPlan().consumeIzbMask 且图含
	// drawLight "light" pass；**门关 = 恒 nullptr，零分配零命令逐位不变**，
	// git:docs/archive/hfts_izb_plan.md）。extent 变化重建（重建前 waitIdle，同 RT 缓存规则）。
	std::unique_ptr<RGL::IzbShadow> izbShadow;
	// 批 11.6d-2：EVSSM 矩图数据层（门 = shadowFormPlan().buildEvssmMoments 且 deferred；
	// **门关 = 恒 nullptr，零分配零命令逐位不变**，同 izbShadow）。
	std::unique_ptr<RGL::EvssmShadow> evssmShadow;
	// I2 Phase 3b：点光 EVSSM 矩链（门 = point_shadows 的 evssm/hybrid 且图里有 point_shadow
	// pass；**门关 = 恒 nullptr，零分配零命令逐位不变**，同 evssmShadow）。与方向光那条**分开**
	// 持有：两条链的构造门正交、资源也各一套（点光图集/矩图在自己名下）。
	std::unique_ptr<RGL::PointEvssmShadow> pointEvssmShadow;
	// 批 14.5：FSR 3.1.4 upscaler（门 = runtime.fsr_upscaler 且 velocity 真的进了图；
	// **门关 = 恒 nullptr，零构造零命令逐位不变**，同 izbShadow / evssmShadow）。
	std::unique_ptr<RGL::FsrUpscaler> fsr;
	bool fsrEnabled = false;   ///< 装配层传入的门（已含 velocity 齐备判据）
	bool fsrTemporal = false;  ///< 批 14.5：false = 每帧 reset（纯空间上采样，口径见 configs/runtime.lua）
	int32_t fsrColorSlot = -1;    ///< FSR 色输入附件 slot（ao_applied → taa_out → scene_hdr）
	bool fsrColorBaseSpace = false;  ///< 色输入是否已在**基空间**（= 选中的是 `taa_out`）；
	                                 ///< 申报给 FSR 的内容位移必须由它推导，见 `initFsr`
	int32_t fsrVelocitySlot = -1; ///< 速度场附件 slot（`transitionAndTrack` 的转换对象；布局
	                              ///< 护栏**不读**它——理由见 `fsrTonemapPassPre` 的 ② 注释）
	bool fsrDispatchedOnce = false;  ///< 首帧之后不再 reset（时域历史已建立）
	int32_t fsrDepthSlot = -1;   ///< 深度附件 slot（布局护栏；**不用 depthAttSlot**——
	                             ///< 那个只在 IZB 门开时由 izbPreFrame 填，FSR 不依赖 IZB）
	uint32_t izbFrameNo = 0;   ///< 帧计数（shadow.lua 的 izb.dump_frame 比对，1 起）
	bool izbMaskSegmentWarned = false;  ///< shadow0 段空 warn-once（mask 依赖投影体）
	/// shadow0 段含簇 draw（12B push）warn-once：IZB mask 重放只覆盖旧形态，簇段被跳过（不静默）
	bool izbClusterSegWarned = false;
	bool memStatsLogged = false;        ///< 显存基线只打一次（首帧懒建资源入账用）
	int32_t depthAttSlot = -1; ///< 图内 depth 附件 slot（IZB sandwich 读布局追踪表用）

	// scene data staging ring（Phase 5 批次 2，见 createSceneStaging；slot 数 =
	// FrameSession::kFramesInFlight，与帧 slot 一一对应）
	std::array<RGL::VmaBuffer, FrameSession::kFramesInFlight> sceneStaging;
	// P2-I I1：前向灯数组 staging ring（容量 = Resources::forwardLightBytes；每帧槽一份，
	// device buffer 写入 = recordFixedDataPath 的 vkCmdCopyBuffer）。
	std::array<RGL::VmaBuffer, FrameSession::kFramesInFlight> forwardLightStaging;
	// DI 灯 staging ring（门 rtgi.di 开才分配；每帧槽一份 ⟹ CPU 写本帧槽时上一帧 GPU
	// 读的还是另一份。device buffer 的写入 = recordFixedDataPath 的 vkCmdCopyBuffer）。
	std::array<RGL::VmaBuffer, FrameSession::kFramesInFlight> diLightStaging;
	// D 批：上一帧历史 staging ring（门 velocity.object_motion 开才分配；每帧槽一份）。
	// device buffer 由 Resources 持有，本类只持裸指针门 velocityHistory（见 setVelocityHistoryService）。
	std::array<RGL::VmaBuffer, FrameSession::kFramesInFlight> velocityHistoryStaging;
	RGL::Resources* velocityHistory = nullptr;  ///< 门关 = 恒 nullptr（零命令零分配判据）
	// 双缓冲游标 / 帧计数 / noPresent / 四套同步对象 / 每帧命令缓冲（原
	// MAX_FRAMES_IN_FLIGHT/currentFrame/frameCount/noPresent/graphicsQueue/
	// imageAvailableSemaphores/renderFinishedSemaphores/inFlightFences/presentFences/
	// commandBuffers）已随手术 4 迁 FrameSession 私有成员。
};

}  // namespace RGL
