# 运行时场景装载/卸载与编辑器边界计划

> **状态（2026-12-18）**：**v1 已落地**（rlbase `runtime_scene` 状态机 + `editor_protocol` 单槽
> latest-wins + app `scene_host`/`scene_world` + `Resources` 场景槽作用域 + 无头探针与测试）。
> 长期边界与 API 手册 → `docs/编辑器运行时边界与API.md`；本文保留阶段/验收记录与已知边界。
>
> 上游裁决：`docs/编辑器地基_三议题_讨论稿.md` §5.4（独立加载、校验先于卸载、全局帧延续、
> 场景本地时钟从 0 起、场景照明归场景档）、`docs/室内场景渲染能力与编辑器接入_plan.md`
> （doc→app→渲染器单向投影、基础风格/cutaway 边界）、`docs/场景档_plan.md`（场景档合并链）。

---

## 1. 目标与边界

### 1.1 目标

在 app 运行时提供**场景激活/卸载**能力，并让编辑器和游戏玩法通过同一套类型化 API 驱动：

- **加载场景**：解析并校验目标场景档/场景配置，在帧边界安全点替换当前活动场景；
  支持调用方传入已解析好的出生机位（或使用场景档自身相机）。
- **卸载场景**：释放当前场景的实体世界与场景级 GPU 资源，进入空场景运行态
  （窗口、设备、编辑器外壳保持存活，可继续加载或退出）。
- **失败语义**：CPU 侧校验/解析失败 = 保留旧场景并回报归因；不出现“卸了旧的、新的没起来”的半套状态。
- **统一文档**：边界与 API 的长期唯一入口 = `docs/编辑器运行时边界与API.md`
  （本文件只记录这次实施的阶段与验收，不承载长期接口手册）。

### 1.2 非目标（本次 v1 不做）

- 不做多场景同时驻留、子场景流式分块加载、后台预取队列或无缝切换；
- 不做窗口/设备/交换链/全局采样器/Pipeline 缓存的“整引擎重启式”重载——切换期间黑屏可接受；
- 不把出生点、传送门、触发器、玩家控制器语义写进渲染器或场景运行时；
  运行时只接收**已解析的出生机位**；
- 不做场景档的照明/环境所有权迁移（按既有计划后续推进；本次沿用现有配置装载链）；
- 不做未保存编辑器文档的自动落盘/回滚；切换前由编辑器侧负责保存或明确放弃（写入统一文档）；
- 不做运行时着色器组合/管线热变体切换（特性图形态若改变，按现有图编译路径重建）。

### 1.3 分层红线

| 层 | 拥有 | 不知道 |
|---|---|---|
| 编辑器 / 文档（rlgame、rleditor） | CellMap doc、会话、脏位、面板控件、场景命令提交入口 | Vulkan、registry、渲染器对象、GPU 句柄 |
| 协议类型（rlbase 纯值） | 场景请求/快照/状态机类型；零设备零 I/O | 任何渲染后端实现 |
| app 运行时（main 分区） | 场景激活事务、持久设备层、场景实例构建/销毁、命令 drain | 不把编辑器业务规则写进渲染模块；出生点语义由调用方解析 |
| 渲染器内核（rlbase/rlgfx/rlscene/rlframe） | 中性场景资源生命周期支持：注册/注销、资源释放、槽回收、时间性状态随重建清空 | CellMap、Editor、场景档/profile、出生点 |
| 资产 / 场景档（glb、sidecar、Lua） | 物理参数、实体、灯光、相机、剖视基线 | RGL 内部 pass/binding/编辑器协议 |

---

## 2. 持久层与场景实例

### 2.1 持久层（进程/窗口生命周期，跨场景不重建）

- 启动配置中非场景归属部分：runtime / sim / input / audio 等全局配置；
- `AppContext`、`DeviceContext`、`Swapchain`、`Resources`（VMA 分配器、descriptor heap、
  深度图、持久采样槽与持久缓冲）、`GpuProfiler`；
