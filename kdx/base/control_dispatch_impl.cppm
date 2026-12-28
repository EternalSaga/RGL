module control_dispatch:impl;

import control_dispatch;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

namespace {

// ─── 编译期策略表（优先级/路由的唯一集中处；改策略只改这里）─────────────────────
//
// 数值不是“全局优先级”：它只在「同模式、同目标域、同 channel」的占用比较里被读，
// 跨域永不比较（Occupancy 按 (target, channel) 分组）。

/** 来源权威表（模式 × 来源）。越大越权威。 */
struct SourceRank {
	ControlMode mode;
	ControlSource source;
	int authority;
};

// 第一版 = 设计稿 §1.1 的域内表。设计稿明确点名的相对关系：
//   编辑器模式  EditorControl(40) > Sdl3Viewport(10)
//   UI 来源     ImGuiOverlay(30) > WxPanel(20)
//   试玩模式    GameDesign(40) > ImGuiOverlay(30)（“游戏设计控制大于一切”）
// 未被点名的对子沿用同一组数字序；遇到真实消费者冲突再调这张表，不在调用点写魔法 if。
// 被模式门挡掉的来源仍然在表里（0），只是永远走不到比较——表保持穷尽，门保持唯一。
constexpr std::array<SourceRank, 12> kSourceRanks{{
	// 外壳模式生命周期 = 逃生命令：权威最高，但只对 ModeLifecycle 目标开放（见 modeGate）。
	{ControlMode::Editor, ControlSource::Shell, 100},
	{ControlMode::Playtest, ControlSource::Shell, 100},
	{ControlMode::Editor, ControlSource::EditorControl, 40},
	{ControlMode::Editor, ControlSource::ImGuiOverlay, 30},
	{ControlMode::Editor, ControlSource::WxPanel, 20},
	{ControlMode::Editor, ControlSource::Sdl3Viewport, 10},
	{ControlMode::Editor, ControlSource::GameDesign, 0},
	{ControlMode::Playtest, ControlSource::GameDesign, 40},
	{ControlMode::Playtest, ControlSource::ImGuiOverlay, 30},
	{ControlMode::Playtest, ControlSource::WxPanel, 20},
	{ControlMode::Playtest, ControlSource::Sdl3Viewport, 10},
	{ControlMode::Playtest, ControlSource::EditorControl, 0},
}};

/** @return 该模式下该来源的权威值（表不命中 = 0，防御值不是策略） */
[[nodiscard]] constexpr int sourceAuthority(ControlMode mode, ControlSource source) {
	for (const SourceRank& rank : kSourceRanks)
		if (rank.mode == mode && rank.source == source)
			return rank.authority;
	return 0;
}

/** 目标域的固有语义（路由表的一部分）。 */
struct TargetPolicy {
	ControlTarget target;
	bool orderedCommand; ///< 有序 FIFO：永不允许 Drop
	bool coalescible;    ///< 连续量可同帧合并
};

constexpr std::array<TargetPolicy, 7> kTargetPolicies{{
	{ControlTarget::InputAction, false, true},
	{ControlTarget::EditIntent, false, true},
	{ControlTarget::EditCommand, true, false}, // 命令：有序、不合并、不 Drop
	{ControlTarget::CameraView, false, true},
	{ControlTarget::RenderParam, false, true},
	{ControlTarget::Overlay, false, true},
	{ControlTarget::ModeLifecycle, true, false}, // 模式生命周期：一次一条、不合并
}};

/** @return 目标域策略（表不命中 = 保守档：不可合并、非命令） */
[[nodiscard]] constexpr TargetPolicy targetPolicy(ControlTarget target) {
	for (const TargetPolicy& policy : kTargetPolicies)
		if (policy.target == target)
			return policy;
	return TargetPolicy{target, false, false};
}

/**
 * 不可丢弃请求（结构判定，不信调用方）。
 *
 * 三条任一成立即不可丢弃：声明了不 droppable / 目标是有序命令 / 是一次性边沿。
 * 🔴 命令与按下沿“永远不能 Drop”就落在这里：调用方把 droppable 误填成 true 也救不回来。
 */
[[nodiscard]] bool mustDeliver(const ControlRequest& request) {
	return !request.droppable
		|| targetPolicy(request.target).orderedCommand
		|| request.continuity == ControlContinuity::Single;
}

/** @return true = 该请求允许同帧按 coalesceKey 合并（只有可丢弃的连续量才有资格） */
[[nodiscard]] bool canCoalesce(const ControlRequest& request) {
	return request.coalesceKey.has_value()
		&& !mustDeliver(request)
		&& targetPolicy(request.target).coalescible;
}

/** @return true = a 的 (authority, importance) 严格高于 b（先权威后重要度） */
[[nodiscard]] bool outranks(int aAuthority, int aImportance, int bAuthority, int bImportance) {
	return aAuthority != bAuthority ? aAuthority > bAuthority : aImportance > bImportance;
}

// ─── 可读归因 ────────────────────────────────────────────────────────────

/** @return 模式的可读名（原因串用） */
constexpr std::string_view modeName(ControlMode mode) {
	switch (mode) {
	case ControlMode::Editor: return "Editor";
	case ControlMode::Playtest: return "Playtest";
	}
	return "Unknown";
}

/** @return 来源的可读名（原因串用） */
constexpr std::string_view sourceName(ControlSource source) {
	switch (source) {
	case ControlSource::Sdl3Viewport: return "Sdl3Viewport";
	case ControlSource::EditorControl: return "EditorControl";
	case ControlSource::WxPanel: return "WxPanel";
	case ControlSource::ImGuiOverlay: return "ImGuiOverlay";
	case ControlSource::GameDesign: return "GameDesign";
	case ControlSource::Shell: return "Shell";
	}
	return "Unknown";
}

/** @return 目标域的可读名（原因串用） */
constexpr std::string_view targetName(ControlTarget target) {
	switch (target) {
	case ControlTarget::InputAction: return "InputAction";
	case ControlTarget::EditIntent: return "EditIntent";
	case ControlTarget::EditCommand: return "EditCommand";
	case ControlTarget::CameraView: return "CameraView";
	case ControlTarget::RenderParam: return "RenderParam";
	case ControlTarget::Overlay: return "Overlay";
	case ControlTarget::ModeLifecycle: return "ModeLifecycle";
	}
	return "Unknown";
}

/** 造一条裁决（route = 请求的目标域，失败也保留它做归因）。 */
[[nodiscard]] ControlDecision makeDecision(const ControlRequest& request,
	ControlDisposition disposition, ControlCause cause, std::string reason,
	uint64_t revision = 0) {
	return ControlDecision{disposition, request.target, cause, revision, std::move(reason)};
}

}  // namespace

