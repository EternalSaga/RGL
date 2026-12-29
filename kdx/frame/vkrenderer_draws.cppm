module;
module vk_renderer:draws;
import kdxfmt;

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vkerror;
import shader_registry;
import state_kit;
import cull_driver;
import profiler;
import diagnostics;
import frame_draw_list;  // segmentSpan（段名 → draw 序列）
import light_predicates;  // hasEffectiveForwardPointLightOf（无前向点光时跳过 point_shadow 全屏 draw）
import pass_vocabulary;   // kPointShadowState（点光阴影 pass 的 state 名）
import meshlet_shadow_args;  // ★M-1b：MeshletShadowArgsService::upload + 间接 buffer 句柄
import shadow_blackbox;      // 债-140 A1 黑匣子接线（帧记录填充住在该模块，宿主守 500 行红线）
import mdi_rows;             // ★M-1b：kMdiShadowRowStride（MDI 步长唯一真相源，不写字面 24）
import material_types_generated;  // DrawArgs
import render_graph;

// 图内 **draw 执行原语**分区（compute pass 档第一刀拆出；先例 = render_list:mdi、
// vkrenderer:offgraph 的「宿主顶线按职责拆」）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// `:passrec` 的本体职责 = **帧与 pass 循环编舞**（会话开场、固定数据通路、SlotResolver、
// pass 循环、present）；本分区 = **一条 pass 的 draw 怎么变成 vk 命令**（三路分发
// executePassDraws、单条 drawOne、克隆重放、簇叠加段、MDI 行表落 GPU）。两半的失效形态
// 不同轴：编舞错 = 整帧命令流顺序/时序错；原语错 = 某一段 draw 的参数或状态错。
// 触发点 = `:passrec` 实测 497/500 代码行贴线，而 compute pass 档要在 pass 循环加分支——
// 护栏纪律「贴着上限就主动拆到有余量，别等下一个改动撞墙」（用户拍板）。
//
// 🔴 **纯搬移，零行为改动**：六个函数体逐字迁自本模块 `:passrec`（含全部注释）；成员函数
// 声明仍在 vkrenderer.cppm 类内（定义换单元 = 模块内自由），命令流逐条不变。判据 =
// 四枚截图锚逐位不变（交付报告）+ `just gates`。

