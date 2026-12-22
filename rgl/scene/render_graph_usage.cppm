export module render_graph:usage;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rlvk;

// usage 推导表 + 四个 kind 谓词（2026-10-15 批次 B2-3 自 render_graph_impl 拆出，解该文件
// 500 代码行红线；先例 = :formats / :decorate / :rtslot 三次同款拆分）。
//
// 为什么这一批**一起**搬而不是各搬各的：它们是同一条链的源头——`usageInfo` 决定 barrier 的
// 布局/stage/access，四个谓词决定 aspect / 是否图属 RT / 走不走深度面 / 帧首丢不丢布局。
// 全仓按 kind 或 usage 分派的地方最终都落到这七个函数上，把它们放在一个文件里，"加一档要
// 回答哪几个问题"就是一次 grep 能问完的事。
//
// 为什么是**接口分区**（`export module`）而不是实现分区：这七个函数只被本模块的兄弟分区
// （:impl）消费，主接口 `render_graph` 里没有它们的声明 ⟹ 外部模块 import 不到它们，
// 公开面一个名字都没多（形态先例 = `ecs:frame_diag`）。写成实现分区就得把声明抬进主接口，
// 那是为了搬文件而扩大 API。
//
// 🔴 四个 kind 谓词必须保持**穷尽 switch、无 default**，`usageInfo` / `isWriteUsage` /
// `isReadUsage` 同理。理由逐字写在下面的注释块里，一句话版：`-Wswitch` 只对「switch 缺
// case」出声，写了 default 就永远不缺；兜底 = 新档静默按 image 走完全链（§7.10 点名的形态）。

