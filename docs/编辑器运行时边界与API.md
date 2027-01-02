# 编辑器 / 运行时边界与场景 API

> **状态（2026-12-21）**：v1 已落地并接入核心运行时。本文是**编辑器与核心运行时边界、场景装载/卸载 API 的统一入口**；
> 架构全景（愿景、核心运行时/子系统/编辑器总图、目录职责、打包边界）→ `docs/架构.md`；
> 编辑器通用设计（项目/文档模型、操作原语、交互原则、分层审查）→ `docs/编辑器通用设计.md`；
> 控制入口/控制器/编辑器协议 → `docs/控制入口与编辑器协议_设计.md`；
> 输入与相机原语 → `docs/输入与相机控制_设计.md`；
> 模块内部实现以各 `.cppm` 文件头为准。
> 以后编辑器/玩法侧新增跨边界能力，先在这里登记职责、生命周期和 API，再改代码。

---

## 1. 一句话边界

**核心运行时拥有运行中的基础语义并装配子系统；渲染器内核只是被加载的渲染子系统；编辑器拥有作者数据与意图；三者只经类型化协议和单向投影相接。**

- **核心运行时**（`kdx/app` 组合根 + 通用基础机制）：持久设备/窗口层、输入权威与模式栈、帧号与时间/
  固定步调度、场景激活生命周期、子系统装配与卸载；它随成品交付给用户，按游戏需要加载或跳过子系统。
- **子系统**（渲染、资产、物理、音频、玩法脚本、渲染图扩展）：由核心运行时装配；渲染子系统（`kdxbase`/`kdxgfx`/`kdxscene`/`kdxframe`）
  只消费中性的场景资源、可见性掩码、绘制契约与渲染图声明，**不 import CellMap/Editor，不认识场景档/出生点语义**；
  物理/音频/玩法脚本等按配置或场景声明挂载或完全跳过（见 `docs/架构.md` §1.4）。
- **编辑器/文档**（`kdxgame`、`kdxeditor`）：CellMap doc、编辑会话/撤销/保存/脏位、场景激活意图的提交方；
  不直接碰 Vulkan、registry、Renderer、GPU 句柄；编辑器产出的 doc/配置/Lua 脚本/渲染图扩展/资产 sidecar
  随成品一起打包，由核心运行时加载（见 `docs/架构.md` §3）。
- **协议/纯值层**（`runtime_scene`、`editor_protocol`）：跨线程场景意图、场景宿主快照、状态机；
  零设备、零 I/O、零 ECS。
- **app 运行时**（`main:scene_host` / `main:scene_world` / `main:impl`）：唯一执行场景装载/卸载事务、
  把 doc/配置单向投影成中立场景与渲染状态的地方；渲染子系统内核不反向 import app/kdxgame/kdxeditor。

### 1.1 模块归属与依赖方向

