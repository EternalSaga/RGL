# 引擎分层细化：层内 zone 目录 + 静态注册点

> 状态（2027-01-02）：方案定稿（含子系统 shared library 拆分轨道）；阶段 0、1、2、3a、3b、4a、4c、4b 已落地
> （zone/SCC 检查与目录搬移；39 条跨 zone 越级边清零、4 个同层 SCC 清零，zone_baseline 空表无豁免；
> 静态 `SubsystemHooks` 表 + manifest 对账 + 六个子系统目录归位 + 契约下沉独立模块；
> 渲染特性/pass 节点体静态 hooks 表 + 覆盖对账 + P3c 登记迁移；
> 全局 PIC + `kdxlogger` SHARED + `kdxsub_contracts`/`kdxsub_playground` 共享库试点；
> **图编译器硬验收 `kdxsub_graph_compiler` + `kdxsub_graph_contracts` 两共享库**；
> **`kdxsub_training` 共享库 + `KDX_TRAINING` ON/OFF 开关**），
> 阶段 5（其余构建边界与文档收口）按需推进。
> 执行时在 §8 逐段写实测读数与偏离，**不要另开一份进度文档**。
> 相关：`AGENTS.md` 项目哲学第 1/2 条（单一来源、访问路径必须消费来源）、
> `docs/架构.md`（目录职责 / 依赖方向）、`docs/编辑器运行时边界与API.md`（子系统边界 / §1.2
> 内部子系统 ABI 口径）、`kdx/CMakeLists.txt`（模块清单唯一真相源）、
> `tools/checks/rules_layers.py`（分层规则唯一真相源）、skill `kdx-build` / `kdx-new-module` /
> `kdx-render-feature`。

## 0. 结论

1. **保持现有 7 个链接层不变**（`kdxbase` / `kdxgfx` / `kdxscene` / `kdxframe` / `kdxgame` /
   `kdxeditor` / `kdx`），在每层内部加 **zone 子目录**；路径即检索索引：
   `kdx/<layer>/<zone>/<file>.cppm`。
2. **目录拆分的第一验收标准是 LLM/人的定位准确度**，不是“看起来整齐”：
   从「改哪类东西」能直接推出「去哪个 layer/zone/feature 目录」，把候选文件从整层一百多个
   压到单一 zone 或一组 feature 目录；同一特性在各层使用同一个 feature token。
3. **注册点只做少数几个静态、类型化、单一表的登记处**：
   - 子系统生命周期（app）；
   - 渲染特性 / pass 节点体（scene + frame + app）；
   - `frame_hooks` 三个具名帧槽保持现状。
   不做通用插件系统、不做字符串反射、不做全局构造函数自注册、不做运行期 dlopen。
4. **机器判据先立于施工之前**：层内 zone 导入方向、同层无环（SCC）、目录↔清单一致、
   注册表完备/重复检测；每条规则都有阳性锚点，且失效必须 error 出声。
5. **子系统拆出的目标形态 = shared library（优先构建期链接的 `.so`，不是 dlopen 插件）**：
   目录 + 静态检查先给归属与定位，注册点给接线位，随后把子系统整体拆成 `SHARED` 目标。
   **优先试点 = `shader_playground`（小、边界清楚），第二 = `training`（dev-only、跨层深，
   必须先完成注册点与契约清理）**。普通 zone 不因此拆成独立库；只有真实可选构建/链接需求
   才提升目标，例如物理 OFF、wx 外壳。
   - 构建期链接的 shared library 是**构建/链接边界**，不是 C ABI 稳定壳：同一工具链、
     同一份 C++ 模块接口与值类型，仍遵守 `docs/编辑器运行时边界与API.md` §1.2「内部子系统
     不设计 C API / ABI」；跨库的多线程、生命周期与内存归属按 `AGENTS.md` 单独审查；
   - 运行期 dlopen 插件是另一条决策（需要入口握手、ABI/版本、加载前配置、所有权规则），
     不混进本次 shared library 化；确有需要时再单独立项。
6. **明确不做的**：运行期插件发现、通用 service locator、第一阶段改模块名、
   跨层垂直目录（`features/<name>/{base,gfx,scene,frame,app}`）、把 `frame_hooks` 泛化成动态
   system 列表。
7. **硬验收：渲染图编译器必须拆出**（用户 2027-01-02 拍板，不可豁免；它是会持续大改、还会
   变重的子系统，拆出是为了让变更面留在边界内）：图编译器不得继续埋在
   `kdxscene`/`kdxframe`/app 的大目标里，必须成为独立构建/链接目标（shared library，
   建议目标名 `kdxsub_graph_compiler`）。范围以阶段 0 实测依赖为准，至少覆盖：
   图模型与编译核（`render_graph` 的编译/布局/barrier/校验层）、特性目录与特性编译器
   （`render_graph_features*`、`render_graph_feature_compiler*` 含各 `plans_*`）、
   Lua/MathRecipe plan 前端（`lua_graph_plan*`、`lua_plan_provider*`、`math_recipe_compiler*`）；
   执行层/Renderer 只消费编译产物与中性契约，不得反向 import 编译器实现或特性 plan 实现。
   该条的详细边界与验收见 §3.6，属 §5 必须具备的硬门禁，不因“能链接/能跑”而免检。

## 1. 现状（2027-01-02 实测）

### 1.1 各层体积与负载

从 `kdx/CMakeLists.txt` 七份清单解析（合计 664 个 `.cppm`）：

| 层 | 文件数 | 原始行数 | 主要负载（负载过重的来源） |
|---|---:|---:|---|
| `kdxbase` | 211 | 58,394 | 配置解析、场景模型、输入/控制、资产/glTF、物理、VFX、上采样/训练、渲染数学、RPC/诊断、音频契约全在扁平目录 |
| `kdxgfx` | 100 | 37,278 | Vulkan 核心、资源、管线、同步、阴影后端、光追烘焙、RT ground truth、FSR、VFX 粒子池 |
| `kdxscene` | 126 | 40,639 | `render_graph*` 68 个文件、图特性编译、Lua plan、数学视图/recipe、场景数据/render_list、环境/模型/纹理、物理胶水 |
| `kdxframe` | 103 | 30,704 | ECS 帧循环、渲染执行器、shader registry、各 pass 节点体、RTGI/ReSTIR/去噪、上采样/训练、调试 RPC、拾取/捕获 |
| `kdx`（app） | 79 | 20,619 | `main` 模块 73 个文件 19,464 行；`main:scene_world` 1,082 行/89 imports；`main:scene` 929 行/51 imports；特性/子系统接线散在 `main_*` |
| `kdxgame` | 23 | 7,905 | 游戏领域 CellMap / 规则 / play 宿主 |
| `kdxeditor` | 22 | 8,066 | 编辑器会话/协议/wx 面板 |

> 行数口径（阶段 0 实测修正）：上表为 HEAD `cbfdbb93` 的原始行数（`splitlines()`）；早先版本
> 用换行切分多算了每文件一行。去空行/去注释代码行数见 §8 基线。

### 1.2 依赖形态与机器检查盲区

- 全仓 import 边中，**同层边 616 条，跨层边 1,119 条**；现有 `rules_layers.py` 只拦跨层逆向边，
  同层任意依赖与环不拦，且不区分层内职责方向。
- 同层已有 4 个强连通环：
  - base：`scene_config`、`scene_config_entity`、`scene_config_profile`、
    `scene_config_profile_parse`、`scene_config_styles` 五节点环；
  - scene：`render_list` ↔ `render_list_point_shadow`；
  - scene：`physics_scene` ↔ `physics_script`；
  - frame：`ecs` ↔ `restir_window_tick`。
- fan-in 集中在极少数模块：`vkerror` 被 94 个模块引用、`kdxvk` 91 个、`vk_device` 62 个、
  `vk_resources` 58 个、`render_graph` 54 个、`scene_context` 33 个。base 是各层公共底层，
  但自身没有第二级边界，容易继续长成“公共垃圾场”。

### 1.3 app 的负载与已有注册点

已有注册点形态（不是从零造）：

| 位置 | 现有职责 | 问题 |
|---|---|---|
| `kdx/base/input/frame_hooks.cppm` | 三个具名帧槽 + `framePhaseOrder` 顺序唯一真相源 | 形态正确，**保持**，不泛化 |
| `kdx/base/config/subsystem_manifest.cppm` + `kdx/app/registry/main_subsystems.cppm` | 子系统配置合法性 + 固定生命周期挂点 | `main:subsystems` 仍以字符串 `if (name == ...)` 认识每个子系统并汇总 import 各实现 |
| `kdx/frame/renderer/compute_registry.cppm` / `kdx/frame/renderer/graphics_registry.cppm` | pass state 名 → 节点体 | 登记动作集中在 `main:scene.cppm`，存在人工维护的顺序依赖（如 `registerHiZBody` 先于 GTAO/SSGI/DI） |
| `kdx/scene/render_graph/render_graph_features.cppm` + feature compiler | 特性目录、`after/before`、`providesPasses/Attachments`、`requiresResidency`、plan 函数 | 只覆盖图编辑计划，不覆盖节点体构造、资源/槽位接线、配置绑定；这些仍散在 app |
| 编辑器协议 / `controller_registry` / `mode_stack` / RPC schema | 各自领域的显式契约 | 已有既定形态，不在本次改造范围 |

### 1.4 目录扁平造成的定位成本

- 同层文件全平铺，模块归属只能靠文件名前缀和文件头注释记忆；
- 一个渲染特性天然横跨 base 数学、gfx 资源、scene plan、frame pass body、app 接线；
  LLM 修改时要先 `grep` 出一堆命中再逐个读文件判断入口，容易先读错层或读进组装大文件；
- 目录路径本身不携带「层 → 职责区 → 特性」的信息，定位信号几乎全靠文件名。

### 1.5 两个优先拆出对象（shared library 试点）

**`shader_playground`（第一试点，小而清楚）**

- 主要代码：`kdx/app/subsystems/playground/subsystem_playground.cppm`（298 行，阶段 4a 前
  是 main:playground 分区文件）、`kdx/base/config/playground_config.cppm`
  （287 行）、`configs/playground.lua`、`tests/test_playground_config.cppm`（323 行）及其它
  `main_*` 中的启动/挂点接线；
- 与核心的接触面：`main:subsystems` 的 `shader_playground` 名字判断与启动 profile 挂点、
  `main:startup` 的 profile 应用、`main:contract_startup` / `main:subsystem_contract` 的
  `StartupProfileSelection` 类型、`main:scene_world` 的 `wireSubsystemsAfterRenderer`；
- 额外依赖：`main_playground` 还 import `editor_ticket` / `editor_camera_pose`（kdxeditor 层），
  拆出前要核实链接面是否会连带 imgui/wx 或把这两个纯契约模块下沉到共享契约；
- 关键前置：`main:playground` 现在是 `main` 模块的分区，外部 shared library 无法 import
  `main:*` 分区 ⟹ 必须先把中性契约（`ActiveSubsystems` / `StartupProfileSelection` /
  `RpcOutcome` / `CameraRpcService` 等）抽成独立契约模块，再把 playground 变成独立模块。

**`training`（第二试点，大但要先拆核心污染）**

- 代码约 4.4k 行：`kdx/frame/training_pass*.cppm`、`kdx/base/training_dataset*` /
  `training_split*` / `upscale_optimizer` / `upscale_param_registry*` /
  `training_config.cppm`、`kdx/scene/math/math_view_catalog_training.cppm` /
  `math_recipe_catalog_training_*` / `render_graph_training.cppm`、`kdx/app/render_features/main_fsr_node.cppm`
  等；另有 17 个 `training_*` shader、`training_contract_types_generated`、
  `kdx/data/plans/upscale_train_plan.lua` 与 6 个训练单测/配套工具；
- 核心泄漏面（实测 app/scene/frame/gfx 中约 **67 处** `trainingActive` /
  `trainingTemporalLoss` / `trainingDecorated` / `TrainingConfig` 引用）：`main_startup`
  直接读 `training.lua` 并写 `StartupConfigs.training`；`main_graph` / `main_meshlet_graph` /
  `main_scene_capability` 把训练配置当成图装配参数；`main_fsr_node` 在 `registerFsrBody`
  内直接 import `training_pass` / `training_dataset`；`render_graph_features*` 有
  `upscaleTraining` 能力键 / `training` 图附件与 plan 分支；
- 结论：training 的拆分不能只靠文件搬家，**必须先做阶段 3 注册点 + 契约下沉**：
  - 训练配置类型/解析从 `runtime_config` 主模块迁到独立的训练契约；
  - 核心只通过子系统能力/配置查询钩子拿「训练是否激活 / loss 形态」等位，不再直接 import
    `TrainingConfig` 或调 `registerTrainingBodies`；
  - 训练图 plan/附件/节点体/数据加载由训练子系统通过注册点挂入，核心图编译器只保留通用
    特性目录机制；
  - 训练 shader/生成物/plan 数据随训练目标走（至少随 `KDX_TRAINING` 开关编译/打包）。

## 2. 目标与判据

### 2.1 第一验收：LLM / 人的定位准确度

目录设计服从四条规则：

1. **路径编码归属**：`layer` 回答“这属于哪类依赖层”，`zone` 回答“哪个职责区”，
   `feature` 目录/token 回答“哪个功能切片”；同一特性跨层使用同一 token
   （如 `point_shadow`、`water`、`rtgi`、`vfx`、`cellmap`），跨层 `rg` 能按 token 找齐切片，
   层前缀决定该改哪一块。
2. **禁止兜底目录**：不设 `misc/`、`other/`、`common/` 这类会重新变成垃圾场的 zone；
   每个 zone 的职责在 CMake zone 声明处写一行注释（单一来源，不另开目录百科文档）。
3. **一类改动对应确定入口**：例如“加一个渲染图特性”固定落到
   scene 的 features/plans、frame 的 passes 目录、app 的 render_features 目录、app registry、
   对应数据文件；由 `kdx-render-feature` 更新路由，不靠翻大文件猜。
4. **粒度受控**：层内最多两级（`layer/zone` 或 `layer/zone/feature`）；阶段 1 不重命名模块，
   路径和目录归属先提供检索信号，减少文档指针与 import 一次性改动。

