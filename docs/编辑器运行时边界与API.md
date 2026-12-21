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

- **核心运行时**（`rgl/app` 组合根 + 通用基础机制）：持久设备/窗口层、输入权威与模式栈、帧号与时间/
  固定步调度、场景激活生命周期、子系统装配与卸载；它随成品交付给用户，按游戏需要加载或跳过子系统。
- **子系统**（渲染、资产、物理、音频、玩法脚本、渲染图扩展）：由核心运行时装配；渲染子系统（`rlbase`/`rlgfx`/`rlscene`/`rlframe`）
  只消费中性的场景资源、可见性掩码、绘制契约与渲染图声明，**不 import CellMap/Editor，不认识场景档/出生点语义**；
  物理/音频/玩法脚本等按配置或场景声明挂载或完全跳过（见 `docs/架构.md` §1.4）。
- **编辑器/文档**（`rlgame`、`rleditor`）：CellMap doc、编辑会话/撤销/保存/脏位、场景激活意图的提交方；
  不直接碰 Vulkan、registry、Renderer、GPU 句柄；编辑器产出的 doc/配置/Lua 脚本/渲染图扩展/资产 sidecar
  随成品一起打包，由核心运行时加载（见 `docs/架构.md` §3）。
- **协议/纯值层**（`runtime_scene`、`editor_protocol`）：跨线程场景意图、场景宿主快照、状态机；
  零设备、零 I/O、零 ECS。
- **app 运行时**（`main:scene_host` / `main:scene_world` / `main:impl`）：唯一执行场景装载/卸载事务、
  把 doc/配置单向投影成中立场景与渲染状态的地方；渲染子系统内核不反向 import app/rlgame/rleditor。

### 1.1 模块归属与依赖方向

| 模块 | 层 | 职责 | 明确不做 |
|---|---|---|---|
| `runtime_scene` | rlbase | `SceneSpawnPoint` / `SceneLoadRequest` / `SceneUnloadRequest` / `SceneActivationIntent` / `SceneHostSnapshot` / `RuntimeSceneState`（单槽 latest-wins 状态机） | 不读文件、不碰设备、不建 registry、不做跨线程锁 |
| `editor_protocol` | rleditor（rlgame/editor） | 线程安全单槽场景意图提交/取走、场景快照发布、请求号分配、编辑命令 FIFO 保持原样 | 不执行换场、不校验场景档、不碰渲染器 |
| `main:scene_host` | app（持久层） | 意图来源（协议 / 无头探针）、来源期望对账、CPU 预检、先校验后卸旧、空场景等待、驱动世界循环 | 不把场景业务规则塞进渲染内核；不持有场景 GPU 资源 |
| `main:scene_world` | app（场景实例） | 单个场景世界的一次装配 + 帧循环；返回即整个场景世界析构 | 不跨场景保留状态（除经持久层传入的引用） |
| `main:impl` | app（持久层） | 配置/窗口、Vulkan 实例/设备/交换链/Resources、`GpuProfiler`、编辑器协议宿主、`runSceneHost` 外层 | 不持有场景 registry / 渲染器 / 资产表 |
| `scene_config` / `scene_config_profile` | rlbase | `loadSceneConfigProfile(path, profileOverride)` 支持按名字覆盖场景档选择键 | 不改既有 `loadSceneConfig` 语义；不碰设备 |
| `vk_resources` | rlgfx | `beginSceneScope` / `endSceneScope` 场景槽记账与回收；持久缓存槽走持久分配口 | 不回收持久槽；不在帧路径做批量回收 |
| `ecs::renderSystem` | rlframe | 新增可选 `frameBoundaryLeave` 帧边界退出判据（默认空 = 零变化） | 不认识场景宿主/场景档 |
| `compute_access_log` | rlbase | `clear()` 只在场景重建边界调用（槽号跨场景复用，避免旧记录派生假 hazard） | 不做每帧清空 |

> 子系统加载/跳过的条件（渲染常驻、物理按 `entities[].physics`、音频按 `audio.lua` 动态插件、玩法脚本按 `play` 块、
> 渲染图 Lua 扩展按配置门）见 `docs/架构.md` §1.4；打包边界与编辑器产物目录见同文 §3。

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
  （门 = `diagnostics.rpc`；门关/缺插件零监听，`RpcHost` 宿主支持库 + 独立 `rglrpc` 插件）。

