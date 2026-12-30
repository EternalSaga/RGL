module;
#include <vulkan/vulkan.h>  // VK_* 句柄类型；kdxvk 不含
// VK_* 句柄类型；kdxvk 不含
module vk_renderer:offgraph;
import kdxfmt;

/**
 * vk_renderer:offgraph —— **图外 compute 编舞**（批 14.3 自 :passrec 拆出）
 *
 * 职责边界（这就是它不留在 :passrec 的理由，不是"文件太长挪点过去"）：
 * - `:passrec` = **渲染图内**的 pass 录制：执行器盲消费编译图（barrier / load-store /
 *   布局全部来自图，手写布局转换清零）。
 * - 本分区 = **渲染图外**的编舞：IZB 与 TLAS 逐帧 refit 等图外客户在图外自己录 compute、
 *   自己发 barrier、自己管布局回正。它们的命令不出现在编译图里，图内执行器**看不见也不负责**
 *   它们的布局正确性（这条不对称正是批 14.4b 勘察出的根因）。
 *   （方向光 EVSSM 矩链自下一批收口第 1 刀起已收进图内 compute pass；点光 EVSSM 另住
 *   :point_evssm；FSR 上采样阶段 1 起是图内 `upscale` 节点（FsrPassBody），不再是本分区客户。）
 *
 * 为什么现在拆：批 14.5 的 FSR-upscaler 曾是**第三个**图外 compute，接线代码天然长在本
 * 分区。留在 :passrec 会让它一边涨过文件长度红线、一边把两类布局责任混进一个文件——
 * 而这两类布局的**对账方式不同**（图内查编译图，图外只能查执行器现场）。
 *
 * 搬移性质：**纯搬移，非重写**。五个函数体逐行原样（git diff 可逐字核），只换了所在
 * 分区的 import 面。
 */

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :offgraph_declare;  // 五个申报名常量 + reportOffGraphViolation（申报面机制分区，B1）
import kdxstd;
import kdxvk;
import kdxlogger;
import vk_swapchain;     // izbPreFrame 按渲染 extent 重建 mask（批 14.3）
import vk_resources;
import frame_session;    // B2-4③′ 债-124：kFramesInFlight（RT 退役 due 帧计算）
import profiler;         // zone（IZB / FSR 帧首段与重建段观测）
import render_graph;     // RgPassKind + graphHasPassState（IZB 帧首门 = 图里有 izb_create pass）
import graph_rt_spec;    // 图属 RT 规格的唯一转换点（rtSpecFor / needsPreCreatedRtEntry）
import pass_vocabulary;  // kMeshletCullState（终图里图首 cull pass 的判据名）/ kIzbCreateState
import dynamic_render_graph;  // B2-4③′：graph 成员类型（meshlet 生产者/消费者声明改 desc）
import meshlet_cull_service;  // ★1-a2-i：逐簇视锥剔除（帧首图外 compute）
import rt_assembly;            // RTGI 逐帧 refit：updateTlasInstances / recordTlasBuild
import offgraph_sync;    // C1：首帧一次性读 skinned 三条边的实发次数（帧末对账的可观测读数）
import offgraph_contract;  // S4a：五个申报名常量的唯一主人（本分区的 offGraphEnter 调用点）