namespace RGL {

/**
 * usage 推导三元组：目标布局 + 管线 stage + access mask。
 *
 * 🔴 `layout` 是 **optional**，而 nullopt 有明确语义 = 「这个 usage 作用在**没有布局**的资源上」,
 * 也就是 buffer 档（`storageRead` / `storageWrite`）。这不是为了少写一个分支，而是把
 * **plan-only 红线做成类型**：`planBarrier` 与 `planBeginRenderingEntry` 拿到 nullopt 必须早退,
 * ⟹ "buffer 附件出现在 image barrier 计划里"这件事在代码路径上写不出来（判据 =
 * `tests/test_attachment_buffer.cppm`「buffer 档不进 barrier 计划」那条）。
 * 反过来的写法（layout 给个 `eUndefined` 兜底）会把这条红线降级成"记得写注释"——而 eUndefined
 * 作 newLayout 是**合法**的 Vulkan 值，VVL 不报，静默程度与 §7.10 那条 aspect 回落同级。
 */
struct UsageInfo {
	std::optional<vk::ImageLayout> layout;
	vk::PipelineStageFlags2 stage;
	vk::AccessFlags2 access;
};

/**
 * usage → {layout, stage, access} 推导表（接口注释速览的权威实现，单一真相源）：
 * colorWrite→CAO/ColorAttachmentOutput/读+写；depthWrite→DSAO/读+写/Early+LateFragmentTests；
 * sampleRead→SRO/ShaderRead/AllGraphics|ComputeShader；transferRead→TsrcO/TransferRead/Transfer；
 * transferWrite→TdstO/TransferWrite/Transfer；storageImageRead→General/ShaderRead/Compute；
 * storageImageWrite→General/ShaderWrite/Compute。
 *
 * 🔴 **colorWrite 的 access 是读+写**（P2b 实测补的，与 depthWrite 同形）：一个颜色附件
 *   在一个 pass 里既可能被 load（读，`LOAD_OP_LOAD`）又可能被 store/clear（写）。只给
 *   WRITE 时，若前一个使用者在别的布局（例：透射背景副本 sampleRead 之后），那条
 *   SRO→CAO 的布局转换会写图，而紧随其后的 `vkCmdBeginRendering` 以 LOAD 读它 →
 *   syncval 报 `READ_AFTER_WRITE ... must allow COLOR_ATTACHMENT_READ`（two_story +
 *   `--sync` 实测 10 条）。多给 READ 位只多一次无谓等待、不改像素，与 depthWrite 已经
 *   含 read 的口径一致。
 *
 * 🔴 **sampleRead 的 stage 必须是 AllGraphics | ComputeShader**（渲染图 compute pass 档
 * 第一刀改宽，此前只有 AllGraphics）：`VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT` **不包含**
 * compute 阶段（spec synchronization-pipeline-stages 的位定义），而 compute pass 以
 * sampleRead 采样深度/法线/G-buffer 是内建形态（rtgi_trace 读 G-buffer 就是这一档）。
 * dst 侧漏 compute ⟹ barrier 不覆盖 compute shader 的读 = **静默漏同步**（VVL syncval 对
 * "布局对、缺顺序"本就是实测盲区，§4/N3）；src 侧漏 compute ⟹ 上一档 usage 作 src 时
 * 同样漏。改宽的代价 = 图形-only 消费者的 barrier 宽一档（多一次跨阶段等待，无正确性
 * 影响、无像素变化）；本表同时喂 barrier 的 src 与 dst，两侧一起被修。
 *
 * 🔴 depthWrite 的 stage 必须是 **Early | Late 两段并集**（syncval 实测：只给 Early 时
 * VVL 报 `WRITE_AFTER_WRITE hazard ... layout transition ... previously written at the end
 * of the render pass instance by the attachment storeOp`）。依据 spec
 * `synchronization-pipeline-stages`：EARLY_FRAGMENT_TESTS 覆盖早期深度测试与该格式附件的
 * **load**（clear）操作，LATE_FRAGMENT_TESTS 覆盖晚期深度测试与该格式附件的 **store** 操作
 * ——本表同时当 barrier 的 src（上次 usage）与 dst（本次 usage）用，作 src 时漏掉 Late
 * 就等于"深度写入不需要等"，作 dst 时漏掉 Late 就等于"本 pass 不在晚期写深度"。
 * 两段并集是 spec 允许的最小覆盖（不是兜底 AllGraphics；IZB 图外 barrier 用 AllGraphics
 * 是另一条路径，见 izb_shadow_impl）。
 * @param u 附件角色
 * @return 推导三元组（枚举穷尽，末条 return 不可达）
 */
export UsageInfo usageInfo(RgUsage u) {
	using Stage = vk::PipelineStageFlagBits2;
	using Acc = vk::AccessFlagBits2;
	switch (u) {
		case RgUsage::colorWrite:
			return {vk::ImageLayout::eColorAttachmentOptimal, Stage::eColorAttachmentOutput,
				Acc::eColorAttachmentRead | Acc::eColorAttachmentWrite};
		case RgUsage::depthWrite:
			return {vk::ImageLayout::eDepthStencilAttachmentOptimal,
				Stage::eEarlyFragmentTests | Stage::eLateFragmentTests,
				Acc::eDepthStencilAttachmentRead | Acc::eDepthStencilAttachmentWrite};
		case RgUsage::sampleRead:
			// stage 为什么是两阶段并集 → 本函数头注释的 🔴 段（compute 采样 image 是内建形态，
			// AllGraphics 不含 compute = 静默漏同步）。
			return {vk::ImageLayout::eShaderReadOnlyOptimal,
				Stage::eAllGraphics | Stage::eComputeShader, Acc::eShaderRead};
		case RgUsage::transferRead:
			return {vk::ImageLayout::eTransferSrcOptimal, Stage::eTransfer, Acc::eTransferRead};
		case RgUsage::transferWrite:
			return {vk::ImageLayout::eTransferDstOptimal, Stage::eTransfer, Acc::eTransferWrite};
		// storage 两档：**layout 留 nullopt**（buffer 不在任何布局状态机里），stage/access 只
		// 表达"谁在读写 storage"这一语义角色，供校验侧与日志归因用。
		// 🔴 这两个 stage/access **刻意不物化成任何命令**：buffer 的 barrier 由归属模块经
		// `offgraph_sync` 的边名发（plan-only 红线，`docs/compute_调研.md` §5.2）。图一旦拿它们
		// 去发 barrier，模块就无从返回"我真实发了什么"，A 档 `layoutDrift` 那类对账对这类资源
		// 会变成恒真——那正是 14.4b B 档被否决的形态。dst 侧给 AllGraphics 而不是 ComputeShader：
		// buffer 的消费者在本项目里既有 compute（cull 写）也有 mesh/frag（标志表被 mesh shader
		// 读），而图**不知道**具体是哪个 shader 阶段（那是模块的知识），给宽一档 + 不发命令，
		// 比给一个看起来精确但可能错的档位诚实。
		case RgUsage::storageRead:
			return {std::nullopt, Stage::eAllGraphics, Acc::eShaderRead};
		case RgUsage::storageWrite:
			return {std::nullopt, Stage::eAllGraphics, Acc::eShaderWrite};
		// storageImage 两档（compute pass 档第一刀）：**有布局**（eGeneral = storage 读写 image
		// 的唯一合法布局），与上面两档相反——它们作用在 image 上，而 image 侧的布局转换
		// **本来就是图发的**（plan-only 红线只管 buffer/图外侧，docs/rtgi_plan.md
		// §3.5）。stage 只给 ComputeShader 不给 AllGraphics|Compute：这两档被 validatePassRef
		// 限死只准 compute pass 声明，图形阶段到不了这里，给精确档而不是"看起来保险"的宽档
		// （同 depthWrite 那条"最小覆盖"纪律）。
		case RgUsage::storageImageRead:
			return {vk::ImageLayout::eGeneral, Stage::eComputeShader, Acc::eShaderRead};
		case RgUsage::storageImageWrite:
			return {vk::ImageLayout::eGeneral, Stage::eComputeShader, Acc::eShaderWrite};
		// AS 两档（§P3a1）：**layout 留 nullopt**（加速结构不在任何 image 布局状态机里）⟹
		// planBarrier / planBeginRenderingEntry 拿到它们直接早退，与 buffer 两档同一条
		// plan-only 结构性护栏。stage/access 与 `offgraph_sync` 的同名原子逐位同源
		// （`computeReadAs` = CS/AS_READ、`asBuildWrite` = AS_BUILD/AS_WRITE）：
		// 图这一侧只做声明与校验，真正发 barrier 的仍是模块。
		case RgUsage::asRead:
			return {std::nullopt, Stage::eComputeShader, Acc::eAccelerationStructureReadKHR};
		case RgUsage::asBuildWrite:
			return {std::nullopt, Stage::eAccelerationStructureBuildKHR,
				Acc::eAccelerationStructureWriteKHR};
		// AS copy 目的写（P3a2c2）：与 `RgSyncUsage::asCopyWrite` 同源（AllCommands / AS_WRITE）。
		// 阶段不给 AS_COPY：那一位要 rayTracingMaintenance1（本机 RADV 未启用，VVL 会点名），
		// AllCommands 是跨机器唯一正确的那个（理由全文 → offgraph_sync 的宽档表）。
		case RgUsage::asCopyWrite:
			return {std::nullopt, Stage::eAllCommands, Acc::eAccelerationStructureWriteKHR};
	}
	return {std::nullopt, Stage::eTopOfPipe, Acc::eNone};  // 不可达（枚举穷尽）
}

// 写/读角色判定：storage 与 storageImage 四档各自归写/读，**穷尽 switch、不写 default**。
// 🔴 为什么这里不许留 `||` 链：`||` 链对"新增一个 usage"是**静默**的——加一档而不改这里，
// 它既不算写也不算读，于是 `advanceCursors` 不推进 `everWritten`（读前置校验从此看不见这个
// 附件）、`finishPresent` 把"写过 swapchain"判成没写。与四个 kind 谓词同一条理由（见下方
// 注释块）：把失效方向从"静默走错"换成"编译不过"。

/** 写角色判定（colorWrite/depthWrite/transferWrite/storageWrite/storageImageWrite）。 */
export bool isWriteUsage(RgUsage u) {
	switch (u) {
		case RgUsage::colorWrite: return true;
		case RgUsage::depthWrite: return true;
		case RgUsage::transferWrite: return true;
		case RgUsage::storageWrite: return true;
		// storageImageWrite **计为写**：游标推进（读前置/store 完整性）对 compute 写的 image
		// 同样生效——compute 写 → 图形 pass sampleRead 读是 rtgi 链的第一条消费边。
		case RgUsage::storageImageWrite: return true;
		// AS 构建写算写；asRead 是读（见下一条）。asBuildWrite 在本刀只出现在图外工作项
		// 声明里，pass 引用会在 validateUsageKindMatch 被拒——这里仍要回答它的角色，
		// 因为那是"usage 的语义"而不是"它被允许出现在哪"。
		case RgUsage::asBuildWrite: return true;
		// AS copy 目的是写（与 asBuildWrite 同侧；它只在图外工作项声明里出现）。
		case RgUsage::asCopyWrite: return true;
		case RgUsage::sampleRead: return false;
		case RgUsage::transferRead: return false;
		case RgUsage::storageRead: return false;
		case RgUsage::storageImageRead: return false;
		case RgUsage::asRead: return false;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}
/** 读角色判定（sampleRead/transferRead/storageRead/storageImageRead）。 */
export bool isReadUsage(RgUsage u) {
	switch (u) {
		case RgUsage::sampleRead: return true;
		case RgUsage::transferRead: return true;
		case RgUsage::storageRead: return true;
		case RgUsage::storageImageRead: return true;
		case RgUsage::asRead: return true;
		case RgUsage::colorWrite: return false;
		case RgUsage::depthWrite: return false;
		case RgUsage::transferWrite: return false;
		case RgUsage::storageWrite: return false;
		case RgUsage::storageImageWrite: return false;
		case RgUsage::asBuildWrite: return false;
		case RgUsage::asCopyWrite: return false;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

// ── 三个 kind 谓词：全部写成**穷尽 switch、无 default**（正面样板 = vkrenderer_passrec
//    的 imageForSlot）。为什么不许写 default、也不许留三元式：`-Wswitch` 只对「switch 缺
//    case」出声，写了 default 就永远不缺；三元式 `a || b ? X : Y` 更是把「其余一律 Y」这个
//    兜底写进了语义里。本枚举每加一个新值（如 buffer / externalImage 档），这三个谓词是整条链的
//    源头（aspect 进 barrier / view / 描述符，两个布尔位进校验与 clearValue 选择），
//    兜底 = 新 kind 静默按 image 档走完全链，而 docs/compute_调研.md §7.10 点名的正是这条。
//    穷尽 switch 把失效方向换成「编译不过」：加值的人必须在这里逐个回答它是什么面、
//    是不是图属 RT、走不走深度面——答不出来就说明机制还没想清楚，这正是需要的刹车。

/**
 * 附件 kind → aspect mask（深度两档 eDepth，颜色两档 eColor）。
 * @param kind 附件种类
 * @return 该附件全链（barrier / view / 描述符）使用的 aspect mask
 */
export vk::ImageAspectFlags aspectOf(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return vk::ImageAspectFlagBits::eColor;
		case RgAttachmentKind::depth: return vk::ImageAspectFlagBits::eDepth;
		case RgAttachmentKind::offscreen: return vk::ImageAspectFlagBits::eColor;
		case RgAttachmentKind::depthOffscreen: return vk::ImageAspectFlagBits::eDepth;
		// buffer 档**没有 aspect**（aspect 是 image 子资源的概念）。返回**空 mask** 而不是
		// 挑一个兜底：空 mask 在下游任何一处都是"这不是 image"的显式记号，而 eColor/eDepth
		// 都会把 buffer 伪装成 image 继续往下走。它实际不可达——buffer 档不进 barrier 计划、
		// 不进 beginRendering 条目（`usageInfo` 的 nullopt layout 挡住），所以
		// `RgCompiledAttachment::aspect` 对 buffer 恒空，而那个空值没有任何消费者。
		case RgAttachmentKind::buffer: return {};
		// AS 同 buffer：加速结构没有 image 子资源，空 mask = "这不是 image"。
		case RgAttachmentKind::accelerationStructure: return {};
		// externalImage 是 image，但它的子资源视图归模块（图没有 image/view 句柄）；
		// 空 mask = "图不解析它的 aspect"，与 buffer/AS 同一个记号而不是假装知道它是 eColor。
		case RgAttachmentKind::externalImage: return {};
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}
/**
 * 是否"图属 RT"（执行器按名 ensure 的两类：颜色 offscreen + 深度 depthOffscreen）。
 * 判据 = 「资源由渲染图按名申请」，不是「是不是 image」——buffer 档若走的是另一套
 * 申请路径，这里就该答 false（穷尽 switch 逼着当场回答，见上方注释）。
 * @param kind 附件种类
 * @return true = 执行器按名 ensure 的图属 RT
 */
export bool isRtBackedKind(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return false;  // 后缓冲：imageIndex 录制期解析
		case RgAttachmentKind::depth: return false;  // 主深度图：Resources 持有
		case RgAttachmentKind::offscreen: return true;
		case RgAttachmentKind::depthOffscreen: return true;
		// buffer 档的资源由**归属模块**申请（VmaBuffer），不由 `RenderTargetCache` 按名 ensure；
		// 它的"独立尺寸"也不该走 `RgAttachmentDesc::extent`（那是像素二维尺寸，buffer 只有
		// 字节数，字节数在注册表里）⟹ 填 extent 必须被拒，判 false 正是让它被拒的那一步。
		case RgAttachmentKind::buffer: return false;
		// AS 的资源由 `RtAssembly` 持有（BLAS/TLAS 唯一 owner）⟹ 执行器不按名 ensure 它，
		// 独立 extent 对它也毫无意义（它不是像素网格）。
		case RgAttachmentKind::accelerationStructure: return false;
		// externalImage 的资源归模块（EVSSM = RenderTargetCache + EvssmShadow）⟹ 执行器不按名
		// ensure 它；它的尺寸/格式/mip 全在模块的规格里，`RgAttachmentDesc::extent` 表达不了。
		case RgAttachmentKind::externalImage: return false;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}
/**
 * 是否深度类附件（主深度图 / 图属深度 RT）——clearValue 取 depth 分量、aspect 走深度面。
 * @param kind 附件种类
 * @return true = 走深度面（clearValue 用 depth、depthWrite 合法、blit 两端不得用）
 */
export bool isDepthKind(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return false;
		case RgAttachmentKind::depth: return true;
		case RgAttachmentKind::offscreen: return false;
		case RgAttachmentKind::depthOffscreen: return true;
		// buffer 既不是颜色面也不是深度面——它没有面。判 false 的效果：clearValue 不走 depth
		// 分量（buffer 根本没有 clearValue，因为它不进 beginRendering 条目）、depthWrite 被拒、
		// blit 的"不得是深度类"那条 guard 不拦它（拦它的是 usage×kind 匹配那条，更靠前）。
		case RgAttachmentKind::buffer: return false;
		// AS 也没有面：clearValue 不走 depth 分量（它不进 beginRendering）、depthWrite 被拒。
		case RgAttachmentKind::accelerationStructure: return false;
		// externalImage 同理没有图属面：它不进 beginRendering、depthWrite 被 usage 匹配拒。
		case RgAttachmentKind::externalImage: return false;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * 帧首写是否走"内容丢弃"规则（决定 barrier 的 oldLayout 取 eUndefined 还是取执行器
 * 跨帧追踪值）：swapchain/depth/depthOffscreen 每帧内容按 loadOp 重建（阴影图每帧整幅
 * clear 亦归此档）；offscreen 是持久图，必须追踪真实布局。
 *
 * 🔴 为什么这里是穷尽 switch 而不是 `kind != offscreen`：本函数**就在 barrier 物化链上**
 * （RgCompiledAttachment::frameStartDiscard → planBarrier → RgBarrierPlan::oldLayoutDiscard
 * → SlotResolver::emitBarriers 的 oldLayout 选择）。写成不等式，新 kind 会静默落进
 * "丢弃"档 = 每帧首写把 oldLayout 报成 eUndefined，而 eUndefined 的语义是"旧内容随便
 * 丢"——若那一档其实是需要跨帧存活的资源，症状是隔一帧才现的内容丢失，且 VVL 不报
 * （eUndefined 作 oldLayout 合法）。与三个 kind 谓词同一条理由，见上方注释块。
 * @param kind 附件种类
 * @return true = 帧首写可丢弃旧布局
 */
export bool frameStartDiscards(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain: return true;
		case RgAttachmentKind::depth: return true;
		case RgAttachmentKind::offscreen: return false;  // 持久图：跨帧追踪真实布局
		case RgAttachmentKind::depthOffscreen: return true;
		// buffer 档**没有布局**，"帧首丢弃旧布局"这个概念对它不成立。判 false 而不是 true：
		// 本函数的两个取值在下游是"oldLayout = eUndefined"与"oldLayout = 追踪值"，两者对 buffer
		// 都是**编出来的**语义（它压根不进 barrier 计划）。选 false 是为了让"buffer 有跨帧真实
		// 状态"这句话留在数据里——它的真实对应物是"单份 buffer 跨 frames-in-flight 复用"
		// （meshlet 标志表正是这一档，见 `MeshletCullService` 类注释），与 offscreen 同侧。
		// 判据 = 单测钉住 buffer 的 frameStartDiscard == false，改这一行必红。
		case RgAttachmentKind::buffer: return false;
		// AS 同 buffer：没有布局，也就没有"帧首丢不丢旧布局"；它的跨帧状态是 TLAS 本体的
		// 内容（由 RtAssembly 的 refit 管），与布局追踪无关。
		case RgAttachmentKind::accelerationStructure: return false;
		// externalImage 的布局归模块且恒定（EVSSM 矩图全程 GENERAL），图的追踪表里没有它的
		// 真实状态 ⟹ "帧首丢弃"这个概念不成立；判 false = 不与 offscreen 的持久档混淆。
		// 它实际不进 barrier 计划（`graphPlansImageLayout` 挡住），本值只是语义登记。
		case RgAttachmentKind::externalImage: return false;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * 图是否为该 kind 推导并发射 **image 布局链**（`planBarrier` / `planBeginRenderingEntry`
 * 的结构性早退判据）。
 *
 * 与 `usageInfo(usage).layout` 是**两条独立的轴**：那张表回答「这个 usage 的语义布局是什么」，
 * 本函数回答「这个附件的布局归谁」。两者都必须成立才产计划：
 *  - buffer / AS：usage 的 layout 是 nullopt（表就写不出来）；
 *  - **externalImage**：usage 的 layout 不是 nullopt（`storageImageWrite` 语义上就是
 *    eGeneral），但真实布局由模块持有且恒定 ⟹ 图发 barrier 会拿自己从未追踪过的
 *    oldLayout 去转一张模块的图（VVL 报在下一次 barrier 或静默损坏）。
 *
 * 🔴 穷尽 switch、无 default：加一档必须回答「图管不管它的布局」。
 * @param kind 附件种类
 * @return true = 图产布局转换（执行器物化）；false = 布局归模块，图一条不发
 */
export bool graphPlansImageLayout(RgAttachmentKind kind) {
	switch (kind) {
		case RgAttachmentKind::swapchain:
		case RgAttachmentKind::depth:
		case RgAttachmentKind::offscreen:
		case RgAttachmentKind::depthOffscreen: return true;
		case RgAttachmentKind::buffer:
		case RgAttachmentKind::accelerationStructure: return false;
		case RgAttachmentKind::externalImage: return false;  // 布局归模块（plan-only）
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

}  // namespace RGL
