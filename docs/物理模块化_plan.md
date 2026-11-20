# 物理模块化（a+c）：构建期可选 + 契约隔离

> 状态：**现行 · 进行中**（2026-11-18 立项，用户拍板 a+c；**第 1–2 段已落地**：
> 契约搬家 + 帧钩子调度解耦 + 渲染闭包机器规则；实测读数与偏离 → §8。
> 第 3 段（`RGL_PHYSICS` 构建开关）/ 第 4 段（护栏与沉淀）未开工。
> 第 1–2 段产物**尚未 git commit**，回滚 = 丢弃工作树改动。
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
| 渲染侧零物理 import | `rlgfx` 全部、`rlframe` 全部 | 不 import `physics*`（第 2 段起由 `rules_layers.render_closure_checks` 机器判，实测 0 条越界边 → §8） |
| 物理组件住在渲染的契约模块 | `rgl/base/scene_context.cppm` | `RigidBody`、`PhysicsActions`、`PhysicsBallPool`、`PhysicsMeshTemplates` 与 `Transform`/`MeshRef` 同住；渲染侧 import 它就能看见物理 **（第 1 段已改：六枚搬进 `physics_types` / `physics_scene_types`，`scene_context` 不再 import 物理 → §8）** |
| 场景配置知道物理 | `rgl/base/scene_config.cppm` | `SceneEntityDesc.physics` / `PhysicsEntityDesc`，import `physics_types` **（A 方案：本段保留，数据层仍认识物理）** |
| 预设生成知道物理 | `rgl/base/procedural_presets.cppm` | `physicsShapeOfPreset`，import `physics_types` **（第 1 段已改：函数搬进 `physics_presets`，预设清单不再 import 物理 → §8）** |
| 帧循环 import 物理胶水 | `rgl/frame/ecs_impl.cppm` | 系统表硬编码 `physics_input` / `physics`，import `physics_scene` **（第 2 段已改：两个 system 改由 `frame_hooks` 的通用槽注册，`ecs_impl` 不再 import 物理 → §8）** |
| 热重载 import 物理脚本 | `rgl/app/main_wiring.cppm` | import `physics` / `physics_script` 登记脚本监视链 |
| 构建无条件带 Jolt | `rgl/CMakeLists.txt` 的 `rlbase` PRIVATE 链接 `rgl_physics_jolt_bridge` | 没有 `RGL_PHYSICS=OFF`；任何链 `rlbase` 的产物都被动带 Jolt |

### 1.2 两条容易被漏掉的边

- **`rlframe` → `scene_config`**：`shader_registry` import `scene_config` 取 SPV 路径/管线选择；
  而 `scene_config` import `physics_types`。所以只搬 `scene_context` 里的组件**不够**，
  `rlframe` 的 import 闭包仍然看得见物理 **（第 1 段已切：`shader_registry` 改 import
  `scene_render_config`，`rgl/frame/` 与 `rgl/gfx/` 下 `import scene_config;` 零命中 → §8）**。
- **`scene_config` 的 `physics` 段**：它是数据层，不是渲染内核。本文先保留（A 方案），
  只切 `rlframe` 的边；如果以后要求「编辑器也不认识物理」，再做「物理自己解析侧表」的 B 方案
  （见 §7）。

### 1.3 构建/工具面

- configure 期有两道闸门：磁盘上每个 `.cppm` 必须恰好登记一次；登记目录必须等于所在层目录。
  所以**不能**把物理模块从五份清单里简单删掉，否则闸门当场 FATAL。
- 既有先例 `RGL_NRD_MODULE_SOURCES`（清单常驻、开关 ON 才追加编译面）已随 vendor 路径
  2026-11-20 删除；模式本身仍成立，物理需要同款时**重建该形态**即可，不必找回旧清单。
