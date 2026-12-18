export module controller_registry;

import rlstd;
import control_dispatch;  // ControlMode（模式集合的唯一词表，不在这里重造一份）

/**
 * controller_registry —— 控制器清单与元数据层（rlbase：零 SDL / 零 wx / 零 ECS / 零 entt /
 * 零 Vulkan；只 import rlstd 与 control_dispatch 的 `ControlMode`）。
 *
 * 设计稿 = docs/控制入口与wx协议_设计.md §3.2（ControllerDesc）、§3.1（现有逻辑归类）。
 *
 * ## 这是什么，不是什么
 *
 * 这是**声明清单**：每条控制器属于哪个域、什么后端、在哪个帧相位、按什么显式序跑、声明
 * 消费哪些动作/通道、由谁执行。它不是调度器，也不持有任何控制器实例或业务状态：
 * - 控制器注册表（本模块）只回答“有哪些控制器、它们的元数据对不对”；
 * - 帧内调度/执行序的生命周期归 controller lane（设计稿 §3.2 的分工：注册表是 lane 内部
 *   的所有者，dispatcher 只裁决，两者不合并）。
 * 本批只落清单与校验（设计稿 §5 第 3 段标注“只落清单”）；不接 app 运行、不搬 Lua 宿主、
 * 不改 physics/play 接线。
 *
 * ## 三个域，以及为什么 Legacy 是统一兜底桶
 *
 * - `Native`：引擎原生 C++ 控制器（视口相机、编辑器工具驱动）。
 * - `Field`：场地/试玩玩法控制器（rlgame 域宿主：规则查询 + `play_script`）。
 * - `Legacy`：**消费者不明确 / 纯演示 / 遗留控制器逻辑的唯一统一桶**。规则：
 *   ① 没有正式模式激活（`modes` 必须为空，因此不会出现在 `controllersForMode` 里）；
 *   ② 必须写明 `legacyReason`（非空）；
 *   ③ 不参与正式域承诺（没有 modes/consumer 承诺，只是“今天还在跑”的登记）；
 *   ④ 等真正消费者明确后**迁出到对应域并从 Legacy 删除**，不长期定居。
 *   物理演示（`physics_demo.lua`）与遗留 F/G/R 输入翻译（`physicsInputSystem`）都进这里：
 *   它们今天没有正式模式、没有明确消费者，只是演示/遗留路径。**不要**为了表格好看硬塞进
 *   一个并不存在的正式 Physics/Field 域——那会凭空发明一个没人消费的域承诺。
 *
 * ## `modes` 的语义
 *
 * `modes` = **正式域承诺**（该控制器在哪些模式下“正式激活”），不是“今天进程里恰好会跑”。
 * 目前仓库还没有模式系统，清单先把目标归属钉下来：编辑器模式 = 编辑器控制 + 视口相机；
 * 试玩模式 = 场地玩法控制器。Legacy 条目两者皆空。
 *
 * ## 谁不在清单里（核对过，刻意排除）
 *
 * - `configs/input.lua` / `configs/input_editor.lua`：**绑定档数据**，不是控制器（设计稿 §3.1）；
 * - `rgl/data/plans/water_plan.lua`、渲染图 plan 脚本：渲染图计划，不是控制逻辑（设计稿 §3.1）；
 * - wx 面板按钮 / `Ctrl+Z` 快捷键 / ImGui 叠加层：UI 命令与界面来源，不是控制器；它们经
 *   编辑器协议 / dispatcher 进入，不占用控制器清单；
 * - `input_probe`：诊断探针（只读校验输入链），不是控制器。
 *
 * ## 数据生命周期
 *
 * `ControllerDesc` 里的字符串全是字符串字面量（静态存储期），span 指向本模块的
 * `constexpr` 数组（静态存储期）⟹ 没有任何 view 悬空。调用方若要合成坏表（测试/工具），
 * 必须保证自己给的 span 在被校验期间有效（`validateControllers` 只在调用期间读它）。
 */

