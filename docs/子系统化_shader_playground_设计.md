# 子系统化与 shader_playground 设计

> 状态（2026-12-25）：步骤 1–3 已落地——子系统清单 + `audio`/`cellmap` 显式声明；`CellMap` 出内核；`shader_playground` 子系统（profile/锚点约束/相机控制权解耦/RPC `/camera` 归属/编译配方清单热重载）；`just playground`（`just run` 别名）与门禁锚点切换；`just gates` 六步全绿。
> 已知边界：compute / ray trace / unknown 输出的热重载无安全热换路径（清单仍重编校验并明确点名跳过）；task 阶段已纳入热重载基线/契约/重建，但未做实机端到端换入；接续任务 = 按 §5.1 开工 `docs/编辑器ticket通道_设计.md`（F1 机位与 fps 帧数两条真实消费者）。
> 目标：把 `CellMap` 从主路径的内嵌分支迁成可选子系统；把 `shader_playground` 作为第 0 个编辑器和渲染研发工作台独立出来；让 `just run` 成为 just playground 的别名；把当前画面门禁锚点收进 playground 的锚点 profile。
> 相关：`docs/架构.md`、`docs/编辑器通用设计.md`、`docs/编辑器运行时边界与API.md`、`docs/控制入口与编辑器协议_设计.md`、`docs/画面基线.md`、`docs/音频系统_plan.md`。

---

## 0. 先记一条长期规则：自己写的代码不设计 C API

> **RGL 里所有自己写的代码都是一起编译的，子系统之间永远不需要设计 C API / ABI。**
> 内部边界只经 C++ 模块和值类型/接口表达，不为了“以后可能动态加载”预先造 `extern "C"` 壳、稳定结构体或函数表。**唯一需要单独过问的是跨 shared library 的多线程问题**：数据跨库、跨线程时，生命周期、内存归属和同步责任必须明确；已有的独立插件边界（音频后端、RPC 插件等）继续单独审查，不要把这套做法推广到内部子系统。
>
> 本文早先以“避免 ABI 成本”为由否决动态库，这个理由撤回——**不是压缩 ABI 成本，而是根本不需要 ABI**。`CellMap`、`shader_playground` 与核心运行时一起编译。

---

## 1. 决策摘要

1. **子系统由显式清单声明。** 有一份“全部受支持子系统”的完整清单，所有编译进程序的子系统都必须在其中声明，覆盖检查保证没有漏登记；某份配置里的 subsystems.lua 的 `return` 必须是这份完整清单的子集。返回未知名字、重复项、缺配置、缺依赖都在启动期报错。
2. **先迁 `CellMap` 出内核，再迁 `shader_playground` 出内核。** 两步分开验收，不混在一起做。
3. **`shader_playground` 只从内核拿走很少的东西：默认运行配置的选择权 + 渲染研发用摄像机（FPS / trackball）的配置与控制权。** SDL 窗口、glTF 解析、资产缓存与上传、场景世界、渲染器、通用相机数学、shader 热重载的替换机制等留在公共内核，不搬进 playground，也不要求每个子系统各带一份。
4. **`CellMap` 和 `shader_playground` 不共享一个“编辑器内核大杂烩”。** 它们只在通用子系统生命周期、输入裁决、模式栈和场景世界这些中性设施上并列；`CellMap` 有自己的编辑器摄像机与输入，playground 有自己的渲染研发观察摄像机。
5. **命令入口统一到 just playground，`just run` 只是它的别名。** 两条 bistro 画面基线是 playground 的两个命名 profile（锚点），不再是内核的默认路径；锚点定义仍只住在 `docs/画面基线.md` 和 `tools/rtgi_gate_on.py`。
6. **RPC 传输与场景端点挂载保持通用；只有摄像机操控语义归 `shader_playground`。** 不把 HTTP 插件/请求队列搬进 playground，也不把整个场景 RPC provider 绑成 playground 专属——`CellMap` 和其它编辑器同样使用 RPC。目标归属是：传输底座、场景 provider 挂载与 `/quit`、`/shot`、`/state` 等非相机端点继续住中性的场景 RPC 层；`/camera` 这类**渲染研发观察相机**的命令语义归 playground，且只在 playground 是当前相机所有者时生效。受到其它编辑器/模式拥有相机时，`/camera` 明确拒绝（状态码 + 原因），该编辑器用符合自身习性的相机控制语义（例如 CellMap 的轨道/跟随/工具占用），不能绕过模式裁决直接写通用 `Camera`。
7. **Lua 只选择和配置子系统，不加载任意本机代码。** 支持的子系统来自程序内完整清单；未知名字明确失败，不静默跳过。

