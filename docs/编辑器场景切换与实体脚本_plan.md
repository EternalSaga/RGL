# 编辑器：门/楼梯场景切换 + 每实体 Lua 脚本（计划草案）

> **状态（2026-12-20 计划 / 2026-12-21 落地）**：本工作树只碰编辑器侧
> （`rgl/game/`、`rgl/app/` 编辑器接线、`rgl/base/` 纯值、配置/qa/文档），
> **不改渲染内核、shader、pass/图特性**（主 worktree 正在改渲染）。
> 场景切换、剖视可见性、Lua FFI 都复用现有能力；缺口只补编辑器与玩法接线。
>
> **实施（2026-12-21）**：P0–P3 主体已落地（CellMap v3 / 场景档 `cell_map`+`play` /
> 玩法激活车道 / 通用试玩控制器与 portal/实体事件 FFI / `entity_script` 宿主 / 场景实体转
> Placement / 跟随相机 rig 与控制收敛 / 室内外验收配置与无头冒烟）；API 摘要见
> `docs/编辑器运行时边界与API.md`，验收配置 `qa/configs/{village_exterior,interior_ground,interior_upper,interior_walk}`。
>
> 上游：`docs/编辑器运行时边界与API.md`、`docs/网格编辑器_语义与进度.md`、
> `docs/网格编辑器_网格尺度与摆放_研究.md`、`docs/脚本长期规划.md`、
> `docs/室内场景渲染能力与编辑器接入_plan.md`、`goldensun_assets/two_story_interior/`。
>
> **已拍板（2026-12-20）**：楼层按 scene profile 拆分；门/楼梯口按 **E 交互**触发（`interact`）；
> 每实体脚本只挂 CellMap `Placement`；实体脚本 v1 不做 `on_frame`（网格编辑器用不上每帧钩子）；
> 增加「场景实体转 Placement」转换；增加固定高度跟随主角的摄像机（旋转可选）。

---

## 0. 结论速览

目标流程：

```text
村庄外景（village_exterior）
   │  走到某栋建筑门口附近、按 E 交互（portals.interact）
   ▼  场景切换（SceneActivationIntent，现有 scene_host）
室内一楼（interior_ground）
   │  沿东侧楼梯逐格上楼（CellMap level + links，楼梯顶平台按 E 交互）
   ▼  场景切换
室内二楼（interior_upper）
   │  回程门/楼梯口按 E 回一楼，一楼出口按 E 回村庄
```

- **楼层 = 场景档 + 各自一份 CellMap doc**（v1 推荐）：`two_story_interior` 的
  `interior_ground_floor.glb` / `interior_upper_floor.glb` 本来就分开导出，渲染器的
  场景切换已有 CPU 预检、来源期望、出生机位、整世界重建；CellMap 的 `level` 是
  「每格一个表面层号」，**不能表达同一 x/z 上下两层重叠**，所以不做同场景双层 doc。
- **场景档新增 `cell_map` 路径键**：当前 CellMap 文档路径写死 `configDir()/data/cell_map.lua`，
  多场景必须让每个 scene profile 指向自己的 doc（缺省仍回落 `data/cell_map.lua`，旧场景逐位不变）。
- **CellMap doc 升 v3**：新增 `portals`（门/楼梯口触发器）与 `Placement.script`（每实体脚本绑定）；
  旧 `Placement.interiorMap/doorCell` 无消费者，退役为单一真相源 `portals`。
- **编辑器新增**：Portal/Link 编辑工具、场景状态/切换面板、试玩中的触发换场、实体脚本面板；
  **场景实体 → Placement 转换**（美术已摆好的柜子/房子不删不重摆）；**跟随摄像机**（固定高度、
  跟随主角、旋转可选）+ 编辑器摄像机覆盖调整。
- **运行时新增**：玩法侧场景激活车道（现在只有编辑器协议和无头探针两个来源）、
  通用试玩控制器（当前 `play_demo.lua` 硬编码村庄+宝箱，室内没有宝箱就接不上）、
  每实体事件驱动 Lua 宿主（不是每实体每帧热循环）、跟随摄像机模式与无目标池停车语义修正。

---

## 1. 现状基线（已核对代码/文档）

