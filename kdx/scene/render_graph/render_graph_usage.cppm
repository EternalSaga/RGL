module render_graph:usage;

import render_graph;
import kdxstd;
import kdxvk;

// 写/读角色 + 四个 kind 谓词（2026-10-15 批次 B2-3 自 render_graph_impl 拆出，解该文件
// 500 代码行红线；先例 = :formats / :decorate / :rtslot 三次同款拆分）。
//
// 为什么这一批**一起**搬而不是各搬各的：它们是同一条链的源头——`usageInfo` 决定 barrier 的
// 布局/stage/access，四个谓词决定 aspect / 是否图属 RT / 走不走深度面 / 帧首丢不丢布局。
// 全仓按 kind 或 usage 分派的地方最终都落到这七个函数上，把它们放在一个文件里，"加一档要
// 回答哪几个问题"就是一次 grep 能问完的事。
//
// 阶段 4c：这七个函数改为**契约主接口公开**（声明在 render_graph.cppm，定义仍在本分区）。
// 原因 = 编译实现整体迁进独立模块 render_graph_compiler（独立共享库目标）：C++ 分区只能被
// 本模块内部 import，编译分区再也不能 `import :usage`；而执行层与编译器共用这张表（一份
// 来源，失效形态 = 两处各抄一份且漂）。
//
// 🔴 四个 kind 谓词必须保持**穷尽 switch、无 default**，`usageInfo` / `isWriteUsage` /
// `isReadUsage` 同理。理由逐字写在下面的注释块里，一句话版：`-Wswitch` 只对「switch 缺
// case」出声，写了 default 就永远不缺；兜底 = 新档静默按 image 走完全链（§7.10 点名的形态）。

namespace Knodax {

// 写/读角色判定：storage 与 storageImage 四档各自归写/读，**穷尽 switch、不写 default**。
// 🔴 为什么这里不许留 `||` 链：`||` 链对"新增一个 usage"是**静默**的——加一档而不改这里，
// 它既不算写也不算读，于是 `advanceCursors` 不推进 `everWritten`（读前置校验从此看不见这个
// 附件）、`finishPresent` 把"写过 swapchain"判成没写。与四个 kind 谓词同一条理由（见下方
// 注释块）：把失效方向从"静默走错"换成"编译不过"。

/** 写角色判定（colorWrite/depthWrite/transferWrite/storageWrite/storageImageWrite/storageImageReadWrite）。 */
bool isWriteUsage(RgUsage u) {
	switch (u) {
		case RgUsage::colorWrite: return true;
		case RgUsage::depthWrite: return true;
		case RgUsage::transferWrite: return true;
		case RgUsage::storageWrite: return true;
		// storageImageWrite **计为写**：游标推进（读前置/store 完整性）对 compute 写的 image
		// 同样生效——compute 写 → 图形 pass sampleRead 读是 rtgi 链的第一条消费边。
		case RgUsage::storageImageWrite: return true;
		// storageImageReadWrite **计为写**（同时也是读，见 isReadUsage）：游标推进/store 完整性
		// 与写后读 barrier 都按写角色生效——不推进 everWritten 会让后续读前置看不见这档，
		// 不触发 barrier 会让同 layout 的两个 readwrite pass 之间漏写后写同步。
		case RgUsage::storageImageReadWrite: return true;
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
/** 读角色判定（sampleRead/transferRead/storageRead/storageImageRead/storageImageReadWrite）。 */
bool isReadUsage(RgUsage u) {
	switch (u) {
		case RgUsage::sampleRead: return true;
		case RgUsage::transferRead: return true;
		case RgUsage::storageRead: return true;
		case RgUsage::storageImageRead: return true;
		// storageImageReadWrite **计为读**：读前置校验对首次使用（非 history / 非 resident）
		// 保留保守拒绝（声明同时读+写但仍要求本帧有先前写入或历史），且 planBarrier 的
		// sameLayoutRead 必须把它排除在"纯读→纯读"之外（见 :impl 的 planBarrier）。
		case RgUsage::storageImageReadWrite: return true;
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
//    兜底写进了语义里。本枚举每加一个新值（如 buffer 档），这三个谓词是整条链的
//    源头（aspect 进 barrier / view / 描述符，两个布尔位进校验与 clearValue 选择），
//    兜底 = 新 kind 静默按 image 档走完全链，而 git:docs/compute_调研.md §7.10 点名的正是这条。
//    穷尽 switch 把失效方向换成「编译不过」：加值的人必须在这里逐个回答它是什么面、
//    是不是图属 RT、走不走深度面——答不出来就说明机制还没想清楚，这正是需要的刹车。

/**
 * 附件 kind → aspect mask（深度两档 eDepth，颜色两档 eColor）。
 * @param kind 附件种类
 * @return 该附件全链（barrier / view / 描述符）使用的 aspect mask
 */
vk::ImageAspectFlags aspectOf(RgAttachmentKind kind) {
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
bool isRtBackedKind(RgAttachmentKind kind) {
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
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}
/**
 * 是否深度类附件（主深度图 / 图属深度 RT）——clearValue 取 depth 分量、aspect 走深度面。
 * @param kind 附件种类
 * @return true = 走深度面（clearValue 用 depth、depthWrite 合法、blit 两端不得用）
 */
bool isDepthKind(RgAttachmentKind kind) {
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
bool frameStartDiscards(RgAttachmentKind kind) {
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
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}


}  // namespace Knodax