---

## 2. 子系统清单与加载契约

### 2.1 两份东西，职责不同

| 东西 | 位置 | 内容 | 约束 |
|---|---|---|---|
| **受支持子系统完整清单** | 程序内唯一注册表（或由它生成的清单） | 所有已编译支持的子系统名：`shader_playground`、`cellmap`、`audio` 等 | **全部声明**；每个子系统实现必须恰好登记一次；测试保证不重不漏 |
| **某配置目录的 subsystems.lua** | 配置目录（`configDir()`） | 本次启动要加载的子系统子集，以及各自的配置入口 | `return` 必须是完整清单的**子集**；未知名字/重复/缺配置/缺依赖 = 启动失败 |

完整清单解决“新增子系统忘了进加载器”和“拼错名字静默不加载”的问题；配置里的子集解决“这次为什么加载它、配置在哪”的问题。音频今天“有 `audio.lua` 才挂载”的语义保留，但触发改为清单显式声明，不再靠文件存在判断；仍允许用配置关闭来整体回滚。

### 2.2 生命周期挂点

核心运行时只提供固定阶段的挂点，子系统不能自己在主装配函数里找位置插代码：

- 启动前：清单校验、各子系统配置解析（在设备和窗口创建前完成，错误尽早暴露）；
- 场景世界装配：实体注册前 / 实体注册后、光追启动前 / 渲染后端装配后等有名阶段；
- 帧边界：配置重载后按登记顺序调用各子系统 drain；
- 帧内：通过通用 `frame_hooks` 槽追加，不覆盖别人；
- 场景卸载：随场景世界整份析构或显式清理。

同一阶段内的顺序由清单声明顺序决定；跨阶段的先后由宿主固定，不靠调用位置巧合。两个子系统若声明同一份排斥性能力（例如都声称自己拥有交互式主场景或主摄像机）而没有显式模式切换契约，启动期报错，不按声明顺序静默抢占。

---

## 3. 第一阶段：CellMap 出内核

### 3.1 出内核的是什么

以下东西从核心运行时主路径迁进 `cellmap` 子系统：

- CellMap 文档装载、会话、通道、交互驱动、无头探针；
- `wireCellMapStartup` / `wireCellMapDrain` 两段接线及其在场景世界中的固定调用点；
- 基础风格与剖视投影、可见性基线、CellMap 相关的资产摆放目录；
- 试玩接线里依赖 CellMap 的部分（`main:play` 的 CellMap 部分归 cellmap 子系统；玩法脚本宿主作为独立能力存在）；
- 编辑器专用摄像机控制器、`input_editor.lua` 绑定与编辑器模式归属；
- wx 外壳里的 CellMap 面板适配。

核心运行时和通用场景世界保留：中性的场景配置/场景世界装载、ECS、资产与渲染管线、通用 `Camera` 数学/投影、输入快照、控制裁决器与模式栈、通用 `frame_hooks`、编辑器协议类型（`rleditor` 作为中性协议层可以保留，供任意编辑器使用）。

### 3.2 去掉的隐式判据

- 删除“配置目录里存在 `data/cell_map.lua` ⇒ 自动加载编辑器接线”的判断。**文档是数据，不能充当子系统开关。**
- `main_scene_world`、`main_wiring`、`main_scene_host` 不再无条件 import/call `CellMap` 类型与函数；是否加载完全由 subsystems.lua 决定。
- 地图文档路径仍属于场景/profile 数据（哪张图配哪份地图），但“启不启用 cellmap 子系统”由清单决定；没有 cellmap 子系统的配置目录里放了地图文件也不会自动接线。
- 需要 CellMap 的既有配置目录（如 `qa/configs/mesh_cell` 等）显式在 subsystems.lua 中声明 `cellmap`，原有编辑、试玩、无头探针和换场预检照旧通过。

