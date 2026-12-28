export module editor_protocol;

import kdxstd;
import control_dispatch;  // ControlRequest / ControlMode（面板请求的准入形状）
import mode_stack;       // ShellModeCommand（外壳模式命令队列的元素类型）
import mesh_cell_map;    // CellMapStyle（P4 基础风格整段值；纯值 kdxgame，协议只搬运）
import runtime_scene;    // SceneActivationIntent / SceneLoadRequest / SceneSpawnPoint / SceneHostSnapshot（运行期换场车道）

/**
 * editor_protocol —— wx 控件 ↔ 内核的**类型化协议**（kdxeditor：零 wx / 零 SDL / 零 ECS /
 * 零 Vulkan）。设计稿 = docs/控制入口与编辑器协议_设计.md §4.1–§4.5。
 *
 * ## 这条缝是什么
 *
 * wx 面板与引擎线程之间只过这一份契约，四条车道各有各的语义（§4.2）：
 * - **状态意图**（wx → 引擎）：最新覆盖（last-write-wins）。工具、放置资产（**稳定 asset
 *   id**，不是列表下标）、相机跟随选中。
 * - **命令**（wx → 引擎）：有序 FIFO，每条执行一次、不合并；固定容量，满时提交当场拒绝
 *   并给原因。旋转/缩放/适配/层/删除/撤销/重做。
 * - **外壳模式命令**（wx → 引擎）：进入试玩 / 停止试玩 / 返回编辑器，复用
 *   `mode_stack::ShellModeCommand`。同样是小的有序 FIFO（容量 8，满即拒），由
 *   `main:mode` 的模式宿主在帧边界取走；它不是编辑命令，不受编辑器工具状态影响。
 * - **观测**（引擎 → wx）：一份完整不可变快照（revision 单调），面板一次 copy 拿到同一版
 *   的引擎状态、**当前模式**、doc 版本、栈深、选中（id/asset/格/层）、资产表、状态行、
 *   最近拒绝原因/计数。
 * - **票据**：本版**不预埋**（§4.2 末行；满足 ticket 计划 §6.0 才有）。
 *
 * ## 线程模型
 *
 * 一把 mutex 保护全部槽；临界区只做值拷贝/移动，不做会话、文件或 GPU 操作；没有 condvar、
 * 没有 wait、不忙等。wx 线程只写意图/提交命令、读观测；引擎线程只读意图/取命令、写观测。
 * 命令满 = 立即返回拒绝（不阻塞 wx、不自动扩容）。
 *
 * ## 什么不跨这条协议
 *
 * 引擎内部叠加层状态（gizmo 原点/轴端点/悬停轴、拖动辅助线、pointerCaptured）仍住
 * `EditorUiLink`，wx 不读它们，也不塞进观测（§4.3）。doc/view 投影仍是 `EditorChannel`
 * 的内部通道，协议不把 doc 权威交给 wx（§4.1 单写者）。
 *
 * ## 为什么类型在这里而不是 editor_ui_link
 *
 * `EditorTool` / `EditorEngineState` / `EditorAssetEntry` 原来住 `EditorUiLink`；但面板
 * 只许 import 协议，所以它们搬到本模块，`editor_ui_link` 反过来 import 并 re-export。
 * 一份定义，两个消费者，不复制。
 *
 * 判据 = tests/test_editor_protocol.cppm。
 */