- 窗口外壳与编辑器跨场景通道：`SDLWindow` / `PreWindow`、`EditorUiLink`、
  `EditorProtocol`、`ParamBridge`、`RuntimeSceneHost`（命令/状态/当前活动场景快照）；
- 全局配置单例（diagnostics / shadow config）与诊断账注册（`registerDiagnosticReporters` 仅一次，
  `exitDiagnostics` 仅最终退出一次）。

### 2.2 场景实例（每次加载新建、卸载整份销毁，声明序 = 逆序析构契约）

必须把当前 `main_impl.cppm` 里启动期大块装配抽成可复用的场景实例（新 app 分区，
例如 `main:scene_world` / `main:scene_host`）：

- `entt::registry` 及全部每帧 context（输入/相机/帧槽/热载钩子/可见性/物理/脚本等）；
- `SceneDataService`、`SamplerLibrary`、`Environment`、`RenderTargetCache`、`AssetTable`、
  `MeshletAssetStore`、`MeshletGeometryStore`、`RtAssembly`、`RtgiProbe`、`RtgiBake`、
  `RtGt*`、`RtgiSurface*`、`ShaderRegistry`、`UploadedAssets`、`MeshletAssembly`、
  场景网格/阴影/剔除表、`RenderBackEnd`（Renderer + ComputeRegistry + DGC + Cull + Sync）；
- 场景装配出的管线条目、图编译产物、`DebugRpcServer`、`PickingService`、
  `RgGraphEditorService`、ImGui Layer（可重建）、音频挂载（如按场景重建）、
  CellMap 会话/通道/驱动与场景级帧钩子。

**约束**：
- 默认无场景切换命令时，构建/日志/资源槽号/截图与现有启动路径逐一等价；
- 修改/抽取不得引入新的悬空引用：Renderer 引用 ShaderRegistry/AssetTable/Resources/
  SceneDataService/Environment/RT 缓存，成员声明序必须复刻现有生命周期契约；
- 显式销毁场景实例前必须 `waitForIdle()`（含 `DebugRpcServer::stop()`、图编辑服务收口）。

### 2.3 场景配置按目标重建

- 场景档加载需要支持**指定 profile 覆盖**（不是只能读 `scene.lua` 启动时的默认 profile）。
  在 `scene_config` / `scene_config_profile` 增加不破坏既有 `loadSceneConfig` 语义的入口
  （未知键/冲突检查/日志口径沿用既有规则）。
- 出生机位：调用方解析的 `SceneSpawnPoint` 经 `applyCameraPose`/`applyCameraAim` 落到
  Camera（position/target/可选 mode，重算 yaw/pitch/up）；未填字段沿用场景档/全局相机配置。
- CellMap 文档仍由现有 `wireCellMapStartup` 在场景装配中从 `configDir/data/cell_map.lua` 装载；
  加载前校验其可解析性；切换场景等价于按磁盘上的 doc 重建编辑器会话。

---

## 3. 统一 API（编辑器 / 运行时边界）

> 详细签名与长期接口手册见 `docs/编辑器运行时边界与API.md`；
> 本节锁定类型与调用方向。

### 3.1 rlbase 纯值/状态机（零设备、零 I/O，可单测）

- `SceneSpawnPoint`：调用方已解析好的出生机位（位置/注视点/可选相机模式）；
- `SceneLoadRequest { sceneProfile, spawn }`：目标场景档名（空 = 默认场景）与出生机位；
- `SceneActivationIntent`（Load / Unload 变体，携带 `requestId`、`expectedSourceScene`、
  `expectedSourceGeneration`）；`SceneLoadRequest` 含目标 profile 与 `SceneSpawnPoint`；
- `SceneHostPhase { Unloaded, Loaded, Failed }` 与 `SceneHostSnapshot`（generation、phase、
  activeScene、lastError、最近处理的 requestId）；
- `RuntimeSceneState`：用户意图 → 校验 → 待切换/待卸载 → commit/失败保留旧场景的纯状态机；
  generation 单调递增，旧场景失败不改写活动场景；同一时刻最多一个待处理意图。

### 3.2 编辑器协议（`editor_protocol`，线程安全）