### 3.3 验收

- 未声明 `cellmap`：零 CellMap 上下文、零帧钩子、零模块接线；普通场景与当前行为一致。
- 声明 `cellmap`：既有编辑器探针、试玩和换场验收全部通过。
- 源码/依赖检查能证明主路径不再出现 `CellMap` 业务类型与固定调用点；只允许通用注册表知道“有个叫 cellmap 的子系统”。

---

## 4. 第二阶段：shader_playground 出内核

### 4.1 定位：第 0 个编辑器

`shader_playground` 与 `cellmap` 平级，是第 0 个编辑器，也是渲染研发工作台：

- 加载一个模型，使用渲染研发用的 FPS 或 trackball 观察；
- 随便改 `.slang`，编译后随时热重载 SPV 查看效果；
- 承载当前 `just gates` 的画面锚点职能。

“第 0 个编辑器”不意味着它要拥有完整项目/文档/撤销栈，也不意味着它依赖 `rleditor` 的 wx 面板。它拥有自己的小型工作状态（模型/profile、观察相机模式与参数、要监视的 shader、热重载开关与编译状态），单向投影到中立的场景世界；渲染仍走同一条渲染器与渲染图路径，不另开渲染循环。

### 4.2 出内核的部分刻意很小

只把**策略和归属**拿出去，不把公共基础设施搬出去：

| 归 `shader_playground` 子系统 | 留在公共内核 |
|---|---|
| 默认运行 profile 的选择（不再由内核默认指向 bistro） | SDL 窗口/设备/交换链 |
| 渲染研发用 FPS / trackball 摄像机的控制权、配置、输入动作绑定、模式切换 | 通用 `Camera` 数据、投影、`fps` / `trackball` 数学函数（一份，不复制） |
| 热重载的开关、监视范围、编译状态与用户可见反馈 | glTF 解析、资产缓存/上传、纹理池、场景世界、渲染器、渲染图 |
| 渲染研发观察相机的命令语义与端点（`/camera`，以及 `/state` 相机段的 playground 快照） | 场景作用域 RPC provider 挂载、端点集合、HTTP 插件、请求队列、超时、`/quit` 与 `/shot`/`/state` 等非相机端点（CellMap 与其它编辑器照常使用） |
| playground 自己的 profile / 锚点 profile 数据与状态 | 输入快照、控制裁决器、模式栈、帧钩子 |
| 锚点运行时结构性关闭交互与热重载的约束 | shader 热重载的编译/校验/帧边界换入机制（可复用服务，不是 playground 私有实现） |

这里有一个实际改动点需要说清：今天核心启动流程会默认加载 `configs/scene.lua` 的 bistro 场景档，并把 `camera.lua` 的场景机位套到相机上。要让“没有 playground 子系统时内核不默认打开 bistro”，需要把“默认选哪份场景/机位配置”的决定改成由声明了场景/视图能力的子系统提供，核心保留中性的配置装载与投影机制。这是小改动，但它是“默认运行配置出内核”的实体，不只是把配置文件挪个目录。

### 4.3 相机彻底解耦

- 通用相机数学与投影继续住公共层，只保留一份；编辑器与 playground 都用它，不复制矩阵公式。
- **FPS / trackball 摄像机作为“渲染器研发用观察相机”归 playground 所有**：动作名归 playground，参数与速度配置归 playground，Playground 模式下只有它消费观察相机动作。
- **CellMap 编辑器有自己的专用摄像机控制器与视图策略**（轨道、跟随、工具占用等），输入绑定由 cellmap 子系统自己的配置提供，不依赖 playground 的模式、配置或摄像机控制器。
- 控制裁决器/模式栈决定当前模式谁拥有相机：`just run` 只起 playground 模式；wx 编辑路径起编辑器模式；试玩路径起试玩模式。被遮挡或拒绝的请求要有原因，不静默丢。
- 这样渲染器研发的 FPS/trackball 不再寄生在编辑器路径上，编辑器也不再被迫继承渲染研发的相机语义。

