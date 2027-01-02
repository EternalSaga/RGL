// play_script_api.hpp —— 试玩控制器**脚本可见 FFI 面**的契约描述（给生成器看，不被 include）。
//
// 用途与对账口径与 `tools/physics_script_api.hpp` 逐字同构，只换了一份 API：
// 语义来源（脚本名 / arity / 返回值 / 可失败 / 所有权 / has_context）一律取运行时契约清单
// （`PlayScript::ffiContractJson()`，注册表 = kdx/game/mesh_editor/play/play_script_impl.cppm
// 的 `registerFfi`，是唯一真相源）；C++ 函数指针类型里没有参数名，所以**参数名只能从本文件
// 的 AST 来**（`third_party/lua_cpp/tools/ffi/sig_dump` + `apigen.py`）。
//
// 声明形态照宿主侧 C++ 签名写（带 context 的 extern 第一个参数是 context）：apigen 的约定是
// 「清单 has_context 时扣掉头文件第一个参数再比 arity」，所以这里必须包含它。
//
// 🔴 本文件不被任何 TU include：真实返回类型是 `lua::ffi::Result<…>`（模块类型，头文件里
//    写不出来），这里用不完整类型只写参数表与 `/// @return`。**不要**按这里的 return 类型调用。
//
// 判据：`just lua-stub-check` 会把生成物与仓库里的 `tools/lua/play_demo_api.lua` 逐字节比；
// `tests/test_play_script.cppm` 另钉「清单里的名字/arity = 脚本的调用点」。
// 🔴 加/删一条 extern 的处置 = 改 `registerFfi` + 本文件 + 重跑 `just lua-stub`，
//    三处少改一处就红（少改本文件 → arity 对账红；少改重生成 → diff 红）。
#pragma once

#include <cstdint>
#include <string_view>