**定位性验收任务**（阶段 1 结束后由主 agent/人目检，不搭小 agent、不量化 `rg` 命中数）：

| 任务示例 | 拆分后应能直接定位到 |
|---|---|
| 改点光阴影 pass 节点体 | frame 的 `passes/` 或 `gi/` 下 point shadow feature 目录 |
| 改点光阴影图编辑计划 | scene 的 `render_graph/features/plans/` 下 point shadows 模块 |
| 改点光阴影 app 装配 | app 的 `render_features/point_shadow/` |
| 改水面场景数据布局 | scene 的 `scene_runtime/water/` |
| 改子系统启动挂点 | app 的 `subsystems/<id>/` + `registry/` |
| 新增/替换渲染特性注册 | app 的 `render_features/<id>/` + `registry/` 固定表 |

通过标准：能从「layer + 症状」直接推导出目标目录，候选文件落在单一 zone / 一组 feature 目录；
不需要先通读 `main_scene.cppm` / `main_scene_world.cppm` 这类组装大文件。

### 2.2 依赖方向与机器判据（先立后施工）

| 判据 | 形态 | 阳性锚点 |
|---|---|---|
| 跨层不逆向 | `rules_layers.py` 现有规则保持 error | 低层临时 import 高层模块必须红 |
| 层内 zone 方向 | CMake 声明每层有序 zone 列表；import 只能同 zone 或更低 zone，否则 `文件:行号 + zone A → zone B` error | 高层 zone 临时 import 低层 zone 必须红；还原回绿 |
| 同层无环 | 对每层模块基名图跑 SCC，任意大小 > 1 的 SCC 报 error（同 zone 也不允许环） | 合成夹具环 / 恢复现有 4 个环之一必须红 |
| 目录 = 清单 = zone | configure 期：文件路径必须落在其登记清单对应层的合法 zone 下；未登记/未知 zone/层目录不符直接 FATAL | 把文件放进伪 zone 或错层目录，configure 必须失败 |
| 注册表完备/重复 | 子系统 manifest id 集合 == app hooks 表集合；pass state 覆盖/重复登记检查；重复 id 当场拒绝 | 删一条 hooks 或复制一条 id，测试必须红 |
| 定位性 | 阶段 1 的定位任务清单 + 主 agent/人目检试定位（不设量化阈值、不搭小 agent） | 找不到 zone 路由或候选集合未收窄 = 返工 |
| import 闭包不退化 | 现有 `import_closure_baseline.json` 棘轮保持；拆分后只准降 | 新表把全部特性模块拉回 runtime 闭包必须超预算报红 |

🔴 规则失效必须出声：清单读不到 / 模块名解析失败 / 扫描面为空 / zone 表缺失 —— 一律 error，
不得把“零警告”读成“方向都合规”。

### 2.3 注册点纪律

所有注册点满足同一条契约：

- **类型化**：登记项是结构体/接口/函数指针描述符，不用字符串猜语义；
- **单一静态表**：一个表和唯一消费点，禁止靠全局构造函数自注册（初始化顺序、重复、隐藏依赖）；
- **顺序显式**：固定生命周期相位，或走现有 `after/before` 拓扑排序；登记表顺序不能悄悄决定行为；
- **缺失/重复响亮失败**：重复 id 当场抛；声明了却没实现、实现了却不在 manifest/catalog，测试报红。

## 3. 目标形状

### 3.1 层内 zone 子目录

- 路径形态：`kdx/<layer>/<zone>/<module>.cppm`；模块名保持全局唯一，阶段 1 不改名。
- `kdx/CMakeLists.txt` 每层声明有序 zone 列表（命名示例：`KDX_BASE_ZONES`），
  zone 路径第一段必须命中；`generated/` 保留现有例外，视为每层的受控叶区。
- 下面的 zone 划分给出**职责归属草案**；精确的 tier 顺序在阶段 0 用实际 import 边数据固化，
  **不凭直觉写死**。

**base**（211 文件，最重，优先切）：

```text
kdx/base/
  core/             纯值、错误、IO、时间、数学基元、坐标/布局契约
  config/           *_config、lua_config/read、manifest、material_wiring、sidecar 合并
  model/            scene_context、scene_visibility、camera、runtime_scene、scene_param_*、overlay_primitives
  input/            input_*、control_dispatch、controller_registry、mode_stack、frame_hooks、game_events
  assets/           gltf_*、asset_cache*、asset_profile*、procedural_*、meshlet_*、texture/image、uv_handedness
  render_math/      rtgi_*、di_*、gtao/ssgi/hi_z math、rt_gt_* math、shadow math、restir_window、taa_jitter…
  physics/          physics*
  vfx/              vfx_*
  upscale_training/ upscale_*、training_*
  audio/            audio_api、audio_config*
  debug/            debug_rpc*、rpc_api、param_*、diagnostics*、blackbox*、profiler、sensitivity_report
```

方向草案：`core → input/config → assets/render_math → model → 领域包（physics/vfx/upscale_training/audio）
→ debug`。注意 `scene_config` 现状依赖 `asset_profile`、`render_math`、`physics_types`，
精确排序以阶段 0 数据与阶段 2 拆环后的结果为准。

**gfx**（100 文件）：

```text
kdx/gfx/
  vk/               kdxvk、VmaRaii、utils、instance/device/swapchain/offscreen/HDR/queue/features/sdl3window
  pipeline/         shader*、state_kit、sampler_library
  resources/        vkresources*、render_target_cache、asset_table、meshlet_geometry
  sync/             offgraph_sync*
  backends/
    shadows/        izb、evssm、hi_z、static_point_shadow、point_evssm
    raytracing/     rt_assembly*、rtgi_bake*、rtgi_emissive/specular/surface/probe*、rt_gt*
    upscale/        fsr_upscaler、mip_gen
    vfx/            vfx_particle_pool
  debug/            gpu_profiler、device_fault
```

方向：`vk ← pipeline/resources/sync/debug ← backends/*`；`vk/` 不得认识具体后端。

**scene**（126 文件）：

```text
kdx/scene/
  render_graph/
    core/           render_graph、contracts、model、builtin、compute、usage、formats、buffers、facts、precheck、runtime_plan…
    features/       render_graph_features*、render_graph_feature_compiler*、plans_*
    assembly/       render_graph_assembly*、editor_service*、editor_validation*
  lua_plan/         lua_graph_plan*、lua_plan_provider
  math/             math_view_catalog、math_recipe_catalog、math_recipe_compiler*
  scene_runtime/    scene_data*、frame_draw_list、render_list*、meshlet_cull_service、meshlet_shadow_args、velocity_oracle、rtgi_tlas_instances
  assets/           environment、env_prefilter*、env_cube_reload、model_importer*、texture_pool、texture_upload*
  physics/          physics_scene*、physics_script*
```

方向：`render_graph/core ← features ← assembly/lua_plan`；`scene_runtime` 消费图契约；
`physics/` 是子系统胶水，放最上层，图核心不得反向 import 它。

**frame**（103 文件）：

```text
kdx/frame/
  ecs/              ecs*、animation_instance、rigid_motion、velocity_motion 等纯帧/数据系统
  renderer/         vkrenderer*、compute_registry、graphics_registry、frame_session*、shader_registry*、graph_rt_spec、vk_indirect_commands*
  passes/           通用与特性 pass 节点体（可再按特性分 water/bloom/ssgi/…）
  gi/               rtgi_denoise*、rtgi_di*、rtgi_realtime*、rtgi_restir*、shadow_blackbox*、point_evssm_shadow*
  upscale/          upscale_own*、training_pass*、fsr_body
  services/         picking*、gpu_cull*、cull_driver*、gpu_canary*、shader_hot_reload*、capture*
  debug/            debug_rpc*、param_pages*
  input/            input_sdl
```

方向：`ecs → renderer → passes/gi/upscale → services/debug`。`renderer` 只依赖注册表接口，
不依赖具体 pass body；`ecs` 不得 import renderer/pass；服务/调试在最上层。

**app**（79 文件）：

```text
kdx/app/
  contracts/        main_contract_*、subsystem_contract
  runtime/          main_impl/startup、scene_host、scene_world、scene、wiring、assets、scene_entities、shell_state、mode、tuning_contexts
  subsystems/
    cellmap/        main_cell_map*、cell_style、placement_catalog
    play/           main_play
    physics/        main_physics
    audio/          main_audio
    playground/     main_playground
  render_features/
    rtgi/ gi/ ao/ ssgi/ hi_z/ di/ shadow/ meshlets/ vfx/ fsr/ material_debug/ …
  registry/         子系统静态注册表、渲染特性/pass 注册表
  shell/            main_wx、wx_*
  entry/            main.cppm、main_entry、入口分发
```

方向：`contracts ← runtime ← subsystems/render_features ← registry ← entry`；
`runtime` 不点名具体子系统或渲染特性；`shell/` 只由 wx 路径/入口接。

### 3.1.1 阶段 0 实测固化的 zone 列表与 tier 顺序

`kdx/CMakeLists.txt` 的七张 `KDX_*_ZONES` 表是 zone 列表与顺序的唯一真相源（下面只是读数摘要）；
tier 从低到高排列，import 只能同 zone 或指向更低 tier。顺序取自阶段 0 实测 import 边的最小违例
排序（见 §8）；阶段 2a 已把 39 条存量越级边全部清零、阶段 2b 清零 4 个同层 SCC（§8），
`zone_baseline.json` 现为空表（无豁免），后续任何越级/环一律 error。

```text
kdxbase（13）:   core, physics, generated, model, config, sim, assets, render_math,
                vfx, upscale_training, audio, debug, input
kdxgfx（8）:    vk_api, generated, vk, resources, sync, pipeline, backends, debug
kdxscene（6）:  render_graph, math, lua_plan, assets, scene_runtime, physics
kdxframe（8）:  services, renderer, gi, passes, upscale, input, ecs, debug
kdxgame（3）:   cellmap, play, project
kdxeditor（5）: protocol, imgui, cellmap, param, wx_ui
kdxapp（7）:    contracts, render_features, runtime, subsystems, registry, shell, entry
```

实测修正与口径：

- **base 新增 `sim` zone**：`sim_config/sim_clock/sim_schedule/sim_hash` 组成确定性时间策略闭环；
  并入 `config` 会造成 core→config 的方向违例，因此独立成 zone。
- **gfx 新增 `vk_api` 底层 zone（阶段 2a）**：`kdxvk` 住最底层，打破 `vk` 与 `generated` 的
  双向依赖（`generated → kdxvk` 与 `vk → generated` 需要 `vk_api < generated < vk`）。
- **`generated` 是受控叶区**：`kdx/generated/`（base 24 + gfx 1 个 `.cppm`）路径不动，zone 表里
  保留 `generated` 名，阶段 1 不迁进 `<zone>/` 目录。
- **game/editor 的层根保持现状**：`kdx/game/mesh_editor/` 是 kdxgame 层根、`kdx/game/editor/` 是
  kdxeditor 层根；zone 路径是 `kdx/game/mesh_editor/<zone>/` 与 `kdx/game/editor/<zone>/`，
  不把两层混进 `kdx/game/<zone>/`。
- **app zone 规则按文件/分区粒度计算**：`main` 是单一模块基名、其 73 个文件分属 7 个 app zone，
  基名合并口径表达不了；因此 SCC 检查吃 `build_module_graph`（基名合并），zone 方向检查吃
  文件/分区单元图（相对导入 `:part` 解析到具体分区）。两者共用同一份层归属解析。
- **阶段 0 实测的 39 条存量越级边与 4 个同层 SCC 已在阶段 2 清零**（逐条归因见 §8）；base 的
  跨 zone 大 SCC 通过把纯值模块下沉 core/config/assets、`applyUnitScale` 迁入 `gltf_material`、
  `kActiveShadowCascades` 迁入 `scene_context` 消解；不再有跨 zone 环/越级边。

### 3.2 注册点 A：子系统生命周期（app）

把现有固定相位挂点抽象为 `SubsystemHooks`：

- 每个子系统在 `kdx/app/subsystems/<id>/` 导出 hooks 描述符；相位对应固定生命周期
  `AfterEntities`、`AfterPhysicsScene`、`BeforeRtgi`、`AfterRtgiBake`、
  `AfterRenderer`、`FrameBoundary`、`precheckScene`、`effectiveEnvSource` 等
  （`AfterAssets` 阶段 3a 实测为全仓无调用点的死挂点，已删除，见 §8）；
- `kdx/app/<registry>/` 中是唯一汇总表；`main:subsystems` 只遍历表、按 `ActiveSubsystems` 分发，
  不再写字符串 `if`；
- id 与配置合法性仍以 `kdx/base/config/subsystem_manifest.cppm` 为唯一真相源；
  增加测试断言 manifest id 集合 == hooks 表集合；
- 首个迁移对象：`cellmap`、`playground`、`training`、`audio`、`physics`、`play`
  （前四个有 manifest 描述符/静态表条目；`physics`/`play` 是场景驱动而非 `subsystems.lua`
  子系统，仅目录归位，见 §8）。

### 3.3 注册点 B：渲染特性 / pass 节点体（scene + frame + app）

沿用现有两条事实，不重造新目录：

- `RgFeatureCatalog` 继续是**图特性意图/依赖/顺序**登记处：`after/before`、`providesPasses`、
  `requiresResidency`、`plan*` 函数；
- `ComputeRegistry` / `GraphicsRegistry` 继续做 **pass state → 节点体**登记表；
- 新增固定阶段描述符（app 或 frame 的静态表）：`featureId` 对应 catalog implementation id，
  提供“登记节点体 / 装配资源与槽位”等窄阶段回调；每个特性在对应 feature 目录拥有自己的
  `register*` / `assemble*` 实现；
- 登记动作从 `main_scene.cppm` 手工调用迁到特性模块 + 注册表驱动；顺序依赖由
  `RgFeatureCatalog` 的 `after/before` 或固定阶段表达，不再靠调用点注释提醒；
- 保留构造期校验（图里有 pass 但注册表无 body 必须 throw）；增加对账测试：
  `providesPasses` / `pass_vocabulary` 的新增 state 必须有 body 注册或显式 plan-only 豁免；
  重复注册拒绝；