- `tools/checks/rules_layers.py` 从五份清单抽「源文件 → 层」；`coverage_layers` 与它共用。
  物理模块仍登记在原来的 base/scene/app 清单里 ⟹ 归属解析与 configure 闸门不变。
  **工具侧不是零改动**：第 1 段把 R-EC1/R-EC2 的组件定义位从单文件扩成契约模块集合
  （`RigidBody` 搬走后不扩就会静默漏检）；第 2 段在同一文件加 `render_closure_checks`
  （复用同一套归属解析，含分区实现单元与 `export import`）。两处都在 §8 有读数与阳性锚点。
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

### 第 1 段 · 契约搬家（2026-11-20 落地，工作树未 commit）

**改了哪些模块**（全部在 rlbase，纯搬移、不改运行行为）

| 新归主 | 内容 | 从哪来 |
|---|---|---|
| `rgl/base/physics_types.cppm` | 刚体组件 `RigidBody` | `scene_context.cppm`（它零 entt 依赖，本就属纯值层） |
| `rgl/base/physics_scene_types.cppm`（**新**） | `PhysicsActions` / `PhysicsBallTemplate` / `PhysicsMeshTemplate` / `PhysicsMeshTemplates` / `PhysicsBallPool` | `scene_context.cppm`（这五枚要 entt，故与纯值层分格） |
| `rgl/base/physics_presets.cppm`（**新**） | `physicsShapeOfPreset` | `procedural_presets.cppm`（渲染预设清单自此不 import `physics_types`） |
| `rgl/base/scene_render_config.cppm`（**新**） | `PipelineSpec` | `scene_config.cppm`，并 `export import` 回 `scene_config` ⟹ 既有消费者零改动 |

`scene_context.cppm` 自此 **不 import 任何 `physics*` 模块**；`rgl/frame/` 与 `rgl/gfx/` 下
`import scene_config;` 实测零命中（原只有 `shader_registry.cppm` / `shader_registry_impl.cppm` 两处，
已改 `import scene_render_config;`）。消费方按真实依赖补 import：`physics_scene(_impl)`、
`physics_script(_impl)`（接口侧由 `scene_context` 换成 `physics_scene_types`）、`main_scene`、
`tests/test_physics_script`、`tests/test_procedural_presets`。CMake 只登记三份新文件
（`RGL_BASE_MODULE_SOURCES`，逐行带拆缝理由），**未**加 `option(RGL_PHYSICS)`、**未**建 `frame_hooks`。

**无损判据**（不是"看起来一样"）：把改动前后全部非注释代码行取多重集对账 —— 被删改的代码行
只剩 4 条 import 语句（`scene_context` / `procedural_presets` 各删 1 条 `import physics_types;`、
`shader_registry` 两处 `import scene_config;` 换成 `scene_render_config`），**搬走的 struct 与函数体
一条都没被改**；新增行只有三份新模块的骨架（`module;` / `export module` / `namespace` / GMF include /
import）。脚本与输出：/tmp/opencode/phys-split/verify_move.py 与 /tmp/opencode/phys-split/verify_move2.py（仓外一次性，未入库）。