ControlDispatcher::ControlDispatcher(ControlMode mode) : activeMode(mode) {}

void ControlDispatcher::setMode(ControlMode mode) {
	if (activeMode == mode)
		return;
	activeMode = mode;
	// 切模式 = 清掉上一模式的瞬时占用与合并键（按住量不泄漏过去）；owner 声明按模式分组，保留。
	occupancy.clear();
	coalesce.clear();
}

ControlMode ControlDispatcher::mode() const noexcept {
	return activeMode;
}

void ControlDispatcher::beginFrame() {
	// revision 是全局单调的，不随帧重置：同一 key 跨帧重新计，但序号永不回绕重用。
	occupancy.clear();
	coalesce.clear();
}

ClaimResult ControlDispatcher::claim(const ControlOwner& owner, std::string_view channel) {
	if (channel.empty())
		return ClaimResult{false, "claim refused: empty channel has no owner identity"};
	for (const ChannelClaim& claim : claims) {
		if (claim.mode != owner.mode || claim.channel != channel)
			continue;
		if (claim.owner == owner.id)
			return ClaimResult{true, "already claimed by this owner"};
		std::string reason = "owner conflict: channel '";
		reason += channel;
		reason += "' in mode ";
		reason += modeName(owner.mode);
		reason += " already claimed by '";
		reason += claim.owner;
		reason += "'; second owner '";
		reason += owner.id;
		reason += "' refused";
		return ClaimResult{false, std::move(reason)};
	}
	claims.push_back({owner.mode, std::string(channel), std::string(owner.id)});
	return ClaimResult{true, "claimed"};
}

const ControlStats& ControlDispatcher::stats() const noexcept {
	return counters;
}