- 回调上下文按阶段切成窄接口，不造把整个 `RenderBackEnd` 传给所有特性的大 Context。

### 3.4 注册点 C：帧槽（`frame_hooks`）

保留现有三个具名槽与 `framePhaseOrder` 单一真相源。只有出现第二个真实消费者需要新相位时，
才扩展具名相位和顺序测试；**不做**动态可排序 system 列表。

### 3.5 子系统 shared library 边界（目标形态与约束）

**形态**：构建期链接的 `SHARED` 目标（例：`kdxsub_playground`、`kdxsub_training`），
可执行文件/注册表直接链接它；不是 dlopen 插件，不需要 `extern "C"` 稳定 ABI、版本协商或
函数表。源码仍按 `layer/zone/feature` 目录归属，**不新开跨层 `kdx/<subsystems>/` 源码目录**；
shared library 是 CMake **目标/编译清单**的聚合单位（同 `docs/物理模块化_plan.md` 的
“登记清单 ≠ 编译清单”）。每个模块仍必须在七层清单里恰好登记一次，但只被编译进一个目标；
configure/检查期增加“模块 → 编译目标恰好一份”的对账，防止同一 `.cppm` 被核心库和子系统库
双重编译（`typeinfo`/全局状态/符号重复）。

**契约与依赖方向**：

- 子系统共享库可以向下依赖内核层（`kdxbase` / `kdxgfx` / `kdxscene` / `kdxframe`）及纯契约
  模块；内核层与 `runtime` **不得反向 import 子系统实现模块**，只 import 中性契约与注册表。
- 现在很多共用的值/声明藏在 `main:contract_*` / `main:subsystem_contract` / `main:contract_startup`
  等 `main` 模块分区里；C++ 模块分区不能被另一个 shared library import ⟹ 拆子系统前先把
  这些中性契约提升为独立模块（放 `kdx/base/` 或专门的契约模块，由内核和子系统共同链接），
  这是 shared library 化的硬前置。
- 注册表（`app/<registry>/`）在组合根链接子系统目标并持有其 `SubsystemHooks`/特性描述符；
  构建开关关闭时目标不编译、不进注册表，若 `subsystems.lua` 仍声明该 id，启动/配置期必须
  响亮失败，不静默跳过。

**跨 shared library 的必须审查项**（`AGENTS.md`「唯一要单独过问的是跨 shared library 的
多线程、生命周期与内存归属」的落地清单）：

1. **单一工具链与编译定义**：所有 `.so` 与可执行文件同编译器/同标准/同宏（含 `-fvisibility`
   / GLM 宏 / RTTI / exception 设置）；不承诺跨工具链 ABI 稳定。
2. **类型身份唯一**：跨库传递的实体类型、`entt::registry`/ctx 类型、`std::exception`、
   错误类型必须来自同一个共享契约模块；禁止两边各有一份同名类型。
3. **内存归属**：谁分配谁释放；跨库对象通过契约接口销毁（或统一 deleter 的 `shared_ptr`），
   不跨库裸 `new/delete`；`std::function` 捕获对象的析构必须在创建它的库内发生。
4. **全局单例唯一**：`KDXLogger` / diagnostics / profiler / 各类 registry 只能有一个宿主
   （现状是核心库）；子系统库经参数/契约拿引用，不复制一份同名全局注册表或静态对象。
5. **线程与生命周期**：跨库持有的引用不晚于其宿主析构；若线程跨库回调用契约里明确的
   join/停止协议；保持现有“声明序 = 析构逆序”的生命周期契约。
6. **符号面**：条件允许时默认隐藏导出、只导出模块接口与必要符号；`ldd` / 链接命令行 /
   符号表必须有可复现的验收读数（shared library 化后不再把所有子系统代码编进主可执行文件）。

### 3.6 图编译器独立目标（硬验收，不可豁免）

**拍板来源**：用户 2027-01-02 明确“图编译器一定要拆出来，这个硬验收规范”。

**动因（为什么是硬验收而不是锦上添花）**：图编译器是**会时不时大改、且以后还会越来越重**的
子系统。实测 2026-12-29~2027-01-02 四天的连续提交（`83d2bebb` 训练反向 recipe 收编 /
通用执行节点体、`632b1c09` op adjoint + loss/reduction 声明、`4bd4f5c0`/`9b044c56` GTAO/SSGI
入 mathOps 双源镜像、`cbfdbb93` 数学视图/上采样可微训练规范收口）都在改
`math_recipe_compiler*` / `render_graph*` / `lua_graph_plan*` / 生成物与图 plan 数据。
架构含义：
- 图编译器的**变更面必须留在自己边界内**——改编译核/特性 plan/recipe 不应牵动 `kdxframe`
  执行层、场景资产或 app 装配；因此特性扩展走 §3.3 注册点与数据 plan，而不是在核心执行层
  加分支；
- 拆成独立目标后，大改时能单独编译/单测/替换该目标，主可执行与核心场景层不被反复重编，
  产物隔离与依赖审计也更清楚；
- 契约面保持窄而稳定（图模型/编译产物/注册描述符），内部实现可高速演化；不允许因为“反正
  以后还要改”就把编译器实现重新混进 `kdxscene`/`kdxframe`/app。

**独立什么**：从 `kdxscene`（及其在 `kdxframe`/app 的编译期接线）中拆出图编译器子系统，
成为独立构建/链接目标（建议 `SHARED` 目标 `kdxsub_graph_compiler`，与 §3.5 同一套 shared
library 规则，不要求 C ABI、不做 dlopen）。源码仍按 `layer/zone` 归属（`scene` 内的
`render_graph/` 等 zone），目标只是编译清单聚合；每个模块仍只进一个编译目标。

**范围（阶段 0 用实测 import 边固化文件清单，边界只准收紧不准漏项）**：

阶段 0 实测分类（HEAD `cbfdbb93`，逐个读文件头判定）：

| 分类 | 文件数 | 原始行 | 去注释代码行 | 内容 |
|---|---:|---:|---:|---|
| 编译器严格核心 | 66 | 20,916 | 12,152 | 编译核 20（`render_graph*` 模型/契约/usage/formats/buffers/builtin/compute/facts/precheck/external/attachment_spec/moments/rtslot/slot_compat/runtime_plan/training/upscale_own）、`render_graph_features*` 7、`render_graph_feature_compiler*` 23（含全部 `plans_*`）、`lua_graph_plan*`/`lua_plan_provider` 11、`math_recipe_compiler*` 5 |
| 声明层/输入目录（可共享合同，不按编译器实现算） | 11 | 3,031 | 2,087 | base `math_view`/`math_recipe`（含 `:impl`）4、scene `math_view_catalog*`/`math_recipe_catalog*` 7 |
| render_graph zone 内**非编译器** | 18 | 5,572 | 3,350 | `render_graph_assembly*` 4、`render_graph_editor_service*`/`editor_validation` 5、`render_graph_config*` 2、`dynamic_render_graph*` 2、`gate_lint*` 2、`offgraph_contract*` 2、`vfx_graph_contracts` 1 |

（`render_graph` 主接口的纯类型/契约导出是执行层主要消费面：102 个非编译器源文件一共发出 124 条
指向编译器范围的 import 边，其中 **91 条指向 `render_graph` 主接口**——阶段 3b 必须把「中性
图契约/编译产物类型」与「编译器实现入口」拆开，否则执行层无法从编译器目标解耦。）

**范围清单**：

- **编译核**：`render_graph` 主接口及其纯编译/模型分区（模型、契约常量、usage、
  formats、buffers、facts、precheck、builtin、compute、moments、runtime plan 等编译产物与
  纯值类型；不含运行期图编辑服务/编辑器协议适配）；
- **特性编译器**：`render_graph_features*`（目录/能力/状态解析）+ `render_graph_feature_compiler*`
  （`applyFeaturePlan`、`compileFeatures` 与全部 `plans_*`）；
- **plan 前端**：`lua_graph_plan*`、`lua_plan_provider*`、`math_recipe_compiler*`（以及其纯值
  声明依赖的正确归属）；
- **不属于编译器目标的**：设备资源/管线/执行器/节点体（`kdxframe` 的 renderer/passes/gi 等）、
  场景资产与物理、app 装配；它们只能消费编译产物与中性契约，不得反向 import 编译器实现。
  若出现“编译器要实现某接口”的需求，走 §3.3 的注册点由编译器/特性侧向执行层登记，而不是让
  执行层 import `plans_*`/feature compiler。

**边界要求（硬判据）**：

1. `kdxsub_graph_compiler` 为独立目标（`ldd`/链接命令行可证），其模块不被
   `kdxscene`/`kdxframe`/`kdx` 重复编译进其他目标；模块 → 编译目标唯一性检查纳入 checks。
2. 依赖方向单向：编译器目标可依赖低层契约/纯值模块（`kdxbase`、必要的实现无关契约及
   `kdxvk` 这类编译期类型依赖，阶段 0/3 先清掉对 `vk_swapchain`/`render_target_cache` 等
   运行期对象的硬依赖——有则下沉为中性参数/契约）；`kdxframe` 执行层、`kdxscene` 其余部分与
   app 不 import 特性 plan 实现/feature compiler 实现，只能经中性图契约/注册表消费。
3. `compileFeatures` 的节点体/特性接线走 §3.3 的静态注册点与 `RgFeatureCatalog` 边，不硬编码
   调用各 `plans_*` 或执行层 `register*`；Lua/recipe plan 的装载入口随编译器目标，配置/数据路径
   仍由子系统配置解析提供。
4. 行为与画面不变：默认 `just gates` + 冒烟不退化；图编译器自身测试（feature compiler /
   feature catalog / math recipe / lua plan / render graph）全部链到该目标并通过。

**验收门（缺一即不通过）**：

- `ninja -t commands` / 链接命令行 / `ldd` / 符号表：确认独立 `.so` 存在、主可执行与
  `kdxscene`/`kdxframe` 不再包含编译器实现模块，且无双重编译；
- 静态规则：执行层/`kdxframe`/`kdxscene` 非编译器模块的 import 集合不含
  `render_graph_feature_compiler*` / `plans_*` / `math_recipe_compiler*` / `lua_graph_plan*`
  （契约与编译产物类型除外），阳性锚点（临时加一条反向 import）必须红；
- 删除/损坏编译器 `.so` 或关闭其构建时，构建/启动有响亮失败（不静默回落）；
- 跨库六项审查（§3.5）+ 图相关单测/`just gates` 全绿。

**已实测的边界事实（阶段 0）**：

- 编译器范围（含声明层）→ `kdxframe` / `kdx` app 的 import 边 = **0 条**（层边界已守住）；
  对外只依赖 kdxbase/kdxgfx/kdxscene 的 97 条边（27 个目标文件）；
- 编译器对**运行期对象**的直读面（阶段 2/3b 要切）：`vk_swapchain`（2 条）、
  `render_target_cache`（2 条）、`scene_data`（2 条）、`scene_context`（1 条）、`runtime_config`
  （2 条）、`shadow_config`（7 条）、`param_value`（1 条）、`scene_param_defaults`（1 条）。
  优先切分点 = `render_graph_rtslot`（RT 附件名绑 swapchain/RT cache/scene data 的唯一分区）与
  `render_graph_features_catalog_config`（特性目录吃 RuntimeConfig/ShadowConfig 的唯一分区）。

**施工位置**：阶段 0 固化范围清单与越界边读数；阶段 1/2 将编译器相关文件搬入 scene 的
编译器 zone 并消掉其到运行期对象的依赖；阶段 3b 把执行层对 `plans_*`/`register*` 的耦合改为
注册点/契约，并把 `render_graph` 主接口的「中性契约/编译产物类型」与「编译器实现入口」拆开；
阶段 4c 建立独立 shared library 目标并过上述硬验收门（3b 完成后即可与 4b 并行
推进，不等 training 全部收尾）；阶段 5 文档收口时把
“图编译器独立目标”写入 `docs/架构.md` 与 `docs/编辑器运行时边界与API.md`。

## 4. 分阶段施工

每阶段独立可编译、行为不变，单独 commit；推进时在 §8 记录读数与偏离。

### 阶段 0：先立量具与基线（不改代码移动）

**动作**

1. 在 `tools/checks/rules_layers.py`（或同源新模块）加 zone/SCC 检查骨架与阳性锚点夹具；
   复用 `parse_layer_of_file()` / `build_module_graph()`，不建第二套归属解析。
2. 从 `kdx/CMakeLists.txt` 声明每层 zone 顺序表；用脚本导出当前模块边与候选 zone 的越级边，
   整理出每层精确 zone 列表与 tier 顺序（修正 §3.1 草案）。
3. 记录开工基线：4 个 SCC、跨/同层边数、最大 import 闭包、`just test` / 门禁读数。

**验收**：合成夹具上的反向 import / 同层环必须红、合规必须绿；现有代码先只报告存量违例，
不阻塞（或按层开关）；规则失效出声有实测。

**回滚**：工具改动独立 commit；zone 声明未启用前不影响构建。

### 阶段 1：纯目录搬移 + 定位性验收

**动作**

1. 按层依次搬移：base → gfx → scene → frame → app；每层内先搬文件不改内容，模块名不改。
2. 同步更新 `kdx/CMakeLists.txt` 路径、`docs/架构.md` 目录表和文档中的路径指针；
   跑 `tools/checks` 的 doc pointer / md table 检查。
3. 每层搬完启用该层的目录↔zone configure 检查与 zone 方向规则（存量违例按阶段 2 清零，
   不长期挂豁免名单）。

**验收**：每层搬完可 configure、可 build、`just test` 全绿、无行为/画面变化；
按 §2.1 的定位性任务由主 agent/人目检定位；模块名、import 零改动（机械 diff 可审）。

**回滚**：每层一个纯搬移 commit（`git mv` + 路径表），回滚 = revert 单层 commit。

### 阶段 2：消同层环 + zone 方向转绿

**动作**