**计划外的一处必要改动（护栏跟着搬家走，不是抑制）**：`tools/checks/rules_ecs.py` 的 R-EC1/R-EC2
原先把「组件定义位」钉死在单个文件 `scene_context.cppm`，`RigidBody` 搬走后它当场红（正确行为）。
处置 = 把配置项改成**契约模块集合** `ECS_COMPONENT_MODULES`（`scene_context` + `physics_types` +
`physics_scene_types`）——只把 R-EC2 的报错改轻，R-EC1 就会对新家的 `RigidBody` **静默失明**，
正是这条护栏自己 docstring 点名的病；只收前两枚又会让那五枚 registry context 掉出扫描面
（它们搬家前就在 scene_context 里被扫），覆盖面反而比基线小。集合里任一模块读不到 / 解析出零
struct 仍按 error 出声。覆盖面读数（`just build` 的 `ECS 规范护栏` 那行，现量）：**基线 26 → 现 29**
（scene_context 20 + physics_types 4 + physics_scene_types 5），比搬家前只多不少；
两条阳性锚点**实跑两遍**（2026-11-20 23:2x 与 23:4x，命令 = `python3 tools/checks/main.py --build-dir build --only style`；第二遍是在集合扩到三格之后，确认改动没把判据改哑）：
临时在 `physics_types.cppm` 的 `RigidBody` 里加一条 `const float*` 字段 ⟹ 红
「组件 RigidBody 非纯数据 … 指针/引用成员——组件只存值与资产 ID」（`physics_types.cppm:117`）；
临时在 `physics_scene_impl.cppm` 用一枚不存在的组件 `GuardProbeComponentXyz` ⟹ 红「组件
GuardProbeComponentXyz（rgl/scene/physics_scene_impl.cppm 当组件用）不在契约模块集合
rgl/base/scene_context.cppm、rgl/base/physics_types.cppm、rgl/base/physics_scene_types.cppm」。
两次探针（各插入 1 行）跑完即还原，还原后 `grep -c guardProbe` 两文件均为 0、style-check 回到
15 条 ERROR，并用 `diff` 逐字节确认与插入前备份相同。
同步改了 `docs/风格检查规则.md` §9 与 `docs/相对坐标地基_plan.md`（原写 `ECS_COMPONENT_MODULE`
与迁移前的旧路径 `rgl/scene_context.cppm`）。

**实测命令与结果**（机器 = strixhalo-gentoo / AMD Radeon 8060S，HEAD `a155e28f`，同机同命令）

| # | 命令 | 退出码 | 关键读数 | 日志落盘 |
|---|---|---|---|---|
| 1 | `just build` | 0 | style-check **15 警告（ERROR 15）/ 291 个 .cppm** —— 与开工前基线**同一组** 15 条（同一根因：imgqa 调用台账那枚 jsonl 在本 worktree 未生成，被反引号指针对账当成悬空指针；非本次引入）；doc-check 0 警告 | /tmp/opencode/phys-split/FINAL2-build.log（基线 /tmp/opencode/phys-split/baseline-build.log） |
| 2 | `just test` | 0 | **1303 passed / 0 failed / 80 skipped**，断言 523036（基线同 1303 例、断言 523030，+6 的归因见下） | /tmp/opencode/phys-split/FINAL2-test.log（基线 baseline-test.log） |
| 3 | `just smoke`（默认出厂场景） | 0 | `结果 : PASS errors=0 warnings=1`（基线同值），画面读数 `纯黑 0.088% p50=58.3 p95=227.1` 与基线逐字同 | /tmp/opencode/phys-split/FINAL2-smoke.log |
| 4 | `just smoke --config-base qa/configs/proc_physics --name proc_physics` | **1（基线也 1，非本次引入）** | 引擎启动期 fail-fast：`rtgi.restir = true 已请求，但本图接不了它`（蕴含 `rtgi.realtime`）。qa/configs/proc_physics/runtime.lua 没有 realtime / restir / nrd_shape / nrd_split_tail / denoise.wet_spec_filter 五枚键，于是吃**代码默认**（restir / nrd_shape / nrd_split_tail / wet_spec_filter = true）——该目录最后一次改动是 e8f3d162（物理落地），此后 62b22322「交付默认转正」把这几枚的代码默认翻成 true，这个 qa 目录就被落下了。**开工前同命令同报错**，与本刀无关 | /tmp/opencode/phys-split/FINAL2-smoke-proc-repo.log（基线 /tmp/opencode/phys-split/baseline-smoke-proc.log，报错行逐字同） |
| 4′ | 同一份配置的**仓库外副本**（/tmp/opencode/phys-split/cfg_proc_physics，只补上 realtime / restir / nrd_shape / nrd_split_tail / denoise.wet_spec_filter 五枚 = 全 false）跑物理演示 | 0 | `结果 : PASS errors=0 warnings=0`；日志里物理链在场并工作：`physics_scene_impl.cppm:268 physics: 2 rigid bodies (1 dynamic / 1 static), ball pool 8`、`physics_script_impl.cppm:312 on_start: bodies = 17`、`scripted push at frame 240`。⚠ **画面读数不作判据**：本配置的塔会倒、球会动、spin 吃 dt，两次跑的 p50/p95 本就不同（实测基线 136.4/139.4 vs 本次 127.9/181.9）——要位比得 `--start-frame` 钉帧号，那是另一件事 | /tmp/opencode/phys-split/FINAL2-smoke-proc.log（基线 baseline-smoke-proc3.log） |