| 模块 | 层 | 职责 | 明确不做 |
|---|---|---|---|
| `runtime_scene` | kdxbase | `SceneSpawnPoint` / `SceneLoadRequest` / `SceneUnloadRequest` / `SceneActivationIntent` / `SceneHostSnapshot` / `RuntimeSceneState`（单槽 latest-wins 状态机） | 不读文件、不碰设备、不建 registry、不做跨线程锁 |
| `editor_protocol` | kdxeditor（kdxgame/editor） | 线程安全单槽场景意图提交/取走、场景快照发布、请求号分配、编辑命令 FIFO 保持原样 | 不执行换场、不校验场景档、不碰渲染器 |
| `main:scene_host` | app（持久层） | 意图来源（协议 / 无头探针）、来源期望对账、CPU 预检、先校验后卸旧、空场景等待、驱动世界循环 | 不把场景业务规则塞进渲染内核；不持有场景 GPU 资源 |
| `main:scene_world` | app（场景实例） | 单个场景世界的一次装配 + 帧循环；返回即整个场景世界析构 | 不跨场景保留状态（除经持久层传入的引用） |
| `main:impl` | app（持久层） | 配置/窗口、Vulkan 实例/设备/交换链/Resources、`GpuProfiler`、编辑器协议宿主、`runSceneHost` 外层 | 不持有场景 registry / 渲染器 / 资产表 |
| `scene_config` / `scene_config_profile` | kdxbase | `loadSceneConfigProfile(path, profileOverride)` 支持按名字覆盖场景档选择键 | 不改既有 `loadSceneConfig` 语义；不碰设备 |
| `subsystem_manifest` | kdxbase | 受支持子系统完整清单 + `subsystems.lua` 子集/配置路径/依赖校验 + `validateSubsystemHookIds`（manifest ↔ 静态 hooks 表集合对账；纯 CPU，无文件 IO） | 不加载子系统实现、不碰 registry/设备 |
| `subsystem_identity` | kdxbase | 子系统身份值类型：`ActiveSubsystems` / `StartupProfileSelection` / `StartupProfileState` + 中性配置仓储 `SubsystemConfigBlob` / `SubsystemConfigEntry` / `SubsystemConfigs`（纯值，零设备；阶段 3a/4b 自 `main:subsystem_contract` 下沉，独立/外部模块可 import） | 不含实现/不认具体子系统；两个 profile 函数声明因模块归属规则留在 `main:subsystem_contract` |
| `config_path` | kdxbase | 配置目录与路径唯一拼写点：`configDir()`（`KDX_CONFIG_DIR` 覆盖）/ `configPath(fileName)`（纯 CPU，零设备） | 不读文件、不认识具体配置文件名 |
| `audio_mount` | kdxbase | runtime → audio 子系统的生命周期输入契约 `AudioMountRequest`（可选 `AudioConfig` + `nullOutput`；纯值，零设备） | 不挂载音频/不碰插件/不碰帧槽；挂载仍归 `main:audio` |
| `playground_config` | kdxbase | `shader_playground` 配置 `playground.lua` 的纯值类型 + 严格解析/装载（`profile` → `scene_profile` + 可选 `anchor` / `rtgi_di`；纯 CPU） | 不加载子系统实现、不碰设备/相机/热重载状态 |
| `camera_rpc` | kdxbase | 相机姿态快照的唯一编码 `rpcCameraPoseJson`（`/state` 与 `/camera` 共用）+ 中性 `CameraRpcService` 服务契约（registry ctx：`snapshot` / `apply`） | 不加载子系统实现、不认子系统名/相机所有权；`/camera` 命令语义归 `shader_playground` |
| `camera` | kdxbase | 通用 `Camera` 数据、投影、fps/trackball 数学与动作消费纯函数 `applyCameraActions`（一份）+ 中性 `CameraControlHook` 挂点（registry ctx：`step(Camera&, entt::registry&, float dt)`；`cameraSystem` 只按 hook 调用，无 hook 不读 `InputActions`） | 不认子系统名/模式归属/输入回落；动作由当前相机 owner 的子系统 controller 决定消费 |
| `subsystem_hooks` | app（contracts，`kdxsub_contracts` 静态契约库） | 子系统静态生命周期描述符 `SubsystemHooks`（窄函数指针字段；`id` 必填，其余默认 nullptr）：AfterEntities / AfterPhysicsScene / BeforeRtgi / AfterRtgiBake / AfterRenderer / FrameBoundary / precheckScene / effectiveEnvSource / startupProfile / loadConfig（返回不透明 `SubsystemConfigBlob`）/ registerGraphExtensions（启动期注册子系统自持图扩展） | 不含实现/不 import 子系统实现；**不** import uploaded_assets / vk_renderer / shader_registry / audio_config（afterRenderer 收窄、AfterAssets 已删）；`SceneConfig` 只从纯类型层 `scene_config_types` 取（阶段 4b 收窄闭包） |
| `subsystem_camera_contract` | app（contracts，`kdxsub_contracts` 静态契约库） | 子系统与核心共用的相机所有权 ctx 契约：`CameraPoseTicketOwner` / `FollowCameraState`（阶段 3a 自 `main:contract_startup` 原样下沉） | 不含相机数学/owner 判据；仅值类型 |
| `main:subsystem_contract` | app（分区接口） | 兼容 shim：`export import subsystem_identity` + `resolveSubsystemStartupProfile` / `loadSubsystemConfigs` / `subsystemShaderHotReloadAllowed` 声明（函数定义在 `main:subsystems`，同模块才合法；由 `main.cppm` `export import` 转出口，既有 importer 零改动） | 不含实现/不认具体子系统；生命周期阶段分发仍在 `main:subsystems` |
| `main:subsystems` | app（通用挂点） | 唯一静态 `SubsystemHooks` 表（cellmap / shader_playground / training（仅 `KDX_TRAINING=ON`）/ audio）遍历 × `ActiveSubsystems::contains(h.id)` × 回调非空分发；启动期先经 `validateSubsystemHookIds` 与 manifest 集合对账、`loadSubsystemConfigs` 收集中性配置仓储、`registerSubsystemGraphExtensions` 按表遍历注册子系统图扩展；不再写子系统名字符串 `if`（含 `resolveSubsystemStartupProfile` / `subsystemShaderHotReloadAllowed` / 训练能力位查询）；含 app 侧薄包装转调训练节点体登记 | 不定义子系统业务规则；主路径其它分区不 import 子系统实现 |
| `subsystem_playground` | app（子系统实现，`kdxsub_playground` SHARED） | `shader_playground` 在 app 侧的实现模块（`kdx/app/subsystems/playground/`，阶段 4a 自 `main:playground` 分区独立）：启动 profile 解析/投影（`resolvePlaygroundProfile`：scene_profile / profile 名 / anchor / rtgi_di）+ `/camera` 相机命令语义（请求解析、fps `target`→`cameraAimAt`、`yaw_at_frame` 锚点、`frameDolly`）；导出 `playgroundSubsystemHooks()`（startupProfile / afterRenderer），`wirePlaygroundSubsystem` 装配 `CameraRpcService` 与（非锚点 profile 且 `cellmap` 未声明时）`CameraControlHook`（锚点 profile 下不注册 hook 且 `/camera` 409；`cellmap` 声明在场时按既有过渡规则 409 且不注册 hook） | 未声明 `shader_playground` 一行不进；清单驱动 shader 热重载机制留公共内核 `kdxframe`（`ShaderHotReloader`），子系统只决定开关与锚点结构性约束 |
| `subsystem_training` / `training_feature_body` | app（子系统实现，`kdxsub_training` SHARED，`KDX_TRAINING` 默认 ON） | `training` 在 app 侧的描述符与节点体登记（`kdx/app/subsystems/training/`，阶段 4b 自 `main:training` 分区独立）：`subsystem_training` 导出 `trainingSubsystemHooks()`（afterRenderer / loadConfig（`training.lua`→不透明 blob）/ registerGraphExtensions（注册训练自持图元数据））；`training_feature_body` 导出 `prepareTrainingFeatureSharedStates`（共享 parity/optimizer 进 ctx）与 `registerTrainingFeatureBodiesForGraph`（`registerFsrBody` 之后加载 GT + `registerTrainingBodies`） | 不 import `main:*` 分区；核心不 import 其模块/`TrainingConfig`；`KDX_TRAINING=OFF` 不建目标/不链/不编训练 SPV/plan/训练生成物/测试，清单登记保留，声明 `training` 的 `subsystems.lua` 解析期响亮失败 |
| `training_config` / `training_dataset` / `training_split` / `training_pass` / 训练图元数据 | kdxbase/kdxframe/app 源码 zone（编入 `kdxsub_training` SHARED，清单 = `kdx/CMakeLists.txt` 的 `KDX_SUB_TRAINING_*_MODULE_SOURCES`，`KDX_TRAINING` 默认 ON） | dev-only 训练配置严格解析（`training.lua`，含 host 优化器键）/ GT 数据集与划分/训练图 loss+反向节点体；训练元数据全自持 `kdxsub_training`（`training_graph_extension{,_impl}` feature/意图/plan 脚本/资源、`training_graph_vocabulary`、`training_pass_states`、`training_graph_attachments` 附件规格、`training_buffer_registration`、`training_buffer_barriers`、`training_view_catalog`、`training_recipe_catalog_*`、`training_compute_*_generated`、`training_contract_types_generated`），经中性扩展面注册；`training_config` 接口与 `:impl` 分区拆开守闭包预算；`TrainingOptimizerKind` 中性契约住 `upscale_optimizer_contract`（kdxbase core） | 不被核心模块 import；`KDX_TRAINING=OFF` 不编；训练元数据不在编译器/契约目标，OFF 编译器/契约两 `.so` 零训练残留；详细终态 → 还债总账 `债-242`、`docs/引擎分层细化_规范.md §4.3` |
| `render_graph` / `offgraph_contract` | kdxscene（`kdxsub_graph_contracts` SHARED，图中性契约库） | 图类型模型/契约常量/格式词表/buffer-AS 注册表/图事实查询/附件规格工厂/图外工作申报面（阶段 4c 独立目标，文件仍住 `kdx/scene/render_graph/`） | 不含编译入口/不依赖运行期对象（`Swapchain`/`RenderTargetCache`）；执行层可 import |
| `render_graph_compiler` / `render_graph_feature_compiler` / `lua_plan_provider` / `graph_compiler_recipe` | kdxscene（`kdxsub_graph_compiler` SHARED，图编译器独立目标） | 图编译入口/特性编译 plan/Lua plan provider/MathRecipe 纯值编译与目录（阶段 4c 独立目标；清单 = `kdx/CMakeLists.txt` 的 `KDX_SUB_GRAPH_COMPILER_MODULE_SOURCES`）；对外只经窄公共入口 `graph_compiler`（核心）`/ graph_compiler_plans`（plan 前端）`/ graph_compiler_recipe`（MathRecipe 编译与 desc 类型，同目标）；中性扩展面含 feature 目录/资源/屏障/词表/生命周期/view-recipe 目录/pass state/反射注册表/Lua 词表 | 不链 `kdxscene`/`kdxframe`/app、不依赖运行期对象；执行层/非编译器模块直接 import 编译器实现即静态规则报红（无白名单） |
| `vk_resources` | kdxgfx | `beginSceneScope` / `endSceneScope` 场景槽记账与回收；持久缓存槽走持久分配口 | 不回收持久槽；不在帧路径做批量回收 |
| `ecs::renderSystem` | kdxframe | 新增可选 `frameBoundaryLeave` 帧边界退出判据（默认空 = 零变化） | 不认识场景宿主/场景档 |
| `compute_access_log` | kdxbase | `clear()` 只在场景重建边界调用（槽号跨场景复用，避免旧记录派生假 hazard） | 不做每帧清空 |