1. `scene_config` 五节点环：共享值类型下沉为叶子模块，解析器居上；
2. `render_list ↔ render_list_point_shadow`：抽共享值/状态或合并到一方；
3. `physics_scene ↔ physics_script`：共享契约下沉或经既有 `physics_scene_types`；
4. `ecs ↔ restir_window_tick`：依赖经 ctx/帧钩子注入或契约下沉；
5. 清理剩余 zone 越级边：要么调整归属 zone，要么改依赖方向，不留长期豁免。

**验收**：SCC 规则 0 命中、zone 方向规则 0 命中；`just test` 与默认冒烟无退化；
未超过 import 闭包基线（下降则按流程收账）。

**回滚**：每个环/每条规则独立 commit；不允许把规则降为 warn 后长期保留。

### 阶段 3：注册点整理

**3a 子系统注册点**

- 实现 `SubsystemHooks` 静态表与 manifest 对账测试；迁移 `cellmap`、`playground`、`training`、
  `audio`、`physics`、`play`；`main:subsystems` 退化为遍历；每个子系统迁入
  `subsystems/<id>/` 目录。
- 同步把 `main:subsystem_contract` / `main:contract_startup` 等被外部子系统需要的纯契约
  类型抽成独立模块（不放在 `main` 分区里），为阶段 4 的 shared library 化清障。

**3b 渲染特性 / pass 节点体注册点**

- 建立特性注册描述符与 `registry/` 静态表；把 `main_scene.cppm` 与各 `main_*` 中的
  `register*` 调用迁入对应 `render_features/<id>/` 或 `frame/passes|gi|upscale`；
  顺序依赖改为 `RgFeatureCatalog` 边或固定阶段；保留缺 body 即 throw；
- 增加覆盖/重复对账测试（positive anchor：删一条登记 / 复制一条登记必须红）。

**验收**：行为与画面逐位/现有门禁不退化（`just gates` 与默认冒烟）；注册顺序测试、
缺失/重复测试先有阳性锚点；`main:scene` / `main:scene_world` 行数与 import 数明显下降；
`just coverage` 不因拆分出现结构性漏测。

**回滚**：3a、3b 分开提交；每个子系统/特性迁移独立 commit；回滚 = 恢复旧 `main_*` 调用与表项。

### 阶段 4：子系统 shared library 化（优先 `shader_playground` → `training`）

**4a `shader_playground`（第一试点）**

**动作**

1. 把 `playground_config` 与 `main:playground` 的语义迁成独立模块，并新增 `kdxsub_playground`
   `SHARED` 目标；它导出子系统 hooks 描述符（启动 profile 解析、AfterRenderer 装配、
   shader 热重载允许查询），依赖共享契约 + 必要的低层模块。
2. 从 `main:subsystems` / `main:startup` / `main_scene_world` 移除对 playground 实现分区与
   `shader_playground` 字符串分支的直接引用，改由注册表遍历 hooks；`configs/playground.lua`
   仍由子系统自己的配置解析入口读取。
3. 核实并断开对 `kdxeditor` 的非必要拖带：当前 `main_playground` import `editor_ticket` /
   `editor_camera_pose`；若二者是纯契约，下沉到共享契约层；若确实需要编辑器能力，明确写入
   shared library 的链接面并避免通过静态 `kdxeditor` 拖进 imgui/wx。
4. CMake 输出 `.so` 并验证主可执行文件的链接与运行期搜索路径；测试仍链到同一个目标。
5. 更新 `docs/架构.md` 的 `shader_playground` 说明与 `docs/编辑器运行时边界与API.md` §1.2
   的“一起编译”口径为「一起构建、同工具链；shared library 是构建边界不是 C ABI 插件边界，
   运行期 dlopen 仍需单独审查」。

**验收**：`just gates` + 默认冒烟通过；`ldd`/链接命令行证明 `kdxsub_playground` 独立存在且
主可执行文件不重复编译其模块；`shader_playground` 未声明时零挂载行为不变；
去掉/损坏该 `.so` 的构建或启动有响亮失败；跨库所有权/线程检查清单逐项通过。

**回滚**：子系统模块与 CMake 目标改动独立 commit；回滚 = 恢复 `main:playground` 分区 +
从核心目标移除 `kdxsub_playground`。

**4b `training`（第二试点，大改）**

**动作**

1. 前置契约拆分：把 `TrainingConfig` / 训练解析与图能力位从 `runtime_config` 和
   `render_graph_features` 的硬编码字段下沉到训练契约 + 子系统能力/配置查询钩子；
   `main_startup` 不再直接 `loadTrainingConfigForSelection` 并写 `StartupConfigs.training`，
   而是经 `SubsystemHooks` 读取并注入不透明配置；核心图装配通过能力位/钩子问训练状态，
   不直接 import `TrainingConfig` 或 `training_pass`。
2. 用阶段 3b 注册点迁入训练图 plan/附件、反向节点体、`math_view_catalog` /
   `math_recipe_catalog` 扩展、GT 数据加载与 host 优化器；从 `main_fsr_node` 的
   `registerFsrBody` 摘出训练专属注册逻辑。
3. 新增 `kdxsub_training` `SHARED` 目标（默认开发构建 ON，提供 `KDX_TRAINING` 构建开关；
   关闭时训练模块、shader、生成物、plan 数据、测试均不进产物）；训练 shader/生成物/数据
   随目标打包或挂到可选构建清单。
4. 增加阳性锚点：开启时训练图/单测/梯度检查全过；关闭时 `ldd`/产物中无训练库与训练符号，
   声明 `training` 的启动响亮失败；只有训练库编译该批模块（核心目标无重复编译）。

**验收**：开发默认构建 `just gates` 全绿；训练专用单测与 `tools/training_*` 检查保持通过；
关闭开关的构建能编译、默认场景冒烟无训练产物；核心层不再 import 训练实现模块或直接
读 `TrainingConfig`；跨库所有权/线程/单例审查过清单。

**回滚**：先以“契约/注册点归零”为可独立回滚的一步，再迁移模块到目标；4a 与 4b 分开提交，
每一步可 revert 单 commit。

**4c 图编译器独立共享库（硬验收，不可豁免）**

**动作**

1. 按 §3.6 固化范围清单（阶段 0 已出实测边界），先在阶段 2/3b 清理图编译器到运行期对象
   （如 `vk_swapchain` / `render_target_cache`）与执行层 `plans_*`/`register*` 的反向耦合；
2. 建立 `kdxsub_graph_compiler` `SHARED` 目标，把 §3.6 范围模块从 `kdxscene` 编译清单迁入
   （每模块只编译进一个目标），`kdxscene`/`kdxframe`/app 通过链接与中性契约/注册表消费；
3. 加静态检查与阳性锚点：执行层/非编译器模块 import 编译器实现必须红；模块→目标唯一性对账；
4. 跑通 §3.6 验收门（`ldd`/链接命令行/符号表、删除/缺失 `.so` 响亮失败、图相关测试与
   `just gates` 全绿）并把读数写入 §8。

**回滚**：独立 commit；回滚 = 恢复 `kdxscene` 编译清单并移除 `kdxsub_graph_compiler` 目标
及其链接，静态规则随之回退（不允许保留了 `.so` 却把范围缩回旧状态的“假拆”）。

### 阶段 5：其余可选构建边界与文档收口

**动作**

1. 只在确有需求时把其他 zone/子系统提升为可选编译清单/独立目标：`KDX_PHYSICS=OFF`、
   wx 外壳；沿用 `docs/物理模块化_plan.md` 的“登记清单 ≠ 编译清单”形态。
2. 更新 `docs/架构.md` 的目录/zone 路由表与 `kdx/CMakeLists.txt` 注释；
   更新 `kdx-render-feature` / `kdx-new-module` skill 的“新文件该放哪”入口。
3. 架构级重构完结时不删文档，按 `kdx-doc-placement` 收敛为
   `docs/引擎分层细化_*规范.md` 或保留必要时重开条件（更名时创建新文件并修全仓指针）。

**验收**：文档指针检查全绿；新加的硬规则在 checks 里而非 AGENTS 堆条目；
若完成更名/收敛，全仓指针同步更新。

**回滚**：构建开关逐项独立；文档更名按“先补目的地、再修指针”顺序，单 commit 回滚。

## 5. 验收总表

| # | 判据 | 验证方式 |
|---|---|---|
| 1 | 层内目录与 CMake 清单/zone 一致 | configure 期 FATAL 检查 |
| 2 | 层内无逆向 zone 依赖 | `rules_layers` zone 规则 error + 阳性锚点 |
| 3 | 同层无循环依赖（SCC 0） | `rules_layers` SCC 规则 + 合成/存量环阳性锚点 |
| 4 | 跨层依赖仍不逆向 | 现有 `lib_layering_checks` |
| 5 | 渲染闭包边界不退化 | 现有 `render_closure_checks` |
| 6 | import 闭包预算不超基线 | `import_closure_baseline.json` 棘轮 |
| 7 | 子系统注册表完备/无重复 | 测试：manifest id 集合 == hooks 表；重复 id 拒绝 |
| 8 | 渲染特性/pass 注册覆盖 `providesPasses` | 对账测试 + 构造期缺 body throw；删/复制登记必须红 |
| 9 | 定位性提升 | §2.1 任务清单由主 agent/人目检（不量化命中数） |
| 10 | 行为/画面不退化 | `just gates`（含 build/test/tools-check/checks --strict/rtgi-gate-on/velocity-check）+ 默认冒烟 |
| 11 | 子系统共享库独立且不重复编译 | `ldd` / 链接命令行 / 符号表 + 模块→编译目标唯一性检查 |
| 12 | 核心层不 import/链接子系统实现 | 分层/注册表检查 + `rules_layers` 新规则；只允许契约与注册表引用 |
| 13 | 子系统关闭/缺失响亮失败 | configure/构建开关关掉后声明该子系统的启动必须报错；打开时训练/playground 单测全过 |
| 14 | 跨 shared library 生命周期/所有权/线程合规 | §3.5 六项审查清单逐项记录，跨库对象/单例/回调有新测试或实测证据 |
| 15 | **图编译器独立目标（硬验收，不可豁免）** | §3.6 验收门：独立 `.so` 且无双重编译、执行层不 import 编译器实现（阳性锚点红）、缺失/损坏响亮失败、图相关测试与 `just gates` 全绿 |

## 6. 风险与代价

- **机械搬移面大**：664 个文件路径变化；缓解 = 每层独立纯搬移 commit，模块名不改，
  路径/文档指针同步更新，先跑 doc pointer 检查；可回滚单层。
- **文档指针与工具引用**：路径移动会触发 `doc_pointer_checks`、CMake 清单、
  skill 中的路径模式；在每层搬移 commit 里一并处理，不在后续阶段补债。
- **注册表把闭包拉回来**：若 `runtime` 直接 import 汇总所有特性的 `registry`，
  传递 import 闭包会重新变大；缓解 = 由 entry/装配层导入 registry 后注入 runtime，
  或按生命周期切多张小注册表，并用闭包棘轮量出来。
- **目录过度碎片化**：太多小 zone/过深层级反而让路径更难猜；控制在 5~10 个 zone/重层、
  最多两级，沿真实依赖缝与定位需求切，不按行数机械切。
- **zone 顺序僵化**：新增跨域依赖时可能要调整 zone 顺序；缓解 = 同 zone 内允许无环依赖，
  zone 表改动显式 review，规则本身不设“历史豁免名单”。
- **注册表漂移**：手工静态表可能漏登记；用 manifest/catalog 集合相等测试 + 重复拒绝 +
  构造期缺 body throw 兜底，不让“少一条”静默通过。
- **shared library 跨边界风险**：同工具链 C++ 模块可跨 `.so`，但符号可见性、重复全局单例、
  `typeinfo`/entt ctx 类型身份、跨库 `new/delete`、回调析构归属、异常跨库与线程 join 都可能
  静默出错；缓解 = §3.5 六项审查清单 + 契约模块下沉 + 阳性锚点（缺 `.so` / 重复编译 /
  关闭开关），不为“能链接”牺牲所有权清晰。
- **拆 subsystem 与核心契约纠缠**：`main:*` 分区类型目前不可被外部 `.so` import，且
  training 有约 67 处核心泄漏引用；缓解 = 严格按阶段顺序（3a/3b 注册点与契约先行），
  不允许直接“先建 `kdxsub_*` 再把模块塞进去”。

## 7. 待阶段 0 实测固化（不阻塞开工）

1. ~~每层 zone 的精确列表与 tier 顺序~~ → **已固化**（阶段 0，见 §3.1.1 与
   `kdx/CMakeLists.txt` 的 `KDX_*_ZONES`）；残留 39 条存量越级边是阶段 2 拆环目标。
2. 同层规则的严格度：已定「有序 tier + 同 zone 无环」；zone 方向按文件/分区粒度（app 的 `main`
   分区跨 zone），SCC 按主模块基名粒度。阶段 2 已清零全部存量（4 个 SCC + 39 条越级边），
   `zone_baseline.json` 为空表、无豁免；后续新增环/越级一律 error，不再退回基线放行。
3. `shader_playground` / `training` 拆出后的契约模块命名与放置：合同类型统一放 `kdxbase`
   共享契约区还是独立 `kdx_*_contract` 模块；以「都能被内核与 `.so` 同时 import，且只有
   一份类型定义」为准，阶段 4 前定稿。
4. 是否进一步做**运行期 dlopen**：默认只做构建期链接 `.so`（本计划阶段 4）；若产品要求
   不发版即可插拔工具，再单独立项评估入口握手/版本/加载前配置/所有权，不把 dlopen 偷偷
   混进 shared library 化。
5. `KDX_TRAINING` 的默认档：建议开发构建默认 ON（保持现有门禁与训练脚本行为）、提供 OFF
   构建验证产物隔离；正式发布的默认档在阶段 4b 前拍板。
6. ~~`import_closure_baseline.json` 已过期~~ → **已按收账流程重建**（2027-01-02，阶段 0）：
   基线从 600 单元 / total 21412 收紧为 664 单元 / total 22982（108 个存量下降值同步收紧、
   64 个新单元入表；0 个上升、超预算 0、最大闭包 205 = `main_scene_world`）。

## 8. 执行记录

