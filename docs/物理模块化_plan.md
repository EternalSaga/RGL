# 物理模块化（a+c）：构建期可选 + 契约隔离

> 状态：**现行 · 规划（未开工）**（2026-11-18 立项，用户拍板 a+c）。
> a = `RGL_PHYSICS=OFF` 能编出不带 Jolt 的渲染器；c = 场景/渲染契约不再 import 物理，
> 只有组合根同时看见两边。
>
> 本文只回答：现状是什么、目标形状是什么、分几段做、每段的验收与回滚、哪些事明确不做。
> 执行时在 §8 逐段写实测读数与偏离，**不要另开一份进度文档**。
> 相关：`AGENTS.md` 项目哲学第 1/2 条（单一来源、访问路径必须消费来源）、
> `docs/技术概念.md` 的模块表与构建段、`rgl/CMakeLists.txt`（模块清单唯一真相源）、
> `tools/checks/rules_layers.py`（分层规则唯一真相源）。

## 0. 结论

1. **渲染器与物理的代码依赖是干净的**：`rlgfx`/`vkrenderer` 不 import 物理，物理不 import
   渲染；Jolt 被 `rgl_physics_jolt_bridge` 的 C ABI 关在唯一一个非模块 TU 里，`just test`
   不碰设备就能跑物理。
2. **紧的是契约、调度和构建**：`scene_context` 拥有物理组件；`ecs_impl` 硬编码帧内物理系统；
   `rlbase` 无条件编 `physics_impl` 并私有链 Jolt bridge；没有构建开关。
3. 所以这不是「重写」，而是**把模块化的实现接上模块化的装配**：契约搬家、帧钩子、构建开关、
   一条机器判据。默认构建的行为与画面不变。
4. **明确不做的**：运行期 dlopen 插件、多物理后端抽象、通用插件系统、编辑器数据模型改造。
   目标是编译期组合，不是运行期热插拔。

## 1. 现状（2026-11-18 实测）

### 1.1 代码依赖面

| 事实 | 位置 | 影响 |
|---|---|---|
| 物理后端零渲染依赖 | `physics_types`、`physics`、`physics_impl` | 纯 CPU；Jolt 头只进实现分区 GMF |
| 渲染侧零物理 import | `rlgfx` 全部、`rlframe` 的渲染模块 | 不 import `physics*` |
| 物理组件住在渲染的契约模块 | `rgl/base/scene_context.cppm` | `RigidBody`、`PhysicsActions`、`PhysicsBallPool`、`PhysicsMeshTemplates` 与 `Transform`/`MeshRef` 同住；渲染侧 import 它就能看见物理 |
| 场景配置知道物理 | `rgl/base/scene_config.cppm` | `SceneEntityDesc.physics` / `PhysicsEntityDesc`，import `physics_types` |
| 预设生成知道物理 | `rgl/base/procedural_presets.cppm` | `physicsShapeOfPreset`，import `physics_types` |
| 帧循环 import 物理胶水 | `rgl/frame/ecs_impl.cppm` | 系统表硬编码 `physics_input` / `physics`，import `physics_scene` |
| 热重载 import 物理脚本 | `rgl/app/main_wiring.cppm` | import `physics` / `physics_script` 登记脚本监视链 |
| 构建无条件带 Jolt | `rgl/CMakeLists.txt` 的 `rlbase` PRIVATE 链接 `rgl_physics_jolt_bridge` | 没有 `RGL_PHYSICS=OFF`；任何链 `rlbase` 的产物都被动带 Jolt |

### 1.2 两条容易被漏掉的边

- **`rlframe` → `scene_config`**：`shader_registry` import `scene_config` 取 SPV 路径/管线选择；
  而 `scene_config` import `physics_types`。所以只搬 `scene_context` 里的组件**不够**，
  `rlframe` 的 import 闭包仍然看得见物理。