| 能力 | 现状 | 本计划要补的缺口 |
|---|---|---|
| 场景切换 | `runtime_scene` 状态机 + `EditorProtocol::submitSceneActivation` 单槽 latest-wins + `main:scene_host` CPU 预检/先校验后卸旧/出生机位 + `RGL_SCENE_PROBE` | 编辑器 UI 没有提交入口；**玩法/脚本没有提交来源**；协议要求调用方自己等 snapshot；场景切换只认固定 `data/cell_map.lua` |
| CellMap | `level/flags/terrain/placement/links`；`mesh_play_rules::canStep` 已支持显式 link 跨层；`cellCenterWorld/levelSurfaceY` 支持层高 | 编辑器没有 link/portal 编辑工具；文档路径按场景分离；v1 无重叠双层；地形/楼梯 doc 需先由资产布局生成或导入 |
| 试玩 | `play_script` 单个 Lua 状态机，`play_demo.lua` 硬编码村庄出生格/主角/宝箱；`main:play` 要求 hero+chest 资产与宝箱摆放都存在 | 室内场景没有 chest 会 `warnPlay` 不接线；需要通用控制器（hero 必填、chest 可选）+ 门/楼梯触发 + 玩法换场 FFI |
| 室内资产 | `two_story_interior`：地面 y=0.15、二楼 y=3.35（差 3.2m），东侧 15 级踏步+第16级=二楼面（踢面 0.20m）；ground/upper 分开 glb；glb 节点 extras 带 `visibility_group`/cutaway 元数据；渲染侧 P3 剖视已落地 | 还没有室内 `cell_map` doc；需要按布局生成 ground/upper 两份 doc + 场景档（含花园/灯光/剖视） |
| 每实体脚本 | 只有 scene 级 `play.script`；没有 placement 绑定、没有宿主、没有事件分发；`just lua-stub` 两套 FFI（physics/play） | 新增 `Placement.script`、实体脚本宿主、事件钩子、FFI stub 第三项、编辑器脚本面板 |
| 资产位置 | 建模在 NAS `/home/robin/mounts/robin-nas/raid5/goldensun_assets/`（`village_fantasy`、`two_story_interior`） | 验收配置只引用/拷贝说明，不把大 glb 提交进仓；沿用现有 `build/rgl/models/` 暂存方式 |

---

## 2. 场景切换与楼层

### 2.1 场景与文档归属

每个可玩场景 = 一个 scene profile + 一份 CellMap doc：

| 场景档（暂名） | `cell_map` | 内容 |
|---|---|---|
| `village_exterior` | `data/cell_map_village.lua` | 现有村庄地形/摆放（从 `qa/configs/village*` 演进） |
| `interior_ground` | `data/cell_map_interior_ground.lua` | `interior_ground_floor` + 一楼家具 + 花园（窗外可见）+ 玩家/灯 |
| `interior_upper` | `data/cell_map_interior_upper.lua` | `interior_upper_floor` + 二楼家具 + 花园/窗外 + 玩家/灯 |

- **场景档新键**：`cell_map = "data/cell_map_xxx.lua"`（相对配置目录；缺省 `data/cell_map.lua`）。
  - `main:scene_host` CPU 预检解析目标场景档自己的 doc（`precheckCellMapDoc` 改为吃路径）；
  - `wireCellMapStartup` / `CellMapSession::saveToFile` 用当前活动场景档的 doc 路径；
  - `terrain_source` 仍相对 doc 所在目录解析，不引入第二套相对路径规则。
- **剖视/层组**：沿用现有 `cutaway.hidden_groups` + `entities[].visibility_group`；
  `interior_ground`/`interior_upper` 档可各自只加载本层几何（省资产/RTGI 成本），
  也可两层都加载并用 `layer_ground`/`layer_upper` 隐藏另一层——首选前者，剖视只负责天花/近墙；
  这属于配置选择，不改渲染器。
- **切换前保存**：按 `docs/编辑器运行时边界与API.md` 的既有规则，编辑器在提交场景激活前
  必须先保存（或明确放弃）当前 doc；`SceneHost` 不替编辑器保存/回滚。面板对 dirty doc 给
  明确按钮/拒绝原因，不静默丢修改。

### 2.2 CellMap doc v3：`portals`

```lua
-- data/cell_map_interior_ground.lua
return {
    cell_map_version = 3,
    unit_meters = 0.25,
    level_height = 0.20,
    origin_x = -4.0, origin_z = -3.0, base_y = 0.15,
    -- width/height、level/flags/terrain（可来自 terrain_source 或自包含）
    placements = { ... },
    links = { ... },          -- 已有字段：楼梯逐格连接
    portals = {
        {
            id = 1,
            cell = { x = 12, z = 22 },   -- 交互目标格（门口/楼梯口；与 doc 的 level 对齐）
            level = 0,
            trigger = "interact",
            radius_m = 1.5,              -- E 交互交互距离（米）
            target_scene = "village_exterior",
            spawn = {
                position = { -0.65, 1.7, 2.5 },
                target = { -0.65, 1.5, 0.0 },
                camera_mode = "fps",
            },
        },
    },
}
```

- **v1 触发方式 = `interact`（E 交互）**：玩家在门口/楼梯口附近按交互键（E）触发；portal 带
  `radius_m`（交互交互距离，米，>0 的有限数；编辑器从 doc 的格距换算/填写），由引擎按玩家位置
  判定交互距离内最近的 portal。schema 预留 `trigger` 字段，v1 只接受 `"interact"`；
  `enter`（踩入即触发）留作后续扩展，不在 v1。