### 4.4 热重载

由 playground 子系统决定启用与监视范围；底层热重载机制留在公共内核并绑定到场景世界的帧边界。要解决当前 L1 的三个限制：

1. **编译配方单一来源**：CMake 里 `rgl_shader` / `rgl_shader_specialize` / `rgl_shader_defined` 的产物声明在构建期生成清单（源文件、输出 SPV、特化/宏定义、依赖闭包）。热重载器按清单编译，不再从 SPV 文件名反推 `.slang`，也不复制一份 `SLANG_FLAGS`。
2. **覆盖各种变体与阶段**：mesh、frag、compute、task 等阶段与特化/宏定义变体都按清单处理；无法安全热换的条目明确点名跳过。
3. **失败保留旧管线**：编译失败、接口签名变化、新管线创建失败都保留在役管线并上报原因；接口契约变化的第一版明确提示需要重启/重建，不静默换半套。

### 4.5 RPC 归 playground 管理

#### 之前 RPC 重构到了哪里

RPC 做过两层重构，但**只拆了传输与 schema，没有改场景能力归属**：

- **传输/宿主流**：HTTP 服务器在独立插件 `plugins/rpc/plugin`（`rglrpc`）；队列、超时、停机结算、帧边界 `poll()` 在 `plugins/rpc/host`（`rlrpc_host`）；纯值类型在 `rgl/base/debug_rpc.cppm`；app 持久的插件宿主与 `/quit` 分流在 `rgl/app/main_rpc.cppm`（`AppRpc`），由 `main_scene_host` 启动和驱动。
- **协议单源化**（`docs/rpc_单源_plan.md`）：端点、方法、超时、请求/响应字段的唯一来源是 `rgl/rpc_schema.lua`，经 `just reflect` 生成 `rgl/generated/rpc_schema_generated.cppm`、`rpc_schema.json`、`rpc_schema.md`，注册、分发、超时和形状校验都消费生成物。
- **场景 provider 本体**仍在 `rgl/frame/debug_rpc_exec.cppm` / `debug_rpc_exec_impl.cppm` 的 `makeSceneRpcProvider`，由 `main_scene_world::wireFrameBoundaryServices` 注册到 `SceneWorldIo::rpcSetProvider`；相机端点仍住在 `git:rgl/frame/debug_rpc_camera.cppm`，直接读写内核 `Camera` ctx，并假定 `fps` / `trackball` / `frameDolly` 那套渲染研发相机语义。

所以“RPC 会操控摄像机”这条线今天没有归属：`/camera` 绕过了未来 playground 的相机控制器，直接改通用 `Camera` 上下文。

#### 目标归属