namespace Knodax::play_script_api {

/// 宿主上下文（真实类型 `PlayScriptContext`，只活在宿主侧；脚本签名里看不到它）。
struct PlayScriptContext;
/// 强类型标量：脚本错误码（真实类型 `PlayError`）。
enum class Err : std::int32_t;
/// 聚合体：脚本侧 Vec3（真实类型 `PlayVec3`，字段 x/y/z = float，16B payload 约束）。
struct Vec3;

// ─── 输入（引擎事实：电平与按下边沿都由输入层算，脚本不自己记上一帧）───────────

/// 动作是否按住（电平）。探针的"前进"按**或**并入，不取代键盘。
/// @ffi string:external-id configs/input.lua 的动作名（运行期配置，C++ 无法枚举）
/// @return boolean
void input_held(PlayScriptContext& ctx, std::string_view name);

/// 动作本帧是否被按下（**边沿**，由 InputMap 算）。探针的 E 脉冲按或并入。
/// @ffi string:external-id configs/input.lua 的动作名（运行期配置，C++ 无法枚举）
/// @return boolean
void input_pressed(PlayScriptContext& ctx, std::string_view name);

// ─── 格子规则查询（全部转发 mesh_play_rules；判据本体不在脚本里）───────────────

/// 这格能不能站：界内 ∧ Walkable ∧ 非 Blocked ∧ 摆放派生列空。
/// @return boolean
void cell_walkable(PlayScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 这格的表面层号（越界 = -1，区别于"在第 0 层"）。
/// @return number
void cell_level(PlayScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 这格属于哪条摆放（空格与越界都是 65535 = kNoPlacement）。
/// @return number
void cell_placement(PlayScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 格心世界坐标（y = 该格表面；半高由脚本自己加，那是玩法约定）。
/// @return Vec3 | nil, Err
void cell_center(PlayScriptContext& ctx, std::int64_t x, std::int64_t z);

/// 一格多少米（脚本把"米/秒"换算成"格/帧"的唯一来源）。
/// @return number
void unit_meters(PlayScriptContext& ctx);

/// 一层多少米。
/// @return number
void level_height(PlayScriptContext& ctx);

/// 从一格迈到相邻格行不行（同层要可站；跨层只认显式 link；只许正交相邻一格）。
/// @return boolean
void can_step(PlayScriptContext& ctx, std::int64_t from_x, std::int64_t from_z, std::int64_t to_x,
	std::int64_t to_z);

// ─── 两枚实体的状态读写（写 Transform / AnimationState，不写 doc）───────────────

/// 主角当前世界位置（读 Transform.absolute 的平移列）。
/// @return Vec3 | nil, Err
void hero_position(PlayScriptContext& ctx);

/// 主角视觉全高（米）。
/// @return number
void hero_height(PlayScriptContext& ctx);

/// 宝箱当前世界位置（射程判定的中心点）。
/// @return Vec3 | nil, Err
void chest_position(PlayScriptContext& ctx);

/// 宝箱摆放 id（脚本日志点名用；无宝箱 = 0）。
/// @return number
void chest_placement_id(PlayScriptContext& ctx);

/// 同层、射程内最近的 portal id（无 = 0；射程 = portal.radius_m）。
/// @return number
void portal_near(PlayScriptContext& ctx, double x, double z, std::int64_t level);

/// 请求切到 portal 的目标场景/出生机位（写玩法激活车道；由帧边界 scene_host 执行）。
/// @return true | nil, Err
void request_portal(PlayScriptContext& ctx, double id);

/// 射程内最近带脚本摆放 id（无 = 0；E 交互选目标用）。
/// @return number
void nearest_scripted_placement(PlayScriptContext& ctx, double x, double z, double range);

/// 把事件分发给 placement 绑定的实体脚本（on_<event>；失败返回 scriptError）。
/// @ffi string:external-id 事件名（v1: interact）
/// @return true | nil, Err
void entity_event(PlayScriptContext& ctx, std::string_view event, double placement_id);

/// 写主角位姿 = translate(x,y,z) * rotateY(yaw) * scale(装配期尺度)。尺度不在参数里：
/// 它是 scene.lua/池子的装配期事实。
/// @return true | nil, Err
void set_hero_pose(PlayScriptContext& ctx, double x, double y, double z, double yaw);

/// 写主角播放态（clip 传空串 = 不改名，只重置起点与 loop）。
/// @ffi string:external-id 场景 glTF 的动画名（资产内容，C++ 无法枚举）
/// @return true | nil, Err
void set_hero_animation(PlayScriptContext& ctx, std::string_view clip, bool loop);

/// 写宝箱播放态（一次性开/关盖传 loop=false ⟹ C++ 侧夹到末帧停住）。
/// @ffi string:external-id 场景 glTF 的动画名（资产内容，C++ 无法枚举）
/// @return true | nil, Err
void set_chest_animation(PlayScriptContext& ctx, std::string_view clip, bool loop);

// ─── 语义事件（中性队列；脚本不认识音频，映射归 audio.lua）──────────────────────

/// 发送一条不带世界坐标的语义事件（无事件队列时 no-op）。
/// @ffi string:freeform 语义事件名（如 play.ping）；由 audio.lua 映射到音效，脚本不认识音频
/// @return 无
void emit_event(PlayScriptContext& ctx, std::string_view name);

/// 发送一条带世界坐标的语义事件（无事件队列或坐标非有限时 no-op）。
/// @ffi string:freeform 语义事件名（如 play.footstep）；由 audio.lua 映射到音效，脚本不认识音频
/// @return 无
void emit_event_at(PlayScriptContext& ctx, std::string_view name, double x, double y, double z);

// ─── VFX 粒子特效（经 registry ctx 的 VfxRuntime；vfx 门关 = vfxUnavailable）──────────

/// 播放一个特效实例；锚点坐标为绝对层世界米，yaw 为绕 +Y 度（与 VfxAnchor 同约定）。
/// @ffi string:external-id data/vfx/<id>.kdx.lua 效果描述符
/// @return number | nil, Err
void play_vfx(PlayScriptContext& ctx, std::string_view id, double caster_x, double caster_y,
	double caster_z, double caster_yaw, double target_x, double target_y, double target_z,
	double target_yaw);

/// 实例描述符的效果时长（秒）。
/// @return number | nil, Err
void vfx_duration(PlayScriptContext& ctx, double handle);

/// 查实例的 marker 时刻（秒）；name 首版只认 release / hit / end。
/// @ffi string:external-id data/vfx 描述符 markers（首版 release/hit/end）
/// @return number | nil, Err
void vfx_marker(PlayScriptContext& ctx, double handle, std::string_view name);

/// 取消实例（立即回收，不发任何 marker/light_flash 事件）。
/// @return true | nil, Err
void vfx_cancel(PlayScriptContext& ctx, double handle);

/// 跳过实例（oneshot 补发未跨越事件含 hit 后回收；loop 等价取消且不发事件）。
/// @return true | nil, Err
void vfx_skip(PlayScriptContext& ctx, double handle);

/// 暂停/恢复 VFX 展示时钟（runtime 级；暂停时有效 dt = 0）。
/// @return true | nil, Err
void vfx_set_paused(PlayScriptContext& ctx, bool paused);

/// 设置 VFX 展示时钟倍速（runtime 级；0 冻结，1 实时；非有限或 <0 拒绝不夹取）。
/// @return true | nil, Err
void vfx_set_time_scale(PlayScriptContext& ctx, double scale);

/// 把脚本日志接进引擎日志（脚本层不碰 stdio）。**无 context**（纯函数）。
/// @ffi string:freeform 日志消息是人类可读文本，没有机器语义。
/// @return 无
void log(std::string_view msg);

}  // namespace Knodax::play_script_api