### 阶段 0（2027-01-02，HEAD `cbfdbb93`）

**实测基线（阶段 0 脚本读数，完整临时报告未入库；关键数字已固化在下面）**：

- 七层清单：664 个 `.cppm`、336 个模块基名，解析失败 0；分层文件数 211/100/126/103/23/22/79，
  原始行数 58,394/37,278/40,639/30,704/7,905/8,066/20,619。
- import 边（主模块基名合并口径）：内部边 1,735 = 同层 616 + 跨层 1,119，跨层逆向 0；
  按文件/分区口径：内部边 3,838（同层 1,575 / 跨层 2,263），外部叶 import 1,427。
- 同层 SCC 共 4 个（与计划一致，均落在单一候选 zone）：
  - base：`scene_config, scene_config_entity, scene_config_profile,
    scene_config_profile_parse, scene_config_styles`（9 条环内边，核心边住 `scene_config_impl`）；
  - scene：`physics_scene ↔ physics_script`；
  - scene：`render_list ↔ render_list_point_shadow`；
  - frame：`ecs ↔ restir_window_tick`。
- import 闭包：基线文件过期（600 单元 / total 21,412）；现算 664 单元 / total 22,982 / 最大闭包
  205（`kdx/app/runtime/main_scene_world.cppm`）/ 超预算 0；64 个新单元不在基线（最大 60 =
  `kdx/frame/upscale/upscale_own_setup.cppm`），108 个存量下降、0 上升。
- fan-in 前列：`vkerror` 94、`kdxvk` 91、`vk_device` 62、`vk_resources` 58、`render_graph` 54、
  `file_io` 41、`shader` 39、`VmaRaii` 34、`scene_context` 33、`lua_config` 31。

**zone 分析**：候选映射覆盖 664/664 文件，无 `misc/other/common` 兜底；有序 zone 表与 39 条
存量越级边、跨 zone SCC 明细见 §3.1.1 与 `tools/checks/zone_baseline.json`（阶段 0 实测矩阵
与逐条 文件:行号读数已固化在基线签名与 §8）。阶段 0 只固化基线与规则，不移动任何源码。

**阶段 0 工具落地（2027-01-02）**：

- `kdx/CMakeLists.txt`：声明七层有序 zone 表（49 zone，含职责注释）+ zone 表自身校验
  （非空/无重复/无 `misc|other|common`）；目录↔zone configure 闸门留给阶段 1 随搬移启用。
- `tools/checks/rules_zones.py`：`parse_zone_tables` / `parse_layer_roots`（层根来自
  `KDX_DIR_LIST_PAIRS`，不建第二份目录真相源）/ `resolve_file_zone` / 文件粒度 zone 方向扫描 /
  基名同层 SCC / `zone_scope_checks` 阳性阴性锚点；`tools/checks/config.py` 增
  `LIB_LAYER_ZONE_VARS` / `ZONE_BASELINE_FILE` / `ZONE_FORBIDDEN_NAMES`。
- `tools/checks/zone_baseline.json`：4 个 known SCC + 39 条 known zone violation 签名；
  `tools/checks/main.py` 接入三条规则并打印
  `[style-check] 层内 zone/SCC 对账: zone 表 7 层/49 zone / 已迁移 0/664 文件 /
  同层 SCC 4 个（基线 4，新增 0）/ 跨 zone 越级 0 条（基线 39 条，未迁移阶段不激活）`。
- 自检读数：`zone_scope_checks()` 0 条（合成夹具反向 import / 同层环 / 缺表/空表/重复/兜底名 /
  未知目录 / 新越级 / 基线陈旧均会红，合规/基线条目/扁平态绿；变异关闭 zone 越级判据后锚点报
  2 条失效、关闭 SCC 基线放行报 1 条失效，恢复后 0）；`layer_zone_checks()` /
  `layer_scc_checks()` / 分层/闭包规则均 0 条；
  `python3 tools/checks/main.py --build-dir build --only style --strict` → rc=0 / 0 警告
  （缓存命中 638、解析 0、失败 0）；`--only doc --strict` → rc=0 / 0 警告；
  `just test` → rc=0，两轮一致 2728 用例 / 455625 断言（skipped 87）。
- import 闭包基线已收账：`--update-import-closure-baseline` 重写为 664 单元 / total 22982
  （原 600 / 21412），重跑 `--only style --strict` 仍 rc=0、超预算 0。
- 阶段 1 预演：把阶段 0 候选 zone 映射离线喂 `_zone_direction_scan` →
  观测 39 条越级边全部命中 `known_zone_violations`、new=0 / stale=0，说明阶段 1 按该映射搬进
  `<zone>/` 后存量棘轮可直接接住（无需临时改基线）。
- 已知待收账：阶段 1 搬移后由 `zone_baseline.json` 棘轮接住 39 条存量越级边与 4 个 SCC，
  阶段 2 清零并删除基线；阶段 1 的目录↔zone configure FATAL 随每层搬移启用。

### 阶段 1（2027-01-02，纯目录搬移 + 路径同步）

**搬移**：639 个非 generated `.cppm` 按阶段 0 zone 映射搬入 `kdx/<layer>/<zone>/<basename>`
（game/editor 层根保持 `kdx/game/mesh_editor/`、`kdx/game/editor/`；25 个 `kdx/generated/` 不动）；
搬后层根下无扁平 `.cppm`、磁盘共 664 个无丢失；`kdx/CMakeLists.txt` 七份清单 664 条路径逐项
更新（0 缺失/0 重复），新增 `KDX_DIR_ZONE_PAIRS` 与 configure 期目录↔zone FATAL 闸门
（`<zone>/<feature>/<file>` 允许；`generated/` 豁免）。发现并修正 `.gitignore` 的 `[Dd]ebug/`
规则会把 `base/debug`、`frame/debug`、`gfx/debug` 三个 zone 吞掉（加 `!kdx/*/debug/`，36 个文件
重新可见）。

**路径同步（机械替换，无模块/import 语义改动）**：

- 旧 `kdx/<layer>/...` 模块路径串全局替换 1588 处（227 个非搬移/已移文本文件 + `review/nrd_math`
  2 个文件），覆盖 docs、skills、tools、tests、configs、源码注释与 shader 注释；
- 以路径为键的基线 JSON 同步：`import_closure_baseline.json`（664 键）、
  `doc_pointer_baseline.json`、`ecs_global_baseline.json`、`generated_init_baseline.json`、
  `raw_vulkan_baseline.json`（键重映射后值逐项不变；`zone_baseline.json` 用 basename 不改）；
- 非完整路径修正：`tools/checks/restir_spec_checks.py` 的 `IMPL_EXTRA` 正则改为新
  `kdx/base/config/runtime_config*.cppm`；12 个测试文件的源树相对路径 71 处 + 3 个 `gfxDir`
  常量同步；`docs/架构.md` §2 加 zone 目录说明；
- 机械性验证：639 个搬移文件的模块声明 + import 集合与 HEAD 639/639 不变；反向替换可逐字节
  还原 HEAD 原文件 639/639；非搬移被替换文件反向替换还原失败 0。
- shader 注释路径变化触发 `just reflect` rc=0，更新 `kdx/generated/reflection_manifest.txt`
  的源码哈希与 `kdx/generated/math_ops.json` 的 `mirrorModule` 路径（仅路径/哈希，无数值变化）。

**验证读数**：

- Python 直调：`zone_scope_checks()` / `layer_zone_checks()` / `layer_scc_checks()` 均 0 条；
  readout = `zone 表 7 层/49 zone / 已迁移 639/664 文件 / 同层 SCC 4 个（基线 4，新增 0）/
  跨 zone 越级 0 条（基线 39 条，存量 39，已激活）`；`_zone_direction_scan` 观测
  observed=39 / known=39 / new=0 / stale=0（阶段 1 映射与 zone 基线严丝合缝）。
- `python3 -B tools/checks/main.py --build-dir build --only style --strict` → rc=0 /
  0 警告（缓存命中 638、解析 0；热缓存耗时实测 12s）。
- `python3 -B tools/checks/main.py --only doc --strict` → rc=0 / 0 警告（热缓存 <1s）。
- `cmake -B build` → rc=0（2.9s，新目录↔zone 闸门启用）。
- 目录↔zone 闸门阳性锚点：临时把 `gfx/sync/offgraph_sync_edges.cppm` 挪到 `gfx/pseudo_zone/`
  并改 CMake 条目 → `cmake -B build` rc=1，FATAL 点名 `未知 zone 'pseudo_zone'`；还原后
  `cmake -B build` rc=0。
- `just test` → rc=0，两轮一致 2728 用例 / 455625 断言（87 skipped，与阶段 0 一致）。
- `just build`（增量补建 app/检查目标）→ rc=0，21s；style/doc 均 0 警告。
- 阶段 1 定位性目检待主 agent 按 §2.1 任务清单执行（不量化）。

**偏离/说明**：主 agent 后置回填 §8 与状态文字；搬移期间对 `docs/引擎分层细化_plan.md` 自身
的 13 处旧路径串做了机械替换（否则 doc_pointer/风格检查必然悬空）；工作树尚未提交，按层/阶段
的 commit 拆分待提交时整理（639 个搬移可一并对 rename 检测）。

### 阶段 2（2027-01-02：39 条越级边清零 + 4 个同层 SCC 清零）

**2a 跨 zone 越级清零（39 → 0，不改 SCC）**：

- 搬移 36 个 `.cppm`：base→core 13（`env_sh`/`image_codec` 含 impl、`gltf_material`、
  `input_types`、`control_dispatch` 含 impl、`param_value`、`math_view` 含 impl、`math_recipe`
  含 impl）；base→config 2（`scene_param_mirror`、`asset_profile_scene`）；base→assets 1
  （`physics_presets`）；gfx：`kdxvk`→新底层 `vk_api`、`device_fault` 含 impl→`vk`、
  `mip_gen` 含 impl→`pipeline`；frame→renderer 12（`capture_sink`×3、`cull_driver`×2、
  `shader_hot_reload`×2、`izb_service`、`shadow_blackbox`×2、`point_evssm_shadow`×2）；
  game `vfx_preview`→play；app `main_rpc`/`main_audio`→runtime。
- 依赖拆接：`applyUnitScale` 从 `asset_profile` 迁入 `gltf_material`（`asset_profile` re-export
  保持调用点与 tests 零改动；`scene_config_impl` 已直连 `gltf_material`）；`kActiveShadowCascades`
  从 `scene_data` 迁入 `scene_context`（附完整实测依据注释；消掉 scene 3 条）。
- gfx zone 表改为 8 个（`vk_api → generated → vk → resources → sync → pipeline → backends → debug`），
  总 zone 数 49→50；路径/基线键/测试源树路径同步（23 个文本文件 77 处 + 4 个测试相对路径）。
- `zone_baseline.json` 的 `known_zone_violations` 置 `[]`（SCC 4 条保留待 2b）；
  `layer_zone_checks()` 0 / observed=0 / new=0 / stale=0。
- `just reflect` 更新 `reflection_manifest.txt`（仅注释路径哈希变化）；`cmake -B build` rc=0；
  style/doc strict rc=0；`just test` rc=0（2728 / 455625；2b 前）。

**2b 同层 SCC 清零（4 → 0）**：

- 环 1 base `scene_config` 五节点环：新增叶子模块
  `kdx/base/config/scene_config_types.cppm`（9 枚纯值类型自 `scene_config.cppm` 原样搬出），
  `scene_config.cppm` `export import scene_config_types;` 保持消费者零改动；4 个解析/样式模块
  改依赖 types；`scene_config_styles` 补 `import scene_render_config;`。
- 环 2 scene `physics_scene ↔ physics_script`：新增叶子模块
  `kdx/scene/physics/physics_kernels.cppm`（三个批量 kernel + 包装从 `physics_scene_impl` /
  `physics_scene` 原样搬出）；`physics_scene` `export import physics_kernels;`，
  `physics_script_impl` 改 import kernels。
- 环 3 scene `render_list ↔ render_list_point_shadow`：`ShadowCandidate` 契约原样迁入
  `render_list_point_shadow.cppm`；`render_list.cppm` 改为 `export import render_list_point_shadow;`
  再导出（既有调用点/tests 零改动），point_shadow 删 `import render_list;`。
- 环 4 frame `ecs ↔ restir_window_tick`：`updateRestirWindowLive` 末尾加 `glm::uvec2 renderExtent`
  入参，`restir_window_tick` 删 `import ecs;`；`ecs_impl` 调用点先取 `RenderExtent` 再传参
  （保留测试源码绊线子串 `updateRestirWindowLive(rg, ft.frameId`）。
- 补回 `kActiveShadowCascades` 被 2a 删除的实测依据注释（GPU 时间/4 级拍板/分离理由），并注明
  render_graph 侧经 `scene_context` 的依赖列为阶段 4c 图编译器边界收敛项。
- `zone_baseline.json` 清为 `known_sccs: {}` / `known_zone_violations: []`（空表无豁免）；
  `tools/checks/config.py` 无需路径常量改动（零现有文件搬移，仅新增两文件登记）。

**读数与收账**：

- 规则直调：`zone_scope_checks()` / `layer_zone_checks()` / `layer_scc_checks()` 均 0 条；
  readout = `zone 表 7 层/50 zone / 已迁移 641/666 文件 / 同层 SCC 0 个（基线 0，新增 0）/
  跨 zone 越级 0 条（基线 0 条，存量 0，已激活）`。
- 阳性锚点：临时给 `physics_script_impl.cppm` 加回 `import physics_scene;` →
  `layer_scc_checks()` 报 1 条 `层内 SCC 环 {physics_scene, physics_script}` error；还原后回绿。
- import 闭包收账：666 单元 / total **22982 → 22972（−10）**；新叶子闭包
  `scene_config_types=16`、`physics_kernels=18`；58 个存量单元上升（46 个 +1、8 个 +2、
  4 个 +3，全部来自新叶子入闭包与 `render_list` 再导出 `point_shadow` 的结构性传递），
  11 个单元下降（最大 `restir_window_tick` 99→15、`render_list_point_shadow` 71→61）；
  最大闭包 206、超预算 0。按官方收账命令重写基线并逐单元归因（见工装日志）。
