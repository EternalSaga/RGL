// entity_script_api.hpp —— 每实体脚本**脚本可见 FFI 面**的契约描述（给生成器看，不被 include）。
//
// 用途与对账口径与 `tools/play_script_api.hpp` 逐字同构，只换了一份 API：
// 语义来源（脚本名 / arity / 返回值 / 可失败 / 所有权 / has_context）一律取运行时契约清单
// （`EntityScriptHost::ffiContractJson()`，注册表 = kdx/game/mesh_editor/play/entity_script_impl.cppm
// 的 `registerFfi`，是唯一真相源）；C++ 函数指针类型里没有参数名，所以**参数名只能从本文件
// 的 AST 来**（`third_party/lua_cpp/tools/ffi/sig_dump` + `apigen.py`）。
//
// 声明形态照宿主侧 C++ 签名写（带 context 的 extern 第一个参数是 context）：apigen 的约定是
// 「清单 has_context 时扣掉头文件第一个参数再比 arity」，所以这里必须包含它。
//
// 🔴 本文件不被任何 TU include：真实返回类型是 `lua::ffi::Result<…>`（模块类型，头文件里
//    写不出来），这里用不完整类型只写参数表与 `/// @return`。**不要**按这里的 return 类型调用。
//
// 判据：`just lua-stub-check` 会把生成物与仓库里的 `tools/lua/entity_script_api.lua` 逐字节比；
// `tests/test_entity_script.cppm` 另钉「清单里的名字/arity = 脚本的调用点」。
// 🔴 加/删一条 extern 的处置 = 改 `registerFfi` + 本文件 + 重跑 `just lua-stub`，
//    三处少改一处就红（少改本文件 → arity 对账红；少改重生成 → diff 红）。
#pragma once

#include <cstdint>
#include <string_view>

namespace Knodax::entity_script_api {

/// 宿主上下文（真实类型 `EntityScriptContext`，只活在宿主侧；脚本签名里看不到它）。
struct EntityScriptContext;
/// 强类型标量：脚本错误码（真实类型 `EntityError`）。
enum class Err : std::int32_t;
/// 聚合体：脚本侧 Vec3（真实类型 `EntityVec3`，字段 x/y/z = float，16B payload 约束）。
struct Vec3;

// ─── 输入（引擎事实：电平与按下边沿都由输入层算，脚本不自己记上一帧）───────────

/// 动作是否按住（电平）。
/// @ffi string:external-id configs/input.lua 的动作名（运行期配置，C++ 无法枚举）
/// @return boolean
void input_held(EntityScriptContext& ctx, std::string_view name);

/// 动作本帧是否被按下（**边沿**，由 InputMap 算）。
/// @ffi string:external-id configs/input.lua 的动作名（运行期配置，C++ 无法枚举）
/// @return boolean
void input_pressed(EntityScriptContext& ctx, std::string_view name);

// ─── 格子规则查询（全部转发 mesh_play_rules；判据本体不在脚本里）───────────────

/// 这格能不能站：界内 ∧ Walkable ∧ 非 Blocked ∧ 摆放派生列空。
/// @return boolean
void cell_walkable(EntityScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 这格的表面层号（越界 = -1，区别于"在第 0 层"）。
/// @return number
void cell_level(EntityScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 这格属于哪条摆放（空格与越界都是 65535 = kNoPlacement）。
/// @return number
void cell_placement(EntityScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 格心世界坐标（y = 该格表面；半高由脚本自己加，那是玩法约定）。
/// @return Vec3 | nil, Err
void cell_center(EntityScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 一格多少米。
/// @return number
void unit_meters(EntityScriptContext& ctx);

/// 一层多少米。
/// @return number
void level_height(EntityScriptContext& ctx);

/// 从一格迈到相邻格行不行（同层要可站；跨层只认显式 link；只许正交相邻一格）。
/// @return boolean
void can_step(EntityScriptContext& ctx, std::int64_t from_x, std::int64_t from_z,
	std::int64_t to_x, std::int64_t to_z);

// ─── 主角与自身 ─────────────────────────────────────────────────────────────────

/// 主角当前世界位置（读 Transform.absolute 的平移列）。
/// @return Vec3 | nil, Err
void hero_position(EntityScriptContext& ctx);

/// 主角视觉全高（米）。
/// @return number
void hero_height(EntityScriptContext& ctx);

/// 当前回调的 placement id（回调外 = 0）。
/// @return number
void self_id(EntityScriptContext& ctx);

/// 自身世界位置：优先绑定实体的 Transform，否则该 placement 的世界中心（层表面 y）。
/// @return Vec3 | nil, Err
void self_position(EntityScriptContext& ctx);

/// 写绑定实体的播放态（clip 传空串 = 不改名，只重置起点与 loop）。
/// @ffi string:external-id 场景 glTF 的动画名（资产内容，C++ 无法枚举）
/// @return true | nil, Err
void self_animation(EntityScriptContext& ctx, std::string_view clip, bool loop);

// ─── 语义事件与场景激活 ─────────────────────────────────────────────────────────

/// 发送一条不带世界坐标的语义事件（无事件队列时 no-op）。
/// @ffi string:freeform 语义事件名（如 entity.ping）；由 audio.lua 映射到音效，脚本不认识音频
/// @return 无
void emit_event(EntityScriptContext& ctx, std::string_view name);

/// 发送一条带世界坐标的语义事件（无事件队列或坐标非有限时 no-op）。
/// @ffi string:freeform 语义事件名；由 audio.lua 映射到音效，脚本不认识音频
/// @return 无
void emit_event_at(EntityScriptContext& ctx, std::string_view name, double x, double y, double z);

/// 把 portal 的目标场景/出生机位提交给玩法激活车道（mailbox 不在场 = notReady，id 找不到 = badArg）。
/// @return true | nil, Err
void request_portal(EntityScriptContext& ctx, std::int64_t portal_id);

/// 把脚本日志接进引擎日志（脚本层不碰 stdio）。**无 context**（纯函数）。
/// @ffi string:freeform 日志消息是人类可读文本，没有机器语义。
/// @return 无
void log(std::string_view msg);

}  // namespace Knodax::entity_script_api