- **`scene_config` 的 `physics` 段**：它是数据层，不是渲染内核。本文先保留（A 方案），
  只切 `rlframe` 的边；如果以后要求「编辑器也不认识物理」，再做「物理自己解析侧表」的 B 方案
  （见 §7）。

### 1.3 构建/工具面

- configure 期有两道闸门：磁盘上每个 `.cppm` 必须恰好登记一次；登记目录必须等于所在层目录。
  所以**不能**把物理模块从五份清单里简单删掉，否则闸门当场 FATAL。
- 既有先例 `RGL_NRD_MODULE_SOURCES`（清单常驻、开关 ON 才追加编译面）已随 vendor 路径
  2026-11-20 删除；模式本身仍成立，物理需要同款时**重建该形态**即可，不必找回旧清单。
- `tools/checks/rules_layers.py` 从五份清单抽「源文件 → 层」；`coverage_layers` 与它共用。
  保持物理模块在原来的 base/scene/app 清单里，工具侧零改动。
- 登记清单 ≠ 编译清单：前者是唯一真相源，后者按开关过滤。这个区别要写进 CMake 注释，
  否则下一个人会以为「清单里没有 = 模块不存在」。

## 2. 目标形状

```
[契约层 · 永远编译]
  physics_types        形状 / 位姿 / 描述 + RigidBody（无 entt、无 Jolt）
  physics_scene_types  PhysicsActions / BallPool / MeshTemplates（有 entt、无 Jolt）
  frame_hooks          preCamera / postCamera 两个通用帧槽（无物理类型）

[后端层 · 仅 RGL_PHYSICS=ON]
  physics / physics_impl        Jolt pimpl + C ABI
  physics_scene / physics_script
  main_physics                  建世界、注册 bodies、注册帧钩子、注册脚本热重载

[组合根]
  main / main_scene / main_wiring   同时看见契约与后端，但只通过契约/钩子调用
```

三条不变量（最后都要有机器判据，不能只靠这段文字）：

1. `rlgfx` / `rlframe` 的**传递 import 闭包**里没有 `physics*` 模块。
2. `RGL_PHYSICS=OFF` 的产物不链接 Jolt，物理用例不编译，默认场景仍能跑。
3. `RGL_PHYSICS=ON`（默认）的帧内顺序、画面、门禁与现在一致。

## 3. 判据（先立，后施工）

| 判据 | 形态 | 阳性锚点 |
|---|---|---|
| 渲染闭包无物理 | `tools/checks/rules_layers.py` 新增闭包规则，error 级 | 临时给 `rlgfx` 加一条 `import physics;`，规则必须红；删掉回绿 |
| OFF 构建可用 | 一次性 configure + build + `just test` + 默认场景冒烟 | 故意让一个 OFF 构建缺模块，configure/build 必须红 |
| OFF 不链 Jolt | `ldd build/rgl/rgl`（或链接命令行）无 Jolt | 在 OFF 下强行链接 bridge，判据必须红 |
| ON 行为不变 | `just gates` 五道全绿 + 物理演示冒烟 | 默认场景截图按现有 SSOT/门禁口径判，不新立锚 |
| 帧序不变 | 纯逻辑测试：假 hooks 记录调用顺序 | 交换两个槽，测试必须红 |

🔴 **闭包规则要能失效出声**：读不到清单 / 模块名解析失败 / 扫描面为空 —— 都报 error，
不许静默返回 0 条（同 `rules_layers.py` 现有纪律）。

## 4. 分四段做

### 第 1 段：契约搬家（c 的主体）

**动作**

1. `RigidBody` 搬进 `physics_types`（它本来就不需要 entt）。
2. 新增物理自己的场景契约模块（拟名 `physics_scene_types`）：`PhysicsActions`、
   `PhysicsBallTemplate`、`PhysicsMeshTemplate`、`PhysicsMeshTemplates`、`PhysicsBallPool`。
   有 entt、零 Jolt。
3. `scene_context` 删掉 `import physics_types` 与上述结构；渲染侧从此在 `scene_context` 里
   看不到物理。