- `just build` rc=0、`just build-tools` rc=0；`--only style --strict` rc=0（640 `.cppm` 缓存命中
  640）；`--only doc --strict` rc=0（7676 声明）；`cmake -B build` rc=0。
- `just test` rc=0：**2728 用例 / 455655 断言**（+30 = `test_render_mode` 递归源码护栏对新增
  2 个 `.cppm` 各跑 15 条固定 CHECK；用例数/跳过数 87 不变，两轮一致）。
- 说明：`ShadowCandidate` 采用「合并到 point_shadow + render_list 再导出」方案，因此
  `render_list` 闭包 69→71、其部分上层消费者 +2；总体 total 仍净降 10。基线文件现为空表，
  后续任何同层环/越级直接 error。

**偏离/备注**：2b 未改 `docs/引擎分层细化_plan.md`（本节由主 agent 回填）；工作树待主 agent
审阅后与 2a 一并提交。

### 阶段 3a（2027-01-02：静态子系统注册点 + 契约下沉 + 子系统目录归位）

**契约独立模块（全部新单元闭包 ≤60）**：

- `kdx/base/config/config_path.cppm`（closure 2）：`configDir()` / `configPath` 自 `main:startup`
  原样搬出（`KDX_CONFIG_DIR` 覆盖逻辑逐字不变）；`main:contract_common` 改
  `export import config_path;` 保消费者零改动。
- `kdx/base/config/subsystem_identity.cppm`（closure 2）：`ActiveSubsystems` /
  `StartupProfileSelection` / `StartupProfileState` 自 `main:subsystem_contract` 下沉；
  **偏离**：两个 profile 函数声明（`resolveSubsystemStartupProfile` /
  `subsystemShaderHotReloadAllowed`）因 C++20 模块归属规则（声明与定义须同属模块 main，
  跨模块实测 clang 报错）留在 `main:subsystem_contract` 兼容 shim。
- `kdx/base/audio/audio_mount.cppm`（closure 8）：`AudioMountRequest{config, nullOutput}`，
  供 runtime 向 audio 子系统传生命周期输入（runtime 不再 import `:audio`）。
- `kdx/app/contracts/subsystem_camera_contract.cppm`（closure 18）：`CameraPoseTicketOwner` /
  `FollowCameraState` 自 `main:contract_startup` 原样搬出；contract_startup 再导出。
- `kdx/app/contracts/subsystem_hooks.cppm`（closure 59）：`SubsystemHooks` 全函数指针窄描述符
  （`id` + 11 个相位/查询回调，无 `std::function`、无全局构造自注册）。`afterRenderer` 收窄为
  `void(*)(entt::registry&)`（现有 playground/training 都不消费 Renderer/ShaderRegistry），
  避免契约拖入 `shader_registry`/`vk_renderer`。
- **`AfterAssets` 死挂点删除（偏离）**：全仓实测 `wireSubsystemsAfterAssets` 无任何调用点；
  按行为不变原则删除声明/定义/表字段并同步 docs/CMake/源码注释；
  `buildPlacementCatalogFromSidecars` 本体与测试保留但当前无接线，记为后续单独接线（需 A/B
  画面锚）。同时避免把 `UploadedAssets` 拖进 `subsystem_hooks` 使新单元闭包超 60。
- `subsystem_manifest.cppm` 新增纯函数 `validateSubsystemHookIds`（重复/未知/缺失逐条点名）。

**子系统描述符 / registry 退化**：

- 新增 `kdx/app/subsystems/training/subsystem_training.cppm`（`main:training`，closure 60）：
  `trainingSubsystemHooks()`（旧训练日志逐字保留；`trainingActive` / `trainingTemporalLoss`
  读 `TrainingConfig` ctx）；`main:subsystems` 删 `runtime_config`/`kdxlogger` 与旧
  `wireTrainingSubsystem`。
- `main_cell_map.cppm` 导出 `cellMapSubsystemHooks()`（afterEntities/afterPhysicsScene/
  beforeRtgi/afterRtgiBake/frameBoundary/precheckScene/effectiveEnvSource 纯转发）；
  `subsystem_playground.cppm`（阶段 4a 前为 main:playground 分区文件）导出 `playgroundSubsystemHooks()`
  （startupProfile 文案/路径拼接逐字
  等价旧实现 + afterRenderer）；`main_audio.cppm` 导出 `audioSubsystemHooks()`
  （FrameBoundary 读 `AudioMountRequest` 调 `wireAudio`）。
- `main:playground` / `main:cell_map_camera` / `main:cell_style` / `main:play` 改直连独立契约
  （`subsystem_identity` / `subsystem_camera_contract` / `config_path`），不再从 main 分区取类型。
- `main:subsystems` 唯一静态表 `kHooks[]` 表序 = cellmap → playground → training → audio
  （FrameBoundary 保证 cellmap 的 play 钩子先于 audio；AfterRenderer 两消费者无 ctx 交集）；
  所有相位改为「遍历表 × `ActiveSubsystems::contains` × 回调非空」；训练能力位按表回调；
  resolve profile 先 `validateSubsystemHookIds` 对账再按表调 `startupProfile`。
- **额外拆分**：`main_cell_map.cppm` 加描述符后 538/500 代码行，按职责拆出
  `kdx/app/subsystems/cellmap/main_cell_map_doc.cppm`（closure 14：doc 读取/解析/换场预检，
  行为逐字保留）。

**目录归位与运行时接线**：

- 搬移：cellmap 7 件 + 新 doc 1 件 → `app/subsystems/cellmap/`；play/physics/playground 各 1 →
  对应 `<id>/`；audio 自 `app/runtime/` → `app/subsystems/audio/`；training 新建。`main:*`
  模块名保持不变，分区 importer 零改动。
- `main_scene_world`：删 `import :audio` / `audio_config` / 直调 `wireAudio`；在
  `wireStartupContexts` emplace `AudioMountRequest{configs.audio, configs.runtime.headless}`；
  `wireFrameBoundaryServices` 删 audio 形参；音频由 FrameBoundary 表中 cellmap 之后的 audio
  回调挂载（同帧玩法事件→音频顺序不变）。
- **说明**：`physics` / `play` 不是 manifest 子系统（分别 scene.lua 驱动、cellmap 内部调用），
  只迁目录不造伪 descriptor；manifest ↔ hooks 表对账覆盖四个子系统。

**测试与读数**：

- 新增 `tests/test_subsystem_hooks.cppm`（源码树扫描 `kSupported[]` id ↔
  `app/subsystems/**/*.cppm` `.id = "..."` 集合 + `kHooks[]` 恰好 4 个不重复 `*SubsystemHooks()`
  调用且各有 export 定义；合成源码正反阳性锚点）；`tests/test_subsystem_manifest.cppm` 增
  `validateSubsystemHookIds` 合法/空/重复/缺失/未知用例与 M13 红线。
- `cmake -B build` rc=0；`just build` rc=0；`--only style --strict` rc=0 / 0 警告
  （647 `.cppm` 缓存命中；673 单元 / 3868 边 / 最大闭包 203 / 超预算 0；zone 7 层/50 zone、
  已迁移 648/673、SCC 0、越级 0、子系统边界命中 0 / 主路径 6/6）。
- `--only doc --strict` rc=0 / 0 警告（7695 声明）。
- `just test` rc=0（两轮一致）：**2735 用例 / 455831 断言**（87 skipped，0 失败）。
  +7 用例来自 manifest/hooks 新用例；+176 断言 = 7 个新 `.cppm` × `test_render_mode` 15 条
  = +105，加新用例断言 +71。既有用例/断言未改。
- 闭包收账：666 单元 / total 22972 → **673 单元 / total 23190（+218）**；
  新模块 `config_path=2`/`subsystem_identity=2`/`audio_mount=8`/`subsystem_camera_contract=18`/
  `subsystem_hooks=59`/`main:training=60`/`main:cell_map_doc=14`。同路径上升 30 个（+1~+3，
  全部为契约模块/`subsystem_hooks` 入闭包或 shim 传递），下降 3 个（`main_contract_subsystems`
  110→96、`main_scene_host` 138→129、`main_scene_world` 206→203）；搬迁文件对比旧同源：
  `main_cell_map_camera` 49→20（−29 直连契约）、`main_playground` 58→75（+17 hooks）、
  `main_audio` 25→70（+45 hooks）、`main_cell_map` 151→156（+5）等；无无解释上升。
- 变异阳性锚点：临时删 `kHooks[]` 的 `audioSubsystemHooks(),` → `test_subsystem_hooks` 红
  （`REQUIRE(3 == 4)`）；改 `subsystem_training.cppm` `.id = "training"` → `"bogus"` → 集合对账红；
  还原后均绿、无残留。
- 工作树已在审阅后提交（3a 单 commit）；`zone_baseline.json` 保持空表未动。

**偏离/备注**：删除死挂点 `AfterAssets`；`afterRenderer` 回调签名收窄；两个 profile 函数声明
留在 `main:subsystem_contract`（C++20 模块归属）；新增 `main_cell_map_doc` 守 500 行红线；
`physics`/`play` 仅目录归位无 descriptor。下一阶段 3b 按调研边界先做覆盖对账量具与 P3c 节点体
登记表（water/bloom/rtgi/di_chain/fsr 的局部产物链表驱动推迟到 4b/4c 前）。

### 阶段 3b（2027-01-02：渲染特性/pass 节点体静态注册点 + 覆盖对账）

**设计选择（复用现有文件守闭包预算）**：

- 新增纯数据模块 `kdx/base/core/render_feature_body_map.cppm`（closure **2**，≤60）：
  `kHookedRenderFeatureIds`（9 项：`shadow.evssm`/`shadow.izb`/`point_shadows.evssm`/`hi_z`/
  `di.raster`/`ao.gtao`/`gi.ssgi`/`diagnostics.material_debug`/`meshlet_cull`）、
  `kLegacyRenderFeatureIds`（8 项：仍由 `main_scene` 直接 register* 的 `aa.fsr`/`upscale.train`/
  `gi.realtime`/`di.restir`/`water`/`bloom`/`vfx`/`material.transmission`）、
  `kCatalogExemptStates`（`{"upscale"}`：vendor 单节点 legacy body，由 `main:fsr_node` 的
  `registerFsrBody` 注册但目录 `aa.fsr` 只申报自家 8 段 `upscale_*`，非 plan-only；测试同时
  断言豁免必须真无 catalog provider 防陈旧豁免）。`point_shadows.hybrid` 与 `point_shadows.evssm`
  共用同一对 body/回调，不重复挂表。
- 描述符类型与声明放 `kdx/app/contracts/main_contract_pass_registration.cppm`（避免新开
  >60 闭包 app 单元）：`RgFeatureBodyCtx`（节点体登记阶段窄服务面：compute/graphics/sync/
  device/resources/rtCache/sceneData/pipelines/samplers/izbService/graph/renderExtent/
  gbSlots/meshletCullService/materialDebug 两位）、`RgFeatureBodyFn`、`RendererFeatureHooks`
  （`featureId` + `registerBodies`）、9 个 `register*FeatureBodies` 声明与
  `rendererFeatureHooks()` 声明。
- 静态表定义放 `kdx/app/registry/main_subsystems.cppm`（registry zone 唯一现有文件；表 =
  `kRendererFeatureHooks[]`，显式表序、函数内 static 无全局构造自注册）：表序 = 原 `main_scene`
  中这批注册的相对顺序（meshlet_cull → material_debug → evssm → izb → point_evssm → hi_z →
  di.raster → ao.gtao → gi.ssgi），`hi_z` 先于 di/ao/ssgi 的硬依赖由测试钉住；图落图先后仍由
  `RgFeatureCatalog` after/before 管，本表只管装配期 P3c 固定阶段。

**登记迁移（行为/错误串/日志逐字保留）**：

- `main_scene.cppm` 的三个匿名 shadow register 函数（EVSSM 矩链 / IZB / 点光 EVSSM）原样搬入
  `kdx/app/render_features/main_shadow_slots.cppm`（文件头补 shadow 节点体登记职责）并加 ctx 包装；
  `hi_z`/`di`/`ao`/`ssgi`/`material_debug`/`meshlets` 各自加 `register*FeatureBodies(ctx)` 纯转发
  （原 `register*` 函数保留，不动 tests/调用面）；`meshlet_cull` 原 `main_scene` 内联登记迁入
  `main_meshlets` 包装。
- `main_scene.cppm` 删 3 个匿名函数 + `registerShadowGraphBodies` 聚合 + meshlet_cull 内联 if +
  material_debug 直接调用；新增文件内 helper `registerHookedFeatureBodies`（守 assembleBackEnd
  ≤100 代码行）构造 `RgFeatureBodyCtx` 并遍历 `rendererFeatureHooks()`；删 5 个不再用的 body
  imports。原始行 929→864、直接 import 51→46、检查器代码行 462→423（<500）。
- 迁移边界（按调研）：`water`/`bloom`/`rtgi`/`di_chain`/`fsr` 与 `assembleHdrAoChain`/
  `gBuffer`/烘焙槽等局部产物链强耦合，本阶段保持直接调用并在覆盖表显式标 legacy；留待 4b/4c
  前产物链拆分后再表驱动。`main:fsr_node` 的训练污染仍归 4b。

**测试与读数**：

- 新增 `tests/test_render_feature_hooks.cppm`（2 用例 / 56 断言）：
  ① 词表 `kComputePassStates`(57)+`kGraphicsPassStates`(3) ↔ `builtinFeatureCatalog()`
  `providesPasses`/`providesPassPrefixes` ↔ hooked/legacy/exempt 覆盖对账（缺覆盖/未知 id/
  重复/交集/陈旧清单/陈旧豁免/挂空钩子逐条红）；
  ② 源码树扫描 `main_subsystems.cppm` 的 `kRendererFeatureHooks[]` `.featureId` 集合 ==
  `kHookedRenderFeatureIds`，并断言 `hi_z` 顺序不变量；纯 helper 合成数据正反阳性锚点。