> 子系统加载/跳过的条件：`subsystems.lua` 是必需启动文件，声明的子集必须命中 `subsystem_manifest::supportedSubsystems()`（当前已接线：`audio` 需要 config 路径，`cellmap` 无清单 config 路径、doc 由场景档 `cell_map` 决定，`shader_playground` 需要 config 路径且由其 `playground.lua` 当前 profile 投影默认场景档 + `anchor` / 可选 `rtgi_di`，`training` 需要 config 路径且仅在 `KDX_TRAINING=ON` 构建登记；其 `training.lua` 由 `SubsystemHooks::loadConfig` 读成不透明 `SubsystemConfigs` blob）。
> 未声明 = 零挂载（即使配置目录里存在 `audio.lua` / `playground.lua` / `data/cell_map.lua` 也不读、不接线）；其它子系统门（渲染常驻、物理按 `entities[].physics`、玩法脚本按 `play` 块、渲染图 Lua 扩展按配置门）见 `docs/架构.md` §1.4；打包边界与编辑器产物目录见同文 §3。

### 1.2 内部子系统不设计 C API / ABI

**Knodax 里所有自己写的代码一起构建、同工具链、同标准/宏/PIC，子系统之间永远不需要 C API / ABI。**
内部边界只经 C++ 模块和值类型/接口表达，不为「以后可能动态加载」预先造 `extern "C"` 壳、稳定结构体
或函数表。早先有过“动态库 ABI 成本高”的否决理由，已撤回——**不是压缩 ABI 成本，而是根本不需要 ABI**：
`CellMap` 与核心运行时一起构建；`shader_playground` 已拆成独立 `shared library`（`kdxsub_playground`），
dev-only 训练子系统拆成独立 `shared library`（`kdxsub_training`，`KDX_TRAINING` 默认 ON），
图编译器也拆成独立 `shared library`（`kdxsub_graph_compiler`）+ 图中性契约库（`kdxsub_graph_contracts`），
但它们都是**构建边界不是 C ABI 插件边界**：同一次构建、直接链接并 import 模块 BMI，不设 `extern "C"` 壳、
不 dlopen、不卸载（运行期 dlopen 的插件边界仍需单独审查）。图编译器的边界判据（模块→目标唯一、
执行层 import 禁令、缺失 `.so` 响亮失败）见 `docs/引擎分层细化_规范.md` §4.3 与
`tools/checks/rules_layers.py::graph_compiler_boundary_checks`。

