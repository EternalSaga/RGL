module;

module render_graph_editor_service:impl;
import kdxfmt;

import render_graph_editor_service;
import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import render_graph_editor_validation;  // 前段语义闸门（纯值，见该文件头的拆分区理由）
import kdxlogger;

namespace Knodax {

namespace {

/** 被拒/取消的 diff：三段空、四枚 graph hash 都回填 committed 基线。 */
void fillBaselineDiff(RgGraphDiff& diff, const RgGraphDesc& desc, std::string_view stateHash) {
	// 先整份清空再填 hash：commit 的写者拒绝发生在 diff 已经算完之后，只覆写四枚 hash
	// 会留下「三段还有变化、hash 却相等」的自相矛盾回包。
	diff = RgGraphDiff{};
	diff.stateHashBefore = std::string{stateHash};
	diff.stateHashAfter = std::string{stateHash};
	diff.activeGraphHashBefore = rgActiveGraphHash(desc);
	diff.activeGraphHashAfter = diff.activeGraphHashBefore;
	diff.attachmentTableHashBefore = rgAttachmentTableHash(desc);
	diff.attachmentTableHashAfter = diff.attachmentTableHashBefore;
}

/**
 * 幂等提交判据（用户拍板：内核按「把这份状态换成那份」工作，编辑器可能反复提交同一份）。
 * 三枚确定性 hash 全等 = 试算出的状态/活动图/附件表都与 committed 相同 ⟹ 无变化提交：
 * 不调 sink、不增 revision、diff 三段空且四 hash 相等。
 */
bool isNoChangeCommit(const RgGraphDiff& diff) {
	return diff.stateHashBefore == diff.stateHashAfter
		&& diff.activeGraphHashBefore == diff.activeGraphHashAfter
		&& diff.attachmentTableHashBefore == diff.attachmentTableHashAfter;
}

/**
 * baseRevision 冲突（S5b-4）：消息里回显**当前** revision，客户端据此重读 /graph/state。
 * 缝 = 裁决阶段：这不是图的语义拒绝，而是「你基于的那一版已经不是当前版」，所以它在
 * trialEdit 之前产生，且 committed 零改动（RPC 层把它映成 409，别处映成 422 就错了）。
 */
RgRefusal revisionConflictRefusal(uint32_t expected, uint32_t current) {
	return RgRefusal{.code = RgRefusalCode::revisionConflict, .feature = "",
		.anchor = "baseRevision",
		.message = fmt::format("baseRevision {} 已过期：当前 revision = {}；请重读 /graph/state 后重试",
			expected, current)};
}

}  // namespace

namespace {

/** 把 resolver 的 unavailable 行折成结构化拒绝（没有自带拒绝时补一枚 capabilityMissing）。 */
RgRefusal unavailableRefusal(const RgResolution* row) {
	if (row->refusal.refused())
		return row->refusal;
	return RgRefusal{.code = RgRefusalCode::capabilityMissing,
		.feature = row->intentSlot,
		.message = fmt::format("运行期把语义槽 '{}' 切到了不可用档（本次解析 unavailable）",
			row->intentSlot)};
}

/** 第一条 unknownChoice（整份状态里未知档由 resolver 唯一拍板，不抄第二份档表）。 */
const RgResolution* firstUnknownChoice(const RgResolutionReport& report) {
	for (const auto& row : report.resolutions)
		if (row.refusal.code == RgRefusalCode::unknownChoice)
			return &row;
	return nullptr;
}

}  // namespace

/** 启动构造（契约见接口）：搬 seed 的八枚值并捕获 owner，不组装。 */
RgGraphEditorService::RgGraphEditorService(RgGraphServiceSeed seed, RgGraphCommitSink sink,
	RgNodeParamSink paramSink)
	: ownerThread(std::this_thread::get_id()),
	  assemblyContext(std::move(seed.context)),
	  committedState(std::move(seed.state)),
	  committedDesc(std::move(seed.desc)),
	  committedResolution(std::move(seed.resolution)),
	  committedReport(std::move(seed.report)),
	  committedProvenance(std::move(seed.provenance)),
	  committedResidency(std::move(seed.residency)),
	  committedOverrides(std::move(seed.overrides)),
	  commitSink(std::move(sink)),
	  paramSink(std::move(paramSink)) {}

/** 测试/便利构造（契约见接口）：构造期 assembleGraph 一次作为启动基线；拒绝即抛。 */
RgGraphEditorService::RgGraphEditorService(RgGraphAssemblyContext context, RgGraphState initial,
	std::vector<RgResolutionOverride> overrides, RgGraphCommitSink sink, RgNodeParamSink paramSink)
	: ownerThread(std::this_thread::get_id()),
	  assemblyContext(std::move(context)),
	  committedState(std::move(initial)),
	  committedOverrides(std::move(overrides)),
	  commitSink(std::move(sink)),
	  paramSink(std::move(paramSink)) {
	// override 只在 committedOverrides 那份；图、解析报告、stateHash 因此看到同一份选择。
	auto assembled = assembleGraph(assemblyContext, committedState, /*includeMeshletCull=*/true,
		committedOverrides);
	if (!assembled)
		throw std::runtime_error("S5a: initial graph assembly refused: "
			+ assembled.error().message);
	committedDesc = std::move(assembled->desc);
	assemblyContext.catalog = std::move(assembled->catalog);
	committedResolution = std::move(assembled->resolution);
	committedReport = std::move(assembled->report);
	committedProvenance = std::move(assembled->provenance);
	committedResidency = std::move(assembled->residency);
}

/** owner 守卫（契约见接口）：always-on 的一次 thread-id 比较。 */
void RgGraphEditorService::requireOwner(std::string_view method) const {
	if (std::this_thread::get_id() != ownerThread)
		throw std::logic_error(std::string{method}
			+ ": owner-thread-only; 跨线程读请用 submitRead/pollRead");
}

/** 只读目录面（契约见接口；owner-only）。 */
RgGraphCatalogView RgGraphEditorService::catalog() const {
	requireOwner("catalog");
	return RgGraphCatalogView{.catalog = assemblyContext.catalog,
		.capability = assemblyContext.capability, .residency = committedResidency};
}

/** 只读艺术意图面（契约见接口；owner-only，override 读 committed 那份）。 */
RgGraphStateView RgGraphEditorService::state() const {
	requireOwner("state");
	return RgGraphStateView{.state = committedState, .overrides = committedOverrides,
		.snapshot = snapshot()};
}

/** 只读解析面（契约见接口；owner-only）。 */
RgResolutionView RgGraphEditorService::resolution() const {
	requireOwner("resolution");
	return RgResolutionView{.resolution = committedResolution, .report = committedReport,
		.provenance = committedProvenance, .snapshot = snapshot()};
}

/** 线程安全入队（契约见接口）：delta 与整份状态共用一条 FIFO。 */
std::optional<RgEditTicket> RgGraphEditorService::submit(RgGraphEdit edit, RgEditMode mode,
	std::optional<uint32_t> expectedRevision) {
	std::lock_guard lock(queueMutex);
	if (commandQueue.size() >= kQueueCapacity)
		return std::nullopt;
	const uint64_t id = ticketCounter++;
	commandQueue.push_back(QueuedCommand{.id = id, .kind = QueuedCommand::Kind::edit,
		.edit = std::move(edit), .mode = mode, .expectedRevision = expectedRevision});
	return RgEditTicket{.id = id};
}

/** 整份期望状态入队（契约见接口）：overrides 随本操作走，trial 不写 committed。 */
std::optional<RgEditTicket> RgGraphEditorService::submitState(RgGraphState desired,
	std::vector<RgResolutionOverride> overrides, RgEditMode mode,
	std::optional<uint32_t> expectedRevision) {
	std::lock_guard lock(queueMutex);
	if (commandQueue.size() >= kQueueCapacity)
		return std::nullopt;
	const uint64_t id = ticketCounter++;
	commandQueue.push_back(QueuedCommand{.id = id, .kind = QueuedCommand::Kind::state,
		.desired = std::move(desired), .overrides = std::move(overrides), .mode = mode,
		.expectedRevision = expectedRevision});
	return RgEditTicket{.id = id};
}

/** 跨线程读只入队（契约见接口）；与编辑共用容量和顺序。 */
std::optional<RgReadTicket> RgGraphEditorService::submitRead(RgGraphReadKind kind) {
	std::lock_guard lock(queueMutex);
	if (commandQueue.size() >= kQueueCapacity)
		return std::nullopt;
	const uint64_t id = ticketCounter++;
	commandQueue.push_back(
		QueuedCommand{.id = id, .kind = QueuedCommand::Kind::read, .readKind = kind});
	return RgReadTicket{.id = id};
}

/** drain 中执行一条读命令（契约见接口）：owner 线程拷值 → 对应结果表。 */
void RgGraphEditorService::executeRead(uint64_t id, RgGraphReadKind kind) {
	switch (kind) {
	case RgGraphReadKind::catalog: {
		RgGraphCatalogView view = catalog();
		std::lock_guard lock(queueMutex);
		catalogResults.emplace(id, std::move(view));
		break;
	}
	case RgGraphReadKind::state: {
		RgGraphStateView view = state();
		std::lock_guard lock(queueMutex);
		stateResults.emplace(id, std::move(view));
		break;
	}
	case RgGraphReadKind::resolution: {
		RgResolutionView view = resolution();
		std::lock_guard lock(queueMutex);
		resolutionResults.emplace(id, std::move(view));
		break;
	}
	}
}

/** 逐 ticket 消费读结果（契约见接口；三个面各查各的表，同 ticket 只成功一次）。 */
std::optional<RgGraphCatalogView> RgGraphEditorService::pollCatalog(RgReadTicket ticket) {
	std::lock_guard lock(queueMutex);
	const auto it = catalogResults.find(ticket.id);
	if (it == catalogResults.end())
		return std::nullopt;
	RgGraphCatalogView out = std::move(it->second);
	catalogResults.erase(it);
	return out;
}

std::optional<RgGraphStateView> RgGraphEditorService::pollState(RgReadTicket ticket) {
	std::lock_guard lock(queueMutex);
	const auto it = stateResults.find(ticket.id);
	if (it == stateResults.end())
		return std::nullopt;
	RgGraphStateView out = std::move(it->second);
	stateResults.erase(it);
	return out;
}

std::optional<RgResolutionView> RgGraphEditorService::pollResolution(RgReadTicket ticket) {
	std::lock_guard lock(queueMutex);
	const auto it = resolutionResults.find(ticket.id);
	if (it == resolutionResults.end())
		return std::nullopt;
	RgResolutionView out = std::move(it->second);
	resolutionResults.erase(it);
	return out;
}

/** 逐 ticket 消费 edit 结果（契约见接口）。 */
std::optional<RgEditResult> RgGraphEditorService::poll(RgEditTicket ticket) {
	std::lock_guard lock(queueMutex);
	const auto it = editResults.find(ticket.id);
	if (it == editResults.end())
		return std::nullopt;
	RgEditResult out = std::move(it->second);
	editResults.erase(it);
	return out;
}

/**
 * 前段试算（契约见接口）：delta 与整份状态在这里分叉，之后全程共用。trialState 是副本，
 * committed 的 state/desc/resolution/residency/revision 一个都不碰。
 */
bool RgGraphEditorService::trialEdit(const QueuedCommand& command,
	std::span<const RgResolutionOverride> overrides, RgGraphState& trialState,
	RgGraphAssemblyResult& trial, RgEditResult& result) {
	const std::string baselineHash = rgStateHash(committedState, assemblyContext.capability,
		committedResolution);
	RgRefusal inputRefusal;
	if (command.kind == QueuedCommand::Kind::edit) {
		inputRefusal = applyGraphEdit(trialState, assemblyContext.catalog, command.edit);
	} else {
		inputRefusal = rgValidateDesiredState(command.desired, assemblyContext.catalog);
		if (!inputRefusal.refused())
			trialState = command.desired;
	}
	if (inputRefusal.refused()) {
		result.applied = false;
		result.refusal = inputRefusal;
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	result.applied = true;
	// 🔴 效果门在最前面（apply/validate 之后、resolve 之前）：`device`/`reload` 参数运行期
	// 不能改。整份状态只查**值变了**的——编辑器把 reload 参数原样带过来必须放行。
	const RgRefusal effectRefusal = command.kind == QueuedCommand::Kind::edit
		? rgGateDeltaParamEffect(assemblyContext.catalog, command.edit)
		: rgGateStateParamEffects(assemblyContext.catalog, trialState, committedState);
	if (effectRefusal.refused()) {
		result.refusal = effectRefusal;
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	// 图级反向开关 `backprop` 只在启动期由 `trainingActive` 唯一种入（训练 buffer 附件注册与
	// `upscale.train` plan provider 装载都在启动期按它决定）⟹ 运行期切换必须结构化拒绝，
	// 不静默半切换（训练资源没配而图长出反向节点 = 坏图/缺附件）。
	if (trialState.backprop != committedState.backprop) {
		result.refusal = RgRefusal{.code = RgRefusalCode::notRuntimeEditable,
			.feature = "base_plan", .anchor = "backprop",
			.message = "backprop 是图级反向单开关（启动期由 trainingActive 唯一种入；训练附件"
				"注册与 upscale.train plan provider 装载只在启动期按它装配），运行期不可切换；"
				"请重启进程并改 training.lua enabled / 子系统声明"};
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	// 常驻门（设计 §4.4）：这一份 resolve 只服务门、不进 hash；门在 build 前，
	// 拒绝时不调用 assembleGraph。查本次**新解析出来**的实现（槽解析差集 + 新 active）。
	// 旧侧不查：旧实现是当前 live 图，资源必然在场；查它只是让快照自证。
	const RgResolutionReport trialReport = resolve(trialState, assemblyContext.catalog,
		assemblyContext.capability, overrides);
	// 🔴 运行期把「改到的槽」切到 unavailable 必须结构化拒绝（启动期降级语义不动）：没有
	// plan 函数的实现（external 档 / 关档）会被 compileFeatures 跳过，assembleGraph 会静默
	// 少一条 pass 而不报——前段消费 resolver 已经算好的 refusal，不改编译层、不抄第二份能力表。
	if (const auto* unavailable = rgNewlyUnavailableSlot(assemblyContext.catalog, trialState,
			committedState, trialReport)) {
		result.refusal = unavailableRefusal(unavailable);
		result.resolution = trialReport;
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	// 🔴 未知语义档由 resolve 的 resolution.refusal 唯一拍板（不在 submitState 的校验里
	// 抄第二份档表）。整份状态里一个未知档会让该组没有 selectedByIntent 的实现，
	// assembleGraph 那就只少一条 pass 而不报——所以前段必须消费 resolve 的拒绝。
	if (const auto* unknown = firstUnknownChoice(trialReport)) {
		result.refusal = unknown->refusal;
		result.resolution = trialReport;
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	// 实现门：本次新解析出来/换到的实现若 runtimeEditable=false 或 switchCost=reload
	// （meshlet_cull / rtgi.bake / rtgi.dynamic_tlas）→ 整笔拒绝；已激活的旧项不重查。
	if (const RgRefusal bad = rgGateImplementationEditable(assemblyContext.catalog, trialReport,
			committedResolution);
		bad.refused()) {
		result.refusal = bad;
		result.resolution = trialReport;
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	const RgResidencyGap gap = rgFirstResidencyGap(trialReport, committedResolution,
		assemblyContext.catalog, committedResidency);
	if (gap.impl) {
		result.refusal = RgRefusal{.code = RgRefusalCode::capabilityMissing,
			.feature = gap.impl->id,
			.anchor = std::string(residencyKeyName(gap.key)),
			.message = fmt::format("运行期切换到 '{}' 需要本次装配已建好常驻资源 '{}'"
				"（requiresResidency）", gap.impl->id, residencyKeyName(gap.key))};
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		result.resolution = trialReport;
		return false;
	}
	auto assembled = assembleGraph(assemblyContext, trialState, /*includeMeshletCull=*/true,
		overrides);
	if (!assembled) {
		result.refusal = assembled.error();
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	trial = std::move(*assembled);
	result.executable = true;
	result.resolution = trial.resolution;
	result.report = trial.report;
	result.provenance = trial.provenance;
	// 用组装自己产出的 resolution 算 hash：override 只改报告却装另一张图的裂缝不让发生。
	result.diff = rgDiffGraphs(committedDesc, trial.desc, baselineHash,
		rgStateHash(trialState, assemblyContext.capability, trial.resolution));
	return true;
}

/** FIFO drain，单消费者/owner；读命令与两种编辑按队列序逐条执行。 */
void RgGraphEditorService::drain() {
	requireOwner("drain");
	for (;;) {
		QueuedCommand command;
		{
			std::lock_guard lock(queueMutex);
			if (commandQueue.empty())
				return;
			command = std::move(commandQueue.front());
			commandQueue.pop_front();
		}
		// 读命令在 owner 线程拷值；它排在哪条 commit 之后就看到哪个版本。
		if (command.kind == QueuedCommand::Kind::read) {
			executeRead(command.id, command.readKind);
			continue;
		}
		const uint64_t startedNs = static_cast<uint64_t>(std::chrono::duration_cast<
			std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		RgEditResult result;
		result.ticket = RgEditTicket{.id = command.id};
		RgGraphState trialState = committedState;  // 纯副本；committed 状态全程不碰
		RgGraphAssemblyResult trial;
		// 🔴 effective overrides 只在 owner 线程选一次：delta 没有随行 override，它必须在
		// committedOverrides 上试算/提交；整份状态用本次操作随行的那一份。入队线程不读
		// committed，队列里的命令因此只是「意图」，没有跨线程共享状态。
		const std::span<const RgResolutionOverride> effectiveOverrides =
			command.kind == QueuedCommand::Kind::edit
				? std::span<const RgResolutionOverride>(committedOverrides)
				: std::span<const RgResolutionOverride>(command.overrides);
		// 🔴 baseRevision 只在**执行时**查（设计 §7.9）：两条相同 base 的提交在同一 tick 入队，
		// 收单时两者都会通过；只有 drain 串行执行时第二条才看到第一条推进后的 revision。
		// 冲突路径不进 trialEdit：applied/executable/committed 全 false，diff 四 hash 回填基线。
		if (command.expectedRevision && *command.expectedRevision != currentRevision) {
			result.refusal = revisionConflictRefusal(*command.expectedRevision, currentRevision);
			fillBaselineDiff(result.diff, committedDesc,
				rgStateHash(committedState, assemblyContext.capability, committedResolution));
		} else if (trialEdit(command, effectiveOverrides, trialState, trial, result)
			&& command.mode == RgEditMode::commit) {
			commitTrial(trialState, effectiveOverrides, std::move(trial), result);
		}
		result.trialNs = static_cast<uint64_t>(std::chrono::duration_cast<
			std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count())
			- startedNs;
		{
			std::lock_guard lock(queueMutex);
			lastTrialNs = result.trialNs;
		}
		result.snapshot = snapshot();  // commit 成功后这里读到的是新 revision
		{
			std::lock_guard lock(queueMutex);
			editResults.emplace(command.id, std::move(result));
		}
	}
}

/**
 * commit 分支（契约见接口）：三分类 — 无操作（三 hash 全等）/ hot-only（图与附件表不变）/ 图提交。
 * 🔴 任何失败路径都只动 result，不碰 committed 族——失败 = 旧图与旧镜像都完整（设计 §4.6）。
 * 成功的图提交先过写者再写镜像；写者拒绝时镜像零调用。
 */
bool RgGraphEditorService::commitTrial(const RgGraphState& trialState,
	std::span<const RgResolutionOverride> overrides, RgGraphAssemblyResult trial,
	RgEditResult& result) {
	// 无操作：三枚 hash 全等 = 状态/活动图/附件表都与 committed 相同。两个 sink 都不调、
	// revision 不增；override 随操作走（同实现 override 不改 hash，但读面要回显新选择）。
	if (isNoChangeCommit(result.diff)) {
		result.applied = true;
		result.executable = true;
		result.committed = true;
		if (overrides.data() != committedOverrides.data())
			committedOverrides.assign(overrides.begin(), overrides.end());
		return true;
	}
	// fillBaselineDiff 会整份重置 result.diff；先把基线 hash 拷出来，不能喂它一个指向
	// 即将被清空的字符串的 string_view（那是悬空视图，回包 hash 会变成垃圾）。
	const std::string baselineHash = result.diff.stateHashBefore;
	const bool graphChanged =
		result.diff.activeGraphHashBefore != result.diff.activeGraphHashAfter
		|| result.diff.attachmentTableHashBefore != result.diff.attachmentTableHashAfter;
	// 成功必写全量 hot 镜像（含节点新激活时没改过的旧参数）；没有写者就不能假装写过。
	const auto assignments = rgCollectHotAssignments(assemblyContext.catalog, trialState,
		trial.resolution);
	if (!assignments.empty() && !paramSink) {
		result.executable = false;
		result.refusal = RgRefusal{.code = RgRefusalCode::notCommittable,
			.feature = "", .anchor = "paramSink",
			.message = "有 active hot 参数但没有镜像写出点；请给服务接上 RgNodeParamSink"};
		fillBaselineDiff(result.diff, committedDesc, baselineHash);
		return false;
	}
	if (graphChanged) {
		if (!commitSink) {
			result.executable = false;
			result.refusal = RgRefusal{.code = RgRefusalCode::notCommittable,
				.feature = "", .anchor = "sink",
				.message = "只装配了只读图编辑服务，没有提交目标；这张图只能试算，不能换进渲染器"};
			fillBaselineDiff(result.diff, committedDesc, baselineHash);
			return false;
		}
		RgGraphCommitRequest request{.desc = trial.desc, .graph = std::move(trial.graph),
			.state = trialState};
		RgRefusal refusal = commitSink(std::move(request));
		if (refusal.refused()) {
			result.executable = false;
			result.refusal = std::move(refusal);
			fillBaselineDiff(result.diff, committedDesc, baselineHash);
			return false;
		}
	}
	// —— 从这里起不可失败：只搬值、写一次镜像、只加一个整数 ——
	if (paramSink)
		paramSink(assignments);
	committedState = trialState;
	committedDesc = std::move(trial.desc);
	// 目录的 base 名字跟 committed 图同源（preset 切换后 basePasses/baseAttachments 随之更新）。
	assemblyContext.catalog = std::move(trial.catalog);
	committedResolution = std::move(trial.resolution);
	committedReport = std::move(trial.report);
	committedProvenance = std::move(trial.provenance);
	// delta 拿到的就是 committedOverrides 本身：别拿自己的迭代器 assign（标准不保证），
	// 也不需要写——delta 提交本来就不改会话选择。整份状态那份才真正替换。
	if (overrides.data() != committedOverrides.data())
		committedOverrides.assign(overrides.begin(), overrides.end());
	// committedResidency 不动：它是启动那一次装配的常驻事实，不随提交变化。
	++currentRevision;
	result.executable = true;
	result.committed = true;
	return true;
}

/** 已持锁填一份 committed 快照（契约见接口）：两处回包共用的唯一一份字段清单。 */
RgGraphSnapshot RgGraphEditorService::makeSnapshotLocked(std::string_view stateHash,
	uint32_t pendingEdits) const {
	RgGraphSnapshot out;
	out.stateHash = std::string{stateHash};
	out.revision = currentRevision;
	out.pendingEdits = pendingEdits;
	out.lastTrialNs = lastTrialNs;
	out.passCount = committedDesc.passes.size();
	out.attachmentCount = committedDesc.attachments.size();
	out.dirty = pendingEdits > 0;
	out.activeGraphHash = rgActiveGraphHash(committedDesc);
	out.attachmentTableHash = rgAttachmentTableHash(committedDesc);
	return out;
}

/** 当前 committed 快照（契约见接口）。 */
RgGraphSnapshot RgGraphEditorService::snapshot() const {
	std::lock_guard lock(queueMutex);
	return makeSnapshotLocked(
		rgStateHash(committedState, assemblyContext.capability, committedResolution),
		static_cast<uint32_t>(commandQueue.size()));
}

/** 停机收口（契约见接口）：排队编辑结算 cancelled；排队读直接丢弃（poll = nullopt）。 */
size_t RgGraphEditorService::cancelPending() {
	std::lock_guard lock(queueMutex);
	if (commandQueue.empty())
		return 0;
	const std::string baselineHash = rgStateHash(committedState, assemblyContext.capability,
		committedResolution);
	const RgGraphSnapshot snap = makeSnapshotLocked(baselineHash, 0);
	size_t cancelled = 0;
	while (!commandQueue.empty()) {
		QueuedCommand& command = commandQueue.front();
		if (command.kind != QueuedCommand::Kind::read) {
			RgEditResult result;
			result.ticket = RgEditTicket{.id = command.id};
			result.cancelled = true;
			fillBaselineDiff(result.diff, committedDesc, baselineHash);
			result.snapshot = snap;
			editResults.emplace(command.id, std::move(result));
			++cancelled;
		}
		commandQueue.pop_front();
	}
	return cancelled;
}

}  // namespace Knodax