- `cmake -B build` rc=0；`just build` rc=0；`--only style --strict` rc=0 / 0 警告
  （648 `.cppm`；674 单元 / total 23396 / 最大闭包 203 / 超预算 0；zone 7/50、SCC 0、越级 0）；
  `--only doc --strict` rc=0 / 0 警告（7717 声明）。
- 闭包收账：673 单元 / 23190 → **674 单元 / 23396（+206）**；新模块 `render_feature_body_map=2`。
  同路径上升：`main_contract_pass_registration` 67→84(+17，ctx 引入 6 个服务类型 imports)、
  `main_subsystems` 172→178(+6，import contract_pass_registration)、`main_hi_z` 60→91(+31)、
  `main_di` 57→87(+30)、`main_ao` 57→88(+31)、`main_ssgi` 58→89(+31)、`main_material_debug`
  72→88(+16)、`main_meshlets` 133→137(+4)、`main_shadow_slots` 61→107(+46，搬入 shadow body
  登记 imports)；`main_scene` 194→186(−8)。无新增 >60 单元，所有上升有归因。
- `just test` rc=0 两轮一致：**2737 用例 / 455902 断言**（87 skipped，0 失败）。相对
  2735/455831：+2 用例 / +71 断言 = 新测试 56 + 新 `.cppm` 触发 `test_render_mode` 15 条；
  既有测试源码未改（仅 tests/CMakeLists 加一行登记）。
- 变异阳性锚点（均还原并 sha256 校验）：删表 `di.raster` → 红（8 vs 9）；复制 `meshlet_cull`
  → 红（重复/条数）；`hi_z` 移到 `di.raster` 后 → 红（顺序不变量）；`pass_vocabulary` 加
  `"bogus_state"` → 红（点名未覆盖 state）。
- 偏离/风险：为守 `assembleBackEnd` 100 行红线抽 `registerHookedFeatureBodies`；meshlet_cull /
  material_debug 并表后相对非迁移注册位置迁移，但均无 preFrame 顺序依赖且在 Renderer 构造前；
  中等闭包（84/90/107）来自共享 `RgFeatureBodyCtx` 服务面，已记录为后续 4c 边界清理可继续收缩项。

### 阶段 4a（2027-01-02：`kdxsub_playground` 共享库 + 共用前置）

**P0 先验（能力验证，先做）**：在临时 spike 目录最小复现验证 Clang 23.1.6 + CMake 4.3.6
支持「可执行/测试 import `SHARED` 目标内 C++20 named module」，且 STATIC 契约/基础库链进 `.so`
可运行（输出 5/7，`nm -D libsharedmod.so` 导出 `sh::run`）；spdlog/fmt 静态库链 `.so` 亦通过。
结论 = 4a 形态可行，不改成 dlopen/不造 C ABI。

**共用前置（后续 4b/4c 复用）**：

- **PIC**：顶层 `CMakeLists.txt` 在全部 `add_subdirectory` 前 `set(CMAKE_POSITION_INDEPENDENT_CODE ON)`；
  全量重编一次（675 个 kdx `.cppm` 全部 `-fPIC`/`-fPIE`，`.so`/静态库 `-fPIC`，可执行/测试 `-fPIE`）。
- **`kdxlogger` SHARED**：`logger/CMakeLists.txt` 改为 `SHARED`（默认 `build/logger/`）；解决
  `.so` 静态拉入 `KDXLogger` 第二份单例（§3.5.4）。`nm -D` 证明定义只在 `libkdxlogger.so`，
  `kdx` 与 `libkdxsub_playground.so` 均只 `U` 同一 `getInstance`，`ldd` 共享同一 `.so`。
- **`kdxsub_contracts` STATIC**：把 `app/contracts/subsystem_hooks.cppm` +
  `subsystem_camera_contract.cppm` 从 `KDX_APP_MODULE_SOURCES` 移入新清单
  `KDX_SUB_CONTRACT_MODULE_SOURCES`（文件仍在 `app/contracts` zone）；PUBLIC 链
  `kdxbase kdxgfx kdxscene kdxeditor`；`kdx`/`kdxsub_playground`/`kdx_tests` 共同链接。
  纯类型模块零 out-of-line 符号（契约类型身份两侧同源）。
- **模块→目标唯一性闸门**：`kdx/CMakeLists.txt` configure 期新增逐文件清单来源计数，同一 `.cppm`
  重复登记 >1 即 FATAL 并点名清单（补上原 `REMOVE_DUPLICATES` 盲区）；新清单纳入
  `KDX_REGISTERED_MODULE_FILES` / `KDX_DIR_LIST_PAIRS` / `KDX_DIR_ZONE_PAIRS`（app contracts/subsystems
  zone）。阳性锚点：临时把 `subsystem_hooks.cppm` 再加进 `KDX_SUB_PLAYGROUND_MODULE_SOURCES`
  → configure rc=1 FATAL 点名，还原 rc=0。
- **tools/checks 同步**：`config.py` 增 `LIB_LAYER_EXTRA_LIST_VARS`、`rules_layers.py` /
  `rules_zones.py` 解析新清单并映射到 app 层（防未登记模块被静默跳过）；`import_closure_baseline`
  仅键改名（main_playground 旧名 → `subsystem_playground.cppm`；75，total/单元数不变）。

**4a 本体**：

- 原 main:playground 分区文件改名为 `kdx/app/subsystems/playground/subsystem_playground.cppm`，模块名
  `main:playground` → `subsystem_playground`（导出符号/行为/日志/错误串逐字不变）；新增
  `add_library(kdxsub_playground SHARED)`（FILE_SET CXX_MODULES，PUBLIC `kdxsub_contracts`，
  PRIVATE `kdxbase kdxgfx kdxscene kdxeditor`）；`kdx` 与 `kdx_tests` 链接该目标并加依赖；
  `main:subsystems` 改 `import subsystem_playground;`（表调用不变）。
- **澄清**：`playground_config` 在 3a 前已是独立 kdxbase 模块，无需迁移（保 `test_playground_config`
  链接面）；`subsystemShaderHotReloadAllowed` 是中性查询（读 `StartupProfileState::anchor`），
  不属于 playground 描述符，未改 `SubsystemHooks` 接口。
- 新增 `tests/test_subsystem_playground.cppm`（2 例 / 23 断言）：共享库 hooks id/回调集合、
  startupProfile 缺 config 响亮失败 + 真 `configs/playground.lua` 投影，并自证链到 `.so` 而非重编。
- `kdx/rpc_schema.lua` 路径注释更新触发 `just reflect`（仅 `reflection_manifest.txt` 3 行哈希变，
  生成码未变）。

**验收读数**：

- `cmake -B build` rc=0；`just build` rc=0；`just reflect` rc=0；`--only doc --strict` rc=0 / 0 警告
  （7717 声明 / 648 `.cppm`）；`--only style --strict` 修完 plan 旧路径/黑话后 rc=0 / 0 警告。
- `just test` rc=0 两轮一致：**2739 用例 / 455925 断言**（87 skipped；相对 3b 2737/455902
  = +2 用例 / +23 断言，全部来自新测试）。
- 闭包/规则：674 单元 / total 23396 不变；仅 `subsystem_playground.cppm=75` 换键；
  渲染/音频闭包 344→345 基名、2525→2541 边、0 越界；zone 已迁移 649/674、SCC 0、越级 0；
  子系统边界命中 0。
- 缺 `.so` 响亮失败：临时移走 `build/kdx/libkdxsub_playground.so` → `./kdx` rc=127，loader 报
  `libkdxsub_playground.so: cannot open shared object file`；还原后 sha256 一致。
- 共享库验收：`ldd build/kdx/kdx | grep kdxsub_playground` 在场；`nm -D` 导出
  `playgroundSubsystemHooks`；`compile_commands`/链接行证明 `subsystem_playground.cppm` 仅
  `kdxsub_playground` 编译一次、契约模块仅 `kdxsub_contracts` 一次、`kdx` 不重编；
  `nm -D libkdxsub_playground.so | grep -iE 'imgui|wx'` = 0（未拉 UI 符号）；默认 visibility
  未隐藏（后续可选收紧）。
- §3.5 六项：工具链/标准/宏/PIC 一致；跨库类型全部来自同一契约/基础模块目标；回调捕获均为
  指针/小值（8/16/0B，无跨库堆 new/delete，`.so` 直接链接不卸载）；KDXLogger 单例唯一；无新线程，
  hook/RPC/帧边界线程语义不变；符号与双编译读数如上。
- 行为：`just smoke` rc=0（日志含 `subsystems: shader_playground` + profile default 行）；
  零挂载配置冒烟 rc=0（`subsystems: <none>`，无 playground profile 行）。
- 文档：`docs/架构.md`、`docs/编辑器运行时边界与API.md` §1.1/§1.2（「一起构建、同工具链；
  shared library 是构建边界不是 C ABI 插件边界，运行期 dlopen 仍需单独审查」）、
  `docs/调试通道.md`、`docs/在飞帧_plan.md`、`docs/还债总账.md` 与相关源码注释同步；
  计划本文两处旧路径与 §8 黑话措辞已由主 agent 修正。

### 阶段 4c（2027-01-02：图编译器独立共享库，硬验收）

**spike 结论**：本仓 CMake 4.3 + Clang 23 支持 `SHARED`→`SHARED` 模块 import、
`STATIC`（kdxscene）import `SHARED` 模块、可执行/测试 import `SHARED` 模块；但**跨模块 import
分区**（`import M1:part;`）不合法（实测 clang 拒绝），因此契约分区必须经契约主接口导出；
未使用 `extern "C"`/dlopen。

**目标与文件划分（文件仍住 scene 层原 zone，不搬家）**：

- `kdxsub_graph_contracts` **SHARED**（12 文件，模块名 `render_graph` 保持，152 条
  `import render_graph;` 零改动）：`render_graph.cppm`（瘦身主接口）、`:contracts`、`:model`、
  `:usage`、`:formats`、`:buffers`、`:facts`、`:moments`、`:training`、`:upscale_own` +
  `offgraph_contract.cppm`/`offgraph_contract_impl.cppm`（编译器与执行层共消费的中性图外契约，
  留 kdxscene 会成环）。为什么 SHARED：buffer/handle/AS 注册表是进程级可变状态，STATIC 会让
  exe 与 compiler `.so` 各一份；验收 `nm -D` 证明 `registerBufferAttachment`/`registerBufferHandle`/
  AS 注册定义只在 contracts `.so`，compiler/kdx 均 `U`。
- `kdxsub_graph_compiler` **SHARED**（65 文件）：新 `render_graph_compiler.cppm`（5 条编译入口
  `compileRenderGraph`/`materializeBarrier`/`renderGraphSelfCheck`/`deferredRenderGraphDesc`/
  `buildShadowBasePasses`）+ 6 个实现分区改模块名 `render_graph_compiler:{impl,compute,precheck,
  external,attachment_spec,builtin}` + `render_graph_features`×7（名不变）+
  `render_graph_feature_compiler`×23 + `lua_graph_plan*`/`lua_plan_provider`×11 +
  `math_recipe_compiler*`×5 + `render_graph_slot_compat` + `render_graph_runtime_plan`×2 +
  `math_view_catalog*`×3 + `math_recipe_catalog*`×4（声明层随编译器走避免 CMake 环）+
  `graph_compiler.cppm`/`graph_compiler_plans.cppm` 两公共入口模块。`KDX_SOURCE_ROOT` 宏随
  `lua_plan_provider` 挂新目标。编译器目标不链 `kdxscene`/`kdxframe`/app、不依赖运行期对象。
- **运行期对象解耦**：32 条 `ensure*Slot` 从编译核抽为执行侧模块 `render_graph_rt_slots`
  （留 kdxscene，接口 + `:sampled`/`:storage` 2 分区共 3 文件守 500 行护栏），调用点 15 个 kdx 文件
  + 1 测试加 import；`kActiveShadowCascades`/`shadowPassName`/`shadowDrawSource` 从 kdxbase
  `scene_context` 迁入 `render_graph_contracts.cppm`（编译核不再依赖 `scene_context`）；
  `render_graph.cppm` 删 `vk_swapchain`/`render_target_cache` imports。现状实测编译器范围内
  `scene_data` 直读 0 条（旧 2 条已在 2b 消除）。
- **公共入口**：按 zone tier 方向（`render_graph` 0 ← `math` 1 ← `lua_plan` 2）拆两模块：
  `graph_compiler`（render_graph zone，转出 `render_graph_compiler` + `render_graph_feature_compiler`）
  与 `graph_compiler_plans`（lua_plan zone，转出 `graph_compiler` + `lua_plan_provider` +
  `math_recipe_compiler`）。非编译器/执行层只准经 `render_graph`/`render_graph_features` 中性契约
  或两公共入口消费；直接 import `render_graph_compiler`/`render_graph_feature_compiler`/
  `lua_plan_provider`/`math_recipe_compiler`/`lua_graph_plan` 会被静态规则拦截。
  非编译器调用点：`render_graph_assembly*`、`dynamic_render_graph_impl`、`vkrenderer_passrec`、
  `main_graph` 改经公共入口；`main_contract_graph` 删多余 import；31 个测试补
  `import render_graph_compiler;` 等（无 TEST_CASE/断言改动）。

**静态规则与工具**：

- `tools/checks/config.py` 增两新清单映射到 scene(2)、`GRAPH_COMPILER_OWN_LIST_VARS`、
  `GRAPH_COMPILER_FORBIDDEN_PREFIXES`（5 个禁名前缀）；`rules_layers.py` 增
  `graph_compiler_boundary_checks`/readout/合成夹具自检（禁名红/允许绿/空扫描面 error/
  缺清单变量 error），`main.py` style 组接入。
- 规则读数：非编译器 `.cppm` 602 个（排除编译器目标 77 个）/ import 边 4960 条 / **禁名命中 0**；
  真锚：临时给 `water_pass.cppm` 加 `import render_graph_feature_compiler;` → style rc=1 点名；
  还原 rc=0。configure 唯一性正锚：临时把 `render_graph_impl.cppm` 双登记 → cmake FATAL；还原 rc=0。

**验收门读数（§3.6 逐项）**：