### 2.2 场景世界（`runSceneWorld`，每次加载新建、卸载整份销毁）

`entt::registry` 及全部每帧 context、`SceneDataService`、`SamplerLibrary`、`Environment`、
`RenderTargetCache`、`AssetTable`、`MeshletAssetStore` / `MeshletGeometryStore`、`RtAssembly`、
`RtgiProbe` / `RtgiBake` / `RtGt*` / `RtgiSurface*`、`ShaderRegistry`、`UploadedAssets`、
`MeshletAssembly` 与场景网格/阴影/剔除表、`RenderBackEnd`（Renderer/ComputeRegistry/DGC/Cull/Sync）、
`CompiledGraphResult`、场景作用域 RPC provider（`RpcProviderLease`，注销时结算在途 503）、`PickingService`、
`RgGraphEditorService`、ImGui Layer、音频挂载、CellMap 会话/通道/驱动、场景级帧钩子与风格/可见性基线。

- 声明序即析构逆序：与原先一次性启动装配保持同一契约（`Renderer` 引用 `ShaderRegistry` /
  `AssetTable` / `SceneDataService` / `Environment` / RT 缓存等，不能提前析构）。
- 退出帧循环时 `Renderer::waitForIdle()`；场景世界返回后其全部 RAII 对象已析构，
  随后 `Resources::endSceneScope(true)` 才整批归还场景自有描述符槽。
- 场景重建自动清空时域历史（TAA / RTGI / ReSTIR / 去噪 / 速度历史等随新世界重新建立）；
  `computeAccessLog().clear()` 清掉旧世界的访问记录；`render_graph_buffers` 的名字/句柄按名覆盖，
  sampler 台账按 owner 幂等（重建后拿回同槽）。

---

## 3. API 手册

### 3.1 `runtime_scene`（rlbase，纯值/状态机）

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
- **分层现状与待修项**：`editor_protocol` 属 rleditor（可用 rlbase 的控制裁决/模式/输入原语与 rlgame 的纯值类型），
  不是 rlbase 模块；当前它同时携带 CellMap 专属载荷（`CellMapStyle`/`Portal`/`CellLink` 等），第二个编辑器不能直接复用。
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
- `ecs::renderSystem(..., onFrame = {}, frameBoundaryLeave = {})`：每帧末尾（统计之后）询问
  `frameBoundaryLeave`，true = 与 `AppExit` 同一收尾路径退出（循环外 `waitForIdle`）。默认空 = 零变化。
- `Resources::beginSceneScope()` / `endSceneScope(bool recycle = true)` / `sceneScopeDepth()` /
  `sceneOwnedSlotCount()`：场景作用域内 `allocSlot` 记入场景账，`freeSlot` 即时出账；
  `endSceneScope(true)` 批量归还到各段 free-list（最小号优先）；`recycle=false` 仅进程最终退出用。
  调用前必须已 `waitIdle` 且场景世界已析构。
- `main::precheckCellMapDoc(relativePath = "data/cell_map.lua")`：装载前复用 CellMap 解析链，
  不发布、不建池；`cellMapDocPresent(relativePath)` 同参。文档路径来自场景档 `cell_map` 键
  （`SceneConfig::cellMapPath`），装配期经 registry ctx 的 `CellMapDocPath` 传给 `main:cell_map`
  的装载/保存/预检；缺省仍 `data/cell_map.lua`。
- **CellMap doc v3**：`portals`（`id/cell/level/trigger/radius_m/target_scene/spawn`，v1 只
  `trigger="interact"`）、`Placement.script`（相对配置目录 `data/scripts/*.lua`）、`style.camera`
  （`mode` + `follow` rig 覆盖）；v2 兼容（`interior=0`、无 `door`），v1 拒绝；旧
  `interior/door` 退役。
- **场景档**新增 `cell_map`（相对配置目录的 doc 路径）、`camera.follow`（固定高度跟随 rig 基线）、
  `play`（每场景 `script/hero_asset/chest_asset`，与全局 `scene.lua` 的 `play` 互斥）。
