module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
/**
 * physics_scene —— ECS 与刚体物理世界的**胶水层**（rlscene）。
 *
 * ## 三个入口各管一拍
 *
 * | 入口 | 时机 | 职责 |
 * |---|---|---|
 * | `registerPhysicsBodies` | 启动期（实体注册之后、后端装配之前） | 把 `RigidBody` 组件变成 Jolt 刚体；发现球体模板并建运行时球池 |
 * | `physicsInputSystem` | 帧首、`cameraSystem` **之前** | 把 `physics.throw/push/reset` 动作的按下沿翻译成 `PhysicsActions` |
 * | `physicsSystem` | `cameraSystem` **之后**、renderlist 之前 | 推进物理、执行请求、把动态刚体位姿写回 `Transform` |
 *
 * ## 为什么输入与步进分两段
 *
 * 投球方向要用**本帧**相机姿态，所以输入翻译必须在相机之前、步进必须在相机之后，
 * 中间用 `PhysicsActions` 这个一帧请求结构跨过去。（动作层只读，`cameraSystem` 与
 * `physicsInputSystem` 同看一份 `InputActions`，互不清空。）
 *
 * ## 与渲染侧的边界
 *
 * 物理只写 `Transform::absolute` / `Transform::world`（以及重置时的 `local`），不碰
 * `MeshRef` / `MaterialRef` / 管线 / scene data。渲染侧因此**零改动**：`renderListSystem`
 * 本来每帧就从 `Transform::absolute` 取世界矩阵，物理只是换了一个写者。
 *
 * 后两行的**挂点**也不在渲染侧：组合根（`main:physics`）把这两个入口填进 `frame_hooks` 的
 * `preCamera` / `postCamera` 两个通用槽，`ecs_impl` 因此不需要 import 本模块（阶段 2 的刀，
 * `docs/物理模块化_plan.md` §4 第 2 段）。谁在相机前、谁在相机后由 `framePhaseOrder` 定，
 * 判据 = `tests/test_frame_hooks.cppm`。
 */
export module physics_scene;

import rlstd;
import frame_time;  // FrameTime（stepsThisFrame = 本帧固定步数；T1b-1 调度搬进 sim_clock）
import physics;
import physics_scene_types;  // PhysicsActions / PhysicsBallPool / PhysicsBallTemplate（物理自己的场景契约）
import scene_context;
import camera;  // Camera（三个批量 kernel 的入参；脚本 FFI 也复用同一批 kernel）

namespace RGL {

/**
 * 启动期注册：遍历 `Transform + RigidBody` 建 Jolt 刚体，并建运行时球池。
 *
 * 前置：场景实体已注册（`RigidBody` 已由 `main:scene` 挂好），且 `PhysicsWorld` 已
 * emplace 进 registry context。门关 / 无刚体 = 返回 0，不建任何 ctx。
 *
 * @param rg 场景 registry（读 Transform/RigidBody/MeshRef/...，写 body 句柄与三个 physics ctx）
 * @param world 刚体世界（与 registry 同生命周期）
 * @return 成功注册的刚体数（含球池；0 = 场景没有刚体或全部失败）
 */
export uint32_t registerPhysicsBodies(entt::registry& rg, PhysicsWorld& world);

/**
 * 帧首输入翻译（必须在 `cameraSystem` 之前调用）：`physics.throw` = 投球、
 * `physics.push` = 推塔、`physics.reset` = 重置。
 *
 * 只读本帧 `InputActions` 的**按下沿**（pressed，不是 held：按住不重复触发），
 * 不清空、不改动作。绑定名住 configs/input.lua（F/G/R 是它的默认绑定）。
 * `PhysicsActions` 或 `InputActions` 不存在 = no-op。
 *
 * @param rg 场景 registry（读 InputActions，写 PhysicsActions）
 */
export void physicsInputSystem(entt::registry& rg);

/**
 * 每帧物理推进（必须在 `cameraSystem` 之后、`renderListSystem` 之前调用）：
 * 执行 `ft.stepsThisFrame` 个固定步 → 执行 `PhysicsActions` → 把动态刚体位姿写回 `Transform`。
 * 调度（几步）由 `sim_clock::advanceSim` 决定，本入口只消费步数；脚本的 `on_frame`
 * 仍吃 `ft.dtSeconds`（表现层时间，与步数无关）。
 *
 * 门关（没有 `PhysicsWorld` ctx）= 首行早退零开销；球池/模板缺失时投球键静默无效
 * （启动日志已点名"没有动态球模板"）。
 *
 * @param rg 场景 registry（读写 Transform；读 PhysicsWorld/PhysicsActions/Camera/球池）
 * @param ft 本帧唯一时间输入（读 stepsThisFrame / dtSeconds）
 */
export void physicsSystem(entt::registry& rg, const FrameTime& ft);

/**
 * F 键的批量 kernel（从相机位置沿视线投出一枚球池里的球）。
 *
 * 暴露成独立函数是为了**脚本 FFI 复用同一批 kernel**：Lua 只决定"什么时候投"，
 * 逐刚体的查找/传送/速度设置仍在 C++（逐实体跨界是脚本层的禁区，见 lua_cpp FFI 手册 §1）。
 */
export void physicsThrowBall(entt::registry& rg, PhysicsWorld& world, const Camera& camera);

/**
 * G 键的批量 kernel（对全部动态刚体沿相机水平前向施加抬高冲量）。
 * 同一份 kernel 供 C++ 输入与 Lua `on_frame` 调用；不要在脚本里重写逐刚体循环。
 */
export void physicsPushTower(entt::registry& rg, PhysicsWorld& world, const Camera& camera);

/**
 * R 键的批量 kernel（全部动态刚体回注册位姿、球池休眠）。
 * 脚本 spawn 出来的刚体同样有 `RigidBody.initialAbsolute`，所以也被这条覆盖。
 */
export void physicsReset(entt::registry& rg, PhysicsWorld& world);

} // namespace RGL