namespace RGL {

/** 控制器域宿主：谁承担真正的绑定与写原语。 */
export enum class ControllerDomain {
	Native,  ///< 引擎原生 C++ 控制器（相机、编辑器工具驱动）
	Field,   ///< 场地/试玩玩法控制器（rlgame 域宿主：规则查询 + play_script）
	Legacy,  ///< 统一兜底桶：消费者不明确 / 纯演示 / 遗留逻辑（无正式模式，必须写 legacyReason）
};

/** 控制器的执行后端。 */
export enum class ControllerBackend {
	NativeCpp,  ///< C++ 内建
	LuaScript,  ///< Lua 脚本（script 非空）
};

/**
 * 分发方式（设计稿 §3.2：每帧控制器与事件驱动控制器共用注册表/生命周期，分发方式分开）。
 * 当前全部条目都是 `Frame`；`Event` 是词表的一档，本批没有条目使用（不假装有）。
 */
export enum class ControllerTick {
	Frame,  ///< 每帧一次
	Event,  ///< 事件驱动（on_event；谜题/对话一类）
};

/**
 * 控制器在帧内的相位。
 *
 * 与 `frame_hooks::FramePhase` 的对应（不 import 它：那个模块带 entt 类型，本模块必须纯净）：
 * - `FrameBoundary` → 帧首汇合点（doc drain / UI 命令应用，早于任何 system）
 * - `PreCamera`     → `cameraSystem` 之前（preCamera 槽）
 * - `Camera`        → `cameraSystem` 本体
 * - `PostCamera`    → `cameraSystem` 之后、`animation` 之前（postCamera 槽）
 */
export enum class ControllerPhase {
	FrameBoundary,
	PreCamera,
	Camera,
	PostCamera,
};

/**
 * 一条控制器的元数据（设计稿 §3.2 的 `ControllerDesc` 落地形）。
 *
 * `order` 是**显式固定序**（同一相位内按它排），不靠容器/哈希序；清单数组本身按 order 升序。
 */
export struct ControllerDesc {
	std::string_view id;  ///< 控制器实例名（日志/冲突归因用，清单内唯一）
	ControllerDomain domain = ControllerDomain::Legacy;  ///< 域宿主
	ControllerBackend backend = ControllerBackend::NativeCpp;  ///< C++ 内建或 Lua 脚本
	std::string_view script;  ///< Lua 路径（LuaScript 必填；NativeCpp 必须为空）
	ControllerTick tick = ControllerTick::Frame;  ///< 分发方式
	ControllerPhase phase = ControllerPhase::FrameBoundary;  ///< 帧内相位
	int order = 0;  ///< 同相位内的显式执行序（不靠容器序）
	std::span<const ControlMode> modes;  ///< 正式模式集合（Legacy 必须为空）
	std::span<const std::string_view> inputs;  ///< 声明的动作/通道集合
	std::string_view consumer;  ///< 谁执行它（模块/类/脚本；非 Legacy 必须非空）
	std::string_view legacyReason;  ///< 仅 Legacy：为什么在兜底桶（Legacy 必须非空）
};

/** 校验问题的类别（结构化，测试按它断言，不解析自由文本）。 */
export enum class ControllerIssueKind {
	EmptyId,             ///< id 为空
	DuplicateId,         ///< id 在表内重复
	LegacyHasFormalMode, ///< Legacy 却声明了正式模式
	LegacyMissingReason, ///< Legacy 却没写 legacyReason
	MissingFormalMode,   ///< 非 Legacy 却没声明任何正式模式
	MissingConsumer,     ///< 非 Legacy 却没写 consumer
	LuaMissingScript,    ///< LuaScript 却没有 script
	NativeHasScript,     ///< NativeCpp 却带了 script
	DuplicateMode,       ///< 同一个 modes 集合里同一模式出现两次
};

/** 一条校验问题（带条目归因与可读消息）。 */
export struct ControllerIssue {
	ControllerIssueKind kind;  ///< 类别
	std::string_view id;       ///< 出问题的控制器 id（EmptyId 时为空）
	std::string message;       ///< 可读说明（点名出错的值）
};

/**
 * 编译期清单（显式 order 升序；重复调用返回同一份静态表）。
 * @return 当前仓库全部控制器条目的稳定视图
 */
export std::span<const ControllerDesc> defaultControllers();

/**
 * 按 id 查条目。
 * @param id 控制器实例名
 * @return 条目指针；不存在 = nullptr（不静默回落第一条）
 */
export const ControllerDesc* findController(std::string_view id);

/**
 * 某正式模式下激活的控制器（按清单序）。
 * Legacy 条目 modes 为空，因此**永远不会**出现在结果里。
 * @param mode 正式模式
 * @return 该模式声明的控制器指针
 */
export std::vector<const ControllerDesc*> controllersForMode(ControlMode mode);

/**
 * Legacy 兜底桶里的全部条目（按清单序）。
 * @return Legacy 控制器指针
 */
export std::vector<const ControllerDesc*> legacyControllers();

/**
 * 校验一份清单（默认清单必须零问题；合成坏表逐条点名）。
 *
 * 检查项：id 非空且唯一；Legacy = modes 空 + legacyReason 非空；非 Legacy = modes 非空 +
 * consumer 非空；LuaScript 有 script、NativeCpp 无 script；单个条目的 modes 不重复。
 * @param controllers 待校验清单（只在调用期间读）
 * @return 问题列表（空 = 合法）；顺序 = 条目序，同一问题按检查项顺序
 */
export std::vector<ControllerIssue> validateControllers(std::span<const ControllerDesc> controllers);

}  // namespace RGL