namespace Knodax {

namespace {


/**
 * extent 漂移 → **退役**（B2-4③′ 债-124；ensureOffscreenAttachments 的判据本体）。
 *
 * 发现帧 D：立刻摘出活动表（下帧 ensure 按新尺寸重建），GPU 资源到 D + frames-in-flight
 * 才销毁——in-flight 帧继续安全引用退役区旧图。「有 in-flight 用户逐出必须炸」= 台账拒
 * 重复 retire（Error 出声；连续 resize 的销毁记账吞并形态在这里红）。
 * 三个否定分支一行早退（认知复杂度：ensure 主循环是逐附件布局表唯一重置入口，红线留给它）。
 */
void requestRetireOnDrift(RenderTargetCache& cache, const std::string& name,
                          vk::Extent2D want, uint64_t frame) {
	auto* live = cache.find(name);
	if (!live || live->extent == want || cache.retiredPending(name))
		return;
	if (auto r = cache.retire(name, frame + FrameSession::kFramesInFlight); !r)
		reportOffGraphViolation(r.error());
}

}  // namespace

// IZB 帧首段（下一批收口第 2 刀：定义迁 IzbService，本函数只剩驱动它）。
// 判据 = 图事实「终图里有 izb_create compute pass」，与 mask/create 节点体的登记判据同一个
// 表达式；extent 漂移重建前 waitIdle（旧 buffer 可能被上一帧命令引用，RT 缓存同款规则）。
void Renderer::izbPreFrame() {
	auto z = zone("drawFrame.izbPre");  // 批 9.5 观测：IZB 帧首段（dump 收割 + 门控重建）
	izbService.preFrame(swapchain->getRenderExtent(),
		graphHasPassState(renderGraph.passes, RgPassKind::compute, kIzbCreateState));
}

// B2-4④′ meshlet 标志表的图侧同步（声明注释见 vkrenderer.cppm）。与 IZB 的差别不是细节：
// IZB 是 producer-only（图里没有消费者，barrier 全走图外边表），meshlet 是**图的第一批
// 真消费者声明**——storageRead 进 pass inputs 后，「off-graph 写 × in-graph 读」这份共享
// 对图可见，并由 declareBufferConsumptions 落账前的附件↔边对账机器核对（缺边 = 下面的
// throw 在装配现场，消息点名附件 + 两侧 pass + 表名）。两条声明都**不产任何命令**
// （buffer 档 storage usage 结构性不进 barrier / beginRendering），逐位不变量不受影响。
//
// S4b-3b：终图已含图首 `meshlet_cull` pass，它自己在 plan 里就声明了 visibleFlags 的
// storageWrite 生产者——此时**不再重复 declareBufferProductions**（同名 pass 追加同名输出是
// 幂等，但「谁声明了生产者」这件事必须只有一个真相源：图 plan 优先）。opaque 的 consumption
// 仍在这里声明（plan 只声明 cull pass 自己的读写，不碰别的 pass）。早图路径（门关 / 服务缺位
// 时 graph 里没有 cull pass）保留原生产者锚点 = 图首 pass，行为逐字不变。
void Renderer::syncMeshletGraphAttachments() {
	const auto& passes = graph.desc().passes;  // desc = 真相源（初始图已在 main 装饰并编译）
	if (passes.empty())
		throw std::runtime_error("Renderer: meshlet 图声明失败——desc 里没有 pass（装配错）");
	const auto consumer = std::ranges::find_if(passes, [](const RgPassDesc& p) {
		return p.kind == RgPassKind::drawMesh && p.drawSource == "opaque";
	});
	if (consumer == passes.end())
		throw std::runtime_error("Renderer: meshlet 图声明失败——图里没有 drawSource=opaque 的 "
		                         "drawMesh pass（meshlet 取代段无处落点，装配错）");
	const bool cullPassInGraph = std::ranges::any_of(passes, [](const RgPassDesc& p) {
		return p.name == kMeshletCullState;
	});
	if (!cullPassInGraph) {
		// 早图路径（cull 未纳图）：生产者锚点 = 图首 pass（一切消费者之前）。
		if (auto r = graph.declareBufferProductions(passes.front().name,
				{ std::string{kMeshletVisibleFlagsAttachment} }); !r)
			throw std::runtime_error(fmt::format("Renderer: meshlet 标志表生产者声明失败：{}",
				r.error().describe()));
	}
	if (auto r = graph.declareBufferConsumptions(consumer->name,
			{ std::string{kMeshletVisibleFlagsAttachment} });
		!r)
		throw std::runtime_error(fmt::format("Renderer: meshlet 标志表消费者声明失败：{}",
			r.error().describe()));
}



// 批 11.6d-2：方向光 EVSSM 帧首段与 light-pass sandwich 已删除（下一批收口第 1 刀）——
// 矩链现在是图内 `evssm_moments` compute pass 的节点体（evssm_moments_body.cppm），
// 位置由图的附件/输入依赖表达，不再由 Renderer 在 pass 循环头部插入。

// 批 9.5 补：显存账的**懒构造盲区**修补。logStartupBaseline 在帧循环之前打统计，而
// IzbShadow 自下一批收口第 2 刀起归 IzbService：仍首帧 drawFrame 内懒构造（izbPreFrame）
// ⟹ startup 那次统计系统性漏掉这个模块的全部资源。此处在 preFrame 之后补打一次，让
// 显存账真的含它们。一次性；抽成方法而非内联 if 是为了不把 drawFrame 的认知复杂度推过
// 15 红线。（EVSSM 矩链自下一批收口第 1 刀起在装配期随节点体构造，已进 startup 账。）
void Renderer::logFirstFrameMemory() {
	if (memStatsLogged)
		return;
	memStatsLogged = true;
	resources->logMemoryStats("first_frame");
}

// S4b-3b：Renderer::recordMeshletCullDispatch 已删除——剔除 dispatch 现在是图首 compute pass
// 的 bodyOwned 节点体（MeshletCullBody::record）录的，位置契约由图保证（图首 = 一切图形
// consumer 之前）。本文件仍保留 `meshletCull` 裸指针（供帧末发射账读 itemCount）与四条
// OffGraphSync buffer 边——B1b 的发射对账不依赖工作项覆盖，工作项申报已随纳图退役。

// 骨骼动画 C1：逐帧 CPU 蒙皮位置上传 + 动态 BLAS refit（门 = 启动期建出动态 BLAS）。
// 位置契约 = recordTlasUpdate 之前（同帧首段、render pass 之外）。门关 = 一次判空、零命令。
void Renderer::recordSkinnedBlasUpdate(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
	uint32_t frameSlot) {
	if (skinnedBlas == nullptr || list.skinnedPositions.empty())
		return;
	auto z = zone("drawFrame.skinnedBlas");
	// 不另调 offGraphEnter：与 TLAS refit 共用 `kWorkTlasRefit` 工作项（同一个帧首相位、
	// 同一个挂点），recordTlasUpdate 会为这段申报一次；重复 enter 会把覆盖对账变成恒假。
	// ① 先跑完**所有实例**的 CPU 半边：任一失败就一条 barrier 都不发（与 recordTlasUpdate
	// 的 TLAS CPU 半边同一条纪律），帧末发射账读到 0 次 = 症状、这里的 error 是根因。
	for (const auto& batch : list.skinnedPositions)
		if (auto updated = skinnedBlas->updateDynamicBlas(batch.objectSlot, batch.positions,
			frameSlot); !updated) {
			reportOffGraphViolation(updated.error());
			return;
		}
	// ② 三条 barrier **包围整个循环各发一次**：host→build / scratch prior 在所有 build 之前，
	// build→compute 在所有 build 之后。边表 expectedPerFrame 因此恒 1，与 N 无关。
	const uint32_t n = static_cast<uint32_t>(list.skinnedPositions.size());
	skinnedBlas->recordDynamicBlasPreBarriers(cmd, offGraphSync);
	for (const auto& batch : list.skinnedPositions)
		skinnedBlas->recordDynamicBlasUpdate(cmd, batch.objectSlot, frameSlot);
	skinnedBlas->recordDynamicBlasPostBarrier(cmd, offGraphSync);
	// vkcmd.count 口径：3 条 pipelineBarrier2 + N 条 buildAccelerationStructuresKHR = 3 + N。
	// 改 RtAssembly 那三个函数的命令流必须同步改这里（旧口径 4×N 是收获账写错的，已校正）。
	profilerAddCommands(3 + n);
	if (!skinnedBlasFirstLogged) {
		skinnedBlasFirstLogged = true;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi: 动态 BLAS 首帧发射账：实例 {} 枚 / 命令 {} 条 / "
				"三条边实发 {}/{}/{}（skinned_pos_host_to_build / scratch_prior / build_to_compute，"
				"应发 1/1/1，与实例数无关；帧末 OffGraphSync 对账不响即一致）",
				n, 3 + n,
				offGraphSync.emitted(RgSyncEdgeId::skinnedPosHostToBuild),
				offGraphSync.emitted(RgSyncEdgeId::skinnedBlasScratchPrior),
				offGraphSync.emitted(RgSyncEdgeId::skinnedBlasBuildToCompute));
	}
}

// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`；位置契约三条 → vkrenderer.cppm 声明注释）。
// 门关 = 恒 nullptr ⟹ 一次指针判空、**零命令零分配**（逐位不变的构造性保证，口径逐字照上面那条）。
void Renderer::recordTlasUpdate(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
	uint32_t frameSlot) {
	if (tlasRefit == nullptr)
		return;
	// zone = 本通路自身成本的量具（CPU 半边 = 排布 + 直写 + flush + 一次 VMA 判断；GPU 半边只是
	// 录制，不含构建执行）。口径同 faultPollTick：帧墙钟分辨不出的 µs 级成本，只有逐 zone 列量得动。
	auto z = zone("drawFrame.tlasRefit");
	offGraphEnter(kWorkTlasRefit);
	// C1：动态 BLAS refit **先于** TLAS build。把本帧蒙皮 positions 拷进 ring + 录 UPDATE。
	// 🔴 依赖依据不在 TLAS build，而在 ray query 访问：spec §Top Level Acceleration Structures
	// 要 BLAS "valid when the TLAS is **accessed**"；TLAS build 只读实例数组里的设备地址，
	// 不解引用 BLAS 内容。所需的 BLAS 写 → compute ray-query 读已由前面
	// `skinnedBlasBuildToCompute`（AS_BUILD/AS_WRITE → CS/AS_READ）覆盖，故无第四条边。
	recordSkinnedBlasUpdate(cmd, list, frameSlot);
	// C1/C2a：Renderer 认识服务、render_list 不认识服务 —— 按装配表现查地址，**拷一份** desc 再
	// 覆盖，不改契约本体（否则采集侧那份就带了设备地址，两个真相源）。
	// 🔴 C2a 起每 slot 每帧槽一枚 BLAS，这里按**当前帧槽**取；上一帧的 TLAS 引用的那枚
	// 不会被本帧 refit 改写（上一帧 clone 仍可查，供 C2b 的 g_prevTlas 消费）。
	std::vector<TlasInstanceDesc> instances = list.rtgiTlasInstances;
	if (skinnedBlas != nullptr)
		for (auto& desc : instances)
			if (const uint64_t dyn = skinnedBlas->dynamicBlasAddress(desc.objectSlot, frameSlot);
				dyn != 0u)
				desc.blasAddress = dyn;
	// 🔴 CPU 半边**先**跑，且失败时必须一条 barrier 都不发：发射账的门位是「refit 在场」，
	// 若先发了 barrier 再发现这一帧根本不能 refit，帧末读数就是"同步做够了而构建没做"——
	// 那正好把根因（集合变了 / 分配失败，消息在下一条 error 里）盖成一个假的漏同步。
	if (auto updated = tlasRefit->updateTlasInstances(instances, frameSlot); !updated) {
		reportOffGraphViolation(updated.error());  // 根因（可归因消息）
		return;                                    // 症状由帧末发射账一起出声
	}
	tlasRefit->recordTlasBuild(cmd, frameSlot, offGraphSync);
	// vkcmd.count 口径（C2a）：5 条 pipelineBarrier2（①–③ + ④⑤，一条边一条命令）+ 1 条
	// buildAccelerationStructuresKHR + 1 条 copyAccelerationStructuresKHR = 7。
	// 改 RtAssembly::recordTlasBuild 的命令流必须同步改这里（旧口径 4 是 C2a 之前的）。
	profilerAddCommands(7);
}