namespace Knodax {

namespace {

/**
 * ★M-1b（§19.2 D3 参数序红线）：`vkCmdDrawMeshTasksIndirectEXT` 的**唯一具名入口**。
 *
 * 真实签名 = `(commandBuffer, buffer, offset, drawCount, stride)`（vulkan_core.h:27021）。
 * spike §6.3 的 M4 教训：`offset == drawCount == 2` 这类"两个数相等 ⟹ 互换测不出东西"
 * 曾让参数序变异静默存活 ⟹ 本入口的形参名逐一对应 vkCmd 语义，且**全项目只此一处**调用
 * （行步长取 kMdiShadowRowStride = 24，而实测行数 1530/偏移 KB 级/12 的命令尾——四个数
 * 两两不等，互换必现形；`just test-all` 的自证回路 + A4 阳性对照是它的牙）。
 * @param cmd          本帧命令缓冲（录制期）
 * @param buffer       行表 VkBuffer（MeshletShadowArgsService 的 ring 整张）
 * @param offsetBytes  行表字节偏移（= DrawCall::argsOffset，同源 pair 的一半）
 * @param drawCount    行数（> 1，调用方守；VUID-07090 的边界核对在 upload 采集两侧都拦）
 * @param strideBytes  行步长（= kMdiShadowRowStride，调用点不许写数值）
 */
void recordMeshTasksIndirectEXT(vk::raii::CommandBuffer& cmd, vk::Buffer buffer,
	uint64_t offsetBytes, uint32_t drawCount, uint64_t strideBytes) {
	cmd.drawMeshTasksIndirectEXT(buffer, offsetBytes, drawCount, strideBytes);
}

}  // namespace

// 单个 mesh draw：push DrawArgs（pushDataEXT）→ bindShaders → drawMeshTasksEXT
//（★M-1b：drawCount > 1 = 唯一判据，第三条换成一次 MDI 展开，见接口注释）。
void Renderer::drawOne(vk::raii::CommandBuffer& cmd, const DrawCall& call) {
	const auto& entry = registry.entry(call.pipeline);
	cmd.pushDataEXT(vk::PushDataInfoEXT(
		entry.pushDataSet, vk::HostAddressRangeConstEXT(call.pushData.data(), call.pushData.size())));
	entry.pipeline.bindShaders(cmd);
	if (call.drawCount > 1u) {
		// 行表载体必然在位：prepareMdiShadowRows 已在 pass 循环前把段写好并核对过服务指针
		// （段非空而指针空 = 那里已 throw，走到这里 mdiShadowArgs 非空是构造性事实）。
		// 债-140 §27 直派模拟（gfx1151 workaround，上游 Mesa#16670，判据 → §26/§27）：条目位与
		// task SPV 变体同源（addShadowMeshletMdiEntry 唯一产地）⟹ grid X = 段行数直派，行表/
		// push/上传/消费全同；行消费契约的 CPU 算式 = mdi_rows::mdiDirectEmu*（测试钉）。
		if (entry.directTaskDispatch)
			cmd.drawMeshTasksEXT(call.drawCount, 1, 1);
		else
			recordMeshTasksIndirectEXT(cmd, vk::Buffer{mdiShadowArgs->buffer()}, call.argsOffset,
				call.drawCount, kMdiShadowRowStride);
		profilerAddMdi(call.drawCount);  // mdi.count/mdi.rows + draw.count 的逻辑口径修正
		return;
	}
	cmd.drawMeshTasksEXT(call.groupCount, 1, 1);
}

// ★M-1b：录制期行表落 GPU（契约与四道 fail-fast 见 vkrenderer.cppm::prepareMdiShadowRows 声明）。
void Renderer::prepareMdiShadowRows(const FrameDrawList& list, uint32_t frameSlot) {
	// 债-140 **A1 黑匣子**（门 diagnostics.blackbox，门关首行即退 = 逐位不变）。
	// 为什么在**判空之前**、而不是贴着 upload：① 对照臂（mdi_shadow=false → 零段）必须也能
	// 留下"开录"证据，否则"黑匣子坏了"与"没东西可记"同形；② 记录内容全部取自 CPU 侧的段
	// 数据（不读 ring，本机统一内存读回是恒真判据 ★1-a0），upload 前后逐字相同；③ upload
	// 被拒是 throw = 本帧直接死，记在之前反而留下"它想写什么"的现场。
	// 接线为什么不在这里展开：见 kdx/shadow_blackbox.cppm 文件头（宿主守 500 行红线）。
	recordShadowMdiBlackbox(list, session.frameNumber(), mdiShadowArgs);
	if (list.mdiSegments.empty())
		return;  // 门关 / 回落 = 零 upload 零新命令（逐位不变的构造性保证；首行判空即全退）
	// 债-143 CPU 断言（常开，不经门；只读不拦，口径与限流 → shadow_blackbox 接口注释）。
	auditShadowMdiRows(list, session.frameNumber());
	// 🔴 雷 3 定案：以下每一条按构造都不可达（采集期预检全数拦下 + 装配层同点接线），
	// 到达 = 接线 bug，一律 throw —— upload 被拒后照常提交 = GPU 拿陈旧行表画影子，
	// 「画面错但没有任何信号」正是 §19.8 第 3 条与债-105 反复堵的形态。
	if (mdiShadowArgs == nullptr)
		throw std::runtime_error(fmt::format(
			"mdi shadow: draw list 带 {} 段但行表载体未挂（装配层 setMeshletShadowArgsService "
			"漏接或 MeshletAssembly 生命周期错位）", list.mdiSegments.size()));
	// MDI DrawCall 条数 = 段数（每段恰一条 draw；分家 = A5 读数骗人 + 某级联读陈旧行）。
	uint32_t mdiCalls = 0;
	for (const auto& call : list.shadowCalls)
		if (call.drawCount > 1u)
			++mdiCalls;
	if (mdiCalls != static_cast<uint32_t>(list.mdiSegments.size()))
		throw std::runtime_error(fmt::format(
			"mdi shadow: shadowCalls 内 drawCount>1 条目 {} ≠ mdiSegments {}（行表与 draw 分家）",
			mdiCalls, list.mdiSegments.size()));
	// 🔴 债-140 第三击 ①：描述符堆**槽内容**对账（门 = diagnostics.heap_slot_audit，默认关）。
	// 为什么在 upload 之前：要判的是"本帧录制时这个槽里还是不是构造期写进去的那份字节"。放在
	// upload 之后读，会把"槽被改写"与"行内容写错"两类现场混在一起（虽然它们是不同的内存）。
	// zone = 开销量具（沿用上批教训：帧墙钟的 run-to-run 带比被测量大几个数量级，量不动它）。
	if (diagnostics().heapSlotAudit) {
		auto z = zone("heapSlotAudit");
		mdiShadowArgs->auditAndLog(frameSlot, list.mdiSegments.size());
		mdiShadowArgs->auditEntrySlotsOnce();  // 全部 8 枚槽，不只 34
	}
	uint32_t tasks = 0;  // 债-113：本帧 MDI task 数（= Σ 段锚）。上界 = 总行数（不变量 4 逐行守
	                     // gcX ≤ 1 ⟹ tasks ≤ rows ≤ ring 容量），uint32_t 内不会回卷
	for (const auto& seg : list.mdiSegments) {
		if (seg.frameSlot != frameSlot)
			throw std::runtime_error(fmt::format(
				"mdi shadow: 段 c{} 自带 frameSlot {} ≠ 本帧录制槽 {}（写错槽 = 踩在途帧读，"
				"ring×2 前提破）", seg.cascadeIndex, seg.frameSlot, frameSlot));
		if (auto err = mdiShadowArgs->upload(seg.frameSlot, seg.firstRow, seg.rows); err)
			throw std::runtime_error(fmt::format("mdi shadow: c{} upload 被拒 —— {}",
				seg.cascadeIndex, *err));
		tasks += seg.taskCount;
	}
	// 债-113：`mdi.tasks` 入账 = 全部段真的落进 ring 之后（与 mdi.count/mdi.rows 同为录制期口径；
	// 为什么不在 drawOne、也不在采集侧 → profiler.cppm::profilerAddMdiTasks 声明注释）。
	profilerAddMdiTasks(tasks);

}

/**
 * 克隆管线重放（Phase 10 批 10.5 picking / 10.7 highlight 共用）：逐 opaque 段 draw，
 * 把原 draw 的管线换成指定用途的克隆条目后重录一遍。
 *
 * 不走 cull/DGC：可见性由 depth 测试保证（借 scene depth），点选/高亮正确性与剔除无关。
 * 非 model 族 draw（天空盒/光）无克隆条目 = 跳过。
 *
 * @param slotFilter 空 = 不过滤（picking：整段重放）；非空 = 只重放 objectSlot ∈ 集合的
 *   draw（highlight：选中实体及其子树，判据 = highlightMatches）
 */
void Renderer::replayClonedPass(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
	ClonePurpose purpose, std::span<const uint32_t> slotFilter, bool includeTransparent) {
	uint32_t clonedDraws = 0;  // 批 9.5：实际发出的 draw 数（跳过项不计）
	auto replaySpan = [&](std::span<const Knodax::DrawCall> seg) {
	for (const auto& call : seg) {
		if (!slotFilter.empty()) {
			// objectIndex 在 pushData 里（DrawArgs 4B，同 cull_driver 的 reinterpret 手法）；
			// 推数据不足 = 该 draw 不是 model 族，跳过（非 model 族本来也没有克隆条目）
			if (call.pushData.size() < sizeof(Knodax::DrawArgs))
				continue;
			const auto* args = reinterpret_cast<const Knodax::DrawArgs*>(call.pushData.data());
			if (!highlightMatches(slotFilter, args->objectIndex))
				continue;
		}
		auto clone = registry.cloneEntryFor(purpose, call.pipeline);
		if (!clone)
			continue;
		const auto& entry = registry.entry(*clone);
		cmd.pushDataEXT(vk::PushDataInfoEXT(entry.pushDataSet,
			vk::HostAddressRangeConstEXT(call.pushData.data(), call.pushData.size())));
		entry.pipeline.bindShaders(cmd);
		cmd.drawMeshTasksEXT(call.groupCount, 1, 1);
		++clonedDraws;
	}
	};
	replaySpan(segmentSpan("opaque", list));
	if (includeTransparent && list.transparentStart < list.calls.size())
		replaySpan(std::span<const Knodax::DrawCall>{
			list.calls.data() + list.transparentStart,
			list.calls.size() - list.transparentStart});
	profilerAddDraws(clonedDraws);  // 批 9.5：picking/highlight 克隆重放段（门默认关 = 0）
}

void Renderer::replayVelocitySkinnedPass(vk::raii::CommandBuffer& cmd, const FrameDrawList& list) {
	// D 批（债-35 ②）+ 债-212：重放「有蒙皮数据」或「本帧刚体搬动过」的对象。
	// 两者都不满足时一条 draw 都不发 ⟹ 静态非动画对象的像素在速度附件里仍是全屏 pass
	// 写下的相机/自旋值，**逐字节不变**（这条是门关/静态对象的回归基准）。
	// moved = absolute 世界矩阵变了（不随渲染原点跳，见 render_list.cppm 那条注释）；
	// 非蒙皮槽的 skin 表 jointCount=0 ⟹ skinning.slang::skinVertex 首行早退走恒等，
	// prevClip 用上一帧对象矩阵算 ⟹ 同一条管线直接产出物体自身速度，不用换管线。
	const auto seg = segmentSpan("opaque", list);
	const auto& sd = list.sceneData;
	const auto& skins = sd.objectSkins;
	const auto& moved = sd.movedObjectSlots;
	uint32_t skinnedDraws = 0;
	for (const auto& call : seg) {
		const auto* args = reinterpret_cast<const Knodax::DrawArgs*>(call.pushData.data());
		if (args == nullptr || args->objectIndex >= skins.size())
			continue;
		const auto slot = args->objectIndex;
		const bool objectMoved = slot < moved.size() && moved[slot] != 0u;
		if (skins[slot].jointCount == 0u && !objectMoved)
			continue;
		auto clone = registry.cloneEntryFor(ClonePurpose::velocitySkinned, call.pipeline);
		if (!clone)
			continue;  // 非 model 族无克隆（天空/光），跳过而非造空 draw
		const auto& entry = registry.entry(*clone);
		cmd.pushDataEXT(vk::PushDataInfoEXT(entry.pushDataSet,
			vk::HostAddressRangeConstEXT(call.pushData.data(), call.pushData.size())));
		entry.pipeline.bindShaders(cmd);
		cmd.drawMeshTasksEXT(call.groupCount, 1, 1);
		++skinnedDraws;
	}
	profilerAddDraws(skinnedDraws);
}

// pass draw 三路分发：drawLight 固定全屏单 group（无 push constant）/ opaque 段 GPU culling（DGC execute 或读回重放，能力位自动切换）/ 普通段逐 draw。
// Phase 10 批 10.5/10.7：picking 与 highlight pass 走第〇分支 = 克隆管线重放（见函数体注）。
void Renderer::executePassDraws(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list, uint32_t frameSlot) {
	if (pass.state == "picking") {
		// GPU id 点选（批 10.5，D3）：逐 opaque 段 draw 用**克隆条目**重放——heap slot
		// 绑定/scene data 全 bindless 已就位（recordFixedDataPath 在 pass 循环前），
		// per-draw 只差 push 的 DrawArgs(objectIndex)。不走 cull/DGC（遮挡由 depth
		// 测试保证，点选正确性与剔除无关）；非 model 族 draw（天空盒/光）无克隆 = 跳过。
		replayClonedPass(cmd, list, ClonePurpose::picking, {}, /*includeTransparent=*/true);
	} else if (pass.state == "velocity_skinned") {
		// D 批（债-35 ②）：蒙皮对象速度 prepass。只重放有蒙皮数据的 draw（非动画对象零 draw），
		// 走 velocitySkinned 克隆管线（binding 60/61 读上一帧历史 buffer）。门关 = 图里没这条 pass。
		replayVelocitySkinnedPass(cmd, list);
	} else if (pass.state == "highlight") {
		// 点选高亮（批 10.7 / 网格编辑器批）：与 picking 同机制，按 **objectSlot 集合**过滤
		// （选中实体 + 子树；判据 = highlightMatches）。按材质过滤会让同预设实体一起亮。
		// 无选中 = highlightSlots 空 = 整段跳过（本 pass 零 draw，Esc 取消即走这条）。
		if (list.hasSelection)
			replayClonedPass(cmd, list, ClonePurpose::highlight, list.highlightSlots);
	} else if (pass.kind == RgPassKind::drawLight) {
		drawLightPass(cmd, pass, list);
	} else if (pass.drawSource == "opaque" && cullDriver.drivesDraws()) {
		// GPU culling 路（手术 3：双路提交迁 CullDriver::executeOpaqueSegment——
		// DGC execute（NVIDIA）/ 读回重放（RADV，args = CPU 位级真相源 → BIT-IDENTICAL）
		// 能力位自动切换，重放顺序契约见其类注释）。
		// 债-30 方案 C：判据是 drivesDraws() 而非 active()——`cull_replay` 为 cpu/gpu_lagged
		// 时 draw 由 CPU 剔除结果驱动，落下面那条通用 segmentSpan + drawOne 路（两者参数同源
		// CPU args ⟹ 逐位同，实测截图 SHA256 相同，docs/cpu_perf_plan.md §4）。
		cullDriver.executeOpaqueSegment(cmd, list, registry, frameSlot);
	} else {
		const auto seg = segmentSpan(pass.drawSource, list);
		// 批 9.5：整段一次性入账（每 pass 一次调用，不是每 draw 一次——观察者效应约束）
		profilerAddDraws(static_cast<uint32_t>(seg.size()));
		for (const auto& call : seg)
			drawOne(cmd, call);
		// 簇化轴 ★1-a1ii-α：影子叠加段 = opaque 段之后盲执行（同 pass 同动态状态；正常档
		// 与底共面 + eLess ⟹ 零像素写入，A1/A2 逐位不变的构造性保证）。独立向量不进
		// 候选序对账（FrameDrawList::meshletCalls 注释）；`cull_replay=gpu_sync` 走上面
		// cullDriver 分支 = 本分支不执行 = 叠加静默跳过（本批不接 DGC，★1-b 再议）。
		// 门 meshlet.assets 关 = 空向量 = 零 draw 零开销。
		// ★0.5-b2：叠加 draw 自带深度比较（coplanar = equal/ne 时 loop 前 set loop 后复原，
		// 复原目标 = 本 pass 段首 applyDynamicState 用的值）；off/门关 = 零 set，本 pass 的
		// 命令流与旧逐 bit 同（→ executeMeshletOverlay 注释）。
		if (pass.drawSource == "opaque")
			executeMeshletOverlay(cmd, list,
				stateKit.stateFor(pass.state).depthCompareOp);
	}
}

void Renderer::drawLightPass(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list) {
	// 空跑裁剪（2026-12-28，阶段 0B 加可见度 active 门）：前向灯表没有有效点光、或点光可见度
	// buffer 未激活（`di.restir` 下 header words=0：`light.frag` 跳过前向点光、透明段 1.0 旁路）
	// 时 point_shadow 输出不被任何点光分支读取，跳过全屏 draw = 不读 G-buffer、不写可见度
	// SSBO；pass 的 clear/布局链留在图里，light 读边无需改拓扑。
	if (pass.state == kPointShadowState
		&& (!resources->pointVisibilityActive()
			|| !hasEffectiveForwardPointLightOf(list.sceneData.lightArray)))
		return;
	// Phase 7 D1 / Phase 8 ①：固定全屏单 group draw（无 push constant；采样描述符 baked 在
	// shader object 的 extra mapping，输入 RT 的 CAO→SRO 布局转换已由 pass.barriers 完成）；
	// 条目按 pass.state 名解析（"light"/"tonemap"，构造期校验过必命中）。
	registry.entry(fullscreenPipelineIdx.at(
		pass.entryState.empty() ? pass.state : pass.entryState)).pipeline.bindShaders(cmd);
	cmd.drawMeshTasksEXT(1, 1, 1);
	profilerAddDraws(1);  // 批 9.5：drawLight 档（light/tonemap/ao/taa）恒 1 draw
}

void Renderer::executeMeshletOverlay(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
	vk::CompareOp passDepthCompareOp) {
	if (list.meshletCalls.empty())
		return;  // 门关 / 无叠加条目 = 零 draw 零命令（连深度 set 都不发）
	// ★0.5-b2 共面双臂：叠加 draw 携带自己的深度比较（`meshlet.coplanar` = equal/ne，
	// 装配 = wireMeshletOverlayDepthCompare → setter）。
	// 🔴 nullopt（off / 门关）⟹ 本函数**一条 setDepthCompareOp 都不发** ⟹ 门关与 off 档
	// 的动态状态序列逐 bit 不变 = A1 判据的构造性保证（改这条 = 撞 A1 红线）。
	// equal/ne = loop 前 set、loop 后复原 pass 原值：状态窗口恰好盖住叠加那几条 draw，
	// pass 与旧路径的状态序列不动（旧路径 draw 已在本 loop 之前提交；后续 pass 各有段首
	// applyDynamicState，复原本身也不被它们观察到——复原只是把「叠加自己改的」还原，
	// 让本函数对 pass 外零影响，RADV「显式 set ≠ 从不 set」教训的防御性写法）。
	const bool overrideCompare =
		meshletOverlayDepthCompareOp && *meshletOverlayDepthCompareOp != passDepthCompareOp;
	if (overrideCompare) {
		cmd.setDepthCompareOp(*meshletOverlayDepthCompareOp);
		profilerAddCommands(1);  // 批 9.5 vkcmd.count 口径：与 applyDynamicState 同法入账
	}
	profilerAddDraws(static_cast<uint32_t>(list.meshletCalls.size()));
	for (const auto& call : list.meshletCalls)
		drawOne(cmd, call);
	if (overrideCompare) {
		cmd.setDepthCompareOp(passDepthCompareOp);
		profilerAddCommands(1);
	}
}

}  // namespace Knodax