- **目标出生机位**直接存 `SceneSpawnPoint` 三个字段（与现有 `SceneLoadRequest.spawn` 同构），
  编辑器从目标 doc 的格子/层号/朝向换算后写入；校验有限数、`camera_mode` 合法；
  目标 scene profile 文件存在性、目标 doc 可解析、模型存在性由 `scene_host` CPU 预检负责
  （纯 doc 层不读文件）。
- **门与建筑摆放的关系**：`Placement` 的足迹格是阻挡格，交互目标格可以是门口/墙门所在的
  格子（不要求可站），玩家站在交互距离内的可走格按 E；portal 不绑定 placement id，独立以格子
  定位（同一建筑多扇门/室内出口门都可用）。引擎判定交互距离时按玩家位置与目标格格心（含层高）
  的水平/3D 距离，取交互距离内最近且同层的 portal。
- **防连触发**：`interact` 只在 `input_pressed("interact")` 的**按下边沿**触发，按住不重复；
  场景世界重建后第一帧不触发。校验/警告：目标 `spawn` 不要落在某个 portal 的 `radius_m`
  交互距离内（否则新场景出生后立刻按 E 会原地再触发）；楼梯口 portal 放在楼梯顶平台，
  出生点放平台内侧、交互距离外一格。
- **旧字段退役**：`Placement.interiorMap` / `doorCell` 目前只被解析/写出，无任何消费者。
  v3 写入不再输出 `interior`/`door`；读取 v2 文档时接受 `interior = 0` 且无 `door`（旧 qa doc
  继续可读，保存后规范化成 v3），出现非零 `interior` 或 `door` 明确报错并指向 `portals`。
  `cell_map_version = 1` 仍按现有口径直接拒绝；v2/v3 的差异仅此新增可选段。

**校验（纯 `mesh_cell_map`，可单测）**：
- portal id 非零唯一；`cell` 界内；`level` 等于该格 `level[]`；`trigger` 合法（v1 只 `interact`）；
  `radius_m` 有限且 > 0；`target_scene` 非空、无路径分隔符/`..`；spawn 数值有限；
- canonical 排序（按 id）、往返恒等、撤销/重做/保存/脏哈希都覆盖 `portals`；
- 编辑器侧可另给「可达性提示」（从默认出生格按 `canStep` 洪泛能否走到 portal 交互距离内的
  可走格）作为警告，不进 doc 校验硬拒绝（避免编辑器替玩法做决定）。

### 2.3 楼梯与多层（复用现有 `level` + `links`）

不新造楼梯模型，直接用 `CellMap.level[]` + `CellLink`（`mesh_cell_map` 已有）：

- `two_story_interior` 实测参数可直接落进 doc：
  - `unit_meters = 0.25`（8m×6m → 32×24 格；楼梯宽 0.94m≈4 格、长 3.75m=15 格）；
  - `level_height = 0.20`（踢面 0.20m；一楼完成面 y=0.15 → `base_y=0.15`；15 级踏步
    `level = 1..15`，第 16 级=二楼面 y=3.35 = `base_y + 16×0.20`）；
  - 楼梯每格 `flags = Walkable`，相邻踏步之间各一条 `kind = "stairs"` 的 link（逐格链，
    `canStep` 已按显式 link 放行，跨一格只插值一个层高，不会一步跨整层）；
  - 楼梯顶格/平台放 `portal.target_scene = "interior_upper"`，`interior_upper` 的 doc
    `base_y = 3.35`、`level = 0`（或同一世界 y 下的相对层，按场景档相机/出生点标定）；
    二楼楼梯口放反向 portal 回 `interior_ground`，出生在楼梯底外侧；
  - 一楼出口门 portal 回 `village_exterior` 门口外侧，村庄侧门口 portal 进 `interior_ground`。
- **编辑器补齐**：
  - 工具 `Link`：选起点格 → 选正交相邻格，指定 kind（v1 暴露 `stairs`/`ramp`，其余保留），
    生成 `CellLink`；支持删除选中 link；命令进撤销栈、canonical 排序；
  - 工具 `Portal`：选可走格 → 填目标场景档 + 出生点（可从目标 doc 的格子/层号换算填入），
    生成/修改/删除 portal；同样走 doc 命令；
  - 层级显示：面板/叠加层显示当前层号、link 连线与 portal 标记；试玩相机/剖视沿用现有
    `scene_visibility`（不新增第二套墙/层判断）；
  - 自包含 doc 的格子 level/flags 编辑：v1 先用资产布局脚本生成 ground/upper 两份 doc
    （`tools/` 或资产侧 资产侧布局脚本 的一次性转换脚本，输入是布局常量不是运行期真相），
    编辑器首期只做 link/portal/placement 编辑；若后续需要刷 `level/flags` 再加命令，
    不阻塞本目标。
