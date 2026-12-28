module;
#include <fmt/format.h>  // 编译失败文案（唯一口径，不另造消息表）

module render_graph_editor_service:diff;

import render_graph_editor_service;
import kdxstd;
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

namespace Knodax {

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

/**
 * RgComputeDispatch → 可读名（穷尽 switch；compute 声明也是图事实）。
 * ⚠ usage / loadOp / storeOp 三档的可读名**不在这里**：它们是主接口的 `rgUsageName` /
 * `rgLoadOpName` / `rgStoreOpName`（审计 D1/D2 单源化，`dynamic_render_graph_impl` 的报错
 * 标签与此处的摘要字段共用那一份）。本函数还没进那一刀，故本地留一份。
 */
std::string_view computeDispatchName(RgComputeDispatch dispatch) {
	switch (dispatch) {
	case RgComputeDispatch::imageExtent: return "imageExtent";
	case RgComputeDispatch::explicitGroups: return "explicitGroups";
	case RgComputeDispatch::bodyOwned: return "bodyOwned";
	}
	return "?";  // 不可达（穷尽）
}

/**
 * 摘要侧的「一枚字段值 → 可读串」口径（与单源化之前**逐字相同**）：字符串原样、枚举各吃自己的
 * 名字函数、`bool` 吃 "1"/"0"、其余数字吃 `std::to_string`。
 *
 * 🔴 访问器里出现本函数没登记的字段类型 ⟹ 下面那条 `static_assert` 编译不过 = 逼着本文件回答
 *    「它进摘要拼成什么串」。不许加通配兜底：枚举兜成数字 = 图哈希字节漂了而没人回答过这个问题。
 * ⚠ `kindName` / `rgUsageName` / `rgLoadOpName` / `rgStoreOpName` 住主接口（审计 D1/D2 单源化），
 *    只有 `computeDispatchName` 还没进那一族（见它的注释），故仍走本文件的本地表。
 */
template <typename T>
void appendCanonicalValue(std::string& canonical, const T& value) {
	using Field = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<Field, std::string>)
		rgAppendCanonicalField(canonical, value);
	else if constexpr (std::is_same_v<Field, RgAttachmentKind>)
		rgAppendCanonicalField(canonical, kindName(value));
	else if constexpr (std::is_same_v<Field, RgPassKind>)
		rgAppendCanonicalField(canonical, kindName(value));
	else if constexpr (std::is_same_v<Field, RgComputeDispatch>)
		rgAppendCanonicalField(canonical, computeDispatchName(value));
	else if constexpr (std::is_same_v<Field, RgUsage>)
		rgAppendCanonicalField(canonical, rgUsageName(value));
	else if constexpr (std::is_same_v<Field, RgLoadOp>)
		rgAppendCanonicalField(canonical, rgLoadOpName(value));
	else if constexpr (std::is_same_v<Field, RgStoreOp>)
		rgAppendCanonicalField(canonical, rgStoreOpName(value));
	else if constexpr (std::is_same_v<Field, bool>)
		rgAppendCanonicalField(canonical, value ? "1" : "0");
	else if constexpr (std::is_arithmetic_v<Field>)
		rgAppendCanonicalField(canonical, std::to_string(value));
	else
		static_assert(sizeof(Field) == 0,
			"摘要缺这枚字段类型的可读名口径（不许通配兜底：枚举兜成数字 = 图哈希字节漂）");
}

/**
 * 一条 pass 附件引用喂进摘要的字段（读/写两侧同尺）。字段清单 = 主接口 `:model` 的
 * `visitPassAttachmentFields`，本文件不再手抄。
 *
 * 🔴 **`clear.*` 现状不进摘要**（长程计划 §4 P3 第 3 条的待裁决不对称：输入边的
 *    load/store/clear 无语义、输出边的 clear 没进 hash）。裁决前口径不许顺手改，所以这里
 *    **显式忽略**这几格，而不是从访问器清单里删掉它们——桥与两份测试 helper 都要比 `clear`。
 * ⚠ 摘要是单侧计算：访问器只有成对协议，同一对象传两次、只吃 b 值。
 */
void appendPassAttachment(std::string& canonical, const RgPassAttachment& ref) {
	visitPassAttachmentFields(ref, ref,
		[&](std::string_view field, const auto&, const auto& value) {
			if (field.starts_with("clear."))
				return;  // 见上面那条口径说明
			appendCanonicalValue(canonical, value);
		});
}

/**
 * 活动图摘要的本体：canonical string（长度前缀字段）→ FNV-1a 64 → 16 位十六进制。
 * 字段清单与顺序 = 主接口 `:model` 的 `visitPassFields` / `visitPassAttachmentFields`
 * （`entryState` = 软影档唯一的切换载体、`compute.*` 四格 = 执行器三分支与 explicitGroups 组数
 * 的载体，都在访问器里，摘要看不见 = 图变了而 hash 不变）。
 * `outputs` / `inputs` 两枚标签与「容器逐条 append」是本函数自己的口径（成对访问器只管标量，
 * 分两层，见 `visitPassFields` 的注释）。
 */
std::string computeActiveGraphHash(const RgGraphDesc& desc) {
	std::string canonical;
	for (const auto& pass : desc.passes) {
		visitPassFields(pass, pass,
			[&](std::string_view, const auto&, const auto& value) {
				appendCanonicalValue(canonical, value);
			});
		rgAppendCanonicalField(canonical, "outputs");
		for (const auto& ref : pass.outputs)
			appendPassAttachment(canonical, ref);
		rgAppendCanonicalField(canonical, "inputs");
		for (const auto& ref : pass.inputs)
			appendPassAttachment(canonical, ref);
	}
	return rgCanonicalHash(canonical);
}

/**
 * 附件表摘要的本体：按 slot 序吃 `visitAttachmentFields` 的全部字段（含 `reserved` =
 * S4.5 占位标记，漏掉 = 预规划与真引用两种状态在摘要上长得一样）。口径同
 * `computeActiveGraphHash`。
 */
std::string computeAttachmentTableHash(const RgGraphDesc& desc) {
	std::string canonical;
	for (const auto& attachment : desc.attachments)
		visitAttachmentFields(attachment, attachment,
			[&](std::string_view, const auto&, const auto& value) {
				appendCanonicalValue(canonical, value);
			});
	return rgCanonicalHash(canonical);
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
					.before = std::string{rgStoreOpName(refBefore.storeOp)},
					.after = std::string{rgStoreOpName(refAfter->storeOp)}});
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

}  // namespace Knodax