uint64_t ControlDispatcher::coalesceRevision(std::string_view key) const {
	if (const CoalesceEntry* entry = findCoalesce(key))
		return entry->revision;
	return 0;
}

std::string_view ControlDispatcher::lastReason() const noexcept {
	return recentReason;
}

ControlDecision ControlDispatcher::decide(const ControlRequest& request) {
	ControlDecision decision;
	if (std::optional<ControlDecision> consistency = ownerModeGate(request))
		decision = std::move(*consistency);
	else if (std::optional<ControlDecision> gate = modeGate(request))
		decision = std::move(*gate);
	else if (std::optional<ControlDecision> owner = ownerGate(request))
		decision = std::move(*owner);
	else
		decision = priorityGate(request);
	record(decision);
	return decision;
}

std::optional<ControlDecision> ControlDispatcher::ownerModeGate(
	const ControlRequest& request) const {
	// 外壳逃生命令：owner 是外壳自己（Editor 模式），而它要在任意当前模式下提交。
	if (request.source == ControlSource::Shell && request.target == ControlTarget::ModeLifecycle)
		return std::nullopt;
	if (request.owner.mode == activeMode)
		return std::nullopt;
	std::string reason = "mode gate: owner '";
	reason += request.owner.id;
	reason += "' belongs to ";
	reason += modeName(request.owner.mode);
	reason += " but dispatcher is in ";
	reason += modeName(activeMode);
	reason += "; an owner may only submit in its own mode (modeLifecycle does not bypass this)";
	return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
		std::move(reason));
}

std::optional<ControlDecision> ControlDispatcher::modeGate(const ControlRequest& request) const {
	// 模式生命周期：只有外壳来源能发，且必须显式标 modeLifecycle；它是逃生口，不受模式门屏蔽。
	if (request.target == ControlTarget::ModeLifecycle) {
		if (request.source != ControlSource::Shell) {
			std::string reason = "mode gate: only the shell source may issue mode lifecycle "
				"requests (got ";
			reason += sourceName(request.source);
			reason += " from '";
			reason += request.owner.id;
			reason += "')";
			return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
				std::move(reason));
		}
		if (!request.modeLifecycle) {
			return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
				"mode gate: shell lifecycle request must set modeLifecycle");
		}
		return std::nullopt;  // 逃生命令：试玩模式里也必须能回编辑器
	}
	// 外壳来源只能做模式生命周期；拿它做普通控制 = 越权。
	if (request.source == ControlSource::Shell) {
		std::string reason = "mode gate: shell source is only for mode lifecycle requests (got ";
		reason += targetName(request.target);
		reason += ")";
		return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
			std::move(reason));
	}
	const bool editorWrite = request.source == ControlSource::EditorControl
		|| (request.source == ControlSource::WxPanel
			&& (request.target == ControlTarget::EditIntent
				|| request.target == ControlTarget::EditCommand));
	if (activeMode == ControlMode::Playtest && editorWrite && !request.modeLifecycle) {
		std::string reason = "mode gate: Playtest blocks editor write control '";
		reason += request.owner.id;
		reason += "' (";
		reason += sourceName(request.source);
		reason += " -> ";
		reason += targetName(request.target);
		reason += "); mode lifecycle commands must set modeLifecycle";
		return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
			std::move(reason));
	}
	if (activeMode == ControlMode::Editor && request.source == ControlSource::GameDesign) {
		std::string reason = "mode gate: Editor does not activate game-design controller '";
		reason += request.owner.id;
		reason += "'; switch to Playtest mode first";
		return makeDecision(request, ControlDisposition::Refuse, ControlCause::ModeGate,
			std::move(reason));
	}
	return std::nullopt;
}

std::optional<ControlDecision> ControlDispatcher::ownerGate(const ControlRequest& request) const {
	if (request.channel.empty())
		return std::nullopt;
	for (const ChannelClaim& claim : claims) {
		if (claim.mode != activeMode || claim.channel != request.channel)
			continue;
		if (claim.owner == request.owner.id)
			continue;
		std::string reason = "owner conflict: channel '";
		reason += request.channel;
		reason += "' in mode ";
		reason += modeName(activeMode);
		reason += " is claimed by '";
		reason += claim.owner;
		reason += "'; request from '";
		reason += request.owner.id;
		reason += "' refused";
		return makeDecision(request, ControlDisposition::Refuse, ControlCause::OwnerConflict,
			std::move(reason));
	}
	return std::nullopt;
}