- **试玩多级移动**：现有 `play_script` 的 `cell_level` / `cell_center`（y=表面层高）已够；
  把 `play_demo.lua` 里村庄硬编码拆出通用控制器（见 2.4），跨层由 `can_step` + link 判定，
  到达楼梯顶 portal 格发场景激活请求。

### 2.4 玩法侧场景激活车道 + 通用试玩控制器

**缺口**：`main:scene_host` 现在只从 `EditorProtocol` 或 `RGL_SCENE_PROBE` 取意图；
普通运行/脚本没有提交入口。补一条持久层车道：

- 在 `runtime_scene`（rlbase 纯值）或持久层加 `SceneActivationMailbox`：
  单槽 latest-wins（与 `RuntimeSceneState` 同语义）、值拷贝、线程安全或引擎线程独占；
  由 `runEngine` 持久层持有，并以 ctx 注入每个场景世界；
- `main:scene_host` 的 `SceneIntentSource::take` 在协议/探针之外也 drain 这条车道；
  玩法车道请求的 `expectedSourceScene/Generation` 由 scene_host 按**执行时快照**填充
  （与探针同款），陈旧/失败仍走 `scene.stale_source`/CPU 预检拒绝，旧场景保留；
- `play_script` FFI 新增（注册表唯一真相源，同步 `tools/play_script_api.hpp` + `just lua-stub`）：
  - `portal_near(x, z, level) -> id | 0`：查玩家附近（按各 portal 的 `radius_m`）最近的 portal
    （引擎查询，不让脚本重抄 doc）；
  - `request_portal(id) -> true | nil, Err`：把目标 scene/spawn 填进玩法激活车道；
  - 是否/何时触发（E 按下边沿）由控制器 Lua 决定，C++ 只做查询与提交；
- **通用试玩控制器**：`main:play` 现在要求 hero+chest 两个资产、宝箱摆放都存在，室内场景
  会直接不接线。拆成：
  - `PlayRequest.hero_asset` 必填，`chest_asset` 可选（缺省 = 不接宝箱相关 FFI 目标）；
  - 通用控制器脚本（村庄控制器保留宝箱逻辑，可复用同一套输入/步进/portal 代码；
    脚本选择仍在 scene profile 的 `play.script`，每个场景档写自己的脚本/资产 id）；
  - `on_frame` 里若 `input_pressed("interact")` 且 `portal_near(hero.x, hero.z, hero.level)` 非 0
    → `request_portal(id)`；请求成功后不再写本帧位姿，等帧边界换场；
  - 室内场景档需要把主角资产（`village_hero.glb` 或后续角色）注册进 entities 池，
    和村庄一致走 hero pool。

**编辑器 UX**：
- 面板显示 `activeScene` / `scenePhase` / `sceneGeneration` / `sceneError`（观测已有字段）；
- 提供场景档加载/卸载入口（提交 `SceneActivationIntent`，走协议单槽；dirty doc 先保存或拒绝）；
- 试玩中触发 portal 换场后，编辑器会话重建为**目标场景档的 doc**（session/save path/观测
  `docGeneration` 随新世界重置；旧 doc 未保存修改按 2.1 规则处理）；模式栈保持在试玩/编辑器
  由 `main:mode` 决定，若目标场景没有 `play` 块则明确拒绝换场或退出试玩（二选一，开工前定，
  倾向：拒绝换场并给原因，不半截停在无控制器场景）；
- 无头探针：沿用 `RGL_SCENE_PROBE` 验场景宿主；新增编辑器探针脚本路径验「进 portal 格 →
  换场 → 目标 doc 装载/出生点 → 楼梯逐级 level 变化 → 二楼」；不依赖 wx 也能验收。

### 2.5 场景实体 → Placement 转换

痛点：美术已经在 scene profile 里摆好的柜子/房子（`entities[]` 里的 model 实体）应能直接
变成可交互的 `Placement`，不删掉再重新摆放；房子转成 placement 后才有稳定 id/足迹，才好
配门口 portal 的入口格子。`Placement` 与 scene profile 实体的区别见 §3.1。

**当前机制的两个坑（必须先处理）**：
1. `main:placement_catalog` 把所有带 `asset.size` sidecar 的模型都进摆放目录；
   `buildCellMapRuntime` 为目录里**每个** asset 建池，`applyCellMap` 一开始就把**所有池槽**
   停到 `y=-50`。场景里已有但尚未写进 doc 的实体（例如 `two_story_interior` 的柜子/桌椅）
   一开编辑器就会消失；房子已摆好也看不见，谈不上转换。
2. 同一 asset 的多枚实体共用同一个池（按 `MeshRef.asset` 分组），只要 doc 里有一条该 asset
   的 placement，apply 就会把其余同 asset 槽停到 `y=-50`——只转其中一枚会让同模型的其它实体消失。