- wx/编辑器线程提交入口：`submitSceneActivation(SceneActivationIntent)`（Load/Unload 统一入口）；
  场景激活**不走编辑命令 FIFO**，而是**单槽最新意图覆盖（latest-wins）**：新提交覆盖尚未取走的旧
  待处理请求，返回是否替换及旧 requestId 供观测/拒绝记账；锁内只做值赋值，不做校验/IO/GPU 操作；
- 引擎线程 `takeSceneActivation()` 取走消费；禁止面板直接触碰 registry/Vulkan；
- 观测快照新增 activeScene、scenePhase、sceneGeneration、sceneError、最近 requestId 字段，
  完整快照发布；
- 编辑器需要“保存后切换”时，由编辑器侧先完成保存并确认，再提交场景激活意图（两条车道不靠
  混排顺序保证）。

### 3.3 app 运行时入口

- `RuntimeSceneHost` 持有当前 `RuntimeSceneState`、持久设备层引用与命令 drain；
- 帧边界在安全点处理命令：CPU 校验 → 生成待切换请求 → 帧尾退出当前 `renderSystem`
  → 事务替换场景实例 → 继续帧循环；
- 渲染器只接收中性场景状态与 `FrameDrawList`，不感知场景档/出生点语义。
- `renderSystem` 增加可选的帧边界退出判据（默认空 = 零行为变化），用于安全切出当前场景循环。

---

## 4. 场景切换事务

### 4.1 加载（Load）

1. **提交**：编辑器/玩法把目标 `SceneActivationIntent`（Load + 已解析出生机位，带 requestId 与
   expectedSourceScene/Generation）交给运行时；传送门等玩法必须等上一跳 `Loaded/Unloaded`
   后再提交下一跳，不靠队列背压；
2. **陈旧性与 CPU 校验（先于任何卸载/GPU 操作）**：expectedSource 与当前 activeScene/generation
   不匹配 → 拒绝 `scene.stale_source`（不动当前场景）；目标 profile 装载合并、CellMap 文档路径/
   内容、模型与 sidecar 存在性、容量/相机机位合法性任一失败 → 记录 `Failed` + `lastError` +
   日志/协议状态，**旧场景原样继续跑**，清掉待处理意图；
3. **帧边界切换**：在帧尾安全点 `waitIdle`，退出当前帧循环；
4. **卸载旧场景**：销毁场景实例（对象按契约析构，GPU RAII 释放），回收场景自有描述符堆槽；
5. **构建新场景**：按目标配置走同一套场景装配（资产上传/图编译/BLAS/TLAS/RTGI 烘焙/
   实体注册/帧服务/CellMap/风格/可见性投影/出生机位），成功后发布 `SceneHostSnapshot`
   （generation+1、activeScene、phase=Loaded、lastError 清空）；
6. **失败**：GPU 构建阶段抛错 = 亮名返回失败退出（不保留半套世界；CPU 校验已挡掉绝大多数可预期失败）；
7. 场景切换自动清空旧场景的时间性历史（TAA/RTGI/ReSTIR/去噪/速度历史等随新实例重建）。

### 4.2 卸载（Unload）

- 校验无待处理冲突后，帧边界 `waitIdle` → 销毁场景实例 → 回收场景槽位 → 进入空场景运行态
  （`phase=Unloaded`，activeScene 清空；最小空白渲染/事件循环保持窗口与协议存活，可继续 Load 或退出）；
- 不能留下指向已销毁场景的悬空指针/句柄；空场景不得再读旧 Registry/SceneData/RT。

### 4.3 线程与帧边界

- 提交线程只入队/读快照，短临界区不做文件/GPU 操作；
- 唯一写者 = app 运行时在引擎线程帧边界执行事务；与现有 `ConfigReloadHook`/模式宿主
  同一条“帧首 drain、帧尾安全切换”纪律。

---

## 5. GPU 资源与描述符槽生命周期

1. **RAII 释放**：场景实例所有 VmaBuffer/VmaImage/AS/shader object/RT 由场景对象析构自动释放；
   必须在 `waitIdle` 后执行，防止 in-flight 帧引用。
