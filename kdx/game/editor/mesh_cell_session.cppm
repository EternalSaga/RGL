module;
#include <fmt/format.h>
/**
 * mesh_cell_session —— CellMap 的会话层：doc 权威 + 撤销栈 + 发布序号（kdxeditor，纯 CPU）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 数据层只答"一张图是什么"，命令层只答"一笔怎么应用/撤销"，摆放工具只答"这一下落到
 * 哪一格、该缩多少"。本模块答会话自己的那件事：**谁持有 doc、哪一步可撤、何时发哪一版**。
 * 它持有 doc 的唯一副本，所有修改都生成 CellMapCommand 交给 applyCommand/revertCommand，
 * 不自己写摆放表或派生列；只产出 DocSnapshot，不碰通道槽、ECS 或 UI。
 *
 * ## 失效形态
 * 撤销/重做复用旧序号 ⇒ 引擎把后发生的发布当过期丢掉，画面停在撤销前；所以每一次成功
 * 编辑、撤销、重做都领**新**序号（内容回到旧值也是新发布）。被拒绝/无变化的编辑若也
 * 发布或入栈 ⇒ 通道多一版、Ctrl+Z 像卡住；这里以"applyCommand 成功且 doc 实际改变"
 * 为唯一入栈/发布条件。自动分配 id 只在 add 且 p.id==0 时发生，显式冲突不许静默改成
 * 另一个 id。新编辑截断重做分支，否则 Ctrl+Y 会把已废弃的分支写回来。
 *
 * ## 发布代价与脏判断
 * 载荷是整张图的 toLuaSource；1500² 约 11MB 数据每次都重序列化。P2 的交互编辑先接受
 * 这个代价，P4 分块发布时才改增量（本模块不假装它便宜）。`commit` 为了判定"命令成功
 * 但 doc 没变"还会先复制一份 doc（1500² 约 11MB）；这是"不领空发布序号"的代价，
 * P4 改成命令级变更标记后再去掉这份拷贝。
 *
 * 脏判断（D7）= 规范化 doc 字节的 64 位 FNV-1a 摘要：`currentHash` 随每次发布更新，
 * `savedHash` 在成功保存时更新、创建时按**解析后重新规范化**的 doc 初始化（不信磁盘旧
 * 字节），`dirty() = currentHash != savedHash`；撤销回到保存点自然重新变干净。哈希只在
 * 发布/保存路径算，不引入每帧全图扫描。保存走 `writeCellMapFile`（同目录 tmp + rename），
 * 失败不更新 `savedHash`、不改 doc。
 *
 * ## 变异红线
 * 见 tests/test_mesh_cell_session.cppm 头部 M1..M9：拒绝路径也发布、undo 写新值、
 * 不清重做栈、无变化领序号、add 不分配 id 等，每条都先钉序号再断言。
 *
 * 判据 = tests/test_mesh_cell_session.cppm。
 */
export module mesh_cell_session;

import kdxstd;
import vkerror;               // Error（saveToFile 失败归因）
import mesh_cell_map;         // CellMap / Placement / checkPlacement / footprintOf
import mesh_cell_map_io;      // toLuaSource（发布载荷）
import mesh_cell_map_doc;     // cellMapContentHash / writeCellMapFile（保存与脏判断）
import mesh_cell_edit;        // CellMapCommand / PlacementEdit / applyCommand / revertCommand
import mesh_placement_tool;   // nextPlacementId / rotateYaw / fitScale / 缩放上下界
import editor_channel;        // DocSnapshot（只产出，不碰槽）

namespace Knodax {

/**
 * 按 id 查摆放；表按 id 升序，但线性查对几百条足够（这里只读，不持有指针跨提交）。
 * @note inline 成员用到匿名 namespace 实体会触发 TU-local 暴露告警，故放模块作用域且不导出。
 */
const Placement* placementById(const CellMap& map, uint32_t id) {
	for (const Placement& p : map.placements) {
		if (p.id == id)
			return &p;
	}
	return nullptr;
}

/** 按 id 查 portal（同 placementById 的口径）。 */
const Portal* portalById(const CellMap& map, uint32_t id) {
	for (const Portal& portal : map.portals) {
		if (portal.id == id)
			return &portal;
	}
	return nullptr;
}

/** 下一个可用 portal id（当前最大 + 1；空表从 1 起；id 空间耗尽 = nullopt）。 */
std::optional<uint32_t> nextPortalId(const CellMap& map) {
	uint32_t maxId = 0;
	for (const Portal& portal : map.portals)
		maxId = std::max(maxId, portal.id);
	if (maxId >= static_cast<uint32_t>(kNoPlacement) - 1)
		return std::nullopt;
	return maxId + 1;
}

/** 一条摆放改动写成 Modify 命令（before 是完整旧值，撤销不需要外部快照）。 */
CellMapCommand modifyCommand(const Placement& before, const Placement& after) {
	return CellMapCommand{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = before, .after = after}}};
}