4. `procedural_presets` 的 `physicsShapeOfPreset` 拆到物理侧（拟名 `procedural_presets_physics`）；
   预设的渲染几何与碰撞形状各有归主，由 app 组合。
5. `shader_registry` 只吃 SPV 路径/管线选择那几枚：抽一个更小的 `scene_render_config`
   （或由调用方传入），让 `rlframe` 不再 import `scene_config`。
6. `scene_config` 的 `physics` 段先保留（A 方案）；`main_scene` 继续在注册实体时挂 `RigidBody`，
   但改为 import 物理契约模块，不经过 `scene_context`。

**涉及面**：`rgl/base/scene_context.cppm`、`rgl/base/scene_config.cppm`、
`rgl/base/procedural_presets.cppm`、`rgl/frame/shader_registry*.cppm`、
`rgl/scene/physics*`、`rgl/app/main_scene.cppm`、`tests/test_*`。

**验收**：渲染闭包规则先以「warn + 手工核对」跑通，确认零物理边；`just test` 全绿；
默认场景冒烟 `errors=0`；物理演示冒烟 `errors=0`。

**回滚**：每一步是独立 commit；契约搬家不改行为，回滚 = revert 单条。

### 第 2 段：调度解耦（帧钩子 + 热重载服务）

**动作**

1. rlbase 新增 `frame_hooks`：`preCamera(registry)` / `postCamera(registry, dt)` 两个槽。
   先不做通用插件列表——两个命名槽就够表达当前唯一的帧内扩展点。
2. `ecs_impl` 的系统表改为「有 hook 就插在对应位置」；顺序与现在逐字一致：
   `physics_input` 在 `camera` 前，`physics` 在 `camera` 后。
3. `main_physics` 负责把 `physicsInputSystem` / `physicsSystem` 注册进钩子；OFF 版不注册。
4. 热重载：`wireHotReload` 把 `HotReloader` 暴露成 ctx 里的服务；物理脚本的监视链由
   `main_physics` 自己注册。`main_wiring` 不再 import `physics` / `physics_script`。

**验收**：`rlframe` 不再 import `physics_scene`；纯逻辑测试钉住钩子顺序；手动改
`rgl/data/physics_demo.lua` 仍下一帧生效（脚本热重载不回退）。

**风险**：钩子顺序是承重的（相机消费输入会清空队列）。测试必须直接断言顺序，不靠注释。

### 第 3 段：构建开关（a）

**动作**

1. `option(RGL_PHYSICS "Jolt 刚体物理后端" ON)`。
2. **不动五份登记清单**：物理模块仍登记在原来的 base/scene/app 清单里，configure 闸门与
   `rules_layers.py` 的归属真相源不变。
3. 另建三份**编译清单**：默认等于原清单；OFF 时
   - base 去掉 `physics.cppm` / `physics_impl.cppm`；
   - scene 去掉 `physics_scene*` / `physics_script*`；
   - app 用 null 版替换 `main_physics.cppm`（两个文件都登记，gate 看得见，编译面二选一）。
4. null 版提供同签名的 `wirePhysicsScene`：不建世界；若场景配置里有 `physics` 段就 warn
   「本构建未启用物理」，不静默。
5. `rgl_physics_jolt_bridge` 只在 ON 时创建并链接；OFF 时链接命令行与 `ldd` 都不许出现 Jolt。
6. 测试：`test_physics` / `test_physics_script` 仅在 ON 时编入；`test_scene_config` /
   `test_procedural_presets` 只吃纯契约，两种模式都能跑。

**验收矩阵**

| 构建 | 判据 |
|---|---|
| ON（默认） | `just gates` 五道全绿；物理演示冒烟 `errors=0`；脚本热重载仍工作 |
| OFF | configure + build 通过；`just test` 通过（无物理用例）；`ldd` 无 Jolt；默认场景冒烟 `errors=0`；带 `physics` 段的场景启动有一行「未启用」warn |
| 开关切换 | 同一构建目录先 OFF 再 ON，configure/build 不残留（或明确要求 clean） |

