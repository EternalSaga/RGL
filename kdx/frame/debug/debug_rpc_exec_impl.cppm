module;
module debug_rpc_exec:impl;
import kdxentt;
import kdxfmt;
import kdxxjson;

import debug_rpc_exec;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import debug_rpc;   // RpcProvider / RpcRequest / RpcResponder（纯值类型）
import kdxstd;
import kdxlogger;
import ecs;          // ConfigReloadHook（帧边界挂点，同 10.3/10.4 组合追加）
import param_pages;  // buildDebugParamPages（/state、/param 复用面板参数页）
import param_registry;   // ParamPage / DebugPanelState（页结构 + 材质选择器）
import camera;       // Camera ctx（/camera 写、/state 读）
import debug_rpc_burst;  // /shotburst 协议判据（形状解析 + 锚点裁决，kdxbase 层纯逻辑）
import debug_rpc_shape;   // 批 2：请求形状校验（消费 rpc_schema.lua 生成表）
import debug_rpc_claim;   // 认领阶段（方法词表 + 查表 + 形状闸），自分发宿主拆出（行数红线）
import camera_rpc;  // 相机姿态编码（rpcCameraPoseJson）+ 中性 CameraRpcService 服务契约（/camera 语义归 shader_playground）
import debug_rpc_payload;  // B2-5：应答形状闸 + 参数页↔JSON 编解码（拆出去顶的是文件行数红线）
import debug_rpc_capabilities;  // 能力观测批 1：capabilities 段拼装 + 批 3 失败类别→状态码（纯函数，判据在 tests/）
                           //   + 批 2：fsr 段拼装（申报侧 × 生效侧事实 + 阶段 5 五枚旋钮，同一纯函数模块）
import debug_rpc_decorate;     // 能力观测批 4：/decorate 探针（词表 + 分类 + 会话 + 结算全在这一家）
import debug_rpc_graph;         // /graph 只读面的 JSON 投影 + 写操作结果正文（纯逻辑，零设备）
import debug_rpc_graph_rest;    // S5b-4：REST 写请求收单 + 在途表 + 状态码结算（纯逻辑，零设备）
import debug_rpc_graph_codec;   // RgRestKind（收单分类；接口不 re-export 兄弟模块，显式 import）
import render_graph_editor_service;  // registry ctx 里 shared_ptr 持有的图编辑服务（本文件只取 raw 指针）
import scene_context;    // 能力观测批 2：SceneEnv 的 FSR 申报侧两枚 + 抖动生效值
import frame_draw_list;  // 债-134：/state 的透明段条数 = segmentSpan("transparent", …)（段口径单源）
import rpc_schema_generated;  // 路由表（分发的唯一来源；真相源 = kdx/rpc_schema.lua）
import asset_table;  // AssetTable（参数页构建）
import vk_renderer;  // Renderer（/shot 帧捕获 + writeCapturePng 宿主）
import kdxvk;         // 能力观测批 1：capabilities 段入参 vk::Extent2D（渲染网格基准，与执行器同口径）
import vk_swapchain;  // B2-4③′：/resize 经 Renderer::getSwapchainRef 调 requestHeadlessExtent
import capture_sink;    // writeCapturePng（/shot 与 /shotburst 的截图落盘出口）
import runtime_config;  // RuntimeConfig（/decorate 探针的配置门读数）
import debug_rpc_readback;  // /readback 会话 + 跨帧两步（拆出 = 分发宿主的行数红线）
import debug_rpc_sim;       // T1b-2b：/sim/schedule 只读投影（拆出 = 分发宿主的职责缝）
import debug_rpc_gt_direct;  // /gt-direct 会话 + 帧边界执行（读 /readback 缓存，渲染线程跑 RT）
import rt_gt;                // GtDirectService（registry ctx 的非拥有服务指针）

namespace Knodax {

namespace {

/**
 * RPC 装配态（makeSceneRpcProvider 内部；apply/settle/shutdown 闭包经 `shared_ptr` 共享，
 * 跨帧持有 = /shot 的响应句柄）。生命周期 = provider（场景世界）活多久它活多久。
 */
struct RpcWiring {
	/** @param rg 场景 registry（相机/面板态 + ConfigReloadHook 所在 ctx）
	 *  @param assetTable 资产表（材质写通道）
	 *  @param rendererRef 渲染器（帧捕获）
	 *  @param runtimeRef runtime.lua 生效值（/decorate 的配置门读数，只读） */
	RpcWiring(entt::registry& rg, AssetTable& assetTable, Renderer& rendererRef,
		const RuntimeConfig& runtimeRef)
		: registry(rg), assets(assetTable), renderer(rendererRef), runtime(runtimeRef) {}