namespace Knodax {

/** 命令队列容量（固定；满时 submitCommand 当场拒绝，不阻塞、不扩容）。 */
export inline constexpr size_t kEditorCommandCapacity = 32;

/** 外壳模式命令队列容量（固定；满时 submitShellCommand 当场拒绝）。 */
export inline constexpr size_t kShellCommandCapacity = 8;

/** 编辑工具（面板单选 → 引擎左键分支）；旧高度笔刷三值已随 P2b-2c 删除。 */
export enum class EditorTool : uint8_t {
	Select,  ///< 左键选择：点中建筑 OBB 或地面格上的摆放，只改选中
	Place,   ///< 左键放置：地面格落点，按足迹 + 原型 scale 放一栋
};

/** 引擎生命周期（外壳状态栏用；不参与任何判据）。 */
export enum class EditorEngineState : uint8_t { Starting, Running, Stopped, Failed };

/**
 * 资产下拉/池容量预检的一条展示信息（引擎装配期从摆放目录 + runtime 池发布一次）。
 * `asset` 是**稳定资产 id**：协议里跨线程传的永远是它，不是列表下标。
 */
export struct EditorAssetEntry {
	uint32_t asset = 0;          ///< 资产 id（Placement.asset）
	std::string label = {};      ///< 展示短名（空 = 按 asset id 显示）
	double widthM = 0.0;         ///< 视觉宽（米）
	double depthM = 0.0;         ///< 视觉深（米）
	double heightM = 0.0;        ///< 视觉高（米）
	uint32_t poolCapacity = 0;  ///< 该资产的池槽数；0 = 没有池
};

/** 状态意图里可单独准入的字段（每个字段一条 dispatcher 通道）。 */
export enum class EditorIntentField : uint8_t {
	Tool,           ///< 当前工具
	PlaceAsset,     ///< 放置选中资产（稳定 asset id）
	FollowSelected, ///< 相机跟随选中摆放
};

/**
 * 状态意图的整份值（last-write-wins）：wx 线程整份写，引擎每帧读一次。
 * 面板控件改一个字段时也整份写回（读-改-写在同一 UI 线程，不需要额外 CAS）。
 */
export struct EditorIntents {
	EditorTool tool = EditorTool::Select;   ///< 当前工具
	uint32_t placeAsset = 0;                 ///< 放置资产 id；0 = 未选
	bool followSelected = false;             ///< 相机跟随选中
};

/** 面板命令种类（有序 FIFO；每条执行一次）。 */
export enum class EditorCommandKind : uint8_t {
	Rotate,        ///< 旋转 90°
	ScaleUp,       ///< 缩放 +5%
	ScaleDown,     ///< 缩放 −5%
	Fit,           ///< 适配占格
	LevelUp,       ///< 层 +1
	LevelDown,     ///< 层 −1
	DeleteSelected,///< 删除选中摆放
	Undo,          ///< 撤销
	Redo,          ///< 重做
	Save,          ///< 规范化 doc 原子保存到项目文件（不算 doc 编辑；刷新脏位）
	SetStyle,      ///< P4：设置/清除 doc 的基础风格覆盖（必须经 submitStyle 带载荷入队）
	SetPlacementScript, ///< 设置/清除选中摆放的每实体脚本绑定（payload.placementId/placementScript）
	AddPortal,     ///< 新增门/楼梯口 portal（payload.portal）
	UpdatePortal,  ///< 修改已有 portal（payload.portal）
	RemovePortal,  ///< 删除 portal（payload.portalId）
	AddLink,       ///< 新增层间连接（payload.link）
	RemoveLink,    ///< 删除层间连接（payload.link 全字段匹配）
	SetCamera,     ///< 设置/清除 doc 的摄像机覆盖（payload.camera；nullopt = 清除）
	ConvertSceneAsset, ///< 场景实体 → Placement（payload.convertAsset + convertConfirmed）
	PreviewVfx,    ///< 编辑器独立预览 VFX（payload.vfxEffectId + vfxCasterCell/vfxTargetCell；不写 doc）
	StopVfxPreview,///< 停止编辑器 VFX 预览（清独立预览实例；不写 doc）
};

/** 一条可转换的场景实体（装配期池槽的原始位姿；面板列表/转换用）。 */
export struct EditorSceneEntityEntry {
	uint32_t asset = 0;            ///< 逻辑资产 id
	uint32_t slot = 0;             ///< 该 asset 池槽下标（0 起）
	std::string label;             ///< 展示名（asset 名 + 槽号）
	std::array<double, 3> position{0.0, 0.0, 0.0};  ///< 装配期世界中心
	double yawDeg = 0.0;           ///< 装配期绕 Y 朝向（度）
	std::array<double, 3> scale{1.0, 1.0, 1.0};     ///< 装配期尺度
};

/** 一条已入队的命令：`sequence` 由协议在提交时分配（拒绝原因归因用，单调递增）。 */
export struct EditorCommand {
	EditorCommandKind kind = EditorCommandKind::Undo;  ///< 命令种类
	uint64_t sequence = 0;                              ///< 提交序号（协议分配）
	/// SetStyle 载荷：有值 = 写入该风格覆盖；nullopt = 清除覆盖（回到场景档/资产默认）。
	std::optional<CellMapStyle> style;
	/// SetPlacementScript 载荷：目标摆放 id + 脚本路径（nullopt = 清除绑定）。
	uint32_t placementId = 0;
	std::optional<std::string> placementScript;
	/// AddPortal/UpdatePortal 载荷（RemovePortal 用 portalId）。
	std::optional<Portal> portal;
	std::optional<uint32_t> portalId;
	/// AddLink/RemoveLink 载荷。
	std::optional<CellLink> link;
	/// SetCamera 载荷：有值 = 写入覆盖；nullopt = 清除覆盖。
	std::optional<CellMapCameraOverride> camera;
	/// ConvertSceneAsset 载荷：资产 id + 是否已确认显著吸附偏差。
	uint32_t convertAsset = 0;
	bool convertConfirmed = false;
	/// PreviewVfx 载荷：效果 id（data/vfx/<id>.kdx.lua）+ 锚点格（caster/target 格心）。
	std::string vfxEffectId;
	std::array<int32_t, 2> vfxCasterCell{-1, -1};
	std::array<int32_t, 2> vfxTargetCell{-1, -1};
};

/** 一次拒绝/失败的结构化归因（code 机器可判，detail 给人看）。 */
export struct EditorRejection {
	std::string code;      ///< 机器码（如 "command.queue_full" / "dispatch.refused"）
	std::string detail;    ///< 可读原因（点名命令/owner/处置）
	uint64_t sequence = 0; ///< 相关命令序号；0 = 非命令来源
};

/** 驱动每帧发布的、由它拥有的观测字段（其余字段由协议保留）。 */
export struct EditorPublish {
	uint64_t docGeneration = 0;   ///< doc 发布序号
	uint32_t undoDepth = 0;       ///< 撤销栈深
	uint32_t redoDepth = 0;       ///< 重做栈深
	int64_t selectedPlacement = -1;  ///< 选中摆放 id；-1 = 无
	uint32_t selectedAsset = 0;   ///< 选中摆放的 asset；无选中 = 0
	bool dirty = false;           ///< 当前 doc 与保存点是否有差异（规范化字节摘要）
	int32_t selectedCellX = -1;   ///< 选中足迹最小角 x；无选中 = -1
	int32_t selectedCellZ = -1;   ///< 选中足迹最小角 z；无选中 = -1
	int32_t selectedLevel = 0;    ///< 选中摆放层；无选中 = 0
	uint16_t selectedWidth = 0;   ///< 选中摆放 w（局部轴）
	uint16_t selectedDepth = 0;   ///< 选中摆放 d（局部轴）
	uint16_t selectedYaw = 0;     ///< 选中摆放 yaw（0/90/180/270）
	std::string statusLine;      ///< 状态行（引擎内部状态的投影）
	/// P4：当前 doc 的基础风格覆盖（nullopt = 不覆盖）；面板据此回显控件。
	std::optional<CellMapStyle> style;
	/// 选中摆放的脚本路径（空 = 未绑定）。
	std::string selectedScript;
	/// 当前 doc 的 portals/links 摘要（面板/工具回显；按 canonical 序）。
	std::vector<Portal> portals;
	std::vector<CellLink> links;
	/// 已在 doc 里有 placement 的 asset id（升序；场景实体列表据此标记已转换）。
	std::vector<uint32_t> convertedAssets;
};

/**
 * 完整观测快照（引擎 → wx）：一次 copy 拿到同一版全部字段。
 *
 * `revision` 由协议在每次写入时递增（调用方给不了、也不需要给）；资产表在装配/池建好后
 * 发布一次，此后随整快照一起被复制。
 */
export struct EditorObservation {
	uint64_t revision = 0;            ///< 单调递增的观测版本
	EditorEngineState engineState = EditorEngineState::Starting;  ///< 外壳生命周期
	ControlMode mode = ControlMode::Editor;  ///< 当前控制模式（模式宿主在切换时发布）
	uint64_t docGeneration = 0;      ///< doc 发布序号
	uint32_t undoDepth = 0;          ///< 撤销栈深
	uint32_t redoDepth = 0;          ///< 重做栈深
	int64_t selectedPlacement = -1;  ///< 选中摆放 id；-1 = 无
	uint32_t selectedAsset = 0;      ///< 选中摆放 asset；无 = 0
	bool dirty = false;              ///< 当前 doc 与保存点是否有差异（规范化字节摘要）
	int32_t selectedCellX = -1;      ///< 选中足迹最小角 x
	int32_t selectedCellZ = -1;      ///< 选中足迹最小角 z
	int32_t selectedLevel = 0;       ///< 选中层
	uint16_t selectedWidth = 0;      ///< 选中摆放 w
	uint16_t selectedDepth = 0;      ///< 选中摆放 d
	uint16_t selectedYaw = 0;        ///< 选中摆放 yaw
	std::optional<CellMapStyle> style;  ///< P4 当前 doc 的基础风格覆盖（nullopt = 不覆盖）
	std::string selectedScript;      ///< 选中摆放的脚本路径（空 = 未绑定）
	std::vector<Portal> portals;     ///< 当前 doc 的 portals（canonical 序）
	std::vector<CellLink> links;     ///< 当前 doc 的 links（canonical 序）
	std::vector<std::string> availableScripts;  ///< 配置目录 data/scripts/*.lua 列表（相对路径）
	std::string scriptsDir;          ///< 实体脚本目录（配置目录/data/scripts；面板新建/打开用）
	// ── 项目/场景/资产目录（启动观测；面板「打开目录」按钮用，只读）──
	std::string projectDir;          ///< 项目根（= 运行期 configDir 的绝对路径）
	std::string sceneDir;            ///< 当前场景档目录（configDir/scenes；无 scenes 目录 = 项目根）
	std::string assetDir;            ///< 运行期模型根（CWD/models 的绝对路径）
	std::vector<EditorSceneEntityEntry> sceneEntities;  ///< 可转换场景实体目录（装配期原始位姿）
	std::vector<uint32_t> convertedAssets;  ///< 已有 placement 的 asset id（升序；列表标记已转换）
	// ── 运行期场景（编辑器"打开场景档 / 卸载场景"车道；引擎侧 SceneHost 发布）──
	uint64_t sceneRequestId = 0;     ///< 最近一次完成处理的场景请求号（0 = 尚无）
	SceneHostPhase scenePhase = SceneHostPhase::Unloaded;  ///< 场景宿主相位
	uint64_t sceneGeneration = 0;     ///< 已提交的场景代数（每次换场 +1）
	std::string activeScene;         ///< 正在渲染的场景档名（空 = 默认场景 / 无场景）
	std::string sceneError;          ///< 最近一次场景失败原因（成功后清空）
	std::vector<EditorAssetEntry> assets;  ///< 资产表（稳定 asset id）
	std::string statusLine;          ///< 状态行
	std::optional<EditorRejection> lastRejection;  ///< 最近一次拒绝/失败
	uint64_t rejectedCommands = 0;   ///< 累计拒绝命令数
	uint64_t appliedCommands = 0;    ///< 累计执行命令数
};

/** 一条命令的执行结果（驱动填，协议据此记账）。 */
export struct CommandOutcome {
	bool applied = false;  ///< 真的改变了 doc（只有这样才计入 appliedCommands）
	std::string code;      ///< applied=false 的机器码（如 "command.no_selection"）
	std::string detail;    ///< 可读原因（面板据此看到“为什么没生效”）
};

/** 命令提交结果：满/非法 = accepted false + 可读原因。 */
export struct SubmitResult {
	bool accepted = false;  ///< 是否入队
	std::string reason;     ///< 拒绝原因（accepted 时也给一句确认）
	/// 场景激活车道分配的请求号（其余车道恒 0；编辑器据此等待对应 snapshot）。
	uint64_t requestId = 0;
};

/**
 * 协议本体：一把 mutex 保护意图、命令队列与最新观测。
 *
 * 生命周期 = wx 外壳的 frame（与 EditorUiLink 并存）；不可拷贝（共享语义用 shared_ptr）。
 */
export class EditorProtocol {
  public:
	/** 空协议：默认意图 + 默认观测（revision 0）。 */
	EditorProtocol() = default;
	/** 不可拷贝（mutex + 共享语义）。 */
	EditorProtocol(const EditorProtocol&) = delete;
	/** 不可赋值（同拷贝）。 */
	EditorProtocol& operator=(const EditorProtocol&) = delete;

