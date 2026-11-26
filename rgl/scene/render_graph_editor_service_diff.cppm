module;
#include <fmt/format.h>  // 编译失败文案（唯一口径，不另造消息表）

module render_graph_editor_service:diff;

import render_graph_editor_service;
import rlstd;
import render_graph;
import render_graph_features;

// 图摘要与按序差异的**纯值计算**（S5b-3 从 :impl 按职责拆出）。
//
// ## 为什么这是一条缝（拆的判据 = 输入输出类型 + 失效形态，不是文件余量）
// :impl 的职责是**服务生命周期**：队列、单写者的 committed 快照、trial/commit 事务、
// 停机收口——失效形态是「换错版本 / ticket 丢 / 写者失败却改了状态」。本分区的职责是
// 「给两张 desc 算按序差与确定性摘要」：输入只有 (desc, 两枚 hash 字符串)，输出只有
// RgGraphDiff / 摘要字符串；没有队列、没有 ticket、没有 committed，调用多少次都不改任何
// 东西。两类失效不同轴：把 diff 算错 = 回包自相矛盾但状态正确；把事务写错 = 图已换而回包
// 还在说旧版本。触发点 = :impl 实测 492 代码行 / 上限 500，新增读命令与整份状态提交
// 只属于生命周期那一侧，故按此缝拆开，两边各自留有余量。
// 🔴 纯搬移：函数体逐字不动，判据 = 非注释行多重集差为 0（见本刀验收记录）。

