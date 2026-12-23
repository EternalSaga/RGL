module;
#include <vulkan/vulkan.h>  // VK_* 句柄类型；rlvk 不含
// VK_* 句柄类型；rlvk 不含
#include <fmt/format.h>     // initFsr 的异常文本格式化
module vk_renderer:offgraph;

/**
 * vk_renderer:offgraph —— **图外 compute 编舞**（批 14.3 自 :passrec 拆出）
 *
 * 职责边界（这就是它不留在 :passrec 的理由，不是"文件太长挪点过去"）：
 * - `:passrec` = **渲染图内**的 pass 录制：执行器盲消费编译图（barrier / load-store /
 *   布局全部来自图，手写布局转换清零）。
 * - 本分区 = **渲染图外**的编舞：IZB 与 FSR 两个阴影/后处理图在图外自己录 compute、自己发
 *   barrier、自己管布局回正。它们的命令不出现在编译图里，图内执行器**看不见也不负责**
 *   它们的布局正确性（这条不对称正是批 14.4b 勘察出的根因）。
 *   （方向光 EVSSM 矩链自下一批收口第 1 刀起已收进图内 compute pass，不再是本分区的客户；
 *   点光 EVSSM 另住 :point_evssm。）
 *
 * 为什么现在拆：批 14.5 的 FSR-upscaler 是**第三个**图外 compute，接线代码天然长在本
 * 分区。留在 :passrec 会让它一边涨过文件长度红线、一边把两类布局责任混进一个文件——
 * 而这两类布局的**对账方式不同**（图内查编译图，图外只能查执行器现场）。
 *
 * 搬移性质：**纯搬移，非重写**。五个函数体逐行原样（git diff 可逐字核），只换了所在
 * 分区的 import 面。
 */

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :offgraph_declare;  // 五个申报名常量 + reportOffGraphViolation（申报面机制分区，B1）
import rlstd;
import rlvk;
import rllogger;
import vk_swapchain;     // izbPreFrame 按渲染 extent 重建 mask（批 14.3）
import vk_resources;
import frame_session;    // B2-4③′ 债-124：kFramesInFlight（RT 退役 due 帧计算）
import profiler;         // zone（IZB / FSR 帧首段与重建段观测）
import render_graph;     // RgPassKind + graphHasPassState（IZB 帧首门 = 图里有 izb_create pass）
import pass_vocabulary;  // kMeshletCullState（终图里图首 cull pass 的判据名）/ kIzbCreateState
import dynamic_render_graph;  // B2-4③′：graph 成员类型（meshlet 生产者/消费者声明改 desc）
import vulkan_utils;     // layoutDrift（图外布局对账的判定 + 值可读化，批 14.4b 步 2）
import fsr_upscaler;
import meshlet_cull_service;  // ★1-a2-i：逐簇视锥剔除（帧首图外 compute）
import rt_assembly;            // RTGI 逐帧 refit：updateTlasInstances / recordTlasBuild
import offgraph_sync;    // C1：首帧一次性读 skinned 三条边的实发次数（帧末对账的可观测读数）
import offgraph_contract;  // S4a：五个申报名常量的唯一主人（本分区的 offGraphEnter 调用点）
import pass_vocabulary;  // kTonemapState（批 14.5 FSR 认 tonemap pass）
import taa_jitter;        // contentShiftPx（批 14.5 第七批：申报给 FSR 的是内容位移，非投影注入量）