	entt::registry& registry;
	AssetTable& assets;
	Renderer& renderer;
	const RuntimeConfig& runtime;  // /decorate 探针的配置门（aa / velocityField / ssr.enabled）
	std::optional<RpcResponder> pendingShot;  // 在途 /shot（跨帧响应句柄）
	// ── /readback：同帧原始多附件回读（与 /shot、/shotburst 三方互斥）──
	ReadbackSession readback;  // 会话状态本体在 debug_rpc_readback（寿命 = 收单→帧边界结算）
	// ── /gt-direct：读上一次 /readback 缓存，在帧边界跑逐像素 GT（HTTP 线程不碰 Vulkan）──
	GtDirectSession gtDirect;  // 会话状态本体在 debug_rpc_gt_direct
	// ── /shotburst（批 12.6 T4）：连续 N 帧一次性采集 ──
	// 为什么必须有它：`/shot` 是「帧首收单、本帧回读」，两次 HTTP 之间引擎自由跑帧，
	// 跨了几帧**看墙钟时序** ⟹ 时域差分（相邻帧差）测的其实是随机相位窗，不可复现。
	// 突发端点把「下一张」的请求挂在**帧首结算钩子里**（该钩子先于 drawFrame），于是
	// 采集落在连续的第 N、N+1、N+2… 帧上，连续性由帧循环保证，与 HTTP 时序无关。
	std::optional<RpcResponder> pendingBurst;  ///< 在途 /shotburst（与 pendingShot 互斥）
	std::string burstDir;                      ///< 输出目录（相对 CWD）
	std::string burstPrefix = "burst_";        ///< 文件名前缀
	int burstGbuf = -1;                        ///< 回读源（-1 = swapchain 后缓冲）
	std::string burstAttachment;               ///< 具名附件回读（非空 = 覆盖 burstGbuf；temporal-motion 的 taa_out alpha 掩膜连拍）
	uint32_t burstRemaining = 0;               ///< 还差几张（0 = 本批已交齐）
	uint32_t burstIndex = 0;                   ///< 下一张的序号（文件名后缀）
	std::vector<std::string> burstFiles;       ///< 已写盘的绝对路径（完成时在应答里回显）
	// ── 债-89：连拍锚 = 绝对帧号（`start_frame`）──
	uint32_t burstStartFrame = 0;              ///< >0 = 锚点未到（帧首钩子里等帧边界；0 = 无锚/已触发）
	uint32_t burstActualStart = 0;             ///< 首张实际落帧（应答回显；首张写盘时记 = 跳帧时也是真相）
	std::string pendingShotFile;              // 期望 PNG 相对路径（gbuf 通道路径由写盘方定）
	uint32_t shotSeq = 0;                     // 缺省文件名序号（screenshots/rpc_<N>.png）
	uint32_t frame = 0;                       // 帧计数（/state 与根路由回显，纯观测）
	// ── /decorate 动态能力探针（能力观测批 4）：会话状态本体在 debug_rpc_decorate ──
	// 改图走 Renderer 既有复合事务（安全点执行），收单在帧边界、结果要下一帧才读得到；
	// 探针**不新开一条写图路径**（谁申请不等于谁执行在运行期的形态）。
	DecorateSession decorate;
	// ── /graph REST 写面（S5b-4）：跨帧在途表（ticket → 句柄 + preview 状态码策略）──
	RgRestWaiters pendingGraphEdits;
};

/**
 * registry ctx 里的图编辑服务（`wireGraphEditorService` 用 `shared_ptr` 持有并 emplace）。
 * 只取 raw 指针：再复制一份 `shared_ptr` 就是第二所有权，而本接线既不延长服务寿命也不负责
 * 停机（装配 / drain 钩子持有它，main_impl 管停机与 cancelPending）。
 * @return nullptr = 没装配（门全关；rpc 门开时应已构造，缺位按 503 出声）
 */
RgGraphEditorService* graphService(RpcWiring& w) {
	auto* holder = w.registry.ctx().find<std::shared_ptr<RgGraphEditorService>>();
	return holder ? holder->get() : nullptr;
}

/**
 * `/state` 的相机姿态段：优先走 registry ctx 里已装配的 `CameraRpcService::snapshot()`
 * （= 当前相机所有者子系统的原生快照，未声明 shader_playground 时回落同编码的
 * `rpcCameraPoseJson(Camera)`）。两路共用 `rpcCameraPoseJson` 这一份编码，字段形状不变。
 * @param w 装配态
 * @return 相机姿态 JSON（`camera` 段）
 */
nlohmann::json rpcCameraSnapshotJson(RpcWiring& w) {
	if (const auto* service = w.registry.ctx().find<CameraRpcService>();
		service != nullptr && service->snapshot)
		return service->snapshot();
	return rpcCameraPoseJson(w.registry.ctx().get<Camera>());
}

/**
 * POST /camera：查 registry ctx 的 `CameraRpcService`。缺服务（未声明/未装配
 * shader_playground）= 明确 409 + 原因（不静默写通用 Camera）；有服务则把命令体交给
 * 当前相机所有者子系统（shader_playground 的命令语义在 subsystem_playground；CameraRpcService
 * 存在但相机归其它编辑器拥有时由 apply 内部再按所有权明确拒绝）。
 * @param w 装配态
 * @param body 请求体对象（已过形状校验）
 * @return 套用回显或明确拒绝
 */
RpcOutcome rpcHandleCameraRoute(RpcWiring& w, const nlohmann::json& body) {
	const auto* service = w.registry.ctx().find<CameraRpcService>();
	if (service == nullptr || !service->apply)
		return rpcFail(409, "camera command unavailable: shader_playground is not active");
	return service->apply(w.frame, body);
}

/**
 * 阶段 5：`/state fsr.tunables` 的生效值来源 = registry ctx 的 `FsrTunablesLive` 活值载体
 * （装配层唯一实例；`UpscaleOwnRuntime` 每帧现取同一份）。ctx 缺失 = 装配漂移，回落
 * `FsrTuning{}` 默认（不崩、不读第二份配置副本）。
 * @param registry 场景 registry（活值载体 ctx 落点）
 * @return 当前生效五枚旋钮
 */
FsrTuning fsrTunablesLiveValue(entt::registry& registry) {
	const auto* live = registry.ctx().find<std::shared_ptr<FsrTunablesLive>>();
	return (live && *live) ? (*live)->value : FsrTuning{};
}

/** GET /state：相机姿态 + 全部参数页（label 发现面，/param 按 label 寻址）。 */
RpcOutcome rpcHandleState(RpcWiring& w) {
	auto pages = buildDebugParamPages(w.registry, w.assets);
	nlohmann::json pageList = nlohmann::json::array();
	for (const auto& page : pages)
		pageList.push_back({{"name", page.name}, {"entries", rpcEntriesJson(page)}});
	// render 段（批 14.3，判据③「口径显式记录」）：三个 extent 并出 + 生效倍率。
	// 为什么必须在这里出声：像素类判据（imgqa / 闭式解探针）读的是**后缓冲**截图，而
	// renderScale≠1 时画面是内部网格放大来的。判据若不知道自己看的是哪档，就会把
	// "0.5 档变软"误读成"抗锯齿回归"。三个值都给，工具不必再猜换算。
	const auto& we = w.registry.ctx().get<WindowExtent>();
	const auto& re = w.registry.ctx().get<RenderExtent>();
	const auto graph = w.renderer.graphStatus();  // B2-5 图段快照（取一次，别每字段现取）
	// 透明段条数（债-134 的先决读数口）。口径**不在此重算**：吃 `segmentSpan("transparent", …)`
	// = 执行器画那一段时用的同一个 span，所以「RPC 报的条数」与「透明 pass 真录的 draw 数」
	// 结构上不可能各说各话（写成 `calls.size() − transparentStart` 就是第二份口径，会漂）。
	// ⚠ 读数时刻 = 上一次帧边界 drain 时 ctx 里那份 FrameDrawList，即**上一帧**的段：
	//   本端点的 poll 挂在 ConfigReloadHook（system 链**之前**），而 renderListSystem 在链里。
	//   ⟹ 第 1 次 drain（frame==1）读到的是装配期 emplace 的默认空列表，恒 0，
	//   **不是**「场景没有透明图元」。消费方（`imgqa blend-lit`）据此要求 frame ≥ 2。
	const auto transparentSpan = segmentSpan("transparent", w.registry.ctx().get<FrameDrawList>());
	// ⚠ **`render` 的值必须显式写成 `nlohmann::json{...}`**，不能只写 `{...}`。
	//   踩过的坑（批 14.3 引入、本批发现）：写成 `{{"render", {...}}}` 时该元素是
	//   「单元素数组」而不是 `{"key", value}` 二元对，而 nlohmann 的 initializer-list
	//   构造要求**每个**元素都是二元对 ⟹ 只要有一个不是，**整个 `/state` 退化成数组**。
	//   后果：`Engine::paramValue` 的 `out.at("pages")` 抛
	//   `type_error.304 cannot use at() with array` ⟹ `temporal-flicker` 与
	//   `temporal-motion`（含 `temporal-tail` 族）整台仪器起不来。那条异常**是**响亮的
	//   （实测 `imgqa temporal-flicker` 退出码 1），坏在**指错人**——它说"调用侧用了错的
	//   API"，而真因在服务端少一层花括号。形状守卫见 `rpcOk`。
	return rpcOk({{"ok", true},
		{"frame", w.frame},
		{"camera", rpcCameraSnapshotJson(w)},
		{"pages", std::move(pageList)},
		{"render", nlohmann::json{
			{"windowWidth", we.width},
			{"windowHeight", we.height},
			{"renderWidth", re.width},
			{"renderHeight", re.height},
			{"scale", w.renderer.getSwapchainRef().getRenderScale()},
			// 段条数走 span 的 size（口径见上方 transparentSpan 的注释：与执行器同源）
			{"transparentDraws", static_cast<uint32_t>(transparentSpan.size())},
		}},
		// B2-5 图段（判据「开关真的发生了」的**唯一**观测面）：为什么不能只看截图——
		// highlight 在无选中时零 draw，画面本来就不该变，于是「图变了没有」必须从别处读。
		// passes = desc 里的 pass 数（插拔的直接读数）；recompiles / lastRecompileUs =
		// 代价读数（逐帧 = 测试模态不是 SLA 这条裁决靠它）；dynamicPasses = 在册可开关的。
		{"graph", nlohmann::json{
			{"passes", graph.passCount},
			{"presentPasses", graph.presentPasses},
			{"dynamicPasses", graph.dynamicPasses},
			{"recompiles", graph.recompiles},
			{"lastRecompileUs", static_cast<double>(graph.lastRecompileNs) / 1000.0},
		}},
		// 能力段（能力观测批 1，git:docs/archive/能力观测_plan.md §3.2）：内容**一律从编译产物现算**，
		// 与上面的 graph 段是两个口径（graph = 声明侧既有读数；capabilities = 这一帧实际
		// 在画什么 + 每张图属 RT 建没建）。拼装是纯函数（判据 = tests/test_rpc_capabilities），
		// 这里只做取数：编译图 + 脏位来源 + 逐附件问缓存（名单来自图，缓存只被问，§3.3）。
		{"capabilities", rpcCapabilitiesJson(
			w.renderer.dynamicGraphRef(), w.renderer.getRenderGraphRef(),
			[&w](std::string_view name) { return w.renderer.getRtCacheRef().isBuilt(name); },
			vk::Extent2D { re.width, re.height },
			w.renderer.getSwapchainRef().getExtent(), w.frame)},
		// FSR 段（能力观测批 2）：`upscale` 节点在图里，但 context/时域/抖动是节点体与装配
		// 事实（不在编译图声明里）⟹ 判据吃兄弟段。申报侧两枚 = SceneEnv（装配期回填的配置
		// 原值），生效侧六枚 = Renderer / FsrUpscaler 现状（context 建没建、时域跑没跑、
		// vendor 实收尺寸）。
		// 抖动接线（jitterWired / jitterPhase）也是生效侧：SceneEnv 里那两枚就是
		// wireFsrJitter 按 fsrUsable 裁决后的值（申报值 = 配置键，今天无消费者，不报）。
		{"fsr", rpcFsrJson(RgFsrFacts {
			.gateOpen = w.registry.ctx().get<SceneEnv>().fsrGateOpen,
			.usable = w.renderer.fsrUsable(),
			.renderWidth = w.renderer.fsrRenderExtent().width,
			.renderHeight = w.renderer.fsrRenderExtent().height,
			.upscaleWidth = w.renderer.fsrUpscaleExtent().width,
			.upscaleHeight = w.renderer.fsrUpscaleExtent().height,
			.temporalEffective = w.renderer.fsrTemporalEffective(),
			.temporalConfig = w.registry.ctx().get<SceneEnv>().fsrTemporalConfig,
			.jitterWired = w.registry.ctx().get<SceneEnv>().fsrJitter,
			.jitterPhase = w.registry.ctx().get<SceneEnv>().fsrJitterPeriod,
			// 阶段 5：五枚运行期旋钮生效值 = ctx 活值载体（与 UpscaleOwnRuntime 每帧消费同一份）
			.tunables = fsrTunablesLiveValue(w.registry),
		})}});
}

/**
 * POST /param：`{label, value, page?, material?}`。
 * `material` = 先写 `DebugPanelState.materialSel` 再重建页 → 该次写入作用于目标材质
 * （材质页/选中页共用 `appendMaterialControls`，与面板手选等价）。
 *
 * 批 2 换血：四个字段的名字/必填/类型在能力表里（`value` 的**类型**不在——它随目标条目的
 * kind 而异，判据本体在 `rpcWriteParamPage`，那里才知道 label 是滑杆还是颜色）。
 * @param w 装配态
 * @param body 请求体对象（已过形状校验）
 * @return 写入回显；label 未知 → 404
 */
RpcOutcome rpcHandleParam(RpcWiring& w, const nlohmann::json& body) {
	const std::string label = body.at(rpc_field::param::label).get<std::string>();
	if (body.contains(rpc_field::param::material))
		w.registry.ctx().get<DebugPanelState>().materialSel =
			static_cast<uint32_t>(std::max(0, body.at(rpc_field::param::material).get<int>()));
	const auto& value = body.at(rpc_field::param::value);
	auto pages = buildDebugParamPages(w.registry, w.assets);

	if (body.contains(rpc_field::param::page)) {
		const std::string name = body.at(rpc_field::param::page).get<std::string>();
		auto page = std::ranges::find_if(pages,
			[&name](const ParamPage& p) { return p.name == name; });
		if (page == pages.end())
			return rpcFail(404, fmt::format("page not found: {}", name));
		if (auto hit = rpcWriteParamPage(*page, label, value))
			return *hit;
		return rpcFail(404, fmt::format("label not found: {}", label));
	}
	for (const auto& page : pages) {
		if (auto hit = rpcWriteParamPage(page, label, value))
			return *hit;
	}
	return rpcFail(404, fmt::format("label not found: {}", label));
}

/**
 * POST /shot：登记跨帧捕获（应答不在此兑现）。
 * 解析全在 `requestFrameCapture` 与 responder 移交**之前**完成 → 后续抛异常
 * 仍由 rpcDispatch 转 400，不会留下半提交状态。
 *
 * 批 2 换血：`file` / `gbuf` / `attachment` 三个字段的名字、类型，以及「attachment 与 gbuf
 * 互斥」「attachment 非空」两条都在能力表里，由分发层的 `rpcValidateRequest` 执行；本函数
 * 只剩「状态冲突（已有一张在途）→ 409」与登记。
 * @param w 装配态
 * @param body 请求体对象（已过形状校验：`file?` 相对路径、`gbuf?` G-buffer 通道、
 *   `attachment?` 附件名——后两者互斥，同时给 = 400）
 * @param responder 跨帧响应句柄（移交给 w.pendingShot）
 */
void rpcHandleShot(RpcWiring& w, const nlohmann::json& body, RpcResponder responder) {
	if (rpcRejectIfReadbackPending(w.readback, responder)) return;
	if (w.pendingShot) {
		rpcReject(responder, 409, "another /shot is still pending");
		return;
	}
	std::string file;
	if (body.contains(rpc_field::shot::file))
		file = body.at(rpc_field::shot::file).get<std::string>();
	int gbuf = -1;
	if (body.contains(rpc_field::shot::gbuf))
		gbuf = body.at(rpc_field::shot::gbuf).get<int>();
	// attachment（批 12.2）：按名捕获，QA 层取 object_id 全分辨率。与 gbuf 互斥的判据在
	// 能力表里（两者都是"回读哪个源"，同时给必是客户端 bug，静默取一个会拍出用户没要的那张图）。
	if (body.contains(rpc_field::shot::attachment)) {
		const auto name = body.at(rpc_field::shot::attachment).get<std::string>();
		if (file.empty())
			file = fmt::format("screenshots/attach_{}.png", name);
		w.renderer.requestFrameCapture(name);
		w.pendingShotFile = std::move(file);
		w.pendingShot = std::move(responder);
		return;
	}
	if (file.empty())
		file = fmt::format("screenshots/rpc_{}.png", ++w.shotSeq);

	w.renderer.requestFrameCapture(gbuf);  // 本帧 drawFrame 前挂回读（帧边界 = 本帧生效）
	w.pendingShotFile = std::move(file);
	w.pendingShot = std::move(responder);
}

/**
 * @brief 登记一张回读（swapchain 与具名附件二选一）。三处调用（锚点登记 / 到锚首张 /
 *        逐张续拍）同源一份——回读源选择在 burst 生命周期里必须处处一致。
 */
void rpcRequestBurstCapture(RpcWiring& w) {
	if (w.burstAttachment.empty())
		w.renderer.requestFrameCapture(w.burstGbuf);
	else
		w.renderer.requestFrameCapture(std::string_view(w.burstAttachment));
}

/**
 * POST /shotburst：登记「连续 N 帧」采集（应答在最后一张写盘后才兑现）。
 *
 * 与 `/shot` 的**本质**区别不是省了几次往返，而是连续性：`/shot` 每张的帧号取决于
 * 请求落在帧首钩子前还是后（= 墙钟），`/shotburst` 的「下一张」由帧首结算钩子自己登记
 * （见 `rpcSettleShot`），该钩子先于 drawFrame ⟹ 第 N、N+1、N+2… 帧逐张采集。
 * 时域差分（相邻帧差）只有后者测得准（`imgqa temporal`，git:docs/archive/taa_plan.md §7 第 8 条）。
 *
 * 连续性只保证「相邻」，不保证「第几帧」——债-89：抖动相位 = Halton(绝对帧号)，起始帧
 * 随 HTTP 时序漂移 = 判据读数成彩票。`start_frame` 把起点也钉死：首张 = 第 N 帧，
 * 应答回显 `startFrame` 供调用侧自证；锚已过 = 409（**不静默退回相对**）。
 *
 * @param w 装配态
 * @param body 请求体对象（形状由分发层按能力表校验：`n` 必填 [1,1024]、`dir` 必填非空、
 *   `prefix?` 文件名前缀、`gbuf?` 回读通道、`attachment?` 具名附件回读（与 gbuf 互斥、
 *   白名单 swapchain | taa_out；temporal-motion 取 taa_out alpha 的拒收掩膜连拍）、
 *   `start_frame?` **绝对帧号锚点**（债-89：首张保证落在第 N 帧））
 * @param responder 跨帧响应句柄（移交给 w.pendingBurst）
 */
void rpcHandleShotBurst(RpcWiring& w, const nlohmann::json& body, RpcResponder responder) {
	if (rpcRejectIfReadbackPending(w.readback, responder)) return;
	// 与 /shot 抢同一个回读槽：同时挂两种采集 = 客户端 bug，静默排队会拍出错位的图
	if (w.pendingShot) {
		rpcReject(responder, 409, "a /shot is still pending");
		return;
	}
	if (w.pendingBurst) {
		rpcReject(responder, 409, "another /shotburst is still pending");
		return;
	}
	// 形状解析与锚点裁决住在 debug_rpc_burst（kdxbase，可在 just test 里逐条钉死）；本处
	// 只做「解析 → 套用装配态 → 无锚则立即登记首帧」。错误分类不变：形状 = 400、锚已过 = 409。
	BurstRequest req;
	if (auto err = parseBurstRequest(body, req); !err.empty()) {
		rpcReject(responder, 400, err);
		return;
	}
	w.burstDir = req.dir;
	if (req.prefix)
		w.burstPrefix = *req.prefix;
	w.burstAttachment = req.attachment;
	w.burstGbuf = req.gbuf;
	w.burstRemaining = req.n;
	w.burstIndex = 0;
	w.burstFiles.clear();
	uint32_t armed = 0;
	if (auto err = resolveBurstAnchor(w.frame, req.startFrame, armed); !err.empty()) {
		rpcReject(responder, 409, err);
		return;
	}
	w.burstStartFrame = armed;
	if (w.burstStartFrame == 0)
		rpcRequestBurstCapture(w);  // 无锚/锚恰在本帧：第一张 = 本帧 drawFrame 回读
	w.pendingBurst = std::move(responder);
}

/**
 * /shotburst 帧首结算（从 `rpcSettleShot` 拆出——突发分支 = 锚点等待 + 逐张写盘 + 逐张
 * 登记，与单张路径同函数会把认知复杂度顶破红线）。
 *
 * 「连续 N 帧」的全部机制：写完一张就在**本钩子**里登记下一张——本钩子先于 drawFrame，
 * 所以登记立刻作用在本帧。带 `start_frame` 锚点（债-89）时还负责「到锚才起跑」：锚点未到
 * = 直接返回，到锚帧在本钩子里登记首张 ⟹ 首张恰落第 start_frame 帧。
 * @param w 装配态（调用方保证 pendingBurst 在途）
 */
void rpcSettleBurst(RpcWiring& w) {
	if (w.burstStartFrame != 0) {
		// 债-89 锚点未到：不登记回读、不写盘，只等帧边界（零 GPU 成本）。本钩子先于
		// drawFrame ⟹ 到锚帧在这里登记首张，采集就恰好落在第 burstStartFrame 帧。
		if (w.frame < w.burstStartFrame)
			return;
		w.burstStartFrame = 0;
		rpcRequestBurstCapture(w);
		return;  // 首张产物 = 本帧 drawFrame，下个帧边界结算
	}
	if (w.renderer.hasFrameCaptureFailure()) {
		// 回读源注定拿不到（附件不在图里 / RT 不建 / 通道越界）⟹ **必须在这里兑现错误**。
		// 旧写法只有「没产物就下帧重试」，而这个循环对「源永不存在」不收敛：
		// pendingBurst 永不复位 ⟹ 之后每个 /shot、/shotburst 都吃 409，
		// 一次拼错的附件名就把截图端点打死到进程重启（2026-10-19 修）。
		const auto why = w.renderer.takeFrameCaptureFailure();
		auto responder = std::move(*w.pendingBurst);
		w.pendingBurst.reset();
		w.burstRemaining = 0;
		// 状态码按**类别**挑（404 = 点名的东西不存在；400 = 参数越界），不解析 message 猜。
		rpcReject(responder, why ? rpcStatusForCaptureFailure(why->kind) : 500,
		          why ? std::move(why->message) : std::string("frame capture source unavailable"));
		return;
	}
	if (!w.renderer.hasFrameCapture())
		return;  // 本帧无产物（acquire 跳帧）：请求保持 pending，下个帧边界重试
	auto file = writeCapturePng(w.renderer,
		fmt::format("{}/{}{:03d}.png", w.burstDir, w.burstPrefix, w.burstIndex));
	if (!file) {
		auto responder = std::move(*w.pendingBurst);
		w.pendingBurst.reset();
		w.burstRemaining = 0;
		rpcReject(responder, 500, file.error().message);
		return;
	}
	if (w.burstIndex == 0)
		// 首张落帧自证：产物 = 上一帧 drawFrame 画的（锚帧被 acquire 跳帧时这里记的
		// 才是真正出图的那一帧——回显与请求锚点不符会被客户端判抛，不静默）。
		w.burstActualStart = w.frame - 1;
	++w.burstIndex;
	w.burstFiles.push_back(*file);
	if (--w.burstRemaining == 0) {
		auto responder = std::move(*w.pendingBurst);
		w.pendingBurst.reset();
		// startFrame 回显（债-89）：首张实际落帧。带 start_frame 的调用侧拿它自证
		// 「落帧 == 锚点」；不带锚点的旧调用多一个字段无害（少一个字段才有害——
		// 旧构建对 start_frame 静默无回显，客户端据此抛，见 Engine::shotBurstAt）。
		responder.resolve(200, rpcOk({{"ok", true}, {"count", w.burstIndex},
			{"startFrame", w.burstActualStart}, {"files", w.burstFiles}}).body.dump());
		return;
	}
	// 下一张 = 本帧（连续，不跨 HTTP）；回读源与首张同款选择
	rpcRequestBurstCapture(w);
}

/**
 * /shot 跨帧结算（帧首、drain 之前调用）：捕获产物就绪 → 写 PNG → 兑现响应。
 * 未就绪 = 保持 pending（acquire 超时跳帧时请求保持 pending 重试）。
 * ⚠ 但「未就绪」有两种，只有暂时的那种该重试：回读源注定不存在时 `hasFrameCapture()`
 *   恒 false，只按它重试 ⟹ 响应句柄永不兑现（客户端等到超时）且 `pendingShot` 卡死，
 *   之后每个 /shot 都吃 409。⟹ 先查 `hasFrameCaptureFailure()` 并立即回 400。
 * 突发分支先走（与单张互斥，不会两边都活），本体见 `rpcSettleBurst`。
 * @param w 装配态
 */
void rpcSettleShot(RpcWiring& w) {
	if (w.pendingBurst) {
		rpcSettleBurst(w);
		return;
	}
	if (!w.pendingShot)
		return;
	if (w.renderer.hasFrameCaptureFailure()) {
		const auto why = w.renderer.takeFrameCaptureFailure();
		auto responder = std::move(*w.pendingShot);
		w.pendingShot.reset();
		// 状态码按**类别**挑（404 = 点名的东西不存在；400 = 参数越界），不解析 message 猜。
		rpcReject(responder, why ? rpcStatusForCaptureFailure(why->kind) : 500,
		          why ? std::move(why->message) : std::string("frame capture source unavailable"));
		return;
	}
	if (!w.renderer.hasFrameCapture())
		return;  // 本帧无产物：等下个帧边界
	auto responder = std::move(*w.pendingShot);
	w.pendingShot.reset();

	auto file = writeCapturePng(w.renderer, w.pendingShotFile);
	if (!file)
		rpcReject(responder, 500, file.error().message);
	else
		responder.resolve(200, rpcOk({{"ok", true}, {"file", *file}}).body.dump());
}

/**
 * POST /quit：置 `AppExit.requested` = 帧循环正常收尾退出（**下个帧边界**生效）。
 *
 * 为什么需要（自动化测试）：RPC `/shot` 可连拍但进程不自停——测试 harness 只能靠 SIGTERM 杀，
 * 那会打断 present/in-flight 且拿不到
 * profiler 收口输出（`profilerDump` 在帧循环之后）。走 AppExit = 与用户关窗完全
 * 同一条干净退出路径。
 *
 * 应答先兑现再置位：`AppExit` 在帧首判定，置位后本帧 HTTP 线程仍要拿到 200。
 * @param w 装配态
 */
RpcOutcome rpcHandleQuit(RpcWiring& w) {
	auto& exit = w.registry.ctx().get<AppExit>();
	exit.requested = true;
	return rpcOk({{"ok", true}, {"frame", w.frame}});
}

/**
 * POST /resize {width, height}（B2-4③′ resize 冒烟）：**headless** 模式改交换链尺寸。
 *
 * 写 WindowExtent ctx + `Swapchain::requestHeadlessExtent`；真正的重建由**下一帧**
 * resizeSystem 完成——与窗口拖拽 resize 完全同一条路（本端点只是把"SDL 拖窗口"换成
 * "发数字"），退役窗口 / 布局结转 / IZB 重建全部走既有判据。窗口模式 =
 * requestHeadlessExtent 出声拒（false）→ 400（那条路的 extent 真相源是 SDL）。
 * @param w 装配态
 * @param body `{"width": N, "height": M}`——两字段的必填与 `> 0` 都在能力表里（越界那条
 *   文案由 schema 给），本函数不再判 0。
 */
RpcOutcome rpcHandleResize(RpcWiring& w, const nlohmann::json& body) {
	const auto width = body.at(rpc_field::resize::width).get<uint32_t>();
	const auto height = body.at(rpc_field::resize::height).get<uint32_t>();
	if (!w.renderer.getSwapchainRef().requestHeadlessExtent(width, height))
		return rpcFail(400, "resize: headless 模式专用（窗口路径 extent 由 SDL 重查）");
	auto& extent = w.registry.ctx().get<WindowExtent>();
	extent.width = width;
	extent.height = height;
	return rpcOk({{"ok", true}, {"width", width}, {"height", height}, {"frame", w.frame}});
}

/**
 * /graph 七条路由接线：服务缺位当场 503，否则把路由语义交给 debug_rpc_graph_rest
 * （只读面投影 + 写路由收单 + 在途表策略都住那边，本宿主只管帧边界与 registry）。
 */
void dispatchGraphRoute(RpcWiring& w, RpcRouteId route, const nlohmann::json& body,
	const RpcResponder& responder) {
	auto* service = graphService(w);
	if (!service) {
		responder.resolve(503, rpcFail(503,
			"图编辑服务未装配（diagnostics.rpc 门开时应已构造）").body.dump());
		return;
	}
	dispatchGraphRoute(*service, route, body, responder, w.pendingGraphEdits);
}

/**
 * 分发（四档方法同一条路）：方法门 → body 解析 → **`rpcClaimRoute`（查表 + 形状闸）
 * → 穷尽 switch**。
 *
 * 🔴 为什么 switch 里**不写 default**：404 是「路径不在表里」，不是「表里某个 id 没处理」。
 * 把 404 塞进 default 会同时 ① 被本仓第一方启用的 `-Wcovered-switch-default` 拦下，
 * ② 更要命的是新增端点忘写分支时 default 把它吞成 404 —— 那条路由静默变成「存在但永远 404」。
 * 穷尽 switch 让编译器当场点名缺的是哪个 case。
 *
 * 句柄**按值**交给跨帧兑现的处理函数（`/shot`、`/shotburst`），不要改成 `std::move`：
 * 下面的 catch 还要用同一个句柄，move 过去就是空句柄（`resolve` = no-op）→ 异常请求永远
 * 不兑现，只能等传输层超时吐 504（症状 = "只有抛异常的请求 504"）。RpcResponder 是
 * shared_ptr 包装，拷贝廉价，且 `resolve` 幂等。
 *
 * json 异常（形状/类型不符）→ 400，其余 std::exception → 500——调试面不崩进程。
 * @param w 装配态
 * @param request 原始请求（方法 / 路径 / 体）
 * @param responder 响应句柄（/shot 转异步，由 rpcSettleShot 兑现）
 */
void rpcDispatch(RpcWiring& w, const RpcRequest& request, RpcResponder responder) {
	auto reply = [&](const RpcOutcome& outcome) {
		responder.resolve(outcome.status, outcome.body.dump());
	};
	try {
		// 方法先判：四档之外一律 405，连路径都不看（与重构前同序）
		const auto method = rpcMethodFromText(request.method);
		if (!method) {
			reply(rpcFail(405, fmt::format("method not allowed: {}", request.method)));
			return;
		}
		// POST/PUT/DELETE 的 body 解析在分发之前（畸形 = 400；DELETE 空 body 视为 {}，
		// 之后由 codec 因缺 baseRevision 出 400；GET 端点无 body，留 null）
		nlohmann::json body;
		if (*method != RpcRouteMethod::GET) {
			body = request.body.empty()
			    ? nlohmann::json::object()
			    : nlohmann::json::parse(request.body, /*callback=*/nullptr, /*allow_exceptions=*/false);
			if (body.is_discarded()) {
				reply(rpcFail(400, "body is not valid JSON"));
				return;
			}
		}
		RpcRouteId route = RpcRouteId::routes;
		if (auto fail = rpcClaimRoute(request, *method, body, route); fail) {
			reply(*fail);
			return;
		}
		switch (route) {
		case RpcRouteId::routes:
			responder.resolve(200, rpcRoutesJson(w.frame).dump());
			return;
		case RpcRouteId::state:
			reply(rpcHandleState(w));
			return;
		case RpcRouteId::camera:
			reply(rpcHandleCameraRoute(w, body));
			return;
		case RpcRouteId::param:
			reply(rpcHandleParam(w, body));
			return;
		case RpcRouteId::shot:  // 应答跨帧兑现（句柄按值交出，见函数头）
			rpcHandleShot(w, body, responder);
			return;
		case RpcRouteId::readback:  // 同帧原始多附件，跨帧兑现（start_frame 锚用 w.frame 裁决）
			rpcHandleReadback(w.readback, w.pendingShot.has_value(),
				w.pendingBurst.has_value(), body, responder, w.renderer, w.frame);
			return;
		case RpcRouteId::gtDirect:  // 读 /readback 缓存，帧边界执行（句柄按值交出）
			rpcHandleGtDirect(w.gtDirect, w.readback,
				w.registry.ctx().find<GtDirectService>(), responder);
			return;
		case RpcRouteId::shotburst:  // 同上，整批交齐才兑现
			rpcHandleShotBurst(w, body, responder);
			return;
		case RpcRouteId::resize:
			reply(rpcHandleResize(w, body));
			return;
		case RpcRouteId::decorate:  // 应答可跨帧兑现（句柄按值交出，见函数头）
			rpcHandleDecorate(w.renderer, w.runtime, w.frame, w.decorate, body, responder);
			return;
		case RpcRouteId::graphCatalog:    // 三个只读面立即兑现；四条 REST 写路由跨帧
		case RpcRouteId::graphState:
		case RpcRouteId::graphResolution:
		case RpcRouteId::graphStatePut:
		case RpcRouteId::graphStatePreview:
		case RpcRouteId::graphOverridesPut:
		case RpcRouteId::graphOverridesDelete:
			dispatchGraphRoute(w, route, body, responder);
			return;
		case RpcRouteId::simSchedule:  // GET，无 body；只读 registry ctx 的调度环
			reply(rpcHandleSimSchedule(w.registry));
			return;
		case RpcRouteId::simControl:  // T2a GET，无 body；读会话控制状态
			reply(rpcHandleSimControl(w.registry, w.frame));
			return;
		case RpcRouteId::simControlSet:  // T2a POST，有 body；编辑会话控制（400 = 语义拒绝）
			reply(rpcHandleSimControlSet(w.registry, w.frame, body));
			return;
		case RpcRouteId::quit:  // body 恒可解析（上面已兜 400），本端点无参
			reply(rpcHandleQuit(w));
			return;
		}
	} catch (const nlohmann::json::exception& e) {
		responder.resolve(400, rpcErrorJson(e.what()).dump());
	} catch (const std::exception& e) {
		responder.resolve(500, rpcErrorJson(e.what()).dump());
	}
}

}  // namespace

/**
 * makeSceneRpcProvider 定义（契约见 debug_rpc_exec.cppm 接口注释）。要点：
 * ① 本函数不做门控 / 不起服务器：app 持久层按 `diagnostics.rpc` 决定要不要注册 provider；
 * ② 帧边界闭包顺序固定 = 计数 → 结算上帧各端点（/shot / readback / gt-direct / decorate /
 *    graph REST 写面）→ 由 app 追加的 poll 收单本帧新请求（结算先于收单，否则已就绪的结果
 *    会被新请求判冲突）；
 * ③ shutdown 只结算本层的在途句柄（/shot、/shotburst）；其余会话的 responder 由析构兜底
 *    （broken promise → 宿主统一 503），app 在 provider 注销后不会再调进来。
 */
RpcProvider makeSceneRpcProvider(entt::registry& registry, AssetTable& assets,
	Renderer& renderer, const RuntimeConfig& runtime) {
	auto wiring = std::make_shared<RpcWiring>(registry, assets, renderer, runtime);
	RpcProvider provider;
	provider.apply = [wiring](const RpcRequest& request, RpcResponder responder) {
		rpcDispatch(*wiring, request, std::move(responder));
	};
	provider.settle = [wiring] {
		++wiring->frame;
		rpcSettleShot(*wiring);
		rpcSettleReadback(wiring->readback, wiring->registry, wiring->renderer, wiring->frame);
		// /gt-direct：在**渲染线程**帧边界执行（同步跑一次 RT）。排在 app 的 poll 之前 ⟹
		// 本 tick 收的单下个 tick 执行，且执行时 readback 缓存已由上面的结算更新。
		rpcSettleGtDirect(wiring->gtDirect, wiring->readback,
			wiring->registry.ctx().find<GtDirectService>(),
			wiring->registry.ctx().get<Camera>().farPlane, wiring->frame);
		rpcSettleDecorate(wiring->renderer, wiring->decorate);  // 批 4：读上一帧安全点的事务结果定案
		// S5b-4：REST 写请求跨帧结算。⚠ **不是同帧**：本 tick 的 poll 才收进新请求，
		// 图 drain 挂在 RPC tick 之后（main_wiring 组合追加），所以本帧入队的 PUT/DELETE 要到
		// **下个 tick** 的这里才 poll 得到（≤1 帧）。结算先于收单，已就绪的结果不会被新请求挤掉。
		if (auto* service = graphService(*wiring))
			settleGraphRestEdits(*service, wiring->pendingGraphEdits);
	};
	provider.shutdown = [wiring] {
		if (wiring->pendingShot) {
			rpcReject(*wiring->pendingShot, 503, "scene world unavailable");
			wiring->pendingShot.reset();
		}
		if (wiring->pendingBurst) {
			rpcReject(*wiring->pendingBurst, 503, "scene world unavailable");
			wiring->pendingBurst.reset();
		}
	};
	return provider;
}

}  // namespace Knodax