- `just test` 断言数 **+6** 已归因（不是"大概无害"）：`tests/test_world_unit_scale.cppm` 里那条
  用例「不许把 0.01 提成全局常数 / 不许有第二份世界比例真相源」逐文件调用 `readRepoFile()`，
  其中两条 `REQUIRE` 计入断言，本刀新增 3 个 `.cppm`
  ⟹ 3 × 2 = 6。用 doctest XML 逐用例对账定位（改动前后各跑一次，唯一变动的用例就是它）：
  627 → 633，其余 1380 条用例断言数逐字不变。
- 没跑 `just gates`（任务书口径：慢且含设备级门开冒烟，由主 agent 决定）。

**搬家前后·渲染闭包的手工核对**（§4 第 1 段验收要求的「先以 warn + 手工核对跑通」；
**未**新增护栏规则——那是第 4 段的活）：从 `RGL_GFX_MODULE_SOURCES` + `RGL_FRAME_MODULE_SOURCES`
的全部模块出发做传递 import 闭包。🔴 **口径必须把分区实现单元算进主模块**（`module ecs:impl;`
的 import 也是 `ecs` 的依赖）——第一版脚本只从主模块名出发、漏了分区边，得出的“0 处”是假绿；
修正脚本 = /tmp/opencode/phys-split/closure_check2.py（仓外一次性）：

| 树 | 渲染模块基名 | 闭包含 `physics*` 的渲染模块 | 渲染侧直接 import 物理的边 |
|---|---|---|---|
| 基线（HEAD `a155e28f`） | 64 | **25 个**（`ecs` / `debug_rpc_exec` / `param_pages` 经 `ecs:impl`；其余经 `scene_config` / `scene_context` 顺带吃到 `physics_types`） | **1 条**：`ecs -> physics_scene`（来自 `ecs_impl.cppm`） |
| 第 1 段之后 | 64 | **3 个**（`ecs` / `debug_rpc_exec` / `param_pages`，全部经同一条 `ecs:impl -> physics_scene`） | **1 条**：`ecs:impl -> physics_scene` |

第 1 段把 `rlgfx` 闭包清到 **0**，但 `rlframe` 还剩这一条承重边——它是第 2 段（帧钩子）的
目标，不是第 1 段能顺手删掉的。第 2 段删掉后这条读数才是 0；§4 第 4 段的机器规则会把这个
口径（含分区）写成 error 级，并以“给 rlgfx 任一模块加 `import physics_types;`”作阳性锚点。

**与计划的偏离**

1. **模块命名**：§4 第 1 段拟名 `procedural_presets_physics`，实际取 **`physics_presets`**。理由 =
   第 4 段要立的机器判据是「`rlgfx`/`rlframe` 的传递 import 闭包里不许出现 `physics*`」，名字带
   `physics` 前缀让那条规则按前缀就能认（不必维护一份"哪些模块算物理"的名单，名单 = 第二个真相源）。
   代价：`rgl/base/physics_presets.cppm` 的**内容**是物理侧的预设出口，不在"预设"命名族里，
   找它的人要先知道这件事（已写进文件头与 `docs/技术概念.md` 模块表）。
2. **计划外动了护栏工具**（`tools/checks/config.py` + `rules_ecs.py`，见上）。这是"搬家必须带着
   扫描面走"，不是新增功能。
3. **`physics_scene.cppm` 的 `import scene_context;` 留着没删**：它接口声明里其实不用到渲染契约的
   类型（只有 `entt::registry&` / `PhysicsWorld&` / `Camera&`）。第 2 段复核后仍保留——这条边方向是
   rlscene → rlbase（物理侧 import 渲染契约，允许方向），不属于「渲染闭包无物理」这条规则的检查范围；删它只是
   清理，不是承重改动，留到以后顺手做，不与调度解耦混在一刀。