唯一要单独过问的是**跨 shared library 的多线程**：数据跨库、跨线程时，生命周期、内存归属与同步
责任必须明确。已有的独立插件边界（音频后端 `plugins/audio`、RPC 插件 `plugins/rpc`）继续单独审查，
不把这套做法推广到内部子系统。

---

## 2. 生命周期：持久层 vs 场景世界

### 2.1 持久层（`runEngine`，跨场景存活）

- `StartupConfigs` 中全局归属部分（runtime / sim / input / audio 等；场景配置每场景重新解析）；
- `AppContext`、`DeviceContext`、`Swapchain`、`Resources`、`GpuProfiler`；
- 窗口/外壳对象：`PreWindow`、`EditorUiLink`、`EditorProtocol`、`ParamBridge`；
- 诊断账注册（`registerDiagnosticReporters` 仅一次）；`exitDiagnostics` 仅最终退出一次；
- **`Resources` 持久缓存槽**：`ensureDepthSampleSlot` / `ensureIzbSlots` / `ensureEvssmSampleSlot` /
  `ensureFsrSampleSlot` / `ensureRtgiGridSlots` / `ensureRtgiSurfaceSlots` / `ensureDiLightSlot` /
  `ensureVelocityHistorySlots` / `ensureDirectGtSlot`（走持久分配口，不入场景账）；
- **`AppRpc`**（`main:rpc`）：可选动态插件 RPC 宿主 + 场景 provider 单槽 + `/quit` 分流，跨场景世界存活
  （门 = `diagnostics.rpc`；门关/缺插件零监听，`RpcHost` 宿主支持库 + 独立 `kdxrpc` 插件）。

### 2.2 场景世界（`runSceneWorld`，每次加载新建、卸载整份销毁）

`entt::registry` 及全部每帧 context、`SceneDataService`、`SamplerLibrary`、`Environment`、
`RenderTargetCache`、`AssetTable`、`MeshletAssetStore` / `MeshletGeometryStore`、`RtAssembly`、
`RtgiProbe` / `RtgiBake` / `RtGt*` / `RtgiSurface*`、`ShaderRegistry`、`UploadedAssets`、
`MeshletAssembly` 与场景网格/阴影/剔除表、`RenderBackEnd`（Renderer/ComputeRegistry/DGC/Cull/Sync）、
`CompiledGraphResult`、场景作用域 RPC provider（`RpcProviderLease`，注销时结算在途 503）、`PickingService`、
`RgGraphEditorService`、ImGui Layer、音频挂载（仅声明 `audio` 时）、CellMap 会话/通道/驱动（仅声明 `cellmap` 时）、
相机命令服务（`CameraRpcService`，仅声明 `shader_playground` 时由 `wireSubsystemsAfterRenderer` 装配；
锚点 profile 下 `snapshot` 保留供 `/state`，`apply` 明确 409）、
相机输入控制挂点（`CameraControlHook`：声明 `shader_playground` 且非锚点 profile 且未声明 `cellmap` 时由同一阶段挂点装配；
锚点 profile 下 playground 不注册 hook；声明 `cellmap` 时由 `wireCellMapStartup` 注册编辑器自己的 controller hook，
联合配置按过渡判据 cellmap 优先）、
场景级帧钩子与风格/可见性基线（仅声明 `cellmap` 时）。

- 声明序即析构逆序：与原先一次性启动装配保持同一契约（`Renderer` 引用 `ShaderRegistry` /
  `AssetTable` / `SceneDataService` / `Environment` / RT 缓存等，不能提前析构）。
- 退出帧循环时 `Renderer::waitForIdle()`；场景世界返回后其全部 RAII 对象已析构，
  随后 `Resources::endSceneScope(true)` 才整批归还场景自有描述符槽。
- 场景重建自动清空时域历史（TAA / RTGI / ReSTIR / 去噪 / 速度历史等随新世界重新建立）；
  `computeAccessLog().clear()` 清掉旧世界的访问记录；`render_graph_buffers` 的名字/句柄按名覆盖，
  sampler 台账按 owner 幂等（重建后拿回同槽）。

---

## 3. API 手册

### 3.1 `runtime_scene`（kdxbase，纯值/状态机）

```cpp
enum class SceneHostPhase : uint8_t { Unloaded, Loaded, Failed };
enum class SceneActivationKind : uint8_t { Load, Unload };
inline constexpr std::string_view kSceneStaleSourceCode = "scene.stale_source";

struct SceneSpawnPoint {
    std::optional<glm::dvec3> position;
    std::optional<glm::dvec3> target;
    std::optional<std::string> cameraMode;  // "fps" | "trackball"；空 = 不换
    bool provided() const;
};

struct SceneLoadRequest {
    uint64_t requestId = 0;          // 0 = 由协议分配
    std::string sceneProfile;        // 空 = 用 scene.lua 自己的 scene_profile；非空 = 覆盖
    SceneSpawnPoint spawn;           // 调用方解析好的出生机位；全缺省 = 用场景档 camera
    std::string expectedSourceScene; // 空 = 不校验来源场景
    uint64_t expectedSourceGeneration = 0;  // 0 = 不校验来源代数
};

struct SceneUnloadRequest {
    uint64_t requestId = 0;
    std::string expectedSourceScene;
    uint64_t expectedSourceGeneration = 0;
};

struct SceneActivationIntent {
    SceneActivationKind kind = SceneActivationKind::Load;
    SceneLoadRequest load;
    SceneUnloadRequest unload;
    bool isLoad() const;
    uint64_t requestId() const;
    const std::string& expectedSourceScene() const;
    uint64_t expectedSourceGeneration() const;
};

struct SceneHostSnapshot {
    uint64_t requestId = 0;      // 最近一次完成处理（commit 或 reject）的请求号
    uint64_t generation = 0;     // 已提交的场景代数（每次 Loaded/Unloaded +1；失败不跳号）
    SceneHostPhase phase = SceneHostPhase::Unloaded;
    std::string activeScene;     // 正在渲染的场景档名；空 = 默认场景 / 无场景
    std::string lastError;       // 最近一次失败原因；成功换场后清空
};

struct SceneRejection { std::string code; std::string detail; };

class RuntimeSceneState {  // 单线程（引擎线程独占）
    std::optional<uint64_t> submit(SceneActivationIntent);  // 覆盖旧 pending，返回被覆盖 requestId
    std::optional<uint64_t> submitLoad(SceneLoadRequest);
    std::optional<uint64_t> submitUnload(SceneUnloadRequest = {});
    const SceneActivationIntent* pending() const;
    const SceneActivationIntent* accepted() const;
    std::optional<SceneRejection> staleSource(const SceneActivationIntent&) const;
    bool rejectPending(std::string error);   // 清 pending、记 lastError/requestId；有旧场景则保留旧场景
    bool acceptPending();                    // pending → accepted（旧场景仍在渲染）
    bool commitLoaded(std::string_view activeScene);
    bool commitUnloaded();
    bool commitFailed(std::string error);    // GPU 构建失败（旧场景已卸）→ Failed，generation 不变
    SceneHostSnapshot snapshot() const;
    bool hasActiveScene() const;
};
```

