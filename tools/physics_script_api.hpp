// physics_script_api.hpp —— **脚本可见 FFI 面的契约描述**（给生成器看的，不是被 include 的头）。
//
// 用途只有一件事：给 lua_cpp 的 `third_party/lua_cpp/tools/ffi/apigen.py` 提供**参数名**。
// 那个工具的语义来源（名字 / arity / 返回值 / 可失败 / 所有权 / has_context）一律取
// 运行时契约清单（`PhysicsScript::ffiContractJson()`，注册表是唯一真相源）；C++ 的函数
// 指针类型里没有参数名，`__PRETTY_FUNCTION__` 也只有类型——所以参数名只能从 AST 来。
//
// 声明形态照**宿主侧 C++ 签名**写（带 context 的 extern 第一个参数是 context）：
// apigen 的约定是「清单 has_context 时扣掉头文件第一个参数再比 arity」，所以这里
// 必须包含它，否则那条对账会红。
//
// ⟹ **本文件不被任何 TU include**：真实实现的返回类型是 `lua::ffi::Result<…>`
//    （模块类型，头文件里写不出来），所以这里用**不完整类型**（`enum class` 不透明声明 /
//    `struct` 前向声明）表达脚本可见的名字，只写参数表与 `/// @return` 文档。
//    **不要**按这里的 return 类型去调用。
//
// 漂移判据：`apigen` 会把清单里的每条函数与这里按**脚本名**对上，arity 不一致即红
// （清单里有、这里没有也红）。生成物 = `tools/lua/physics_demo_api.lua`（`---@meta` stub），
// 重新生成 → `just lua-stub`。
#pragma once

#include <cstdint>

namespace Knodax::script_api {

/// 宿主上下文（真实类型 `ScriptContext`，只活在宿主侧；脚本签名里看不到它）。
struct ScriptContext;
/// 强类型标量：刚体句柄（真实类型 `ScriptBodyId`，值 0 = invalid）。
enum class BodyId : std::uint32_t;
/// 强类型标量：脚本错误码（真实类型 `ScriptError`）。
enum class Err : std::int32_t;
/// 聚合体：脚本侧 Vec3（真实类型 `ScriptVec3`，字段 x/y/z）。
struct Vec3;

// 下面每条都对应注册点 `Extern("<脚本名>", context, &ffi<Camel>)` 的一条；
// 返回值的真实类型是 `BodyResult` / `VoidResult` / `VecResult`（lua::ffi::Result 的别名）。

/// 刚体 spawn（单位盒；渲染 scale = 2×half_extent）。
/// @return BodyId | nil, Err
void spawn_box(ScriptContext& ctx, double x, double y, double z, double half_extent,
	double mass, double friction);

/// 刚体 spawn（单位球；渲染 scale = 2×radius）。
/// @return BodyId | nil, Err
void spawn_sphere(ScriptContext& ctx, double x, double y, double z, double radius, double mass,
	double friction);

/// 质心冲量。
/// @return true | nil, Err
void apply_impulse(ScriptContext& ctx, BodyId id, double ix, double iy, double iz);

/// 世界点冲量（偏离质心 = 扭矩）。
/// @return true | nil, Err
void apply_impulse_at(ScriptContext& ctx, BodyId id, double ix, double iy, double iz, double px,
	double py, double pz);

/// 设线速度（世界空间）。
/// @return true | nil, Err
void set_velocity(ScriptContext& ctx, BodyId id, double vx, double vy, double vz);

/// 传送 + 清零速度 + 唤醒。
/// @return true | nil, Err
void teleport(ScriptContext& ctx, BodyId id, double x, double y, double z);

/// 激活 / 休眠动态刚体（静态刚体 no-op）。
/// @return true | nil, Err
void set_active(ScriptContext& ctx, BodyId id, bool active);

/// 读刚体位置（聚合体；脚本读 .x/.y/.z）。
/// @return Vec3 | nil, Err
void body_position(ScriptContext& ctx, BodyId id);

/// 当前活着的刚体数。
/// @return number
void body_count(ScriptContext& ctx);

/// 相机绝对位置（投球起点用）。
/// @return Vec3
void camera_position(ScriptContext& ctx);

/// 相机前向（单位向量）。
/// @return Vec3
void camera_forward(ScriptContext& ctx);

/// C++ 批量 kernel：投球池里的一枚球，从相机位置沿视线。
/// @return true | nil, Err
void physics_throw(ScriptContext& ctx);

/// C++ 批量 kernel：对全部可见动态刚体推塔。
/// @return true | nil, Err
void physics_push(ScriptContext& ctx);

/// C++ 批量 kernel：全部动态刚体回注册位姿、球池休眠。
/// @return true | nil, Err
void physics_reset(ScriptContext& ctx);

/// 把脚本日志接进引擎日志（脚本层不碰 stdio）。**无 context**（纯函数）。
/// @ffi string:freeform 日志消息是人类可读文本，没有机器语义。
/// @return 无
void log(const char* msg);

/// 错误码常量入口：把裸数字转成强类型 `Err`（与 `(nil, code)` 比较用）。**无 context**。
/// @return Err
void err_at(std::int64_t code);

} // namespace Knodax::script_api