/**
 * 编辑器侧 CellMap 的唯一权威副本 + 线性命令栈。
 * 生命周期 = 会话；`doc()` 的引用在下次 mutate 前有效，不要跨编辑保存。
 */
export class CellMapSession {
public:
	/**
	 * 建会话：初始地图必须过 validateCellMap（列长/id/足迹/重叠/派生列全查）。
	 * @param initial 初始地图（按值接管）
	 * @return 合法会话；非法 = Error 并点名第一个违例
	 */
	static std::expected<CellMapSession, std::string> create(CellMap initial);

	/**
	 * 首版快照：领发布序号 1 并序列化当前 doc。装配期调一次，之后由成功操作自动发布。
	 * @return 首版快照；写出失败（不变量破坏）= nullopt
	 */
	std::optional<DocSnapshot> initialSnapshot() { return publish(); }

	/**
	 * 把当前 doc 规范化后原子保存到 `path`（源树配置目录里的项目文件）。
	 * 成功 = 更新 `savedHash`/`currentHash` 并返回摘要；失败 = Error，doc/保存点不变。
	 * @param path 目标文件路径
	 * @return 写出的规范化字节内容摘要；失败 = Error（message 带路径）
	 */
	std::expected<uint64_t, Error> saveToFile(std::string_view path) {
		auto written = writeCellMapFile(document, path);
		if (!written)
			return std::unexpected(std::move(written).error());
		currentDigest = written->contentHash;
		savedDigest = written->contentHash;
		return written->contentHash;
	}

	/**
	 * 新增摆放。`p.id == 0` 时自动分配"当前最大 id + 1"；显式 id 冲突 = 被拒绝。
	 * @return 新快照；拒绝/无变化 = nullopt（不入栈、不发布）
	 */
	std::optional<DocSnapshot> addPlacement(Placement p);

	/** 删除摆放；不存在 = nullopt。 */
	std::optional<DocSnapshot> removePlacement(uint32_t id);

	/** 只改足迹最小角 cellX/cellZ；id/朝向/缩放保留，越界或重叠由命令层拒绝。 */
	std::optional<DocSnapshot> movePlacement(uint32_t id, uint32_t cellX, uint32_t cellZ);

	/** 按 90° 一步旋转；旋转后足迹交换，必须重新过 checkPlacement（可能越界/重叠）。 */
	std::optional<DocSnapshot> rotatePlacement(uint32_t id, int steps);

	/** 改底面层号；层号不需要与地形一致（不平提示由 UI 另做）。 */
	std::optional<DocSnapshot> setPlacementLevel(uint32_t id, uint8_t level);

	/** 等比缩放：clamp 到 [kMin,kMax]；不改 footprint；clamp 后等于现值 = nullopt。 */
	std::optional<DocSnapshot> setPlacementScale(uint32_t id, double scale);

	/** 适配占格：用当前足迹宽深与 doc.unitMeters 算等比缩放，只写 scale。 */
	std::optional<DocSnapshot> fitPlacement(uint32_t id, PlacementBounds bounds);

	/**
	 * 设置/清除每实体脚本绑定：script = std::nullopt 清除；同值 = nullopt。
	 * 路径合法性由命令层 checkPlacement 拒绝（失败不入栈、不发布）。
	 * @param id 摆放 id
	 * @param script 新路径（data/scripts/ 下的 .lua）或 nullopt
	 * @return 新快照；拒绝/无变化 = nullopt
	 */
	std::optional<DocSnapshot> setPlacementScript(uint32_t id,
		std::optional<std::string> script);