语义要点：
- **单槽 latest-wins**：任何时刻最多一个 pending；新提交覆盖旧的，旧的 `requestId` 由
  `submit`/`SubmitResult` 回报；不排队、不补执行旧中间跳。
- **来源期望**：`expectedSourceScene`/`expectedSourceGeneration` 任一缺省 = 该项不校验；
  填了就必须与执行时的 `activeScene`/`generation` 一致，否则 `staleSource` 返回
  `scene.stale_source`，拒绝且**不动当前场景**。
- **失败保留旧场景**：CPU 校验失败走 `rejectPending`——有旧场景时 `phase` 仍 `Loaded`、
  `activeScene`/`generation` 不变，只更新 `lastError`/`requestId`；无场景时才落 `Failed`。
- **commit 一次性**：重复/种类不匹配的 commit 返回 `false` 且不改状态。
- **玩法激活车道** `SceneActivationMailbox`（同一模块，单线程/引擎线程独占）：单槽 latest-wins，
  `submit`/`submitLoad` 自动分配 requestId（或保留非零号），`take` 取走即清。`play_script` 的
  `request_portal(id)` 写它，`main:scene_host` 在帧边界 drain 并按执行时快照填
  `expectedSourceScene/Generation`；编辑器协议与探针之外不再缺提交入口。

### 3.2 `editor_protocol`（跨线程 API）

```cpp
struct SubmitResult {
    bool accepted = false;
    std::string reason;
    uint64_t requestId = 0;  // 场景激活车道分配/保留的请求号（其他车道恒 0）
};

class EditorProtocol {
    SubmitResult submitSceneActivation(SceneActivationIntent intent);
    std::optional<SceneActivationIntent> takeSceneActivation();  // 取走即清
    bool hasPendingSceneActivation() const;
    void publishSceneState(const SceneHostSnapshot& state);       // 引擎线程调用
    // 观测（EditorObservation）新增字段：
    // sceneRequestId / scenePhase / sceneGeneration / activeScene / sceneError
};
```

- **线程模型**：一把 mutex 保护意图、命令队列与观测；wx/玩法线程只提交意图/读快照，短临界区不做
  校验/文件/GPU 操作；引擎线程在帧边界 `takeSceneActivation()` 取走消费。
- **不是 FIFO**：场景激活与编辑命令 FIFO 分开。编辑器旋转/撤销/保存仍走原有序命令 FIFO；
  场景切换走单槽 latest-wins。新意图覆盖未取走的旧意图，返回 `reason` 点名被替换的旧
  requestId；`requestId == 0` 时协议单调发号；调用方自带非零号时保留并抬高计数器。
- **调用方顺序**：需要背靠背两次切换（A→B→C）时，等观测 `activeScene`/`scenePhase` 进入
  `Loaded`/`Unloaded` 后再提交下一跳，不靠队列背压。
- **保存后切换**：编辑器先执行并确认保存（或明确放弃脏 doc），再提交场景激活意图；
  两条车道不靠混排保证顺序。v1 运行时不会替编辑器自动保存/回滚未保存 doc。
- **观测互不抹写**：`publishSceneState` 只写五个场景字段并递增 `revision`；普通 `publish(...)`
  不覆盖场景字段，反向亦然。
- **新增命令载荷**（`EditorCommandKind`，全部走同一有序 FIFO / dispatcher 准入 / 拒绝归因）：
  `SetPlacementScript`（`placementId` + `optional<script>`）、`AddPortal`/`UpdatePortal`/`RemovePortal`
  （`Portal` / `portalId`）、`AddLink`/`RemoveLink`（`CellLink`）、`SetCamera`
  （`optional<CellMapCameraOverride>`）、`ConvertSceneAsset`（`asset` + `confirmed`；显著网格吸附
  需二次确认）。观测新增 `selectedScript` / `portals` / `links` / `convertedAssets` /
  `availableScripts` / `scriptsDir` / `sceneEntities` / `selectedWidth|Depth|Yaw`。
- **脏 doc 换场**：面板与 `main:scene_host` 都拒绝 dirty doc 的换场请求（`scene.dirty_doc`），
  由作者先保存（或撤销）再切换；SceneHost 不替编辑器保存/回滚。