**设计**：
- **池停车范围收窄**：`applyCellMap` 只对「doc 里至少有一条 placement 的 asset」执行
  park→bind；doc 里没有任何 placement 的 asset 保持装配期场景位姿不动。
  这样未转换的场景实体（房子/柜子/地板/花园）照常可见；一旦转换该 asset，才进入池管理。
  旧场景（已有 placements 的 asset）逐位不变；空 doc/新增场景实体的测试与锚要同步更新。
- **按 asset 组转换**：转换以「当前选中的 scene 实体所属 asset」为单位，把该 asset 的
  **全部**场景实体一起转成 placements（每个实体保留自己的当前位姿；选中那枚成为当前选中
  placement，其余也生成 placement 并可在 doc 里继续编辑）。只有一个实例的柜子/房子就是
  一对一转换；多把同款椅子/多栋同款房子不会出现「转一把、另一把被 park 掉」。
- **编辑器要能选中场景实体**：
  - 装配期在 `CellMapRuntime` 保留每个池槽的**装配期原始 Transform**（现在只存 baseScales，
    实体被 park 后原场景位姿就丢了）；编辑器观测/协议增加只读场景实体目录
    （entity 下标/asset/名称/原始位姿/是否已在 doc 中）；
  - 场景实体可点击拾取（与 placement 拾取分开识别，未在 doc 的实体也能选中）；被 park 的
    可转实体通过目录列表选中（后续可加原位置 ghost 预览，不阻塞）。
- **转换命令**（doc 编辑，可撤销）：
  - 由原始位姿换算 placement：`asset` = 目录逻辑 id；`yaw` 取最近 90°；`level` 由
    `base_y + level*level_height` 最近层；`cellX/Z` 由足迹中心反算最近格；`scale` 按
    原生尺寸与当前世界尺度换算；`w/d` 默认按视觉尺寸/`unitMeters` 向上取整，转换前可改；
  - 转换前弹出预览（原世界位姿 vs 吸附后位姿/占格/层/朝向/缩放，偏差列出）；网格吸附导致
    明显位移时提示确认，不静默挪走美术摆好的东西；
  - 生成 placements（分配 id、校验重叠/越界）；转换失败/取消不改 doc；
  - 撤销 = 删除这批 placement；由于转换前该 asset 无 placement、实体按原始位姿可见，撤销后
    回到同一可见位姿（不丢美术摆放）。
- **入口格子辅助**：选中转换后的房子 placement 时提供「添加门口 portal」：在足迹边缘/前方
  选一个格（默认门口方向），自动带入目标场景/出生点表单；portal 本身仍是 doc 的独立数据。
- **资产 id 稳定**：转换不改 scene profile 的 `entities` 顺序（池槽仍由原实体充当），
  不重排 asset 首次出现序；若以后要删减场景实体，另走显式资产目录重排，不在转换里顺手做。

### 2.6 摄像机：控制权归编辑器/控制器，固定高度跟随是相机 rig 策略

**先纠正上一版计划的口径**：摄像机不是渲染器的一部分（渲染器只消费最终 `Camera`），
它的控制权本就应该走既有的控制收敛——`ControlDispatcher` + `ModeStack` + 控制器注册表
（`docs/控制入口与wx协议_设计.md`、`docs/输入与相机控制_设计.md`）。上一版把它写成
「新 `CameraMode::Follow` + 场景档/camera.lua 模式开关 + RPC 枚举」，等于让配置和相机
内部再长一份权威，是漏了控制收敛；按下面修正。

**既有设计已定的事实（复用，不另造）**：
- 相机 / 视图域优先级（`docs/控制入口与wx协议_设计.md` §1.1）：
  - 试玩模式：游戏设计相机（剧情/规则） > 玩法跟随 > 调试/自由观察；
  - 编辑器模式：编辑器工具占用 > 视口相机（轨道/平移） > 调试/自由观察；
  - 被高优先级遮挡的连续机位更新 `Drop` 并记原因，不静默。
- `docs/输入与相机控制_设计.md` §5 已明确：**跟随不是新 `CameraMode`**，而是
  `CameraFollowTarget`（世界点 + valid + smoothing）驱动当前相机 rig 的姿态更新；
  `CameraMode` 保持 `fps` / `trackball` 两档，`debug_rpc_camera`/RPC schema 枚举不扩。

**固定高度跟随主角** = 一个相机 rig/控制器策略（暂名跟随相机控制器，域/模式归属按
`controller_registry` 规则登记）：
- 目标：`CameraFollowTarget`（或扩展现有槽）由试玩控制器在 `postCamera` 写主角世界位置；
  编辑器模式跟选中仍走既有 `updateCellCameraFollow`，两套目标源按模式激活，不混写。
  无目标/目标失效时保持当前或场景档初始机位，并给可归因状态（不跳原点）。
- 姿态：相机相对目标的偏移（固定高度 `height`、水平距离 `distance`、俯角/初始 `yaw`）
  由跟随控制器持有；目标移动时相机与 target 同步平移，**高度偏移保持不变**，楼梯换层
  时 y 随主角走（现有 `applyCameraFollow` 的刚体平移公式可直接复用）。