	// ── wx 线程写 ──────────────────────────────────────────────────────────
	/**
	 * 整份覆盖状态意图（last-write-wins）。
	 * 🔴 **不推进观测 revision**：意图是 wx → 引擎的输入，不是引擎发布的观测；
	 * 推进它会让面板自己的每次点击都制造一版“新观测”，revision 也就不再表示
	 * “引擎发布了新状态”。这里刻意不制造每帧噪音。
	 */
	void setIntent(EditorIntents intents);
	/**
	 * 提交一条面板命令（有序 FIFO）。
	 * @param kind 命令种类
	 * @return accepted=false 时 reason 点名队列已满；成功时带分配的序号说明
	 */
	SubmitResult submitCommand(EditorCommandKind kind);
	/**
	 * 提交一条基础风格编辑命令（P4）：与普通编辑共用同一条有序 FIFO（与旋转/撤销/重做交错
	 * 保持提交顺序）；style 有值 = 整段覆盖，std::nullopt = 清除覆盖。空 style（没有任何
	 * 在场面字段）当场拒绝；队列满同样当场拒绝。
	 * @param style 新风格覆盖；nullopt = 清除
	 * @return accepted=false 时 reason 点名空 style/队列已满
	 */
	SubmitResult submitStyle(std::optional<CellMapStyle> style);
	/** 提交设置/清除摆放脚本绑定（payload 走有序 FIFO）。 */
	SubmitResult submitPlacementScript(uint32_t placementId, std::optional<std::string> script);
	/** 提交新增 portal（id=0 由会话自动分配）。 */
	SubmitResult submitAddPortal(Portal portal);
	/** 提交修改已有 portal（按 id 定位，before 由会话取当前值）。 */
	SubmitResult submitUpdatePortal(Portal portal);
	/** 提交删除 portal（按 id）。 */
	SubmitResult submitRemovePortal(uint32_t portalId);
	/** 提交新增层间连接。 */
	SubmitResult submitAddLink(CellLink link);
	/** 提交删除层间连接（全字段匹配）。 */
	SubmitResult submitRemoveLink(CellLink link);
	/** 提交设置/清除 doc 摄像机覆盖（nullopt = 清除）。 */
	SubmitResult submitCamera(std::optional<CellMapCameraOverride> camera);
	/** 提交场景实体 → Placement 转换（asset 整组；confirmed=false 时显著吸附偏差要求二次确认）。 */
	SubmitResult submitConvertSceneAsset(uint32_t asset, bool confirmed);
	/**
	 * 提交编辑器 VFX 预览播放（独立预览实例：不写 doc/存档、不计玩法状态）。
	 * effectId 为空当场拒绝；锚点 = caster/target 格（越界与坏 id 由引擎侧执行时回执点名）。
	 * @return accepted=false 时 reason 点名空 id/队列已满
	 */
	SubmitResult submitPreviewVfx(std::string effectId, int32_t casterX, int32_t casterZ,
		int32_t targetX, int32_t targetZ);
	/** 提交停止 VFX 预览（清独立预览实例；没有活动预览由执行侧回执点名）。 */
	SubmitResult submitStopVfxPreview();
	/**
	 * 提交一条外壳模式命令（进入试玩 / 停止试玩 / 返回编辑器；有序 FIFO，容量 8）。
	 * wx 线程调用；引擎线程由 `main:mode` 的模式宿主在帧边界取走。
	 * @param command 外壳命令
	 * @return accepted=false 时 reason 点名队列已满；成功时给一句确认
	 */
	SubmitResult submitShellCommand(ShellModeCommand command);
	/**
	 * 提交一条场景激活意图（wx/玩法线程；**单槽 latest-wins**，不是有序 FIFO）。
	 *
	 * 覆盖尚未被引擎取走的旧请求（返回的 reason 点名被替换的旧 requestId）：
	 * 传送门式玩法两次穿门之间只该加载最后的目标，执行旧中间跳只会多加载一次场景。
	 * 顺序性由调用方等待 snapshot（activeScene/phase/generation）后再提交下一跳，不靠队列背压。
	 * 请求号：intent 里 requestId=0 时由本协议单调分配，并在 SubmitResult::requestId 带回；
	 * 调用方自带非零号时保留并抬高内部计数器。
	 * @param intent 激活意图（Load 带场景档 + 机位；Unload 无载荷；两者都可带来源期望）
	 * @return accepted 恒 true（单槽不背压）；reason 说明入队或替换；requestId = 本次请求号
	 */
	SubmitResult submitSceneActivation(SceneActivationIntent intent);
	/** @return 当前待处理场景意图（取走即清）；空 = nullopt */
	[[nodiscard]] std::optional<SceneActivationIntent> takeSceneActivation();
	/** @return 是否有一条待引擎取走的场景意图 */
	[[nodiscard]] bool hasPendingSceneActivation() const;
	/**
	 * 发布场景宿主快照（引擎线程在每次提交/失败后调用；revision 自增，其余字段保留）。
	 * 只覆盖五个场景字段（requestId/phase/generation/activeScene/error）——`publish`
	 * 不碰它们，两边互不抹写。
	 */
	void publishSceneState(const SceneHostSnapshot& state);
	/** 设置外壳生命周期（wx 线程；引擎发布观测不覆盖它）。 */
	void setEngineState(EditorEngineState state);
	/** 写状态行展示文本（引擎/外壳都可写；不参与裁决）。 */
	void noteStatus(std::string text);
	/** 记一条拒绝/失败（累加 rejectedCommands；不覆盖调用方拥有的字段）。 */
	void noteRejection(EditorRejection rejection);
	/**
	 * 记一条命令的执行结果：applied → 累加 appliedCommands；否则写最近拒绝原因
	 *（code/detail/sequence）并累加 rejectedCommands。
	 * @param command 原命令（sequence 进归因；快捷键命令 sequence = 0）
	 * @param outcome 驱动的执行结果
	 */
	void noteCommandOutcome(const EditorCommand& command, CommandOutcome outcome);