**验证方式**：一次性 configure（不要永久加第二个 build 目录），跑完 reconfigure 回 ON。
若需要一个常用入口，再加一个一次性配方（拟名 verify-nophys，**尚未加入 Justfile**；
一次性 configure + build + ldd），**不进 gates**（慢检查不该拖慢日常）。

### 第 4 段：护栏与沉淀

1. `rules_layers.py` 加闭包规则（§3 第一行），附阳性锚点记录。
2. `docs/技术概念.md` 的模块表/构建段记 `RGL_PHYSICS` 与「登记清单 ≠ 编译清单」；
   CMake 清单注释写清两者区别与物理模块的可选性。
3. 可选：把 verify-nophys 加成 Justfile 配方。
4. 不新增 AGENTS 条目：这是任务规划，不是每次开工都要读的路由或硬性禁令；机器判据才是防线
   （裁决依据 → skill `rgl-doc-placement`）。

## 5. 验收总表

| # | 判据 | ON | OFF |
|---|---|---|---|
| 1 | 编译 | ✅ | ✅ |
| 2 | `just test` | 全量 | 排除物理用例，其余全过 |
| 3 | 默认场景冒烟 | `errors=0` | `errors=0` |
| 4 | 物理演示冒烟 | `errors=0` | 启动 warn「未启用物理」，不崩 |
| 5 | 链接 Jolt | 预期有 | **无** |
| 6 | 渲染闭包 ∩ `physics*` | 空 | 空 |
| 7 | 帧序 | 与现在一致 | 无物理槽 |
| 8 | 脚本热重载 | 仍生效 | 不适用 |

## 6. 风险与代价

- **共享文件**：`scene_context`、`ecs_impl`、`main_wiring`、`shader_registry` 不只属于物理，
  主 worktree 也在动。拆小 commit、先在这棵树做，合并冲突可控。
- **唯一设计味重的一步**是 `shader_registry → scene_config` 的切线：它决定「渲染配置」与
  「场景配置」的边界，值得单独一刀，别顺手塞进契约搬家。
- **`scene_config` 的物理段**：A 方案（保留）让渲染内核干净，但数据层仍认识物理；B 方案
  （物理自己解析侧表）更纯，但会动编辑器数据模型。建议 A 先落地，B 等编辑器 schema 冻结前
  再拍。
- **OFF 构建可能揭露隐藏 import**：闭包规则先立，再删模块，不要反过来靠编译错误找边。
- **不要动 dlopen**：编译期组合已经够表达边界；运行期插件会把模块 ABI、跨边界类型、热重载
  三件事一起拖进来，收益不匹配。
- **工作量**：契约搬家 2–3 天、调度解耦 2–3 天、构建开关 2–3 天、护栏与沉淀 1–2 天；
  加验证与合并缓冲约 **两周**。不碰 shader、不碰 denoiser。

## 7. 明确不做 / 后置

- **运行期 dlopen 物理后端**：不做。目标 = 编译期可组合。
- **多物理后端抽象**（Jolt/Bullet 可换）：不做。C ABI 已经隔离 Jolt；换后端是另一个成本量级。
- **通用插件系统**：先不做。`frame_hooks` 只开两个命名槽；等第二个模块（音频/动画）真的
  需要时再抽象，不预先设计。
- **`physics_script` 独立成通用脚本模块**：后置。它现在是物理专用 FFI，等脚本层有第二个
  消费者再谈。
- **B 方案（物理自己解析场景侧表）**：后置；触发条件 = 编辑器要求「不认识物理」或物理要
  独立成产品。
- **编辑器改动**：本计划不碰编辑器；它只在数据层与组合根上受益。

## 8. 执行记录

（开工后逐段写：日期 / commit / 实测读数 / 与计划的偏离 / 回滚点。未开工时保持为空。）