	/**
	 * 新增 portal。`portal.id == 0` 时自动分配"当前最大 id + 1"；显式 id 冲突 = 被拒绝。
	 * @return 新快照；拒绝/无变化 = nullopt（不入栈、不发布）
	 */
	std::optional<DocSnapshot> addPortal(Portal portal);

	/** 删除 portal；不存在 = nullopt。 */
	std::optional<DocSnapshot> removePortal(uint32_t id);

	/** 按 id 更新 portal（before = 当前值）；不存在/非法/同值 = nullopt。 */
	std::optional<DocSnapshot> updatePortal(const Portal& after);

	/**
	 * 新增 link：已存在同一条（端点 + 种类逐字段相同）= 拒绝；端点/自环/kind 由命令层校验。
	 * @return 新快照；拒绝 = nullopt（不入栈、不发布）
	 */
	std::optional<DocSnapshot> addLink(CellLink link);

	/** 删除与 `link` 逐字段相同的 link；不存在 = nullopt。 */
	std::optional<DocSnapshot> removeLink(const CellLink& link);

	/**
	 * 替换整份基础风格覆盖（P4）：style = std::nullopt 清除覆盖等于回到场景档/资产默认；
	 * 非法 style / 同值 = nullopt（不入栈、不发布）；成功走同一条 CellMapCommand 撤销栈。
	 * @param style 新风格覆盖（nullopt = 清除）
	 * @return 新快照；拒绝/无变化 = nullopt
	 */
	std::optional<DocSnapshot> setStyle(std::optional<CellMapStyle> style);

	/**
	 * 按 patch 的在场面字段合并到当前 style（P4）：未在 patch 出现的 optional 保持原值；
	 * patch 没有任何字段 = nullopt；结果仍经校验收口。
	 * @param patch 局部风格覆盖
	 * @return 新快照；拒绝/无变化 = nullopt
	 */
	std::optional<DocSnapshot> patchStyle(const CellMapStyle& patch);

	/** 通用入口：一条混合命令（格子 + 摆放 + 风格）；空命令/无变化 = nullopt。 */
	std::optional<DocSnapshot> apply(CellMapCommand cmd);

	/** 撤销最近一条编辑并领新序号；空栈 = nullopt。 */
	std::optional<DocSnapshot> undo();

	/** 重做最近一条撤销并领新序号；空栈 = nullopt。 */
	std::optional<DocSnapshot> redo();

	/** @return 当前 doc（只读；引用在下次 mutate 前有效） */
	[[nodiscard]] const CellMap& doc() const { return document; }
	/** @return 可撤销步数 */
	[[nodiscard]] size_t undoDepth() const { return undoStack.size(); }
	/** @return 可重做步数 */
	[[nodiscard]] size_t redoDepth() const { return redoStack.size(); }
	/** @return 最近一次发布的序号（0 = 还没发布过） */
	[[nodiscard]] uint64_t lastGeneration() const { return publishSeq; }
	/** @return 当前 doc 规范化字节的内容摘要（发布/保存路径维护） */
	[[nodiscard]] uint64_t currentHash() const { return currentDigest; }
	/** @return 上次保存点的内容摘要（创建时 = 当前 doc 规范化后的摘要） */
	[[nodiscard]] uint64_t savedHash() const { return savedDigest; }
	/** @return 当前 doc 与保存点是否不同（规范化字节摘要比较；撤销回保存点 = false） */
	[[nodiscard]] bool dirty() const { return currentDigest != savedDigest; }

private:
	/** 私有构造：只由 create 调用，防止绕过校验。 */
	explicit CellMapSession(CellMap initial) : document(std::move(initial)) {}

	/** 唯一的序号产出点：先序列化（失败不领序号），成功再递增并产出快照。 */
	std::optional<DocSnapshot> publish();

	/**
	 * 应用一条命令：applyCommand 成功且 doc 逐字段变化才入栈、清重做分支并发布。
	 * 失败时恢复工作前副本（applyCommand 本身也保证不变，这里是双保险）。
	 */
	std::optional<DocSnapshot> commit(CellMapCommand cmd);

	CellMap document;
	std::vector<CellMapCommand> undoStack;
	std::vector<CellMapCommand> redoStack;
	uint64_t publishSeq = 0;
	uint64_t currentDigest = 0;  ///< 当前 doc 规范化字节摘要（publish 更新）
	uint64_t savedDigest = 0;    ///< 保存点摘要（create = 当前；saveToFile 成功更新）
};