2. **描述符槽场景作用域**：
   - 在 `Resources` 增加场景作用域记账：场景内通过 `allocSlot` 领取的 Geometry/Texture/Runtime
     槽登记为场景自有；卸载并 `waitIdle` 后一次性归还（进入段内 free-list / 可复用）；
   - **持久槽例外**：`Resources` 自身 lazy 的持久缓存槽（depth sample / IZB / EVSSM /
     FSR output / RTGI grid / RTGI surface / DI lights / velocity history / direct-GT 等）
     必须走持久分配口，不进入场景回收清单；
   - 已经 `freeSlot` 归还的槽不得重复归还；默认单场景路径的槽号序列尽量逐位不变
     （或对默认行为无可见差异）。
3. **静态/全局登记**：`render_graph_buffers` 等全局名字登记、`Resources::computeAccessLog`
   等跨场景状态必须处理陈旧句柄/重复累积，避免新场景指到旧场景资源或产生假 hazard。
4. **采样器台账**：`claimSamplerSlot` 同 owner 幂等，重建 `SamplerLibrary`/`Environment`
   同槽不撞不泄漏。

---

## 6. 验收与测试

### 6.1 离线（`just test`）

- `tests/test_runtime_scene.cppm`：状态机阳性锚点、Load/Unload 次序、校验失败保留旧场景、
  generation 单调、spawn 字段往返、**单槽覆盖（A→B/A→C 只执行 C）与陈旧 expectedSource 拒绝**、
  变异红线声明；
- `tests/test_editor_protocol.cppm`：场景激活单槽覆盖/取走/旧 requestId 回报、快照字段与 revision；
- 既有 `just test` 全绿，默认场景装配行为不被改写。

### 6.2 无头探针（真引擎 + 场景切换）

新增 app 侧无头探针（env 驱动或与现有探针同一入口习惯）与测试配置（小 proc 场景 A/B + 坏档）：

- 启动 A → 帧 N 提交 Load B（带 spawn 机位）→ 日志/快照显示卸载 A、构建 B、
  generation/activeScene 更新、相机位姿来自 spawn；
- 切回 A 或卸载后再加载，验证连续渲染 `errors=0`、无 VVL/VUID error；
  `--sync` 档 hazard 0；
- 坏场景档 Load：返回失败归因，旧场景继续渲染（截图/状态与未切换臂一致或由日志证明仍活动）；
- 多次 A↔B 切换：描述符槽回收复用，无容量耗尽/泄漏（日志槽号/内存读数可核对）。

### 6.3 门禁

- `just build`、`just test`、`just tools-check`、`just checks --strict`；
- 有设备时 `just gates` 六步全绿；默认场景冒烟/回归锚不漂移。

---

## 7. 已知边界与后续

- **v1 切换成本**：场景实例整体重建（资产上传、管线、加速结构、图编译、RTGI 烘焙随之重建），
  接受一次黑屏/加载停顿；不做增量资源复用。
- **文档归属**：完整字段表、C++/协议 API 签名、编辑器保存/脏 doc 责任、运行时调用时序、
  错误码表统一维护在 `docs/编辑器运行时边界与API.md`（已落地并作为入口）。
- **v1 已实测边界**：空场景（Unloaded）态没有 renderer/registry，不泵 SDL 事件，RPC 端点随场景销毁；
  `FrameClock`/`SimClock` 换场后从 0 重启；GPU 建场失败返回 -1 退出（CPU 预检失败才保留旧场景）；
  环境 HDR 缺失沿用告警+回落语义不进硬预检。
- **后续**：场景照明/环境所有权迁入场景档、多场景驻留/后台预取（含传送门双视图/跨场景同时可见所需的多场景驻留，v1 明确搁置：对内核资源生命周期、资产预算与美术拆分都是另一级工程，等单活动场景切换站稳后再单独立项）、RTGI 运行期天空表重烘焙、
  资产级引用计数与跨场景共享缓存、场景切换确定性（全局帧号延续与激活帧验收口径）。