**未做（明确不在本段）**：`frame_hooks`（第 2 段）、`RGL_PHYSICS` 构建开关与 null 版
`wirePhysicsScene`（第 3 段）、§3 那张判据表里的闭包规则（第 4 段）、物理脚本热重载改动（未碰）。
**回滚点**：本段是一次独立改动，未 commit；回滚 = `git checkout -- .` + 删三个新文件 +
`git checkout -- tools/checks docs`（工作树当前即回滚前状态，`/tmp/opencode/phys-split/backup/stage1.patch`
是这段改动的完整 diff）。

### 第 2 段 · 帧钩子调度解耦 + 渲染闭包规则（2026-11-21 落地，工作树未 commit）

**改了哪些模块**

| 模块 | 改动 |
|---|---|
| `rgl/base/frame_hooks.cppm`（**新**） | `PreCameraHook` / `PostCameraHook` / `FrameHooks`（registry ctx）+ `ensureFrameHooks`（幂等）+ `framePhaseOrder`（帧序唯一真相源）。rlbase，零设备、零物理类型，只有 entt 的 registry 类型 |
| `rgl/frame/ecs_impl.cppm` | 删 `import physics_scene;`；system 表改为 `buildFrameSystems` 按 `framePhaseOrder` 生成；`FrameSystem::name` 改 `std::string_view`；无 `FrameHooks` ctx / 槽为空 = 不插对应 system。本分区自此不认识物理 |
| `rgl/app/main_physics.cppm` | 刚体世界与脚本都成功建立后，把 `physicsInputSystem` / `physicsSystem` 填进 `preCamera` / `postCamera`；profiler 名字仍是 `"physics_input"` / `"physics"`。无物理段 / `bodyCount == 0` = 一个槽都不填 |
| `tests/test_frame_hooks.cppm`（**新**） | 四种槽组合各钉一条完整相位序列（逐项比较，不查“包含”）+ `preCamera < camera < postCamera` 不等式 + 两条反向半边 + 槽可用性（空动作 = 没填）+ `ensureFrameHooks` 幂等 / 按 registry 隔离。纯 CPU |
| `tools/checks/rules_layers.py` | 新增 `render_closure_checks` + `render_closure_readout`：从 rlgfx / rlframe 出发做传递闭包，**分区实现单元的 import 并入主模块**，`export import` 也算边；命中 `physics*` = error，每条坏边报一条并给最短链与 `文件:行号`；清单读不到 / 图空 / 某渲染层缺失 / 模块解析失败 = error 出声 |
| `tools/checks/main.py` | 接线 `render_closure_checks()`，并在汇总里打印「渲染闭包对账」读数（模块基名 / 边 / 渲染起点 / 闭包内物理模块 / 越界边） |

**闭包规则实测（含分区正确口径）**

- 绿基线：`模块 165 个基名 / import 边 1101 条（含分区与 export import）/ 渲染起点 64 个（rlgfx+rlframe，分区并入主模块）/ 闭包内物理模块 0 个 / 越界边 0 条`。
- 阶段 1 之后仍存在的 `ecs:impl → physics_scene` 在本段被真正删掉；`debug_rpc_exec` / `param_pages` 经 `ecs` 的间接可达也随之消失。
- 阳性锚点（脚本 `/tmp/opencode/phys-split/closure_anchor.py`，还原时连 mtime 一起恢复，避免无谓重编）：
  - a. `rgl/gfx/features.cppm` 临时加 `import physics_types;` ⟹ **1 条 error**，点名 `features → physics_types`、语句 `features.cppm:8`；还原后回绿。
  - b. `rgl/frame/param_pages_impl.cppm`（**分区实现单元**）临时加 `import physics_types;` ⟹ **1 条 error**，点名 `param_pages`、语句落在 `param_pages_impl.cppm:8`；还原后回绿。这一条专门守阶段 1 那个「漏分区假绿」不再复发。
  - 失效出声：清单读不到 → 1 条 error（消息含“未执行”）；把 rlframe 整层从清单解析结果里拿掉 → error 点名「rlframe 在本仓一个模块都没找到」。