inline std::expected<CellMapSession, std::string> CellMapSession::create(CellMap initial) {
	if (auto valid = validateCellMap(initial); !valid)
		return std::unexpected(fmt::format("cell_map_session: 初始地图非法：{}",
			valid.error()));
	auto canonical = toLuaSource(initial);
	if (!canonical)
		return std::unexpected(fmt::format("cell_map_session: 初始地图无法规范化：{}",
			canonical.error().message));
	CellMapSession session{std::move(initial)};
	session.currentDigest = cellMapContentHash(*canonical);
	session.savedDigest = session.currentDigest;  // 创建即“加载后的保存点”，未编辑 = 干净
	return session;
}

inline std::optional<DocSnapshot> CellMapSession::publish() {
	auto payload = toLuaSource(document);
	if (!payload)
		return std::nullopt;
	currentDigest = cellMapContentHash(*payload);
	DocSnapshot out;
	out.generation = ++publishSeq;
	out.payload = std::move(*payload);
	return out;
}

inline std::optional<DocSnapshot> CellMapSession::commit(CellMapCommand cmd) {
	if (cmd.empty())
		return std::nullopt;
	const CellMap before = document;
	if (auto applied = applyCommand(document, cmd); !applied) {
		document = before;
		return std::nullopt;
	}
	if (document == before)  // 写回同值等"成功但无变化"：不领空序号、不入栈
		return std::nullopt;
	undoStack.push_back(std::move(cmd));
	redoStack.clear();  // 新编辑截断重做分支
	return publish();
}

inline std::optional<DocSnapshot> CellMapSession::addPlacement(Placement p) {
	if (p.id == 0) {
		const auto id = nextPlacementId(document);
		if (!id)
			return std::nullopt;  // id 空间耗尽：不发布、不入栈
		p.id = *id;
	}
	const CellMapCommand cmd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = p}}};
	return commit(cmd);
}

inline std::optional<DocSnapshot> CellMapSession::removePlacement(uint32_t id) {
	const Placement* at = placementById(document, id);
	if (!at)
		return std::nullopt;
	const CellMapCommand cmd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Remove, .before = *at}}};
	return commit(cmd);
}

inline std::optional<DocSnapshot> CellMapSession::movePlacement(uint32_t id,
	uint32_t cellX, uint32_t cellZ) {
	const Placement* at = placementById(document, id);
	if (!at || (at->cellX == cellX && at->cellZ == cellZ))
		return std::nullopt;
	Placement after = *at;
	after.cellX = cellX;
	after.cellZ = cellZ;
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::rotatePlacement(uint32_t id, int steps) {
	const Placement* at = placementById(document, id);
	if (!at)
		return std::nullopt;
	const auto yaw = rotateYaw(at->yaw, steps);
	if (!yaw || *yaw == at->yaw)
		return std::nullopt;
	Placement after = *at;
	after.yaw = *yaw;
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::setPlacementLevel(uint32_t id, uint8_t level) {
	const Placement* at = placementById(document, id);
	if (!at || at->level == level)
		return std::nullopt;
	Placement after = *at;
	after.level = level;
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::setPlacementScale(uint32_t id, double scale) {
	const Placement* at = placementById(document, id);
	if (!at || !std::isfinite(scale) || scale <= 0.0)
		return std::nullopt;
	const double clamped = std::clamp(scale, kMinPlacementScale, kMaxPlacementScale);
	if (clamped == at->scale)
		return std::nullopt;
	Placement after = *at;
	after.scale = clamped;
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::fitPlacement(uint32_t id,
	PlacementBounds bounds) {
	const Placement* at = placementById(document, id);
	if (!at)
		return std::nullopt;
	const CellRect rect = footprintOf(*at);
	const auto scale = fitScale(bounds, rect.width, rect.depth, document.unitMeters);
	if (!scale || *scale == at->scale)
		return std::nullopt;
	Placement after = *at;
	after.scale = *scale;
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::setPlacementScript(uint32_t id,
	std::optional<std::string> script) {
	const Placement* at = placementById(document, id);
	if (!at || at->script == script)
		return std::nullopt;
	Placement after = *at;
	after.script = std::move(script);
	return commit(modifyCommand(*at, after));
}

inline std::optional<DocSnapshot> CellMapSession::addPortal(Portal portal) {
	if (portal.id == 0) {
		const auto id = nextPortalId(document);
		if (!id)
			return std::nullopt;  // id 空间耗尽：不发布、不入栈
		portal.id = *id;
	}
	const CellMapCommand cmd{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Add, .after = std::move(portal)}}};
	return commit(cmd);
}

inline std::optional<DocSnapshot> CellMapSession::removePortal(uint32_t id) {
	const Portal* at = portalById(document, id);
	if (!at)
		return std::nullopt;
	const CellMapCommand cmd{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Remove, .before = *at}}};
	return commit(cmd);
}

inline std::optional<DocSnapshot> CellMapSession::updatePortal(const Portal& after) {
	const Portal* at = portalById(document, after.id);
	if (!at || *at == after)
		return std::nullopt;
	const CellMapCommand cmd{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Modify, .before = *at, .after = after}}};
	return commit(cmd);
}