- 独立 `.so`：`libkdxsub_graph_compiler.so` 4.8M、`libkdxsub_graph_contracts.so` 372K；
  `ldd build/kdx/kdx` 两者在场；compiler `.so` ldd 仅 contracts + kdxlogger；contracts 仅 kdxlogger。
- 无双重编译：compile_commands 逐文件核对：contracts 12/12 只在 `kdxsub_graph_contracts`、
  compiler 65/65 只在 `kdxsub_graph_compiler`、`kdxscene` 只编 19 个非编译器 graph/math/lua_plan
  TU，mismatch=0；`nm --defined-only libkdxscene.a` 中编译入口/feature_compiler 实现符号 0。
- 缺 `.so` 响亮失败：移走 `libkdxsub_graph_compiler.so` → `./kdx` rc=127（loader 报缺失），
  还原 sha256 OK。
- 跨库六项：工具链/标准/宏/PIC 与 4a 一致；元数据/注册表单宿主（contracts `.so`）；
  KDXLogger 单例唯一；`shadowConfig()`/`runtimeConfig()` 在 compiler/contracts `.so` 0 定义/0 引用；
  compiler `.so` 中执行层/运行期对象符号（`@vk_swapchain`/`@render_target_cache`/`@scene_context`/
  `@scene_data`/`Renderer`/`RenderTargetCache`/`Swapchain`）定义 0、未定义 0；编译仍单线程、
  `render_graph_editor_service` 留 kdxscene；内存归属为同工具链/同分配器进程期跨 `.so` 按值返回与
  registry 持有（无卸载）；默认 visibility 未隐藏（后续可选收紧）。
- 规则/构建：`cmake -B build` rc=0；`just build` rc=0；`just reflect` rc=0（生成物无 diff）；
  `--only style --strict` rc=0 / 0 警告（653 `.cppm`；679 单元 / total 21416 / 最大闭包 206 /
  超预算 0）；`--only doc --strict` rc=0 / 0 警告（7726 声明）；`just tools-check` rc=0；
  `just gates` 六步全绿；默认 `just smoke` rc=0、零挂载冒烟 rc=0。
- `just test` rc=0 两轮一致：**2739 用例 / 456000 断言**（87 skipped；相对 4a 455925 = +75，
  来自 5 个新 `.cppm` 的 `test_render_mode` 每文件 15 CHECK；用例数不变）。
- 闭包收账：674→679 单元，total 23396→**21416（−1980）**；新单元闭包：
  `render_graph_compiler=10`、`graph_compiler=19`、`graph_compiler_plans=25`、
  `render_graph_rt_slots=37`、`render_graph_rtslot_storage=38`（均 ≤60）；上升 38 个（含
  `training_pass_shaders` +10、多个 ensure/契约消费者 +1~+5），下降 102 个（`render_graph`
  契约 36→9，编译器分区普遍 −25~−32）。

**偏离/备注**：

- `render_graph:usage` 的 7 个函数 + `UsageInfo` 因跨模块分区不可 import，抬为契约主接口公开导出；
- 契约库 12 文件含 `offgraph_contract*`（中性图外契约，编译器与执行层共用）；
- `graph_compiler` 因 zone tier 不能同时 import math/lua，拆 `graph_compiler_plans`；
- `render_graph_rt_slots` 按槽形态拆 3 文件守 500 行；
- 阴影常量从 `scene_context` 迁入 `render_graph` 契约（消除编译核对 `scene_context` 的唯一依赖）；
- **临时例外（4b 债）**：`frame/upscale/training_pass_shaders.cppm` 经 `graph_compiler_plans`
  拿 `math_recipe_compiler`；4b 把 `training_pass*` 迁入 `kdxsub_training` 后删该转出；
- `kdxsub_graph_compiler` 私链 kdxbase/kdxgfx 会带 lua_core/file_io/VmaRaii 等基础 helper 副本
  （无 renderer/execution 符号、无 shadowConfig/runtimeConfig 单例副本）；visibility 隐藏留后续；
- 下一阶段 4b 按调研设计推进 `kdxsub_training` + `KDX_TRAINING` 开关。

### 阶段 4b（2027-01-02：`kdxsub_training` 共享库 + `KDX_TRAINING` 开关）

**配置契约与核心去训练化（按计划走 `SubsystemHooks::loadConfig`，非仅委托）**：

- 新增 `kdx/base/config/training_config.cppm` + `training_config_impl.cppm`（`:impl` 分区）：
  `TrainingConfig` / `loadTrainingConfig` 自 `runtime_config` / 原 runtime_config_training 分区
  整体迁出；原 runtime_config_training 分区文件删除，`runtime_config` 删全部训练符号。
- 新增中性 `kdx/base/core/upscale_optimizer_contract.cppm`（`TrainingOptimizerKind` /
  `trainingOptimizerKindName`），`upscale_types` 再导出；frame 通用上采样路径不再依赖
  `runtime_config` 训练符号，也不反向 import 训练模块。
- `subsystem_identity` 增不透明配置仓储 `SubsystemConfigBlob` / `SubsystemConfigEntry` /
  `SubsystemConfigs`；`SubsystemHooks` 增 `loadConfig` 回调（并把 import 从 `scene_config`
  收窄到 `scene_config_types`，闭包 59→57）。`main_subsystems` 实现
  `loadSubsystemConfigs(selection)` 遍历静态表调用 `loadConfig`；`main_startup` 删除
  `loadTrainingConfigForSelection`，`StartupConfigs` 改持 `SubsystemConfigs`（核心不 import
  `TrainingConfig`）；`main_scene_world` 把中性配置仓储放入 registry ctx（不再 emplace
  `TrainingConfig`）。
- 核心零训练 import：`rg` 仅命中 training `.so` 自身实现分区；用 kdxbase 编译命令编临时
  `import training_pass;` TU → rc=1 `module 'training_pass' not found`（核心目标闭包无训练 BMI）。

**`kdxsub_training`（SHARED）与调用倒置**：

- 三份清单 `KDX_SUB_TRAINING_BASE/FRAME/APP_MODULE_SOURCES`（文件不搬家）：
  base `training_dataset{,_impl}`、`training_split{,_impl}`、`training_config{,_impl}`；
  frame `training_pass{,_runtime,_shaders,_prev_out,_impl}` 5 件；app `subsystem_training`
  （原 main_training 分区改名独立模块）+ `training_feature_body`。`upscale_optimizer` 纯数学
  与 `upscale_own_optimizer` 留 base/frame 作**中性上采样 host 优化器执行器**（不 import
  `training_config`/训练实现）。`KDX_SUB_TRAINING_*` 纳入注册集/唯一性/目录/zone 闸门及
  `config.py` 层映射。
- `add_library(kdxsub_training SHARED)`，PUBLIC `kdxsub_contracts`，PRIVATE `kdxbase kdxgfx
  kdxscene kdxframe kdxsub_graph_contracts kdxsub_graph_compiler`；`kdx`/`kdx_tests` ON 时
  链接 + 依赖并得 `KDX_TRAINING_ENABLED`。
- `subsystem_training` 导出 `trainingSubsystemHooks()`（afterRenderer 旧日志 / loadConfig /
  trainingActive / trainingTemporalLoss）；配置从 `SubsystemConfigs` blob cast。
- `main_fsr_node` 删除训练分支（`TrainingFrameData`/`loadTrainingFrameData`/`registerTrainingBodies`
  /训练 imports），`registerFsrBody` 签名改为接收训练 hook 放入 ctx 的共享
  `UpscaleFrameParityState`/`UpscaleOptimizerState`（缺失自行创建 frameParity，交付路径不变）。
- `training_feature_body` 两阶段登记（偏离「hook 内一次登记」）：`upscale.train` 静态表项先
  `prepareTrainingFeatureSharedStates` 构造共享状态放 ctx（在 `registerFsrBody` 前，因训练运行时
  `setupParamBufferSlot` 依赖前向先建 `upscale_param_buffer` 句柄）；`registerFsrBody` 之后 app
  侧薄包装 `registerTrainingFeatureBodiesAfterUpscale` 调 `kdxsub_training` 的
  `registerTrainingFeatureBodiesForGraph` 做 GT 加载 + `registerTrainingBodies`。`RgFeatureBodyCtx`
  增 `registry`/`upscaleExtent`；`upscale.train` 在 `render_feature_body_map` 从 legacy 移入
  hooked（10 hooked / 7 legacy）。
- `training_pass_shaders` 直接 import `math_recipe_compiler`（training `.so` 链接编译器目标）；
  `graph_compiler_plans` 临时转出删除；`graph_compiler_boundary_checks` 仅对 training 三份清单
  放行 `math_recipe_compiler`（其余禁名前缀仍红，合成夹具正反+默认口径锚点）。

**`KDX_TRAINING` 开关（默认 ON）**：

- 顶层 `option(KDX_TRAINING ... ON)`；`kdxbase PUBLIC KDX_TRAINING_ENABLED=$<BOOL:...>` 全链一致；
  离线 spike 验证 clang 23 支持 `#if` 包 `import` 声明。
- ON：建目标/链接、14 枚 training shader SPV（源码实际 14 条 entry）、拷 `upscale_train_plan.lua`、
  训练测试与 `fsr_own_oracle` 进构建；OFF：不建目标/不链/不编 SPV/不拷 plan/不编训练测试
  （清单登记保留），`supportedSubsystems()` 与 `kHooks[]`/`rendererFeatureHooks` 训练项条件裁掉；
  `test_subsystem_manifest` 按 ON/OFF 自适应。

**验收读数**：

- ON：`cmake -B build` rc=0；`just gates` 六步全绿；`--only style --strict` rc=0 / 0 警告
  （656 `.cppm`；图编译器边界 605 非编译器 / 4990 边 / 禁名 0）；`--only doc --strict` rc=0 /
  0 警告（7740 声明）；`just reflect` rc=0（无 diff）；`just test` 两轮一致 **2739 用例 /
  456047 断言**（相对 4c +47）；默认 `just smoke` rc=0（attachments=65）、零挂载冒烟 rc=0。
- ON 训练行为冒烟：声明 training 但 enabled=false rc=0（日志 `training: mode=off`）；enabled=true
  缺 dataset rc=1 硬失败；真 dataset l2 rc=0（attachments=106）与 l2_temporal rc=0
  （attachments=114）；`tools/training_optimizer_check.py --selftest` rc=0。
- 独立 `.so`：`libkdxsub_training.so` 6.8M，`ldd kdx` 在现场，`.so` 链
  `libkdxsub_graph_compiler.so`/`contracts`/`kdxlogger`；compile_commands：训练模块只在
  `kdxsub_training`（13 unit），`kdx` 不编；缺 `libkdxsub_training.so` → `./kdx` rc=127。
- 闭包收账：679→682 单元，total 21416→**21526（+110）**；新单元闭包全部 ≤60：
  `training_config=5`、`training_config:impl=9`、`upscale_optimizer_contract=2`、
  `subsystem_training=60`、`training_feature_body=60`；49 个存量上升（`upscale_types` 再导出
  契约 +1、`main_subsystems` +6、`main_scene` +3 等）、8 个下降（`subsystem_hooks` 59→57、
  `training_pass_shaders` 68→59、`training_pass_impl` 70→62 等）；最大闭包
  `main_scene_world`=208（<210）。
- OFF（`cmake -S . -B build-training-off -DKDX_TRAINING=OFF`）：configure/build kdx+kdx_tests rc=0；
  `--test-suite-exclude=gpu` 两轮一致 **2711 用例 / 454163 断言**（相对 ON −28 例 / −1884
  断言，4 个 `test_training_*` 不编）；OFF 默认场景冒烟 rc=0；OFF 声明 training 启动 rc=255
  `unknown subsystem 'training'`；产物无 `libkdxsub_training.so`/training SPV/training plan，
  OFF compile_commands 训练 unit=0，`ldd`/`nm` 无训练库/`TrainingConfig`/`loadTrainingConfig`/
  `registerTrainingBodies`/`trainingSubsystemHooks` 定义；清理 OFF 运行时 `.lua` 副本后
  `main.py --build-dir build-training-off --only style/doc --strict` rc=0 / 0 警告。
- 跨库六项：clang 23/`-std=c++23`/PIC/宏/`KDX_TRAINING_ENABLED` 一致；`SubsystemHooks`/
  `SubsystemConfigs` 来自 `kdxsub_contracts`+kdxbase，`TrainingConfig` 仅在 training `.so` 内
  跨边界只传不透明 blob/shared_ptr；KDXLogger 单例唯一，training `.so` 无
  `shadowConfig()`/`runtimeConfig()` 定义；`unique_ptr<ComputePassBody>` 跨 `.so` 构造/由主程序
  注册表虚析构删除（同工具链/同分配器/不卸载，已记录）；无新线程；默认 visibility 未隐藏。

**偏离/风险**：

- `training_feature_body` 额外模块 + 两阶段登记（前向 `upscale_param_buffer` 先建约束）；
- 中性优化器枚举独立 `upscale_optimizer_contract`（避 base config→upscale_training 越级）；
  `upscale_optimizer`/`upscale_own_optimizer` 留 base/frame 作中性 host 优化器执行器，未迁 training；
- 图侧训练产物（`training_contract_types_generated`、training catalog/math view/recipe/
  `render_graph_training`）仍随 kdxbase / `kdxsub_graph_compiler` 编译；训练 catalog 扩展注册点
  尚未独立，training `.so` 显式链接编译器目标并直接 import `math_recipe_compiler`（规则仅对
  training 三清单放行该前缀）；`render_graph_training` 的 attachment 调用仍留 app/编译器侧；
- OFF 检查需直接跑 `main.py --build-dir build-training-off`（`just checks` 硬编码 `build`，
  且 Lua 路径角色规则不忽略 `build-training-off/`，冒烟后清掉运行时 `.lua` 副本再跑）；
- `just gates` 的 `rtgi-gate-on` 四画面哈希为 WARN（既有策略，非本次改动）；`shader_dep_check`
  既有 R8 预处理配比 ERROR（未改 shader，非阻断）。

**重开时机**：架构级重构完结时不删本文；若后续出现新的大层（编辑器/工具/资产）、
现有 zone 列表无法表达新子系统边界、或注册点被第二套机制绕过，则重开本计划或升起新计划。