ControlDecision ControlDispatcher::priorityGate(const ControlRequest& request) {
	const int authority = sourceAuthority(activeMode, request.source);
	Occupancy* winner = findOccupancy(request);
	if (winner != nullptr
		&& outranks(winner->priority.authority, winner->priority.importance, authority,
			request.importance)) {
		const bool authorityDecided = winner->priority.authority != authority;
		std::string reason;
		reason += targetName(request.target);
		reason += " channel '";
		reason += request.channel;
		reason += "': ";
		reason += sourceName(request.source);
		reason += " from '";
		reason += request.owner.id;
		reason += "' outranked by ";
		reason += sourceName(winner->source);
		reason += " from '";
		reason += winner->owner;
		reason += "' (authority ";
		reason += std::to_string(winner->priority.authority);
		reason += " vs ";
		reason += std::to_string(authority);
		reason += ", importance ";
		reason += std::to_string(winner->priority.importance);
		reason += " vs ";
		reason += std::to_string(request.importance);
		reason += ')';
		const ControlCause cause = authorityDecided ? ControlCause::SourceAuthority
			: ControlCause::DomainImportance;
		if (mustDeliver(request)) {
			reason += "; non-droppable request (command/edge) refused instead of dropped";
			return makeDecision(request, ControlDisposition::Refuse, cause, std::move(reason));
		}
		return makeDecision(request, ControlDisposition::Drop, cause, std::move(reason));
	}
	if (winner == nullptr)
		occupancy.push_back({request.target, std::string(request.channel),
			{authority, request.importance}, request.source, std::string(request.owner.id)});
	else if (outranks(authority, request.importance, winner->priority.authority,
		winner->priority.importance)) {
		winner->priority = {authority, request.importance};
		winner->source = request.source;
		winner->owner = std::string(request.owner.id);
	}
	if (canCoalesce(request)) {
		const uint64_t revision = ++nextRevision;
		for (CoalesceEntry& entry : coalesce) {
			if (entry.key != *request.coalesceKey)
				continue;
			entry.revision = revision;
			std::string reason = "coalesced: key '";
			reason += *request.coalesceKey;
			reason += "' revision ";
			reason += std::to_string(revision);
			reason += " supersedes the earlier value this frame";
			return makeDecision(request, ControlDisposition::Coalesce, ControlCause::Coalesce,
				std::move(reason), revision);
		}
		coalesce.push_back({std::string(*request.coalesceKey), revision});
		std::string reason = "accepted: first value for coalesce key '";
		reason += *request.coalesceKey;
		reason += "' this frame (revision ";
		reason += std::to_string(revision);
		reason += ')';
		return makeDecision(request, ControlDisposition::Accept, ControlCause::None,
			std::move(reason), revision);
	}
	std::string reason = "accepted: ";
	reason += sourceName(request.source);
	reason += " from '";
	reason += request.owner.id;
	reason += "' routed to ";
	reason += targetName(request.target);
	return makeDecision(request, ControlDisposition::Accept, ControlCause::None, std::move(reason));
}

ControlDispatcher::Occupancy* ControlDispatcher::findOccupancy(const ControlRequest& request) {
	for (Occupancy& entry : occupancy)
		if (entry.target == request.target && entry.channel == request.channel)
			return &entry;
	return nullptr;
}

const ControlDispatcher::CoalesceEntry* ControlDispatcher::findCoalesce(
	std::string_view key) const {
	for (const CoalesceEntry& entry : coalesce)
		if (entry.key == key)
			return &entry;
	return nullptr;
}

void ControlDispatcher::record(const ControlDecision& decision) {
	switch (decision.disposition) {
	case ControlDisposition::Accept: ++counters.accepted; break;
	case ControlDisposition::Coalesce: ++counters.coalesced; break;
	case ControlDisposition::Drop:
		++counters.dropped;
		recentReason = decision.reason;
		break;
	case ControlDisposition::Refuse:
		++counters.refused;
		recentReason = decision.reason;
		break;
	}
}

}  // namespace Knodax