- **每实体脚本**：`entity_script`（rlgame）按脚本文件去重共享 Lua State，钩子 `on_start(id)` /
  `on_interact(id)`（无 `on_frame`）；`play_script` FFI 新增 `portal_near(x,z,level)`、
  `request_portal(id)`、`nearest_scripted_placement(x,z,range)`、`entity_event(event,id)`。
- **跟随相机**：`camera::applyCameraFollowRig` + `followCameraRequest`（不新增 CameraMode）；
  `play` 写主角位姿后更新 `CameraFollowTarget`，postCamera 尾部的跟随钩子经 `ControlDispatcher`
  写 Camera；`FollowCameraState`（`FollowCameraState.enabled/rig`）由场景档基线 + doc
  `style.camera` 覆盖投影。

### 3.4 无头探针 `RGL_SCENE_PROBE`

语法：`tick:action[;tick:action…]`，`tick` 非降序，`action`：

- `load:<场景档>[@x,y,z]`：加载场景档，可带出生机位；
- `loadstale:<场景档>`：故意带陈旧来源期望（激励 `scene.stale_source` 拒绝）；
- `unload`：卸载当前场景进入空场景等待态；
- `quit`：正常退出。

例：
```bash
RGL_SCENE_PROBE="8:load:sceneflow_b@1,2,3;16:loadstale:sceneflow_bad;24:unload;28:load:sceneflow_a;36:quit" \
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
   重读 camera.lua、应用场景档 camera 或调用方出生机位、检查模型文件存在性、CellMap 文档可解析。
   任一失败 = `rejectPending` + 日志/协议状态行，旧场景继续。
   - 环境 HDR 缺失**不**在预检硬拒：沿用生产路径“告警 + 回落 PNG faces”的既有语义。
   - sidecar 对账、RTGI 烘焙、资产上传等只能在建场时验证的失败，走建场失败路径。
4. 预检通过 → `acceptPending` → 当前帧循环在帧边界收尾退出（`renderSystem` 调 `waitForIdle`）→
   场景世界全部析构 → `endSceneScope(true)` 归还槽位 → 下一轮装配新世界。
5. 新世界装配完成、帧循环前 `commitLoaded`（generation+1、phase=Loaded、清 `lastError`），
   按场景档/出生机位重建 Camera、实体、灯光、环境、图、RTGI、CellMap 会话与风格/可见性投影。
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
- CellMap 文档解析失败：`cell_map 文档解析失败（详见上方日志）`。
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
  项目清单/项目大厅/项目健康检查/从地形新建项目住游戏/编辑器层（`rlgame` 的 `project_model` +
  `project_model_health` + `project_create`、app 的 `main:shell_state` + `main:wx` +
  `wx_project_create`），核心运行时仍只认 `configDir`；编辑器没有默认项目，启动项目由命令行
  显式传入，否则进项目大厅（见 `docs/编辑器通用设计.md` §2.1/§2.4）。
- **持久槽**：IZB/EVSSM/FSR 等持久槽由每个场景的 owner 重写描述符；默认探针配置全关时该路径未实跑覆盖。
- **RTGI 环境天空表**：沿用既有边界，运行期换 HDR 在 RTGI 烘焙在场时明确拒绝（非本次改动面）。
- **CPU 预检范围**：只覆盖解析/存在性/机位/文档可解析；不预跑 GPU 构建与 sidecar 对账。

---

## 6. 判据与验证入口

- `tests/test_runtime_scene.cppm`：状态机初值、spawn 往返、单槽覆盖 A→B/A→C 只执行 C、
  来源期望匹配/未填/陈旧拒绝、失败保留旧场景、generation 单调、越步调用、GPU 失败相位（M1–M8）。
- `tests/test_editor_protocol.cppm`：场景激活单槽 latest-wins、请求号单调、观测互不抹写、
  并发提交/取走不撕裂。
- `tests/test_render_target_cache.cppm`：场景槽作用域回收/复用、`freeSlot` 不二次归还、持久槽不入账（M11）。
- `tests/test_scene_profile.cppm`：`loadSceneConfigProfile` 覆盖/空串原语义/缺档响亮失败。
- 无头换场冒烟：`qa/configs/sceneflow` 配 `RGL_SCENE_PROBE`（见 §3.4），验证换场、坏档保留旧场景、
  陈旧来源拒绝、卸载后再加载、`--sync` 0 hazard 与默认路径冒烟不变。