- **核心/通用场景层保留 RPC 传输底座与场景 provider 挂载**：插件加载、请求队列、超时、`/quit`、无场景时保持可退出的能力；场景作用域 provider 的注册/注销与非相机端点继续中性，`CellMap` 或以后别的编辑器加载时也照常拿到 RPC，不依赖 playground 在场。`/quit` 没有场景世界也要能用，自动化工具也依赖它，不应绑在 playground 上。跨 shared library 的线程边界（HTTP 插件线程 ↔ 引擎线程）属于 §0 要求单独审查的那一类，继续单独审查。
- **`shader_playground` 只拥有 `/camera` 这类“渲染研发观察相机”的命令语义**：它写入/读取的是 playground 相机状态（模式、位置/目标/朝向、fov、帧驱动等），经 playground 的相机控制器生效；`/camera` 不是直接改通用 `Camera` 上下文的通用命令。`/state` 的 playground 相机快照也从同一份编码生成（若其它编辑器需要自己的相机状态输出，由该编辑器提供符合自身语义的段/端点，不假装成 playground 语义）。未声明 playground 时场景 RPC 仍可按通用能力提供非相机端点，但 `/camera` 不是 playground 的可用端点（明确 404/不可用）。
- **/camera 变成 playground 相机命令**：`debug_rpc_camera` 从 `rlframe` 的通用层迁到 playground 子系统。只有 playground 是当前相机所有者时它才接受；否则明确拒绝（409/不可用 + 原因），不能绕过模式裁决直接写 `Camera`。
- **相机所有者冲突显式处理**：如果当前是 CellMap 编辑器拥有相机（编辑器模式），`/camera` 必须明确拒绝。CellMap 自己若需要 RPC 操控相机，走自己的摄像机控制语义/端点，不复用 playground 的观察相机语义。
- **端点实现不必全部搬进 playground**：`/shot`、`/shotburst`、`/readback`、`/gt-direct`、`/resize`、`/param`、`/graph/*`、`/sim/*`、`/decorate` 等处理器继续住各自的中性模块；场景 RPC provider 的挂载也留在通用层。`rgl/rpc_schema.lua` 仍是所有端点的唯一来源；覆盖检查要保证已挂载场景 RPC 时完整注册 schema 声明的可用端点，缺注册直接报错而不是 404 悬空（playground 专属的 `/camera` 只在其声明/所有者条件满足时开放）。
- **自动化工具同步**：`tools/smoke.py`、`tools/regress.py`、`tools/velocity_check.py`、`tools/cpu_baseline.py` 等通过 RPC 采集的工具，其 staging 配置必须显式声明 `shader_playground`（它们本来就跑 playground profile/锚点）；漏声明会导致 `/camera` 等 playground 端点不可用或场景能力缺失并响亮失败，不能回落到通用内核。其它编辑器（如 CellMap）的 staging 配置则必须声明 `cellmap`，且它们的 RPC 采集不依赖 playground 相机语义。

### 4.6 命令与 profile

- just playground 是正式入口；`just run` 是它的别名，不再有第二条启动语义。
- 两条当前 bistro 画面基线是 playground 的两个命名 profile（如外景 GI 的 `wetground` 机位、室内 DI），供基线/门禁命令选择；它们是数据配置，不是内核默认值。
- 交互默认 profile 与锚点 profile 分开：改交互默认模型/机位/体验不会改到锚点，反之亦然。
- `just baseline-ext`、`just baseline-int`、`just rtgi-gate-on`、`just regress` 通过明确 profile 选择 playground 的锚点配置；锚点画面定义、判据和阈值仍只住 `docs/画面基线.md` 与 `tools/rtgi_gate_on.py`，不复制进 playground。

### 4.7 锚点运行时约束

锚点 profile 必须从结构上固定：

- 固定场景档/模型/环境/灯光/机位，不依赖交互默认 profile；
- 禁用交互相机输入、禁用 shader 热重载；
- 使用固定的采集帧号；
- 启动日志明确写出加载的子系统、profile 名、热重载关闭状态，供门禁日志核对。

这样门禁检验的是 `just run` 同一条核心路径，而不会被开发者当前打开的交互 profile 或改到一半的 shader 污染。

---

## 5. 分步实施与验收

### 步骤 1：清单骨架 + CellMap 出内核

1. 立“受支持子系统完整清单”与 subsystems.lua 子集校验；把 `audio` 按新声明方式迁移，验证“未声明 = 零挂载”不变。
2. 按第 3 节迁 `CellMap`：去隐式文档判据、去主路径固定调用、搬家编辑器相机/输入/驱动/探针；需要 CellMap 的配置目录补声明。
3. 验收：旧编辑/试玩/无头探针全绿；未声明路径零接线；`just gates` 画面与日志不变。

### 步骤 2：shader_playground 出内核