- 旋转可选：`rotate = false`（默认）时该控制器**不声明消费** `look_*` / `orbit`，输入
  归当前模式的其他 owner（不会抢键）；`rotate = true` 时才声明消费 orbit 绕目标转 yaw
  （固定高度不变），动作声明与当前模式绑定档对账，冲突走 dispatcher 裁决。
  `camera.lua` 只放 `follow.rotate/sensitivity` 这类控制参数；场景档 camera 只是初始
  机位/rig 参数基线，不是第二权威。
- **时序**：现有帧序 `cameraSystem` 在 `postCamera`（play 写主角 `Transform`）之前；
  跟随目标/rig 必须在 play 写位姿之后更新，否则慢一帧。接在 `postCamera` 的 play 钩子
  之后（或显式后置相机槽），不把相位拍平、不在 `cameraSystem` 读旧位姿。
- **模式门**：编辑器模式由 `native.camera` + `native.editor_tool` 管视口相机；试玩模式
  由 `field.play` 写跟随目标，游戏设计相机可压过跟随相机（dispatcher 优先级表）；编辑器
  工具/意图在试玩模式被模式门拒绝，不偷偷改相机。

**编辑器「摄像机覆盖调整」**：
- 作者数据放 CellMap doc `style.camera` 覆盖块（模式/跟随 rig 参数/可旋转开关），经
  `EditorProtocol` 命令 FIFO 提交、撤销、保存；`main:cell_style` 只做「场景基线 → doc
  覆盖 → 清除回基线」的值投影，**真正写相机 lane 必须作为带路由凭据的视图请求过
  dispatcher**（不能绕开 dispatcher 直接写 `Camera`）；模式门/优先级/拒绝原因同表。
- 面板加「摄像机」区：模式（场景默认/fps/trackball/跟随 rig）、高度/距离/朝向、
  「可旋转」勾选，实时预览；纯 scene profile 也可写跟随 rig 参数作为基线；
- 渲染器零改动，只消费最终 `Camera`；剖视/主相机可见性照常吃同一份 `Camera`；
  不启用跟随的旧场景逐位不变。

---

## 3. 每实体 Lua 脚本

### 3.1 归属与数据

- **v1 挂载对象 = CellMap `Placement`**（已拍板；编辑器里可选中、可撤销、有稳定作者 id 的实体）。
  scene profile 的 `entities[]` 是池/静态资产声明，没有稳定作者 id（行号会随改配置漂移）；
  需要脚本的已摆实体先经 §2.5 转成 placement，再挂脚本。
- doc v3 `Placement` 增加可选字段：
  ```lua
  { id = 31, asset = 11, x = 16, z = 20, w = 2, d = 2, level = 0, yaw = 0,
    scale = 1.0, script = "data/scripts/chest.lua" }
  ```
  - 路径规则：相对配置目录、以 `data/scripts/` 为根、只允许 `.lua`、禁止绝对路径/`..`；
    同一份脚本可被多个 placement 复用（每实例状态按 placement id 分开）；
  - 无参数表 v1：脚本常量/状态住在脚本文件里，不在 doc 里镜像第二份参数；
  - 绑定修改是 doc 命令：设置/清除 `script`，进撤销/重做/保存/脏哈希/规范化往返；
    脚本文件存在性/契约合法性由编辑器面板提示 + 运行时装载时响亮报错（纯 doc 层不读文件）。

### 3.2 脚本契约与宿主（新 `rlgame` 模块 `entity_script`）

- 住 `rgl/game/mesh_editor/`（rlgame，纯 CPU + Lua 宿主，可单测；不 import rleditor/渲染器），
  与 `play_script` 同款 `lua::embed::State`、严格全局、`Lib::External` 库白名单
  （无 io/os/debug/package）、表不跨界、异常不出界；
- 入口契约（v1 事件钩子，**不做 `on_frame`**——每实体每帧 Lua 是 Lua 长期规划里明确
  要等指令预算/热循环分层的形态，v1 只做事件）：
  ```lua
  return {
      on_start    = function(id) ... end,  -- 场景世界装配/进入试玩时，每个绑定实例调一次
      on_interact = function(id) ... end,  -- 玩家对其实体按交互键（E）时调用
  }
  ```
  - 至少一个钩子；缺省钩子跳过；`id` = placement id（Lua 侧用它维护每实例状态表）；
  - **一个脚本文件一个 State**：多个 placement 指向同一文件时共享代码/State，各自按 id
    在 Lua 表里存状态（避免 N 个实体 N 台 VM）；宿主上下文在每次回调前设置当前 placement，
    `self_*` FFI 据此读取，脚本签名不传宿主对象；