// 批 11.6d-2：方向光 EVSSM light-pass sandwich 已删除（下一批收口第 1 刀）——矩链是图内
// `evssm_moments` compute pass 的节点体（evssm_moments_body.cppm），不再挂在 light pass 头部。


// offscreen attachment RT 幂等 ensure（批次 4；extent 随 resize 重建含 waitIdle，录制期调用安全；format 经词表解析，"inherit"=swapchain 格式、具名=显式 RT）。出参 offscreenRt 按 slot 填（非 offscreen 槽留 null）。
// B2-4③′ 债-124：extent 漂移改走**退役窗口**（retire → due 帧销毁 + 还槽），不再依赖
// ensure 原地重建的 waitIdle；布局表在 due 前**不动**（旧 RT 仍在役，重置 = 下条 barrier
// 拿错 oldLayout），重建那一帧由 generation 失配自然触发重置。
std::expected<void, Error> Renderer::ensureOffscreenAttachments(vk::Extent2D renderExtent,
		vk::Extent2D swapchainExtent, uint64_t frame, std::vector<RtAttachment*>& offscreenRt) {
	auto z = zone("drawFrame.offscreen");  // 批 9.5 观测：offscreen RT 幂等 ensure（稳态 = 查表）
	// P2-I I1：点光可见度 buffer 随渲染 extent 刷新（尺寸/active 不变 = 幂等空转）。
	if (auto refreshed = resources->refreshPointVisibilityBuffer(renderExtent); !refreshed)
		return std::unexpected(refreshed.error());
	// Tiled 光源剔除列表同理：窗口放大后旧 buffer 装不下新 tile 网格，下半屏会被截断。
	if (auto refreshed = resources->refreshDiTileLightBuffer(renderExtent); !refreshed)
		return std::unexpected(refreshed.error());
	offscreenRt.assign(renderGraph.attachments.size(), nullptr);
	// 到期退役收割（安全点语义：本函数跑在 beginFrame 围栏之后，due 帧的 GPU 引用已终结）
	rtCache->processRetired(frame);
	// RT 重建检测：generation 变化（新图布局 Undefined）→ 同步重置 attachmentLayouts，否则下帧首 barrier oldLayout 失配（resize 必现）。
	// ⚠ rtGenerations 是**成员**（跨帧快照），不是本函数的局部量——见 vkrenderer.cppm 成员
	// 注释：局部量每帧归零会让本判断恒真，把每个 offscreen 附件每帧抹成 eUndefined，
	// 摧毁唯一的跨帧消费者 taa_hist（批 12.6 T4 实测：TAA 历史恒黑）。
	for (uint32_t s = 0; s < renderGraph.attachments.size(); ++s) {
		const auto& att = renderGraph.attachments[s];
		// 图属 RT 两类同走本缓存（批 11.2 基建）：offscreen = 颜色档，
		// depthOffscreen = 深度档（阴影图，aspect 随格式走深度面）。
		// 🔴 为什么写成穷尽 switch 而不是原来的「两个 kind 白名单 + 其余 continue」：本函数
		// 是逐附件布局追踪表 `attachmentLayouts` **唯一的重置入口**（RT 重建 → 该槽归零）。
		// 白名单形态下第五个 kind 静默落进 continue ⟹ 它的布局槽永不随资源重建归零，下帧首
		// 条 barrier 拿陈旧 oldLayout —— 与批 12.6 T4 那条「每帧抹成 eUndefined」是同一个
		// 变量的反方向漂移（那次是抹太狠，这次是漏抹），症状同样只在重建帧现形。
		// 穷尽 switch 把「这一档占不占 RT 缓存」变成编译期必答；占的档 aspect 由
		// `aspectOf` 的推导（RgCompiledAttachment::aspect）统一给，不在执行器另算一份。
		switch (att.kind) {
			case RgAttachmentKind::swapchain:  // 后缓冲：录制期按 imageIndex 解析，不占 RT
			case RgAttachmentKind::depth:      // 主深度图：Resources 持有
				continue;
			case RgAttachmentKind::offscreen:  // 图属颜色 RT
			case RgAttachmentKind::depthOffscreen:  // 图属深度 RT（阴影图）
				break;
			// buffer 档不占 RT 缓存（资源归模块申请），故与 swapchain/depth 同侧 continue。
			// 上面那条"漏抹布局"的担心对它不成立：`attachmentLayouts[s]` 只在 planBarrier
			// 生成的 image barrier 计划里被读，而 buffer 档的 usage 带 `layout == nullopt`
			// ⟹ 它的槽**结构性不会**进任何计划（见 render_graph_impl.cppm 的 UsageInfo）。
			// 也就是说这里 continue 的安全性来自那条不变式，而不是"记得写 continue"。
			case RgAttachmentKind::buffer:
			// AS 同理不占 RT 缓存（RtAssembly 持有），且它只会以 asRead 被引用 ⟹ 同样结构性
			// 不进任何 image barrier 计划。
			case RgAttachmentKind::accelerationStructure:
				continue;
		}
		const auto fmt = Knodax::resolveRgFormat(att.format, swapchain->getFormat().format);
		// 尺寸：声明了独立 extent 就用它，否则跟随基准（阶段 1：按 extentBase 选渲染网格或
		// 上屏 extent；× extentScale，批 15.3B：ssr_trace 半分辨率——缩放口径与
		// ensureSsrTraceSlot 共用 scaleRtExtent，两处各写一份 floor = 每帧重建）。阴影图必须
		// 独立——绑在窗口尺寸上会让阴影 texel 密度随窗口变，且每次 resize 白白重建整张图。
		// 能力观测批 1 起「独立优先」也收进 resolvedRtExtent（第二个消费者 = /state 能力段的
		// width/height，公式不再有两份）。
		const vk::Extent2D base = att.extentBase == RgAttachmentExtentBase::swapchain
			? swapchainExtent : renderExtent;
		const vk::Extent2D rtExtent = resolvedRtExtent(att.extent, att.extentScale, base);
		// B2-4③′ 债-124：extent 漂移 → 退役（判据与本体见 requestRetireOnDrift）。
		requestRetireOnDrift(*rtCache, att.name, rtExtent, frame);
		// 图属 RT 规格的唯一转换点（graph_rt_spec::rtSpecFor）：默认档与老四参入口逐字段
		// 相同（单 mip / 默认 usage / 一个全 mip sampled），多 mip / 自定义 usage / 多描述符
		// 由图声明透传。storageImage 的 storage 项仍由 RT 缓存归一化追加在末尾。
		//
		// 🔴 显式描述符链的槽号必须是**已存在**的：它由启动期 ensure（或外部台账预发）
		// 在管线条目烘焙前定好，执行器若成为首建就会领新槽 = 与烘进 shader object 的号
		// 错配（不崩、不 VVL 报错，只是节点体读写自己的图看不见的 view）。退役条目在场
		// 时例外：下面的 ensure 会继承它的描述符链（槽号不变），那是合法的重建路径。
		// 判据本体是纯函数（graph_rt_spec::checkPreCreatedRtEntry，无设备可测）。
		if (auto ok = checkPreCreatedRtEntry(
				att, rtCache->find(att.name) != nullptr, rtCache->retiredPending(att.name));
			!ok)
			return std::unexpected(std::move(ok).error());
		auto rtResult = rtCache->ensure(att.name, rtExtent, fmt, rtSpecFor(att));
		if (!rtResult)
			return std::unexpected(std::move(rtResult).error());
		offscreenRt[s] = *rtResult;
		if ((*rtResult)->generation != rtGenerations[s]) {
			rtGenerations[s] = (*rtResult)->generation;
			attachmentLayouts[s] = vk::ImageLayout::eUndefined;
		}
	}
	return {};
}

}  // namespace Knodax