namespace RGL {

namespace {

/**
 * 两组名字的按序差：before 里没有的进 appeared，after 里没有的进 disappeared。
 * 缝 = 纯名字集合操作，与它是 pass 还是附件无关（调用方各自保证输出次序来自 desc）。
 */
void diffNameLists(const std::vector<std::string>& before, const std::vector<std::string>& after,
	std::vector<std::string>& appeared, std::vector<std::string>& disappeared) {
	const std::set<std::string> beforeSet(before.begin(), before.end());
	const std::set<std::string> afterSet(after.begin(), after.end());
	for (const auto& name : before)
		if (!afterSet.contains(name))
			disappeared.push_back(name);
	for (const auto& name : after)
		if (!beforeSet.contains(name))
			appeared.push_back(name);
}

/** 从 desc 取名字序（pass 按执行序、附件按 slot 序）。 */
std::vector<std::string> passNames(const RgGraphDesc& desc) {
	std::vector<std::string> out;
	for (const auto& pass : desc.passes)
		out.push_back(pass.name);
	return out;
}

/** @see passNames（附件版）。 */
std::vector<std::string> attachmentNames(const RgGraphDesc& desc) {
	std::vector<std::string> out;
	for (const auto& attachment : desc.attachments)
		out.push_back(attachment.name);
	return out;
}

/** 规范化哈希输入：长度前缀 + 内容，避免拼接歧义（口径同 rgStateHash）。 */
void appendField(std::string& out, std::string_view value) {
	out += std::to_string(value.size());
	out += ':';
	out += value;
	out += ';';
}

/** 下面三个枚举→名都是穷尽 switch：加一档不写映射 = `-Werror` 编译不过，不写数字。 */
std::string_view usageName(RgUsage usage) {
	switch (usage) {
	case RgUsage::colorWrite: return "colorWrite";
	case RgUsage::depthWrite: return "depthWrite";
	case RgUsage::sampleRead: return "sampleRead";
	case RgUsage::transferRead: return "transferRead";
	case RgUsage::transferWrite: return "transferWrite";
	case RgUsage::storageRead: return "storageRead";
	case RgUsage::storageWrite: return "storageWrite";
	case RgUsage::storageImageRead: return "storageImageRead";
	case RgUsage::storageImageWrite: return "storageImageWrite";
	}
	return "?";  // 不可达（穷尽）
}

/** RgLoadOp → 可读名（穷尽 switch，不写数字）。 */
std::string_view loadOpName(RgLoadOp loadOp) {
	switch (loadOp) {
	case RgLoadOp::clear: return "clear";
	case RgLoadOp::load: return "load";
	}
	return "?";  // 不可达（穷尽）
}

/** RgStoreOp → 可读名（store / dontCare；穷尽 switch）。 */
std::string_view storeOpName(RgStoreOp storeOp) {
	switch (storeOp) {
	case RgStoreOp::store: return "store";
	case RgStoreOp::dontCare: return "dontCare";
	}
	return "?";  // 不可达（穷尽）
}

/** RgComputeDispatch → 可读名（穷尽 switch；compute 声明也是图事实）。 */
std::string_view computeDispatchName(RgComputeDispatch dispatch) {
	switch (dispatch) {
	case RgComputeDispatch::imageExtent: return "imageExtent";
	case RgComputeDispatch::explicitGroups: return "explicitGroups";
	case RgComputeDispatch::bodyOwned: return "bodyOwned";
	}
	return "?";  // 不可达（穷尽）
}

/** FNV-1a 64 的字节核心 + 16 位小写十六进制输出（与 rgStateHash 同口径）。 */
std::string fnvHex16(std::string_view canonical) {
	uint64_t hash = 14695981039346656037ull;
	for (const unsigned char byte : canonical) {
		hash ^= byte;
		hash *= 1099511628211ull;
	}
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.reserve(16);
	for (int shift = 60; shift >= 0; shift -= 4)
		out.push_back(kHex[(hash >> shift) & 0xfu]);
	return out;
}

/** 一条 pass 附件引用喂进摘要的四枚字段（读/写两侧同尺）。 */
void appendPassAttachment(std::string& canonical, const RgPassAttachment& ref) {
	appendField(canonical, ref.attachment);
	appendField(canonical, usageName(ref.usage));
	appendField(canonical, loadOpName(ref.loadOp));
	appendField(canonical, storeOpName(ref.storeOp));
}

/** 活动图摘要的本体：canonical string（长度前缀字段）→ FNV-1a 64 → 16 位十六进制。 */
std::string computeActiveGraphHash(const RgGraphDesc& desc) {
	std::string canonical;
	for (const auto& pass : desc.passes) {
		appendField(canonical, pass.name);
		appendField(canonical, kindName(pass.kind));
		appendField(canonical, pass.state);
		appendField(canonical, pass.entryState);   // 软影档只改它：漏掉 = 摘要看不见切换
		appendField(canonical, pass.drawSource);
		for (const auto value : pass.viewport)
			appendField(canonical, std::to_string(value));
		// compute 声明也是图事实：pass 名不变而 dispatch 档/组数/sizeFrom 变了，图就是变了。
		// （节点体本身不在 desc 里，图只登记这三件；它们必须进摘要。）
		appendField(canonical, computeDispatchName(pass.compute.dispatch));
		for (const auto value : pass.compute.workgroup)
			appendField(canonical, std::to_string(value));
		appendField(canonical, pass.compute.sizeFrom);
		for (const auto value : pass.compute.groups)
			appendField(canonical, std::to_string(value));
		appendField(canonical, "outputs");
		for (const auto& ref : pass.outputs)
			appendPassAttachment(canonical, ref);
		appendField(canonical, "inputs");
		for (const auto& ref : pass.inputs)
			appendPassAttachment(canonical, ref);
	}
	return fnvHex16(canonical);
}

/** 附件表摘要的本体：按 slot 序吃八枚字段，口径同 computeActiveGraphHash。 */
std::string computeAttachmentTableHash(const RgGraphDesc& desc) {
	std::string canonical;
	for (const auto& attachment : desc.attachments) {
		appendField(canonical, attachment.name);
		appendField(canonical, kindName(attachment.kind));
		appendField(canonical, attachment.format);
		appendField(canonical, std::to_string(attachment.extent[0]));
		appendField(canonical, std::to_string(attachment.extent[1]));
		appendField(canonical, std::to_string(attachment.extentScale));
		appendField(canonical, attachment.history ? "1" : "0");
		appendField(canonical, attachment.storageImage ? "1" : "0");
		appendField(canonical, attachment.reserved ? "1" : "0");
	}
	return fnvHex16(canonical);
}

/** 按名字找对象；只在两侧都存在的对象上比变化，长度差交给名字序差覆盖。 */
const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 按名找一条输出引用（同一 pass 内附件名唯一，编译期保证）。 */
const RgPassAttachment* findOutput(const RgPassDesc& pass, std::string_view name) {
	for (const auto& ref : pass.outputs)
		if (ref.attachment == name)
			return &ref;
	return nullptr;
}

/** 按名找附件声明（附件名全局唯一 = slot 下标）。 */
const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/** 输入被改道：只比两侧同名 pass 的输入列表**同位**，长度差不算 redirect。 */
void diffRedirects(const RgGraphDesc& before, const RgGraphDesc& after, RgGraphDiff& out) {
	for (const auto& passBefore : before.passes) {
		const auto* passAfter = findPass(after, passBefore.name);
		if (!passAfter)
			continue;
		const size_t common = std::min(passBefore.inputs.size(), passAfter->inputs.size());
		for (size_t i = 0; i < common; ++i) {
			const auto& a = passBefore.inputs[i];
			const auto& b = passAfter->inputs[i];
			if (a.attachment != b.attachment)
				out.redirectChanges.push_back(RgRedirectChange{.pass = passBefore.name,
					.index = static_cast<uint32_t>(i), .before = a.attachment,
					.after = b.attachment});
		}
	}
}

/** 只比同名输出附件的 storeOp；输入侧 storeOp 无意义，不比。 */
void diffStoreOps(const RgGraphDesc& before, const RgGraphDesc& after, RgGraphDiff& out) {
	for (const auto& passBefore : before.passes) {
		const auto* passAfter = findPass(after, passBefore.name);
		if (!passAfter)
			continue;
		for (const auto& refBefore : passBefore.outputs) {
			const auto* refAfter = findOutput(*passAfter, refBefore.attachment);
			if (refAfter && refBefore.storeOp != refAfter->storeOp)
				out.storeOpChanges.push_back(RgStoreOpChange{.pass = passBefore.name,
					.attachment = refBefore.attachment,
					.before = std::string{storeOpName(refBefore.storeOp)},
					.after = std::string{storeOpName(refAfter->storeOp)}});
		}
	}
}

/** 同名附件的 reserved 占位变化（按 before 的 slot 序输出）。 */
void diffReserved(const RgGraphDesc& before, const RgGraphDesc& after, RgGraphDiff& out) {
	for (const auto& attachmentBefore : before.attachments) {
		const auto* attachmentAfter = findAttachment(after, attachmentBefore.name);
		if (attachmentAfter && attachmentBefore.reserved != attachmentAfter->reserved)
			out.reservedChanges.push_back(RgReservedChange{
				.attachment = attachmentBefore.name, .before = attachmentBefore.reserved,
				.after = attachmentAfter->reserved});
	}
}

/** 对外 rgDiffGraphs 的本体（见接口的字段口径与两侧都存在的比对规则）。 */
RgGraphDiff computeGraphDiff(const RgGraphDesc& before, const RgGraphDesc& after,
	std::string_view hashBefore, std::string_view hashAfter) {
	RgGraphDiff out;
	diffNameLists(passNames(before), passNames(after), out.appearedPasses,
		out.disappearedPasses);
	diffNameLists(attachmentNames(before), attachmentNames(after),
		out.appearedAttachments, out.disappearedAttachments);
	diffRedirects(before, after, out);
	diffStoreOps(before, after, out);
	diffReserved(before, after, out);
	out.stateHashBefore = std::string{hashBefore};
	out.stateHashAfter = std::string{hashAfter};
	out.activeGraphHashBefore = computeActiveGraphHash(before);
	out.activeGraphHashAfter = computeActiveGraphHash(after);
	out.attachmentTableHashBefore = computeAttachmentTableHash(before);
	out.attachmentTableHashAfter = computeAttachmentTableHash(after);
	return out;
}

}  // namespace

// 三个对外入口只是内部纯函数的薄壳（声明在接口、定义在此，同 rgStateHash 的形态；
// 不把定义直接写进匿名 namespace，否则与接口声明重名造成二义）。

/** 活动图摘要的对外入口（契约见主接口）。 */
std::string rgActiveGraphHash(const RgGraphDesc& desc) {
	return computeActiveGraphHash(desc);
}

/** 附件表摘要的对外入口（契约见主接口）。 */
std::string rgAttachmentTableHash(const RgGraphDesc& desc) {
	return computeAttachmentTableHash(desc);
}

/** 两张终图按序差的对外入口（契约见主接口）。 */
RgGraphDiff rgDiffGraphs(const RgGraphDesc& before, const RgGraphDesc& after,
	std::string_view hashBefore, std::string_view hashAfter) {
	return computeGraphDiff(before, after, hashBefore, hashAfter);
}

}  // namespace RGL