inline std::optional<DocSnapshot> CellMapSession::addLink(CellLink link) {
	for (const CellLink& existing : document.links) {
		if (existing == link)
			return std::nullopt;  // 重复：不发布、不入栈
	}
	const CellMapCommand cmd{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = std::move(link)}}};
	return commit(std::move(cmd));
}

inline std::optional<DocSnapshot> CellMapSession::removeLink(const CellLink& link) {
	const bool exists = std::ranges::any_of(document.links,
		[&link](const CellLink& existing) { return existing == link; });
	if (!exists)
		return std::nullopt;
	const CellMapCommand cmd{.links = {LinkEdit{
		.kind = PlacementChangeKind::Remove, .before = link}}};
	return commit(std::move(cmd));
}

inline std::optional<DocSnapshot> CellMapSession::setStyle(std::optional<CellMapStyle> style) {
	CellMapCommand cmd{.style = StyleEdit{.before = document.style, .after = std::move(style)}};
	return commit(std::move(cmd));
}

inline std::optional<DocSnapshot> CellMapSession::patchStyle(const CellMapStyle& patch) {
	if (!patch.hasAny())
		return std::nullopt;
	CellMapStyle merged = document.style.value_or(CellMapStyle{});
	auto over = [](auto& dst, const auto& src) {
		if (src)
			dst = src;
	};
	over(merged.environmentHdr, patch.environmentHdr);
	over(merged.environmentHdrSize, patch.environmentHdrSize);
	over(merged.environmentIntensity, patch.environmentIntensity);
	over(merged.lightDirection, patch.lightDirection);
	over(merged.lightColor, patch.lightColor);
	over(merged.lightIntensity, patch.lightIntensity);
	over(merged.lightAmbient, patch.lightAmbient);
	over(merged.exposure, patch.exposure);
	over(merged.aoStrength, patch.aoStrength);
	over(merged.cutawayEnabled, patch.cutawayEnabled);
	over(merged.cutawayAuto, patch.cutawayAuto);
	over(merged.cutawayHiddenGroups, patch.cutawayHiddenGroups);
	over(merged.camera, patch.camera);  // camera 整段替换（不是逐子字段合并）
	return setStyle(std::move(merged));
}

inline std::optional<DocSnapshot> CellMapSession::apply(CellMapCommand cmd) {
	return commit(std::move(cmd));
}

inline std::optional<DocSnapshot> CellMapSession::undo() {
	if (undoStack.empty())
		return std::nullopt;
	CellMapCommand cmd = std::move(undoStack.back());
	undoStack.pop_back();
	const CellMap before = document;
	if (auto reverted = revertCommand(document, cmd); !reverted) {
		document = before;
		undoStack.push_back(std::move(cmd));
		return std::nullopt;
	}
	redoStack.push_back(std::move(cmd));
	return publish();  // 内容回到旧值，但这是后发生的一次发布
}

inline std::optional<DocSnapshot> CellMapSession::redo() {
	if (redoStack.empty())
		return std::nullopt;
	CellMapCommand cmd = std::move(redoStack.back());
	redoStack.pop_back();
	const CellMap before = document;
	if (auto reapplied = applyCommand(document, cmd); !reapplied) {
		document = before;
		redoStack.push_back(std::move(cmd));
		return std::nullopt;
	}
	undoStack.push_back(std::move(cmd));
	return publish();
}

}  // namespace Knodax