- FFI 面（第三份契约：新增 `tools/entity_script_api.hpp` + `tools/lua/entity_script_api.lua`，
  在 `tools/lua_stub.py` 的 `ENTRIES` 登记，`just lua-stub-check` 对账）：
  - 查询：复用 `mesh_play_rules` 的 `cell_walkable/cell_level/cell_placement/cell_center/can_step`
    + `hero_position` / `self_id` / `self_position` / `input_pressed`；
  - 写状态：`self_animation(clip, loop)`（写 `AnimationState`，由装配方挂组件）、
    `self_set_pose`（若需要；否则实体位置由 doc 摆放决定，运行期移动走 Transform 原语）；
  - 中性事件：`emit_event` / `emit_event_at` / `log`；场景切换不直接硬编码场景名，
    需要时用 `request_portal(portal_id)`（与 play FFI 共用语义，portal 仍是 doc 唯一真相）；
- 装载/失败口径：
  - 世界装配/进入试玩时从当前 doc 的 placements 收集 `script` 绑定，按文件去重装载；
  - 读不到文件/语法错/入口表缺函数/运行期错误 → `logger->error` 点名 placement id + 脚本路径 +
    错误，**不静默降级**；该脚本不激活，其他实体/场景继续跑（不炸帧循环）；
  - 编辑器观测/状态行回显最近一次脚本装载/错误（面板可见）；
  - doc 绑定在编辑器模式被修改后：在帧边界/下一次进入试玩时按最新 doc 重建脚本绑定
    （v1 不要求运行中热重载脚本文件；热重载沿用 `physics_script` 的帧边界换入路径作为后续）。

**事件分发（谁调 `on_interact`）**：
- 不在 C++ 写「E 开箱」之类玩法判断（用户已裁决游戏逻辑在 Lua）。通用试玩控制器负责
  「输入 → 目标选择」：按 E 时用 FFI 查附近带脚本的 placement（引擎提供查询，如
  `nearest_scripted_placement(x,z,range)` 或复用 `cell_placement`/摆放中心查询），
  调 `entity_event("interact", placement_id)`，由 `entity_script` 宿主分发到对应脚本；
- 现有 `play_demo.lua` 的宝箱行为可迁成挂在该宝箱 placement 上的实体脚本（作为首个
  真实样本），或保留原控制器兼容；验收时至少有一个实体脚本驱动的交互样本。

### 3.3 编辑器脚本面板

- 选中 placement 后显示：当前 `script` 路径、可用脚本下拉（扫配置目录 `data/scripts/*.lua`）、
  「新建脚本」（从最小契约模板创建文件，写失败明确报错）、「清除绑定」；
- 绑定/清除走协议命令 FIFO（与旋转/撤销/保存同序），撤销可恢复，保存写进 doc；
- 面板显示文件存在性/最近装载错误/绑定状态；v1 不做内嵌代码编辑器（脚本文件用外部编辑器，
  提供路径/模板），不把脚本正文塞进 doc；**外部编辑器默认用 Zed**（新建/编辑按钮打开
  `zed <脚本路径>`；可配置，缺省 zed）。

---

## 4. 实施批次与验收

### P0 契约与文档模型（先做，不碰 UI/运行时行为）
- scene profile `cell_map` 路径键（`scene_config_profile` + `scene_host` 预检 + `wireCellMapStartup`
  / 保存路径）；缺省逐位不变，旧场景/测试锚不变；
- CellMap doc v3：`portals` + `Placement.script` + `style.camera` schema/校验/规范化写出/解析
  （v2 兼容、v1 拒绝）、`CellMapCommand`/`CellMapSession` 撤销/保存/脏哈希；
- 退役 `interior/door` 字段（v3 不写，旧值处理如 2.2）；
- 相机契约：跟随 rig 控制器（不新增 `CameraMode`/RPC 枚举）+ `CameraFollowTarget` 目标槽 +
  `camera.lua`/场景档跟随参数键表 + 纯数学单测（固定高度、跟随位移、旋转开关）+ 经
  `ControlDispatcher` 的相机视图路由/模式门/优先级/拒绝归因；
- 池语义：apply 只对「doc 有 placement 的 asset」park→bind；保留装配期原始 Transform；
- 单测：往返/非法 portal/非法 script 路径/v2 读入/撤销/保存/无变化不发布/池停车范围。

### P1 编辑器编辑面
- `EditorProtocol` 新命令（portal/link/script 绑定/场景实体转 placement/摄像机覆盖）与观测字段
  （portals/links 摘要或选中详情、脚本状态、场景实体目录、场景状态已有字段）；协议容量/拒绝
  原因不静默；
- 面板：Portal/Link 工具、脚本面板、场景状态区与加载/卸载/试玩入口、**场景实体列表与
  「转为 Placement」预览**、**摄像机覆盖面板**；
- 编辑器侧资产布局生成脚本：从 资产侧布局脚本（two_story_interior 的 scene_layout） 的布局常量产出
  `cell_map_interior_ground.lua` / `cell_map_interior_upper.lua`（含 level/flags/links/portals），
  以及三份 scene profile；大 glb 留在 NAS/build，qa 配置只写拷贝说明；