	// ── 引擎线程读 / 写 ───────────────────────────────────────────────────
	/** @return 当前状态意图副本 */
	[[nodiscard]] EditorIntents intents() const;
	/** @return 队首命令（取走）；空 = nullopt */
	[[nodiscard]] std::optional<EditorCommand> takeCommand();
	/** @return 待处理命令数 */
	[[nodiscard]] size_t pendingCommands() const;
	/** @return 队首外壳模式命令（取走）；空 = nullopt */
	[[nodiscard]] std::optional<ShellModeCommand> takeShellCommand();
	/** @return 待处理的外壳模式命令数 */
	[[nodiscard]] size_t pendingShellCommands() const;
	/** 发布当前控制模式（模式宿主在切换时调用；revision 自增，其余字段保留）。 */
	void publishMode(ControlMode mode);
	/** 发布驱动拥有的观测字段（revision 自增；engineState/模式/拒绝账/资产表保留）。 */
	void publish(EditorPublish update);
	/** 发布资产表（装配/池建好后一次；revision 自增）。 */
	void publishAssets(std::vector<EditorAssetEntry> assets);
	/** 发布可用实体脚本列表（相对配置目录的 data/scripts/ 下的 .lua；装配/面板刷新用）。 */
	void publishScripts(std::vector<std::string> scripts, std::string scriptsDir);
	/**
	 * 发布项目/场景/资产目录（启动观测；与 scriptsDir 同一发布处、同一单写者）。
	 * 只覆盖这三个只读路径字段并递增 revision；空串 = 未就绪（面板点名拒绝，不静默）。
	 */
	void publishPaths(std::string projectDir, std::string sceneDir, std::string assetDir);
	/** 发布可转换场景实体目录（装配期池槽原始位姿；一次）。 */
	void publishSceneEntities(std::vector<EditorSceneEntityEntry> entries);
	/** @return 最新观测的完整副本（wx 线程读；字段来自同一版） */
	[[nodiscard]] EditorObservation observation() const;
	/** @return 资产表副本（驱动放置预检查用） */
	[[nodiscard]] std::vector<EditorAssetEntry> assets() const;

