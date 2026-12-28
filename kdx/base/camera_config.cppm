module;
#include <glm/glm.hpp>  // applyCameraPose 的 glm::dvec3 形参需名可见（camera 的 GMF include 不传递）
export module camera_config;

import kdxstd;
import kdxlogger;
import vkerror;
import camera;

namespace Knodax {

/**
 * 相机配置（configs/camera.lua）：仅相机姿态（一个 Camera 值）。
 * 本模块是**纯相机**：运行模式（headless / 窗口尺寸 / 截图）不住这里
 *（截图属运行模式，与相机语义无关）。
 * 相机位置不走额外字段——agent 直接编辑 camera.lua 顶层的
 * position/target/fovDegrees（loadCameraConfig 现有解析），无 presets 层。
 */
export struct CameraConfig {
	Camera camera;
	// 🔴 显式覆盖判据 = camera.lua 的 mode / position / target 任一枚在场（机位三兄弟）。
	// 场景档的 camera 与它**不能同时写**：main_startup 读这枚标志做冲突检查（点名两个来源）。
	// 置位发生在 loadCameraConfig 读文件的那一刻，不靠比对值（默认机位 = 现值，比不出写没写）。
	bool poseOverridden = false;
	// ── 跟随相机 rig 的控制参数（camera.lua `follow` 段；设计稿 §2.6）──
	// 姿态参数（height/distance/yaw/pitch）属场景档/编辑器的 rig 基线，不在这里；
	// 这里只放"输入怎么用"：rotate=false（默认）不消费 look_*，true 才 orbit。
	bool followRotate = false;          ///< `follow.rotate`：是否消费 look_x 绕目标转
	float followSensitivity = 0.004f;   ///< `follow.sensitivity`：rad / look_x 单位
};

/**
 * 「placement → yaw/pitch/up」的唯一实现（plan §3.5 的关键约束：只改 position/target
 * 不重算朝向 = 位置走了、画面静默看向别处）。从 readCameraPlacement 抽出，供它与场景档
 * 机位（applyCameraPose）共用同一条换算；判据 = 同一组机位写进 camera.lua 与写进场景档
 * 产生逐位相同的 Camera（tests/test_scene_profile.cppm）。
 * @param camera 读写 position/target 已就位后再调本函数（写 yaw/pitch/up）
 */
export void applyCameraAim(Camera& camera);

/**
 * 应用场景档机位（mode / position / target 各自可选，缺的字段不动现值）。
 *
 * ## 为什么形参是三个 optional 而不是 `const CameraPoseOverride&`
 *
 * `CameraPoseOverride` 住在 scene_config，而本模块是更底层的「纯相机」配置（只依赖 camera）。
 * 让 camera_config import scene_config 会把它拽进 scene_config 的整棵依赖树（含 coordinate_rebase
 * → scene_context，与 camera 自己的前置重叠）——既是无谓的反向依赖，也为后续模块改动留成环的口子
 * （AGENTS：逆向 import 立刻链接失败）。拆成三枚 optional 后本模块零新增依赖边，调用方
 * （main_startup，它本就 import 两份配置）把 optional 原样转发即可。
 * 三枚任一套用后都走 applyCameraAim 重算 yaw/pitch/up（不改朝向的路径不存在）。
 * @param mode "fps" | "trackball"（其它值 = ConfigLoadFailed，消息点名两个来源）
 * @return 成功 = void；非法 mode = ConfigLoadFailed
 */
export [[nodiscard]] std::expected<void, Error> applyCameraPose(Camera& camera,
	std::optional<std::string_view> mode,
	std::optional<glm::dvec3> position,
	std::optional<glm::dvec3> target);

// 🔴 键位绑定已迁至 configs/input.lua（input_map）；camera.lua 不再有 keys 段，
// 本模块与 SDL 键码零关系（设计稿 §4：删掉第二套键位）。

/**
 * 解析器键轨迹（`DiagnosticsKeyTrace` 同形，债-11：git:docs/archive/gate_lint_plan.md §3-B 的
 * 未知键 lint + 覆盖率护栏回灌 camera.lua）。键名书写与 Lua 路径一致，子表字段用
 * `表名.字段`（如 `fps.speed`）。本 loader 没有门回显行 ⟹ 判据表叫 KnownKeys 而非
 * EchoKeys：与 kGateEcho 同角色（未知键 lint 的判据表 + 覆盖率断言的输入），只是无回显输出。
 */
export struct CameraKeyTrace {
	std::vector<std::string> read;     ///< 解析器读过的键（解析器总是全量问一遍 = 与文件内容无关）
	std::vector<std::string> present;  ///< 文件里实际出现的键名：顶层 + 固定字段块下钻一层的 `块.子键`（债-129 第三刀；开放 map 只记表名）
};

/**
 * 键表的全部键名（与 `CameraKeyTrace::read` 同拼写）——单测据此做「读过的键集合 ==
 * 键表键集合」的双向覆盖率断言（解析器读了而表不列 = 表撒谎，表列了而解析器不读 =
 * 陈旧键）；表本体在实现单元（不把 fmt 拉进本模块接口）。
 * @return 键名列表（顺序 = 键表顺序）
 */
export std::vector<std::string> cameraConfigKnownKeys();

/**
 * 从 Lua 配置（configs/camera.lua）初始化相机：字段可选，缺省回落默认值；
 * fovDegrees 为角度，加载时转弧度。键位不在这里（见 configs/input.lua）。
 * 文件缺失 → 返回默认 CameraConfig + warn；脚本/类型错误 → std::unexpected。
 * 配置加载口径（其余 4 份 configs 下的 lua 同此，只在这里写全）：禁 dofile/loadfile/package/require，
 * 与 tools/schema_loader 一致。🔴 它买的是**被加载文件自足 + 是纯数据**——工具的单文件文本补丁与
 * 「改了没生效要响亮失败」那一类护栏靠这条前提；**它不是安全边界**（`base` 里的 `load`/`pcall`
 * 没禁 ⟹ chunk 内任意计算本来就能做，真正关掉的只有文件与模块可达性）。要组合走**生成器**
 * （tools/ 铺目录），不要在 Lua 里 require → 裁决全文 `git:docs/archive/配置正交性_plan.md` §3.7。
 * @param path 配置文件路径
 * @param trace 可选出参：键轨迹（覆盖率护栏与未知键 lint 的输入；传 nullptr = 不记录）
 * @return 解析好的 CameraConfig；失败返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<CameraConfig, Error> loadCameraConfig(
	std::string_view path, CameraKeyTrace* trace = nullptr);

}  // namespace Knodax