- **分层现状与待修项**：`editor_protocol` 属 kdxeditor（可用 kdxbase 的控制裁决/模式/输入原语与 kdxgame 的纯值类型），
  不是 kdxbase 模块；当前它同时携带 CellMap 专属载荷（`CellMapStyle`/`Portal`/`CellLink` 等），第二个编辑器不能直接复用。
  通用协议与专属载荷的拆分目标见 `docs/编辑器通用设计.md` §7 与 `docs/控制入口与编辑器协议_设计.md` §4.5；
  拆分前不要复制本模块作为通用协议。

### 3.3 app 运行时入口（`main`）

```cpp
struct SceneWorldIo {
    StartupConfigs& configs;          // 本场景配置（camera 已应用场景档/出生机位）
    const PreWindow& pre;
    const EngineLaunchOptions& options;
    AppContext& instance;
    DeviceContext& device;
    Swapchain& swapchain;
    Resources& resources;
    std::shared_ptr<SceneActivationMailbox> sceneMailbox;  // 持久玩法激活车道（进 registry ctx）
    std::function<bool()> frameBoundaryLeave;  // 帧边界退出判据
    std::function<void()> onSceneReady;        // 世界装配完成、帧循环前回调
};

int runSceneWorld(SceneWorldIo& io);  // 装配 + 帧循环；返回即场景世界已析构
int runSceneHost(AppContext&, DeviceContext&, Swapchain&, Resources&,
                 const StartupConfigs&, const PreWindow&, const EngineLaunchOptions&);
```

协同接口：
- `scene_config::loadSceneConfigProfile(path, profileOverride, trace = nullptr)`：
  非空 `profileOverride` 覆盖 `scene.lua` 自己的 `scene_profile`；空串与 `loadSceneConfig` 逐位同语义；
  冲突/未知键/缺文件口径沿用同一实现。
- `resolveSubsystemStartupProfile(selection)`（`main.cppm` 声明 / `main:subsystems` 定义）：
  中性启动期 profile 挂点，返回 `StartupProfileSelection`（`profileName` / `sceneProfile` override /
  `anchor` / 可选 `rtgiDi`）。声明 `shader_playground` 时按声明的 `config` 路径调
  `subsystem_playground` 的 `resolvePlaygroundProfile`（`playground_config::loadPlaygroundConfig`
  解析 `playground.lua`，按当前 `profile` 取 `profiles[profile]` 的 `scene_profile` / `anchor` /
  `rtgi_di`）；`main:startup` 用它走 `loadSceneConfigProfile`，并在 `RuntimeConfig` 解析成功后
  把 `rtgi_di` 写进 `runtime.rtgiDi`，同时把 profile 名与 anchor 存入 `StartupConfigs`
  （`wireStartupContexts` 装入 `StartupProfileState` ctx）；未声明 = 空 optional，核心不自行选择
  观察场景（`configs/scene.lua` 的 `scene_profile`/`model` 只是空占位真键）；声明但配置
  缺失/坏档/引用不存在 profile = 启动失败并点名。
- `subsystemShaderHotReloadAllowed(registry)`（`main.cppm` 声明 / `main:subsystems` 定义）：
  读 `StartupProfileState` ctx；`anchor=true` 返回 false，`wireShaderHotReload` 在
  `diagnostics.shader_reload=true` 时也不构造/不启动热重载并打一行原因日志；未声明或
  default profile 行为不变（仍按诊断门）。
- **Shader 热重载（内核机制，`ShaderHotReloader`）**：启动读 `KDX_SHADER_MANIFEST_PATH`
  指向的构建期 `shader_manifest.tsv`（字段/生成链见 `docs/检查机制.md`），按清单监视全部
  `deps` 闭包、只重编受影响 recipe（含 specialize/`-D` 变体）、按 output 做接口契约守卫并
  在帧边界换入 mesh/frag/可选 task 管线；编译/产物失败或契约变化保留旧管线并点名原因，
  compute/ray trace/未装配变体明确跳过并提示重启重建。配置开关仍为
  `diagnostics.shader_reload`，锚点 profile 结构性关闭。
- `ecs::renderSystem(..., onFrame = {}, frameBoundaryLeave = {})`：每帧末尾（统计之后）询问
  `frameBoundaryLeave`，true = 与 `AppExit` 同一收尾路径退出（循环外 `waitForIdle`）。默认空 = 零变化。
- `Resources::beginSceneScope()` / `endSceneScope(bool recycle = true)` / `sceneScopeDepth()` /
  `sceneOwnedSlotCount()`：场景作用域内 `allocSlot` 记入场景账，`freeSlot` 即时出账；
  `endSceneScope(true)` 批量归还到各段 free-list（最小号优先）；`recycle=false` 仅进程最终退出用。
  调用前必须已 `waitIdle` 且场景世界已析构。
- **子系统清单与生命周期挂点**：`StartupConfigs::subsystems` 保存 `subsystems.lua` 声明的子系统名（声明顺序），
  装配期以 `ActiveSubsystems` 放 registry ctx；主路径（`main:scene_world` / `main:wiring` / `main:scene_host` /
  `main:impl` / `main:assets` / `main:rtgi_boot`）只调用 `main.cppm` 声明的通用阶段挂点
  （`wireSubsystemsAfterEntities` / `wireSubsystemsAfterPhysicsScene` /
  `wireSubsystemsBeforeRtgi` / `wireSubsystemsAfterRtgiBake` / `wireSubsystemsAfterRenderer` /
  `wireSubsystemsFrameBoundary` / `precheckSubsystemsScene` / `subsystemEffectiveEnvSource`），
  不 import 任何具体子系统实现；分发只在
  `main:subsystems` 的唯一静态 `SubsystemHooks` 表遍历进行（各子系统在自己的
  `kdx/app/subsystems/<id>/` 导出描述符），且按 `ActiveSubsystems` 判断。
  ⚠ 阶段 3a 删除了全仓无调用点的 `wireSubsystemsAfterAssets` 挂点：`buildPlacementCatalogFromSidecars`
  当前无接线（本体与测试保留，留待后续单独接线并做 A/B 画面锚）。`subsystems.lua` 缺文件/语法错/未知名字/重复/缺依赖/缺声明配置 =
  启动失败并点名。