  private:
	/** 每次写入后的公共收尾：递增 revision（持锁调用）。 */
	void bumpRevision();
	/** 给意图分配请求号（0 = 内部单调发号；非零 = 保留并抬高计数器）；持锁调用。 */
	uint64_t assignSceneRequestId(SceneActivationIntent& intent);

	mutable std::mutex mutex;          ///< 保护下面全部字段
	EditorIntents currentIntents;     ///< 状态意图（LWW）
	std::deque<EditorCommand> commands;///< 有界命令 FIFO
	std::deque<ShellModeCommand> shellCommands;  ///< 有界外壳模式命令 FIFO
	/** 场景激活单槽（latest-wins；不是 FIFO）：新意图覆盖未取走的旧意图。 */
	std::optional<SceneActivationIntent> sceneActivation;
	uint64_t nextSceneRequestId = 0;   ///< 场景请求号发号器（单调）
	EditorObservation latest;         ///< 最新完整观测
	uint64_t nextRevision = 0;         ///< 观测版本发号器
	uint64_t nextCommandSequence = 0;  ///< 命令序号发号器
};

/** @return 命令的动作/通道名（dispatcher channel 与归因用；点号命名） */
export [[nodiscard]] std::string_view editorCommandName(EditorCommandKind kind);

/**
 * 面板命令 → dispatcher 请求。形状是契约（可单测）：wx 来源、编辑命令目标、
 * owner 属 Editor 模式、一次性、不可丢弃、channel = 命令名。
 * @param command 已入队的命令（sequence 进拒绝归因）
 * @return 待准入的请求
 */
export [[nodiscard]] ControlRequest commandRequest(const EditorCommand& command);

/**
 * 状态意图字段 → dispatcher 请求（EditIntent 准入）：wx 来源、Editor 模式 owner、
 * channel 按字段名区分。
 * @param field 意图字段
 * @return 待准入的请求
 */
export [[nodiscard]] ControlRequest intentRequest(EditorIntentField field);

/**
 * 动作层快捷键 → dispatcher 请求。**不是 wx 面板**：来源是 SDL3 视口的动作层，
 * owner 是 `{Editor, "editor.shortcut"}`，channel 仍与对应命令同名（`editor.undo` /
 * `editor.redo` / `editor.save`），一次性不可丢弃。
 * @param kind 命令种类（当前快捷键产生 Undo/Redo/Save）
 * @return 待准入的请求
 */
export [[nodiscard]] ControlRequest shortcutRequest(EditorCommandKind kind);

}  // namespace Knodax