namespace RGL {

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

// ── 批 14.5 FSR ────────────────────────────────────────────────────────────────
// 批 14.5：FSR 的构造（Renderer ctor 调用；抽成方法是为了不把 ctor 的认知复杂度推过红线）。
// 判据与装配层 `assembleBackEnd` 的 fsrUsable **必须一致**——不一致的后果是「tonemap 的色
// 输入槽已烘进管线条目却没人写描述符」= 读到未初始化描述符，画面出垃圾且不指名，
// 所以这里**抛**而不是静默不构造。
void Renderer::initFsr() {
	const auto slot = resources->ensureFsrSampleSlot();
	if (!slot)
		throw std::runtime_error("Renderer: FSR 采样槽领取失败");
	// 三个输入 = 图事实，唯一来源 = `render_graph` 的查询面（债-129 S1a）。色输入优先级链
	// `ao_applied > taa_out > scene_hdr` 与「选 taa_out ⟹ 已在基空间 ⟹ jitterOffset 必须取
	// 0」这条不变量**整段搬进 `graphFsrColorInput`**（链与它的理由都在那儿，本处不重述）。
	// 收口前这里是三次现查 + 两次比较，而装配层 `computeFsrUsable` 另写一份**漏了
	// ao_applied 档**的条件集（4 条 vs 3 条）——两份判据各说各话正是这次正交化的病本体。
	// 🔴 判齐备只准用 `complete()`：那才是与装配层共享的**判据本体**，不是共享函数名。
	const auto inputs = graphFsrInputs(renderGraph.attachments);
	if (!inputs.complete())
		throw std::runtime_error(fmt::format(
			"Renderer: fsrEnabled 但编译图里缺 FSR 输入附件（color={} velocity={} depth={}）"
			"——装配层的 fsrUsable 判据与本处不一致 = 两处判据漂移",
			inputs.color ? static_cast<int32_t>(inputs.color->slot) : -1,
			inputs.velocity ? static_cast<int32_t>(*inputs.velocity) : -1,
			inputs.depth ? static_cast<int32_t>(*inputs.depth) : -1));
	fsrColorSlot = static_cast<int32_t>(inputs.color->slot);
	fsrColorBaseSpace = inputs.color->baseSpace;
	fsrVelocitySlot = static_cast<int32_t>(*inputs.velocity);
	fsrDepthSlot = static_cast<int32_t>(*inputs.depth);
	fsr = std::make_unique<RGL::FsrUpscaler>(vkDevice, *resources,
		swapchain->getRenderExtent(), swapchain->getExtent(), *slot, fsrTemporal);
}

// 只做**渲染网格变化后的重建**。构造不在这里（见 initFsr 的理由）；门关 = 一次指针判空。
// 位置仍在帧首段、logFirstFrameMemory 之前：重建是懒的，重建出来的资源要进
// first_frame 那笔账才不漏（批 9.5 同一病灶）。
void Renderer::fsrPreFrame() {
	auto z = zone("drawFrame.fsrPre");
	if (!fsr)
		return;
	const auto extent = swapchain->getRenderExtent();
	if (fsr->getRenderExtent() == extent)
		return;
	// vendor 的内部共享图按 maxRenderSize 定尺寸 ⟹ 渲染网格一变**必须**重建，且时域历史
	// 全丢（不是可选项，见 §1.12 第 4 条）。重建前 waitIdle（同 RT 缓存 / izb 规则）；
	// 重建往**同一个槽**重写输出描述符，管线条目里烘的槽号因此终身稳定。
	vkDevice.getDevice().waitIdle();
	initFsr();
}

// 图外编舞的**永久布局转换**原子原语（声明注释见 vkrenderer.cppm：为什么 barrier 与追踪表
// 必须由同一个量产出、以及为什么临时 sandwich 不得用它）。目前唯一用户 = 下面的 FSR velocity。
vk::ImageLayout Renderer::transitionAndTrack(vk::raii::CommandBuffer& cmd, size_t slot,
	vk::Image image, vk::ImageLayout newLayout, vk::ImageAspectFlags aspect,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	const auto before = attachmentLayouts[slot];
	// 同布局早退：一条命令都不发。判据的宽窄 = 「是否发 barrier」的判据，别改（声明处有理由）。
	if (before == newLayout)
		return before;
	// ⚠ barrier 的 newLayout 与写进追踪表的值**必须是同一个变量**——本原语存在的全部理由：
	//   一旦拆成两个字面量，表就与真实布局脱钩，而读表的护栏跟着退化成恒真的同义反复。
	const auto written = newLayout;
	vk::ImageMemoryBarrier2 b{};
	b.srcStageMask = srcStage;
	b.srcAccessMask = srcAccess;
	b.dstStageMask = dstStage;
	b.dstAccessMask = dstAccess;
	b.oldLayout = before;
	b.newLayout = written;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange = {aspect, 0, 1, 0, 1};
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(b);
	cmd.pipelineBarrier2(dep);
	attachmentLayouts[slot] = written;
	return written;
}

// FSR sandwich：只认 tonemap pass（其余 pass 零命令）。录在它**之前**、且此刻 tonemap
// 自己的 barrier 已在 :482 物化完 ⟹ 三个输入的真实布局就是追踪表里的值。
void Renderer::fsrTonemapPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list) {
	if (!fsr || pass.kind != RgPassKind::drawLight || pass.state != kTonemapState)
		return;
	// 两个图属输入的解析已提为 `fsrInputs()`：帧末覆盖对账要问「这帧到底该不该录」，
	// 判据必须与这里的早退**是同一个表达式**，否则「输入取不到所以没录」会被读成静默旁路。
	const auto inputs = fsrInputs();
	if (!inputs)
		return;
	const vk::Image colorImage = inputs->color;
	const vk::Image velocityImage = inputs->velocity;
	offGraphEnter(kWorkFsrUpscale);  // 批次 B1：门 = fsr 且两输入可解析，两者都过了才申报

	// ① 速度场在挂点处于 COLOR_ATTACHMENT_OPTIMAL —— 它是全图唯一不达 FSR 要求的输入
	//   （velocity pass 刻意没有下游消费者，布局停在 CAO 且因 attachmentLayouts 跨帧持久
	//   而下帧继续被当 oldLayout 用）。转换走 `transitionAndTrack` ⟹ barrier 的 newLayout 与
	//   写进追踪表的值是同一个变量，「漏写表」（债-72 形态：下帧 velocity 写 barrier 拿错
	//   oldLayout，症状隔一整帧、报错点无辜）在写法上不可能。
	//   自己转而不是让 vendor 转，是为了让「FSR 不改动图属资源布局」成为**结构性**事实，
	//   不依赖 vendor 内部对 SRV 选哪个布局（那会随上游版本漂）。
	//   转换目标取 `fsrInputLayout()`（= 向 vendor 申报的输入 state 所对应的布局，两者在
	//   fsr_upscaler_impl 里成对定义）⟹「转成 A 却申报 B」同样写不出来。
	transitionAndTrack(cmd, static_cast<size_t>(fsrVelocitySlot), velocityImage,
		fsrInputLayout(), vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eColorAttachmentOutput,
		vk::AccessFlagBits2::eColorAttachmentWrite,
		vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);

	// ② 护栏（14.4b 同款，从约定变断言）：色输入与深度进 FSR 前**必须已处于申报布局**，因为
	//   vendor 只在 `currentState != newState` 时才发 barrier（ffx_vk.cpp:1237）——申报错 =
	//   它跳过转换 = shader 在错误布局下读写。VVL 抓得到布局漂移，但报点在下一次使用处，
	//   归因成本高，所以在这里先喊出「进 FSR 之前就已经错」。
	// ⚠ 这里**没有**「速度场」那一支，不是漏写：velocity 的布局正确性现在由**结构**保证
	//   ——转换目标就是 `fsrInputLayout()`，而它与向 vendor 申报的 state 成对定义。原来那一支
	//   读的是 velocity 自己的追踪表槽，而上面那个转换块**无论走不走早退**都已把该槽写成申报
	//   布局 ⟹ 断言恒假。恒假由批 14.4b 步 0 的镜像探针实测确认（改 barrier 的 newLayout 护栏
	//   不响、改表才响）。删掉它没有减少任何保护：velocity 的洞改由**结构**堵（见上），而不是
	//   由一条恒假断言假装在堵。保留的这两支防的是**另一件事**：图把色/深度留在非申报布局就进
	//   FSR（图侧没转，FSR 管不着），那条职责本批一字未动。
	// 判定与值可读化走 `vulkan_utils::layoutDrift`（与上面 IZB 那处共用，批 14.4b 步 2）；
	// 后果说明（vendor 跳过转换）留在本处，不与 IZB 那份并。
	if (auto* lg = RLLogger::getInstance()) {
		const std::pair<std::string_view, int32_t> want[] = {
			{"fsr: 色输入附件", fsrColorSlot}, {"fsr: 深度附件", fsrDepthSlot}};
		for (const auto& [what, slot] : want)
			if (const auto drift = layoutDrift(what, fsrInputLayout(),
					attachmentLayouts[static_cast<size_t>(slot)]))
				lg->error("{} ⟹ vendor 会跳过布局转换。要么补转换、要么改申报", *drift);
	}

	FsrFrameInput in{};
	in.color = colorImage;
	in.depth = *resources->getDepthImage();
	in.velocity = velocityImage;
	in.nearPlane = list.fsrNear;
	in.farPlane = list.fsrFar;
	in.fovVertical = list.fsrFovVertical;
	in.exposure = list.sceneData.exposure;  // tonemap 将施加的曝光（scene data @56）
	// 批 14.5 第四批：把投影里那份抖动原样报给 FSR（口径 → FSR输入契约 §3）。
	// 取 FrameDrawList 而不是重算 = 申报值与实际注入值同源，不可能漂移。
	// 申报给 FSR 的**不是**投影注入量，而是它造成的**内容位移**（Y 轴反号）。
	// 申报 = **色输入实际带的内容位移**（唯一来源 = `initFsr` 的分支选择，见 fsrColorBaseSpace）。
	// 色输入是 `taa_out` 时它已在基空间、位移为 0（照投影抖动申报会让 FSR 再 un-jitter 一次）；
	// 其余分支带抖动。此前申报走**另一条独立链路**，与这里选中哪个分支毫无耦合。
	const auto colorShift = contentShiftPx(list.fsrJitterPx);
	const float shiftScale = fsrColorBaseSpace ? 0.0f : 1.0f;
	in.contentShiftX = colorShift.x * shiftScale;
	in.contentShiftY = colorShift.y * shiftScale;
	// 时域重置（vendor 靠它清内部历史）：首帧（没 dispatch 过）+ 同一份 `HistoryEvents`
	// 里的失效位（首帧 / resize / 相机跳切）。B2 之前这里只认 `fsrDispatchedOnce`，
	// resize / 跳切后 FSR 会拿另一个视图/尺寸的历史继续升频（鬼影）。
	in.reset = !fsrDispatchedOnce || invalidatesTemporalHistory(list.historyEvents);
	if (!fsrDispatchedOnce) {
		if (auto* lg = RLLogger::getInstance())
			// 申报量进这条诊断的理由（批 14.5 第四批）：它是**成对约束的一半**，而错了
			// 不报错——vendor 对 jitterOffset 零校验（只在 |j|>1 时 warn）。开了 fsr_jitter
			// 却因链路某处断掉而恒报 0，画面只是"抖动白加了"，没有任何信号会喊。
			// ⚠ 打印的是**内容位移**（不是投影注入量，两者 Y 反号）——第七批曾因读成注入量而误判。
			lg->info("FSRDIAG near={} far={} fov={} exposure={} contentShift=({},{})",
				in.nearPlane, in.farPlane, in.fovVertical, in.exposure,
				in.contentShiftX, in.contentShiftY);
		fsrDispatchedOnce = true;
	}
	fsr->recordFrame(cmd, in);
	// ③ FSR 输出 → tonemap 采样读：**必须补执行依赖**（缺了是 UB，不是"可能慢一点"）。
	//   为什么图属 barrier 覆盖不到：FSR 的输出图不是图附件（零拷贝烘采样槽），而本 pass
	//   的全部图 barrier 都物化在 `fsrTonemapPassPre` **之前**（`vkrenderer_passrec.cppm`
	//   的 `emitBarriers(pass.barriers)` → 本函数 → `beginPassRendering`，后者体内零 barrier）。
	//   vendor 侧也不补：它只在每个 job **前** flush（`ffx_vk.cpp:4026`），最后一个写 UAV 的
	//   job 之后什么都不发，`ffx_fsr3upscaler.cpp` 里 grep 不到任何 barrier/sync。
	//   ⚠ **VVL 抓不到**：布局本身是对的（输出常驻 GENERAL，GENERAL 可采样），缺的只是
	//   compute-write → fragment-read 的**顺序**。
	//   曾怀疑它是"时域档发糊"的根因（失效形态确实吻合：静止 + 无抖动时「读到上一帧」与
	//   「读到本帧」内容相同 ⟹ 看不出问题；开抖动则上一帧 = 另一个亚像素相位）。
	//   **实测否证**：补完后交付档 6.778→6.849，没动。真根因是申报 Y 反号，见 §1.19 §二。
	//   **但它必须留着**——缺执行依赖是 UB，与"是不是某个症状的病灶"无关；驱动换个调度
	//   就可能真读到上一帧，而那种错一次只会让人以为是着色器问题。
	{
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		b.srcAccessMask = vk::AccessFlagBits2::eShaderWrite;
		b.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
		b.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
		b.oldLayout = b.newLayout = vk::ImageLayout::eGeneral;  // 不做布局转换，只要顺序
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = fsr->outputImage();
		b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(b);
		cmd.pipelineBarrier2(dep);
	}
	// vendor 的 VK 后端逐 job 走 `vkCmdBindDescriptorSets` ⟹ CB 已被切进 classic 模式，
	// heap 绑定作废（坑 9 的新实例，VVL 会点名下一次 mesh draw「heap was not bound」）。
	// tonemap 之后还有 pass（imgui 叠加层等），所以这里**立刻**重绑，不能等下一帧的
	// recordFixedDataPath。
	bindDescriptorHeaps(cmd);
}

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
		if (auto* logger = RLLogger::getInstance())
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
std::expected<void, Error> Renderer::ensureOffscreenAttachments(vk::Extent2D extent,
		uint64_t frame, std::vector<RtAttachment*>& offscreenRt) {
	auto z = zone("drawFrame.offscreen");  // 批 9.5 观测：offscreen RT 幂等 ensure（稳态 = 查表）
	// P2-I I1：点光可见度 buffer 随渲染 extent 刷新（尺寸/active 不变 = 幂等空转）。
	if (auto refreshed = resources->refreshPointVisibilityBuffer(extent); !refreshed)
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
		// 穷尽 switch 把「这一档占不占 RT 缓存、走哪个 aspect」变成编译期必答。
		vk::ImageAspectFlags rtAspect = {};
		switch (att.kind) {
			case RgAttachmentKind::swapchain:  // 后缓冲：录制期按 imageIndex 解析，不占 RT
			case RgAttachmentKind::depth:      // 主深度图：Resources 持有
				continue;
			case RgAttachmentKind::offscreen:
				rtAspect = vk::ImageAspectFlagBits::eColor;
				break;
			case RgAttachmentKind::depthOffscreen:
				rtAspect = vk::ImageAspectFlagBits::eDepth;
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
			// externalImage 的资源归模块（EVSSM 矩图由 EvssmShadow 在 RT 缓存里 ensure），
			// 布局也归模块且恒定 ⟹ 执行器既不 ensure 也不追踪它的布局。它不进
			// `attachmentLayouts` 的任何计划（graphPlansImageLayout == false），这里 continue
			// 的安全性同样来自那条不变式而不是"记得写 continue"。
			case RgAttachmentKind::externalImage:
				continue;
		}
		const auto fmt = RGL::resolveRgFormat(att.format, swapchain->getFormat().format);
		// 尺寸：声明了独立 extent 就用它，否则跟随 swapchain（× extentScale，批 15.3B：
		// ssr_trace 半分辨率——缩放口径与 ensureSsrTraceSlot 共用 scaleRtExtent，两处各写
		// 一份 floor = 每帧重建）。阴影图必须独立——绑在窗口尺寸上会让阴影 texel 密度随
		// 窗口变，且每次 resize 白白重建整张图。能力观测批 1 起「独立优先」也收进
		// resolvedRtExtent（第二个消费者 = /state 能力段的 width/height，公式不再有两份）。
		const vk::Extent2D rtExtent = resolvedRtExtent(att.extent, att.extentScale, extent);
		// B2-4③′ 债-124：extent 漂移 → 退役（判据与本体见 requestRetireOnDrift）。
		requestRetireOnDrift(*rtCache, att.name, rtExtent, frame);
		// compute pass 档第二刀：storageImage 输出必须走**规格入口**（老四参入口只给
		// SAMPLED_IMAGE、image usage 不含 STORAGE ⟹ storage view 非法）。规格必须与启动期
		// 模块烘 shader object 时的那份**逐项一致**（采样项在前、storage 项由 ensure 的
		// storageImage 归一化追加），否则 checkSpec 的项数对账会当场报漂移。
		auto rtResult = [&]() -> std::expected<RtAttachment*, Error> {
			if (!att.storageImage)
				return rtCache->ensure(att.name, rtExtent, fmt, rtAspect);
			RtAttachmentSpec spec{};
			spec.aspect = rtAspect;
			spec.storageImage = true;
			spec.descriptors.push_back(RtDescriptorSpec{
				.range = vk::ImageSubresourceRange{rtAspect, 0, 1, 0, 1},
				.type = vk::DescriptorType::eSampledImage,
				.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
				.heapSlot = std::nullopt,
			});
			return rtCache->ensure(att.name, rtExtent, fmt, spec);
		}();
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

std::optional<Renderer::FsrInputs> Renderer::fsrInputs() {
	// 两个图属输入按**编译图里的附件名**去 RT 缓存取（drawFrame 的 ensureOffscreenAttachments
	// 已在 pass 循环之前跑完 ⟹ 此处必已存在；取不到就是装配错，直接不录而不是崩）。
	// 不在调用点传 VkImage 的理由：那要把本文件私有的 SlotResolver 暴露进接口分区。
	const auto attImage = [this](int32_t slot) -> vk::Image {
		if (slot < 0)
			return {};
		auto* att = rtCache->find(renderGraph.attachments[static_cast<size_t>(slot)].name);
		return att ? static_cast<vk::Image>(att->image.image) : vk::Image{};
	};
	const FsrInputs inputs{attImage(fsrColorSlot), attImage(fsrVelocitySlot)};
	if (!inputs.color || !inputs.velocity)
		return {};
	return inputs;
}

}  // namespace RGL