- **CellMap 子系统（声明 `cellmap` 才挂载）**：`SceneConfig::cellMapPath`（场景档 `cell_map` 键，缺省
  `data/cell_map.lua`）给出文档路径，`wireCellMapStartup(registry, scene)` 直接从该值读取并在
  `CellMapDrainState::docRelativePath` 保存（不再有 `CellMapDocPath` ctx 类型或按文件存在性自动接线）；
  启动成功后同时注册 CellMap 编辑器自己的 `CameraControlHook`（相机输入控制权归当前 owner）。
  已声明 `cellmap` 时文档缺失/读取/解析失败 = 启动期抛错（点名路径/原因），换场 CPU 预检经
  `precheckSubsystemsScene` → `precheckCellMapDoc(scene.cellMapPath)` 返回错误串并拒绝换场、保留旧场景；
  未声明 `cellmap` 时零 CellMap 上下文/零帧钩子/零模块接线。
- **CellMap doc v3**：`portals`（`id/cell/level/trigger/radius_m/target_scene/spawn`，v1 只
  `trigger="interact"`）、`Placement.script`（相对配置目录 `data/scripts/*.lua`）、`style.camera`
  （`mode` + `follow` rig 覆盖）；v2 兼容（`interior=0`、无 `door`），v1 拒绝；旧
  `interior/door` 退役。
- **场景档**新增 `cell_map`（相对配置目录的 doc 路径）、`camera.follow`（固定高度跟随 rig 基线）、
  `play`（每场景 `script/hero_asset/chest_asset`，与全局 `scene.lua` 的 `play` 互斥）。
- **每实体脚本**：`entity_script`（kdxgame）按脚本文件去重共享 Lua State，钩子 `on_start(id)` /
  `on_interact(id)`（无 `on_frame`）；`play_script` FFI 新增 `portal_near(x,z,level)`、
  `request_portal(id)`、`nearest_scripted_placement(x,z,range)`、`entity_event(event,id)`。
- **跟随相机**：`camera::applyCameraFollowRig` + `followCameraRequest`（不新增 CameraMode）；
  `play` 写主角位姿后更新 `CameraFollowTarget`，postCamera 尾部的跟随钩子经 `ControlDispatcher`
  写 Camera；`FollowCameraState`（`FollowCameraState.enabled/rig`）由场景档基线 + doc
  `style.camera` 覆盖投影。
- **相机输入控制权（`CameraControlHook`）**：通用 `Camera` 数据/投影/fps+trackball 数学与
  `applyCameraActions` 一份住 `camera`；`cameraSystem` 只查 registry ctx 的 `CameraControlHook`
  调用 `step`，无 hook = 无输入控制 owner（**不读 `InputActions`，不回落内核默认**）。当前相机 owner
  的子系统 controller 注册 hook 并自己检查 `FollowRigActionGate`：声明 `shader_playground`、
  非锚点 profile 且未声明 `cellmap` 时由 `wirePlaygroundSubsystem` 注册；锚点 profile 下
  结构性不注册 hook、`/camera` 409（`snapshot` 仍供 `/state`）；声明 `cellmap` 时由
  `wireCellMapStartup` 注册（联合配置按过渡判据 cellmap 优先，`/camera` 同时 409；
  完整联合模式裁决留后续 ModeStack）。

### 3.4 无头探针 `KDX_SCENE_PROBE`

语法：`tick:action[;tick:action…]`，`tick` 非降序，`action`：

- `load:<场景档>[@x,y,z]`：加载场景档，可带出生机位；
- `loadstale:<场景档>`：故意带陈旧来源期望（激励 `scene.stale_source` 拒绝）；
- `unload`：卸载当前场景进入空场景等待态；
- `quit`：正常退出。

例：
```bash
KDX_SCENE_PROBE="8:load:sceneflow_b@1,2,3;16:loadstale:sceneflow_bad;24:unload;28:load:sceneflow_a;36:quit" \
python3 tools/smoke.py shot --config-base qa/configs/sceneflow --name sceneflow --frames 36 --sync
```
日志关键行：`scene: 加载 '…' 完成（request=… generation=…）`、
`scene: 拒绝请求 …: …`、`scene: 已卸载（request=… generation=…）`、
`scene slot scope: 回收 geometry=… texture=… runtime=…（共 …）`。

---

## 4. 事务顺序与错误语义

### 4.1 加载（Load）

1. 初始场景：启动期解析的 `configs` 经状态机记为 generation 1（默认路径不额外打日志）。
2. 帧边界取意图（协议或探针）→ `submit` 单槽覆盖 → `staleSource` 对账。
3. **CPU 预检（不碰 GPU、旧场景仍在渲染）**：`loadSceneConfigProfile` 解析 scene.lua + 目标场景档、
   重读 camera.lua、应用场景档 camera 或调用方出生机位、检查模型文件存在性、已声明子系统的 CPU 预检
   （当前 = `cellmap` 时经 `precheckSubsystemsScene` 检查 CellMap 文档可解析）。
   任一失败 = `rejectPending` + 日志/协议状态行，旧场景继续。
   - 环境 HDR 缺失**不**在预检硬拒：沿用生产路径“告警 + 回落 PNG faces”的既有语义。
   - sidecar 对账、RTGI 烘焙、资产上传等只能在建场时验证的失败，走建场失败路径。