- 无头探针覆盖编辑器命令/撤销/保存；`just gates` 相关检查。

### P2 门/楼梯场景切换端到端
- `SceneActivationMailbox` + `scene_host` 消费；`play_script` portal 查询/请求 FFI + stub；
- 通用试玩控制器（hero 必填、chest 可选、portal E 交互、跨层 link 已有）；`main:play` 适配；
- 跟随相机控制器接线：play 写 hero 位姿后更新跟随目标/rig；动作声明按模式/`rotate` 对账；
  编辑器摄像机覆盖经协议命令 → doc → dispatcher 路由的相机请求热生效；
- 场景实体转 placement 端到端：已摆好的房子/柜子选中 → 预览 → 转换 → 试玩挂 portal/script；
- 验收（无头探针 + 截图/日志）：
  1. 村庄门口按 E 交互触发 → `interior_ground` 加载成功、generation+1、出生在一楼门口内侧；
  2. 沿楼梯逐格 `level` 从 0 增到 15、`can_step` 走 link、到顶平台按 E 触发 → `interior_upper`；
  3. 二楼反向按 E 回一楼/回村庄；
  4. 目标 scene 缺文件/doc 解析失败/陈旧来源/无 play 块 → 拒绝且旧场景保留、状态行点名；
  5. dirty doc 切换前保存/拒绝口径；
  6. 转换：未转换场景实体保持原位可见；转换后同一世界位姿（吸附偏差在预览内确认）、
     撤销回到原可见位姿、同 asset 多实例一并转换不丢；房子转换后可配入口 portal；
  7. 跟随相机：固定高度跟主角移动/上下楼梯 y 跟随、`rotate=false` 不声明消费视角动作
     （不抢键）、`rotate=true` 可绕主角旋转、无目标时回落不跳原点、试玩模式游戏设计相机
     可压过跟随相机且被遮挡更新 Drop 有原因；旧非跟随场景逐位不变。

### P3 每实体 Lua 脚本
- `entity_script` 宿主 + 第三套 FFI stub + 单测（真 Lua 文件、多实例共享 State、错误/缺文件/
  严格全局/事件分发）；
- `main:play` 或新 `main:entity_script` 从 doc 绑定装载、`entity_event` 分发；
- 面板新建/绑定/清除脚本；撤销/保存/重开 doc 绑定保留；
- 验收：给宝箱/门/任意摆放挂脚本，试玩中交互触发动画/事件/日志；坏脚本明确报错不静默；
  未挂脚本的场景逐位不变（旧锚）。

### P4 收口
- `just gates` 六步逐条退出码；`just lua-stub-check` 三套契约一致；
- 文档回写：`docs/编辑器运行时边界与API.md` 登记 `cell_map`/portals/script/玩法激活车道 API，
  `docs/架构.md` §3 打包产物表补 `data/scripts` 实体脚本与多场景 doc，必要时更新
  `docs/网格编辑器_语义与进度.md`、skill/检查规则；清掉过期的「场景切换只有探针」表述。

---

## 5. 明确不做（v1）与需要拍板的点

**不做**：同场景重叠双层 CellMap（真 3D 分层另立项）；多场景同时驻留/传送门双视图；
跨场景运行态状态持久化（换场即重建世界，状态只靠场景档/doc/出生点）；通用触发器/事件图；
`enter` 型踩入 portal（v1 只做 E 交互）；实体脚本 `on_frame`、脚本参数表、
内嵌代码编辑器、运行中脚本文件热重载；渲染内核/shader 任何改动。

**已拍板**：
1. **楼层拆分**：每层一个 scene profile + 独立 CellMap doc（复用现有切换）。
2. **进门触发**：按 E 交互（`interact`）；不做踩入即触发。
3. **实体脚本挂载面**：只挂 CellMap placement；已摆好的 scene profile 实体先经
   「场景实体 → Placement」转换（§2.5），不给 scene profile 实体加脚本绑定。
4. **脚本钩子**：v1 只做 `on_start` / `on_interact` 事件钩子，不做每帧 `on_frame`。
5. **摄像机**：固定高度跟随主角，旋转可选；作为相机 rig/控制器接入既有
   `ControlDispatcher`/`ModeStack` 控制收敛（不新增 `CameraMode` 枚举），编辑器可覆盖调整
   （§2.6）。

**待确认**：
6. **脚本目录**：默认实体脚本放配置目录 `data/scripts/`（随 doc/配置打包），与现有内置
   `rgl/data/scripts/`（play/physics 控制器）分开；如需统一路径规则可开工前再定。
7. **跟随相机参数归属**：默认场景档给初始 rig 参数（高度/距离/朝向），`camera.lua` 给
   `follow.rotate/sensitivity`；若要全部放 `camera.lua` 可开工前改。