- 已知盲区（如实记录）：旧的 `lib_layering_checks` 仍只吃 `parse_module_file().imps`，不认 `export import`（全仓 28 处）；本规则自己补扫了，旧规则那条盲区是另一笔账，本段没动。

**实测命令与结果**（机器 = strixhalo-gentoo / AMD Radeon 8060S，HEAD `a155e28f`，同机同命令）

| # | 命令 | 退出码 | 关键读数 | 日志落盘 |
|---|---|---|---|---|
| 1 | `just build` | 0 | style-check **15 警告（ERROR 15）/ 292 个 .cppm** = 与开工前基线同一组（imgqa 调用台账 jsonl 在本 worktree 未生成）；doc-check 0 警告；渲染闭包读数如上 | /tmp/opencode/phys-split/final-build3.log |
| 2 | `just test` | 0 | **1312 passed / 0 failed / 80 skipped**，断言 523125（新增 `test_frame_hooks` 9 例） | /tmp/opencode/phys-split/final-test.log |
| 3 | `just smoke`（默认出厂场景） | 0 | `PASS errors=0 warnings=1`；`纯白 0.000% 纯黑 0.088% p50=58.3 p95=227.1` 与基线逐字同 | /tmp/opencode/phys-split/stage2-smoke-default.log |
| 4 | `just smoke --config-base qa/configs/proc_physics --name proc_physics` | 0 | `PASS errors=0 warnings=0`；日志 `physics: 2 rigid bodies (1 dynamic / 1 static), ball pool 8`、`on_start: bodies = 17`、`scripted push at frame 240` ⟹ 帧钩子接线没把物理弄丢 | /tmp/opencode/phys-split/stage2-smoke-proc.log |

**施工中被 source_checks 抓回的一次返工**：第一版把 `framePhaseOrder` 的 `switch` 直接塞进 `renderSystem`，
`renderSystem` 实测 128/120 代码行、认知复杂度 17/15 ⟹ 新增 2 条 style 警告。处置 =
把整张 system 表构造抽成 `buildFrameSystems(...)`（`ecs_impl.cppm` 匿名 namespace），`renderSystem`
只留一行调用；返工后 style 回到基线 15 条。这条不是“为了过检查”，而是把「相位 → 实现」的映射
从帧循环主流程里分出去，职责更单一。

**与计划 / 任务书的偏离**

1. **热重载服务化未做**：`main_wiring` 仍 import `physics` / `physics_script` 登记脚本监视链。
   它是 app 层（组合根），不在「rlgfx/rlframe 渲染闭包」这条规则的检查范围内；功能与阶段 1 完全一致，脚本热重载仍工作
   （`physics_demo.lua` 的监视链没动）。留到第 3 段一起处理组合根与 OFF 构建。
2. **`scene_config` 的物理段保留**（A 方案，与阶段 1 相同）：数据层仍认识 `entities[].physics`；
   渲染侧已经不再经 `scene_config` 看物理。
3. **`qa/configs/proc_physics/runtime.lua` 补了五枚 RT 子门 = false**（主 agent 在阶段 1 后做的）：
   该目录原先因 2026-11-19 交付默认翻转而启动失败，与本计划无直接关系；补它是为了让物理演示冒烟
   在仓库配置上可复现，不是改交付默认。

**未做（明确不在本段）**：`RGL_PHYSICS=OFF` / null 版 `wirePhysicsScene`（第 3 段）、
热重载服务化、`scene_config` 的 B 方案（物理自己解析侧表）、DLopen 插件。
**回滚点**：本段未 commit；回滚 = 丢弃 `frame_hooks.cppm` / `test_frame_hooks.cppm`，还原
`ecs_impl` / `main_physics` / `rules_layers` / `main.py` / `tests/CMakeLists.txt`（以及本文档）。