4. 预检通过 → `acceptPending` → 当前帧循环在帧边界收尾退出（`renderSystem` 调 `waitForIdle`）→
   场景世界全部析构 → `endSceneScope(true)` 归还槽位 → 下一轮装配新世界。
5. 新世界装配完成、帧循环前 `commitLoaded`（generation+1、phase=Loaded、清 `lastError`），
   按场景档/出生机位重建 Camera、实体、灯光、环境、图、RTGI；声明 `cellmap` 时再建 CellMap 会话与风格/可见性投影。
6. 建场阶段 GPU 异常 = 记录并返回 `-1` 退出进程（旧世界已在帧边界析构，不回退）；不留下半套世界。

### 4.2 卸载（Unload）

- 帧边界接受后 `waitIdle` → 世界析构 → `endSceneScope(true)` → `commitUnloaded`
  （generation+1、phase=Unloaded、activeScene 清空），进入空场景等待态。
- 空场景态没有 renderer/registry：只有持久层、编辑器协议、外壳停止旗标与探针驱动；
  可继续接受 Load 或退出。空场景上重复 Unload 是幂等兑现（generation 仍单调递增）。

### 4.3 错误码 / 归因

- `scene.stale_source`：请求携带的 `expectedSourceScene`/`expectedSourceGeneration` 与执行时状态不符；
  拒绝且不动当前场景。
- 场景档配置错误：沿用 `scene_config_profile` 既有错误串（文件不存在、未知键、来源冲突、灯数超限等）。
- 相机/出生机位错误：沿用 `camera_config` 的 `mode` 合法性与场景档/`camera.lua` 机位互斥口径。
- 模型文件缺失：`模型文件不存在: <path>`。
- CellMap 文档预检失败（仅声明 `cellmap` 时）：文档不存在/解析失败原因串，由 `precheckSubsystemsScene` 返回并写入 `lastError`。
- 拒绝经 `EditorProtocol::noteStatus("scene: " + lastError)` 写状态行并随观测快照发布。

---

## 5. 已知边界（v1）

- **单活动场景**：同一时刻只有一个场景世界；**多场景驻留 / 传送门双视图 / 跨场景同时可见暂不做**
  （对内核资源生命周期、资产预算与美术拆分都是另一级工程，后续单独立项）。
- **整场景重建代价**：换场重建资产上传、管线、加速结构、图编译、RTGI 烘焙；接受黑屏/加载停顿；
  不做增量资源复用/后台预取。
- **时间与帧号**：`FrameClock`/`SimClock` 是 `renderSystem` 局部量，换场后从 0 重新开始；
  跨场景身份由 `requestId`/`generation` 承担。
- **空场景等待态**：不泵 SDL 事件（窗口模式关闭按钮不响应；wx 外壳经 `stopRequested` 正常退出）；
  RPC 端点随场景世界销毁（RPC 属于场景世界）。
- **文档会话**：CellMap 文档按场景档 `cell_map` 指定的磁盘路径重建会话；运行时不会保存/回滚未保存编辑。
  项目清单/项目大厅/项目健康检查/从地形新建项目住游戏/编辑器层（`kdxgame` 的 `project_model` +
  `project_model_health` + `project_create`、app 的 `main:shell_state` + `main:wx` +
  `wx_project_create`），核心运行时仍只认 `configDir`；编辑器没有默认项目，启动项目由命令行
  显式传入，否则进项目大厅（见 `docs/编辑器通用设计.md` §2.1/§2.4）。
- **持久槽**：IZB/EVSSM/FSR 等持久槽由每个场景的 owner 重写描述符；默认探针配置全关时该路径未实跑覆盖。
- **RTGI 环境天空表**：沿用既有边界，运行期换 HDR 在 RTGI 烘焙在场时明确拒绝（非本次改动面）。
- **CPU 预检范围**：只覆盖解析/存在性/机位/文档可解析；不预跑 GPU 构建与 sidecar 对账。
- **同一能力被两个子系统声明**：没有启动期静态冲突检测（例如两个子系统都想要主摄像机）。当前是
  过渡判据——声明 `cellmap` 时 `shader_playground` 不注册 `CameraControlHook` 且 `/camera` 409
  （见 §2.2）；新增互斥能力时必须显式选一条优先级，不能靠声明顺序静默抢占。

---

## 6. 判据与验证入口

- `tests/test_runtime_scene.cppm`：状态机初值、spawn 往返、单槽覆盖 A→B/A→C 只执行 C、
  来源期望匹配/未填/陈旧拒绝、失败保留旧场景、generation 单调、越步调用、GPU 失败相位（M1–M8）。
- `tests/test_editor_protocol.cppm`：场景激活单槽 latest-wins、请求号单调、观测互不抹写、
  并发提交/取走不撕裂。
- `tests/test_render_target_cache.cppm`：场景槽作用域回收/复用、`freeSlot` 不二次归还、持久槽不入账（M11）。
- `tests/test_scene_profile.cppm`：`loadSceneConfigProfile` 覆盖/空串原语义/缺档响亮失败。
- `tests/test_playground_config.cppm`：`playground.lua` 严格解析/装载（多 profile、`anchor`/`rtgi_di` 可选字段与类型错、必填、未知键（含 `capture_frame`/`hot_reload` 假字段）、类型/空串、引用不存在、仓库 `configs/playground.lua` 真实三 profile、读/语法失败带路径）。
- `tests/test_subsystem_manifest.cppm`：受支持子系统清单不重不漏（`audio`/`cellmap`/`shader_playground`）与声明校验。
- 无头换场冒烟：`qa/configs/sceneflow` 配 `KDX_SCENE_PROBE`（见 §3.4），验证换场、坏档保留旧场景、
  陈旧来源拒绝、卸载后再加载、`--sync` 0 hazard 与默认路径冒烟不变。