1. 按第 4 节立 playground 子系统：profile 配置、场景世界投影、FPS/trackball 观察相机归属、热重载开关/状态；只拿走默认运行配置与相机控制权，不动 SDL/glTF/渲染器/相机数学/热重载机制。
2. 把 `/camera` 相机端点语义迁到 playground：操作 playground 相机状态/控制器，`/state` 的 playground 相机段共用同一份编码；RPC 传输、场景 provider 挂载与非相机端点留通用层（CellMap/其它编辑器照常可用）；非 playground 拥有相机时 `/camera` 明确拒绝。
3. 统一入口 just playground，`just run` 设为别名；把两条 bistro profile 归到 playground 锚点 profile。
4. 完成编译配方清单与热重载对特化/变体/各阶段的支持。
5. 验收：改 shader 逻辑能热换看到效果；编译失败保留旧画面；接口契约变化明确拦下；锚点 profile 下热重载/交互结构性关闭；`smoke/regress/imgqa/velocity-check` 在声明 playground 的 staging 配置下全部通过；未声明 playground 时 `/camera` 明确不可用，但 `CellMap` 等已声明子系统的通用场景 RPC 与非相机端点照常工作。

### 步骤 3：门禁与锚点切换

1. `baseline-ext` / `baseline-int` / `rtgi-gate-on` / `regress` 改用 playground 的锚点 profile。
2. 验收：既有画面锚点按当前口径通过；修改交互默认 profile 不影响锚点结果；改动锚点 profile 的阳性/反向用例能变红；`just gates` 六步全绿。

### 5.1 核心运行时 API 的参照与暂缓项

- **核心运行时 API 以 `docs/编辑器运行时边界与API.md` 为参照与唯一登记入口**：本文只定义子系统化后的归属与生命周期阶段；新增/迁移的运行时边界 API 先对齐该文档已登记的 `runtime_scene` / `editor_protocol` / `main:scene_host` / `main:scene_world` 形状，不另造第二套平行的 API 词汇。
- **两条旧功能的临时失效已获允许**：① `F1`（`debug_log_pose` 把当前机位打成 `[camera_saved]`）仍是内核相机动作消费，属于要迁出内核的编辑器消费者；② 参数面板的帧率（fps）读数目前由编辑器侧直接读引擎时钟/快照，也需要跨边界的一次性查询能力。迁移期间这两条可以暂时失效/降级（不阻塞子系统化与门禁），但不得回摆进内核。
- **ticket 通道排期到当前任务结束**：这两条功能使一次性操作回执的需求从一条变成两条（此前只有 fps 帧数，需求不大）。因此把 `docs/编辑器ticket通道_设计.md` 的落地排到**当前子系统化任务（步骤 1–3）结束之后的第一项**；步骤 1–3 不实现 ticket 代码，只保留允许上述两条功能暂时失效的口径，并在收口时把 ticket 通道作为接续任务开工，复用这两条真实消费者验收（恰好一次、FIFO、队满拒绝、停机取消、二次 poll）。

---

## 6. 对“playground 出内核很小”的补充判断

同意这个判断：不建议为了子系统化把 SDL、glTF、资产管线、场景世界或渲染器从内核搬出去。那些是共享基础设施，搬出去只会让 `CellMap` 和 playground 要么互相依赖，要么各自复制一套，反而破坏只有一条渲染路径的约束。

保留意见只有两点，且都属于“小但真实”的边界工作：

1. **默认运行配置不只是文件搬家**：目前“默认场景/机位”由核心启动流程直接选 bistro；要让没有 playground 时内核不默认打开任何观察场景，需要把“选择默认 profile/机位”的决定移到子系统，核心只保留中性装载机制。
2. **相机是控制权解耦，不是数学重写**：通用相机数学留内核一份；搬走的是谁配置、谁消费输入、谁拥有当前模式下的相机控制器。若把数学也搬进 playground，编辑器会被迫依赖 playground 或复制公式，这与目标相反。

---

## 7. 明确不做

- 不为内部子系统设计 C API / 稳定 ABI；不把 `CellMap` / `shader_playground` 做成动态库插件。
- 不把 SDL、glTF、资产系统、场景世界、渲染器和渲染图拆进编辑器或 playground。
- 第一版不让 playground 拥有完整项目、文档、撤销栈或 wx 面板体系。
- 不让锚点定义出现第二份副本；锚点数据归 playground profile，锚点语义与判据仍归 `docs/画面基线.md` 与门禁工具。
- 不保留“核心默认还是 bistro，只是叫 playground”的双路径；默认观察体验只有 playground 一条归属。
