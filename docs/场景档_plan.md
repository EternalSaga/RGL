# 场景档（scenes/）与 bistro 第二场景验证

> 触发：材质接线收敛收尾，第二个自带默认场景 = BistroInterior_Wine（`docs/外部资产实测.md`
> 里叫「Bistro 第二场景」）。

## 0. 结论速览

1. **室内场景今天已经能跑**：`build/kdx/models/bistro_interior_wine.glb` 用一份临时配置就能
   出图，`errors=0`，2289 个 primitive / 3,967,161 个去索引顶点 / 201 张图，BLAS 2289 条。
   没有 sidecar、没有簇产物（`.meshlets.bin` 不存在）也照常回落，不报错。
2. **它还不能算「自带默认场景」**：资产不在 `assets/`（只在 `build/kdx/models/`，未入库）、没有
   sidecar、`configs/scene.lua` 没有选择场景的入口、相机与点光没有归位、没有截图基线。
3. **`scenes/` 层的最小形态**：`configs/scenes/<name>.lua` + `configs/scene.lua` 的
   `scene_profile` 选择键。场景档拥有 **entities / 附加点光 / 相机机位 / spin / 预览剖视 cutaway**；
   天空、太阳、曝光、AO 强度仍走资产 sidecar（那是「这份资产在场时的默认」）。没有选择键 = 今天的行为，
   逐位不变。
4. **点光数组的归属**：场景档里的 `lights` 只放 `type = 1` 的点光，**追加在太阳（index 0）之后**；
   太阳的 direction/color/intensity/ambient 仍由资产 sidecar 的 `scene.light` 给。这样同一颗
   太阳不会在两个场景档里各抄一份。
5. **不能靠场景档解决的三件事**（今天如实记账，别在验收里混进来）：
   玻璃/酒液的完整折射与体积（P2b 已支持 `KHR_materials_transmission`；baseline glb 无扩展，
   玻璃两条由 sidecar `transmission/ior` 物理覆写走 `shadeTransmission` v1，无屏幕空间折射位移）、
   自发光经独立 SH9 发射面场参与漫反射 GI（灯具另有导出点光与 `E_emissive` 一跳；命中面自身自发光仍只走显示）、**Wine 版本来就没有 analytic light**（官方靠
   `emissiveFactor *= 1000` + 折射材质；4 盏灯的是 `BistroInterior.fbx`，不是这一份）。
   今天入库的这份还是 baseline 包（`emissiveStrength = 1.0`），连官方的自发光配方都没有。

## 1. 今天实测到的事实

本机 = AMD Radeon 8060S（RADV STRIX_HALO），2026-11-21，构建 `2ea3de92`。探针 = `configs/`
的临时副本（**未入库**，只改 `scene.lua` / `camera.lua`：室内模型、环境
`san_giuseppe_bridge_4k.hdr` 强度 0.5、曝光 2.0、§1.3 的机位），没有改仓库代码、配置或资产。
读数都复算自引擎日志与出图，不依赖那份临时目录还在不在。

### 1.1 资产与装载

| 项 | 读数 | 来源 |
|---|---|---|
| glb | 433,156,464 B，glTF 2.0，`extensionsUsed = [KHR_materials_emissive_strength]` | 本机 python 读 glb 头 |
| 网格 | 1415 mesh / 2289 primitive / 201 image / 74 material（全部被引用） | 同上 |
| 材质 | 64 OPAQUE / 7 BLEND / 3 MASK；1 个 doubleSided；无 `KHR_lights_punctual` | 同上 |
| 自发光 | 5 个材质带 `KHR_materials_emissive_strength`，值**全是 1.0**（不是官方的 1000） | 同上 |
| 透射/体积 | 无 `KHR_materials_transmission` / `ior` / `volume` | 同上 |
| loader | 2289 primitives（2061 textured / 2061 normal / 2029 orm），201 images，3,967,161 个去索引顶点；`bounds center=(9.715276, 2.2980115, -3.5334861) radius=17.64` | 引擎日志 `glTF loaded` |
| 资产表 | 71 个材质资产（66 个带纹理引用），203 个纹理资产（201 图 + 白 + 中性 normal） | 引擎日志 |
| 簇产物 | `models/bistro_interior_wine.glb.meshlets.bin` 不存在 → 打 INFO 后走现行 mesh 路径 | 引擎日志 |
| sidecar | `models/bistro_interior_wine.kdx.lua` 不存在 → 打 WARNING，按门关态跑 | 引擎日志 |

🔴 **`materialCount` 不要抄 71**：sidecar 的对账口径是「primitives 引用的 distinct materialIndex
个数」= **74**（74 个 JSON 材质全部被引用，没有 -1）。71 是 `AssetTable` 按纹理组合去重后的
资产数，两个口径在 bistro 外景上恰好相等，在室内不相等。这条口径的权威说明在
`kdx/base/assets/asset_profile.cppm` 的模块头。

### 1.2 一次完整出图

命令（探针配置：室内模型 + `san_giuseppe_bridge_4k.hdr` 强度 0.5 + 曝光 2.0 + 临时机位）：

```bash
python3 tools/smoke.py shot --config-base <室内探针配置目录> \
    --name probe_bistro_interior --start-frame 64
```

读数：**PASS，errors=0，warnings=2，用时 5.2s**；`p50=65.1 / p95=162.7`，纯白 0.000%，
纯黑 0.000%。两条 warning 分别是「sidecar 不存在」和「天空亮格方向与美术太阳差 66.5°」
（后者是室内用外景天空的必然结果，不是新缺陷）。

启动期的大项：

| 项 | 读数 |
|---|---|
| BLAS | 2289 条，AS backing = 210,400,640 B（≈200.7 MiB），scratch 峰值 1,740,992 B，431.84 ms |
| TLAS | 2289 实例，backing 519,168 B，1.73 ms |
| 实例矩阵槽 | 2289（容量 4096，余量 1807） |
| 纹理 | BC7 132 张 / BC5 66 张，读盘 0.46 s |
| RTGI 探针 | 90,000 条射线，hits 74,671；网格烘焙 2048 探针，2,097,152 条射线 |
| 图 | 66 attachments / passes，全分辨率 1280×720 |

### 1.3 相机标定（两个可用机位）

室内包围球 `center=(9.715, 2.298, -3.533) r=17.64`，但「整球入画」的轨道机位会穿墙或落在
街外。实测可用的两个第一人称机位（`position → target`，fov 45）：

| 名称 | position | target | 画面读数 | 用途 |
|---|---|---|---|---|
| 吧台机位 | `(18.0, 3.0, -2.0)` | `(0.0, 2.0, -12.0)` | `p50=78.6 / p95=185.1`，纯黑 0.251% | 吧台、酒架、吊灯、酒瓶；主验证机位 |
| 餐厅机位 | `(12.0, 2.5, 2.0)` | `(-2.0, 2.0, -12.0)` | `p50=92.0 / p95=184.6`，纯黑 0.054% | 桌椅、红墙、窗帘、吊扇；检查 GI/阴影 |

另外试过 `(0, 3, 4) → (-5, 1, -10)`：落在运河边、画面大半是街景，**不是室内机位**，不要用。

### 1.4 点光数组的端到端探针

在探针配置里把太阳和环境都关到 0，写两盏点光（位置取吊灯灯具几何的质心，强度/范围是临时值）：

```lua
light = { direction = {0.5,-0.75,-0.45}, color = {1,0.98,0.95},
          intensity = 0.0, ambient = {0,0,0} },
lights = {
    { type = 1, position = { 13.18, 4.60, 3.24 }, color = {1,0.82,0.60}, intensity = 120.0, range = 18.0 },
    { type = 1, position = {  5.84, 4.20, -1.42 }, color = {1,0.82,0.60}, intensity = 120.0, range = 18.0 },
}
```

读数：**PASS，errors=0，warnings=2，4.5s**；`p50=62.9 / p95=183.4`，纯黑 24.294%（右侧
没有灯的酒架是黑的）。画面从「只有环境」变成「吊灯照亮吧台与地板」，说明
`lights` 段 → 灯实体 → 前向灯数组这条链在室内场景上通着，不需要新代码。

⚠ 这两盏灯的位置不是美术标定值，只是「灯具几何质心 + 手调高度」。合成点光的起点与限制见 §4.3。

### 1.5 Wine 场景没有 analytic light，只有灯具几何

`docs/外部资产实测.md` §4 第 2 条 的实测：`BistroInterior.fbx` 有 **4** 盏灯，
`BistroExterior.fbx` 有 **1** 盏，**`BistroInterior_Wine.fbx` 是 0 盏**——官方 Wine 版
本来就不靠 analytic lights 出参考图，靠 `emissiveFactor *= 1000` + 折射材质。

所以本场景**没有「把 4 盏灯的位置找回来」这件事**：glb 里连 `KHR_lights_punctual` 都没有。
名字含 `light` 的 11 个节点全部是**灯具几何**（`Paris_Ceiling_Light_*` /
`Paris_Wall_Light_*`），可以作为「如果我们要加合成点光，灯大概在哪」的参考。逐个算世界质心：

| 节点 | 质心 |
|---|---|
| `Paris_Ceiling_Light_01` | `(13.18, 1.67, 3.24)` |
| `Paris_Ceiling_Light_03` | `(5.84, 1.23, -1.42)` |
| `Paris_Ceiling_Light_02` / `_04` | 塌到 `(0.07, -0.03, 0.02)`（和别的灯同一个变换） |
| `Paris_Wall_Light_Interior_01` | `(0.03, -0.16, -0.83)` |
| `Paris_Wall_Light_Interior_02` | `(-0.64, 2.72, -4.72)` |
| `_02A` / `_03` / `_04` / `_05` / `_06` | 都塌在原点附近，不可用 |

这与 `docs/外部资产实测.md` §4 第 1 条 的结论同源（那一段说的是 `BistroInterior.fbx` 的 4 盏灯
被 assimp 丢了位置），但**不要把它读成 Wine 有 4 盏可恢复的灯**：Wine 是 0 盏。
本文的 2 盏点光探针是**合成的验证灯**，不是从资产里恢复的官方数据。**只有两盏吊灯的质心是
可信的**，它们可以作为合成点光的起点；其余壁灯的几何都塌在原点附近，不可用。

## 2. 为什么第二个场景必须现在做 `scenes/` 层

`entities` / `lights` / `spin` / 相机今天都住在全局 `configs/scene.lua` 与 `configs/camera.lua`，
它们事实上只服务 bistro 外景这一张图。第二个自带场景一来，问题从「参数放错地方」变成
「两张图互相覆盖」：

- 资产 sidecar 是 **per-asset**，同一个 bistro 摆进两张场景拿到的是同一份天空与太阳
  （`docs/场景配置下沉_plan.md` §5 已写明这个代价）；它给不了「每场景一套」。
- 往 sidecar 里加「按 entity 位置/索引选哪份默认」= 把刚退役的材质名 pattern 连连看换个键
  请回来（AGENTS 哲学第 1 条、`docs/资产元数据_plan.md` A6）。
- 16 份 `qa/configs/*` 冻结配置不能跟着复制场景档：它们是验证输入，不是场景定义。

所以正确形态是**另开一层按场景命名的档**，在 `loadSceneConfig` 之后合并。它回答的是
「这一张图里的实例长什么样」，与 sidecar 的「这份资产默认长什么样」是两个问题。

## 3. `scenes/` 层设计（建议形态）

### 3.1 文件与选择

```
configs/
  scene.lua                 # 引擎全局场景配置 + scene_profile 选择键
  camera.lua                # 相机控制（速度/键位/光学），不再扛机位
  scenes/
    bistro_exterior.lua     # 外景的 entities / spin / 附加点光 / 机位
    bistro_interior.lua     # 内景的同上
```

- `configs/scene.lua` 新增 `scene_profile = "bistro_exterior"`（**真键 + 默认值**，理由同
  `spin_frame_angle`：`smoke.py --set` 是替换语义，键只存在于注释里就没法注入）。
- 没有这个键 = 不加载场景档 = 今天的行为。所有 `qa/configs/*` 冻结目录保持没有这个键，
  于是逐位不变。
- 路径解析只有一条：`configDir() + "/scenes/" + name + ".lua"`。文件不存在 / 名字拼错 =
  **启动错误并点名完整路径**，不静默回落。
- 构建期要加一条拷贝规则（`configs/scenes/*` → `build/kdx/configs/scenes/`）；`smoke.py` 的
  staging 现在只复制基准目录的**顶层文件**，要改成连子目录一起复制，否则工厂档带选择键时
  staging 里没有场景档，冒烟会以「文件不存在」失败（这是正确方向：响亮失败，不是悄悄跑
  默认场景）。

### 3.2 归属表

| 键 | 归场景档 | 理由 |
|---|---|---|
| `entities` | ✅ | 「场景里有什么」是每张图的事实；同一资产可在不同场景摆不同实例 |
| `lights`（只允许 `type = 1` 点光） | ✅ | 「场景里有哪几盏灯」是场景构成，不是资产固有 |
| `spin` | ✅ | 这张图要不要整体旋转是取景/演示选择 |
| `camera = { mode, position, target }` | ✅ | 同一张图的取景，换机位不改资产（`docs/场景配置下沉_plan.md` §7 第 2 条） |
| `environment` / `light` / `exposure` / `ao.strength` | ❌ 仍走 sidecar | 「这份资产在场时默认多亮」是资产默认，可被全局显式键压过 |
| `taa.*` / `ao.strength` / `meshlet.*` / `rtgi.*` | ❌ 仍走 runtime.lua / sidecar | 图形态与引擎全局调参，与场景无关 |
| `pipelines` / 模式路由表 / `material_wiring.lua` | ❌ 已收敛 | 材质接线唯一真相源，按数值 `RenderMode` 查表，不随场景分叉 |
| `physics.script` | ❌ 暂不动 | 演示/物理脚本是另一条线；真需要时再裁决 |
| `cube` | ✅ 已删除 | 内建 cube 子系统已删；地面/盒子用 `proc_ground` / `proc_box` / `proc_sphere`，场景档里写 `type="cube"` 加载期报错 |

### 3.3 太阳与点光的分工

场景档的 `lights` **不是**完整替换 `lights` 数组，而是「太阳之后的附加点光」：

```
最终 lights = [ sun（来自 sidecar 的 scene.light / 全局 light） ] + [ 场景档的 point lights ]
```

- 太阳（index 0）是 `light.frag` 的头单灯，ambient 也只在 index 0 生效；它的方向/颜色/强度
  是 look 默认，归 sidecar。场景档只决定「这一张图里有没有额外点光」。
- 场景档写 `type = 0`（定向光）= **启动错误**：太阳是单数，多一颗会把 index 0 的语义打散。
- 数量检查：**P2-I I1 起不再有编译期灯数上限**（旧 `≤ kMaxLights(8)` / `≤ kDiLightMaxLights(16)`
  的解析拒绝已删）。场景档点光追加在太阳之后，前向/DI 灯 buffer 的容量按场景灯数运行期分配；
  超真实资源预算时在 staging 更新端显式报错（不静默截断）。

### 3.4 优先级与冲突

- 场景档是**显式选择**：选了它，`entities` / `lights` / `spin` / 相机机位 / 预览 `cutaway` 就以它为准。
- 如果全局 `scene.lua` 同一次运行里也写了这些键 → **启动错误，点名两个来源**。理由与
  sidecar 的 B5 同一条：两份都写着时，「取第一个 / 取最后一个 / 逐字段合并」都没有规则，
  而「取第一个」会把结果绑到文件顺序上。迁移完成后，工厂 `configs/scene.lua` 不再写这几段。
- `scene_profile` 本身可被 `smoke.py --set scene:scene_profile="bistro_interior"` 注入
  （键必须恰好出现一次）；这是切换场景的正式入口。窗口模式可以直接改文件，或加
  `KDX_SCENE` 环境变量做一次性覆盖（建议加，并像 `KDX_CONFIG_DIR` 一样在启动日志回显
  生效值；不加也能跑，见 §7 待拍板）。

### 3.5 时序

```
loadSceneConfig(configs/scene.lua)           ← 全局场景配置 + scene_profile 选择键
  → loadSceneProfile(configDir/scenes/<name>.lua)
  → applySceneProfile(cfg, profile)
        · 写 cfg.entities / cfg.spin
        · 把点光 append 到 cfg.lights（太阳留在 index 0，点光从 index 1 起）
        · **不置 lightsOverridden**
loadCameraConfig(configs/camera.lua)          ← 控制参数（速度/键位/fov/near/far）
  → applySceneProfileCamera(cameraCfg, profile)
        · 写 mode / position / target（并重算 yaw/pitch/up，见下一条）
wireStartupContexts(...)                      ← 相机 ctx 与 SceneSpin 在这里落值
  → uploadModelAssets(...)                    ← 用 cfg.entities；sidecar 在这里装载
  → applySceneDefaultsFromSidecars(...)       ← 写太阳（cfg.light 与 lights[0]）/ 环境 / 曝光 / AO
  → uploadEnvironment / registerSceneEntities ← 太阳在 0，点光在 1+
```

- 场景档必须在 `wireStartupContexts` 与 `uploadModelAssets` 之前应用：相机 ctx 与
  `SceneSpin` 在那里落值，entities 决定上传哪些模型。
- 🔴 **场景档不置 `lightsOverridden`**。sidecar 的 `scene.light` 合并条件是
  `!cfg.lightOverridden && !cfg.lightsOverridden`（`scene_sidecar_defaults.cppm`），合并动作
  只写 `cfg.light` 与 `lights[0]`，**不碰 index 1 起的条目**。所以把点光提前 append 进
  `cfg.lights` 是安全的：太阳仍由 sidecar 写进 index 0，点光原样留在后面。如果反过来把
  `lightsOverridden` 置真，太阳的 sidecar 值会**整块不合并**（不是"只跳过点光"），室内就会
  拿引擎默认太阳——这是这条时序里最容易写错的一格。
- 相机机位必须在 `wireStartupContexts` 之前覆盖；`camera.lua` 的热重载只套 fov/速度/键位，
  机位是启动期量（与今天一致）。
- 选中的场景档只解析**一次**：`SceneConfig` 带上解析结果（或由 `loadAllConfigs` 在
  `loadSceneConfig` 之后把同一份结果交给相机那一步），相机侧不要再去读一遍 `scene_profile`
  或自己拼路径——两个地方各解析一次 = 两个优先级判据。
- 🔴 **机位不能只赋值 `position` / `target`**：`Camera` 的 `yaw` / `pitch` / `up` 是由
  「position → target」在 `readCameraPlacement` 里反推出来的（fps 模式的朝向读的是 yaw/pitch，
  trackball 的 `up` 也在那里按 world-up 初始化）。只改 position/target = 位置走了、朝向还留在
  `camera.lua` 的旧机位，画面静默看向别处。正确做法 = 把「placement → yaw/pitch/up」这段
  抽成同一个函数，`loadCameraConfig` 与场景档都调它；判据 =「场景档机位」与「把同样三行写进
  `camera.lua`」产生逐位相同的 `Camera`（单测直接比全字段）。

### 3.6 热重载

- `scene.lua` 的现有回调：spin / exposure / env intensity / sh_band_gain。场景档选中后，
  `spin` 来自场景档，回调要**重放**一遍 `applySceneProfile` 再套活值（与 sidecar 的重放
  同一条纪律；不重放 = 改一下 scene.lua 就把 spin 静默改回全局默认）。
- 场景档文件本身建议也监视：只热套 `spin`；`entities` / `lights` / 相机机位要重启
  （与今天的「entities/灯不热载」逐字一致，日志写明）。
- `--set` 注入：`spin_frame_angle` / `spin_axis` 继续留在全局 `scene.lua`（它们是诊断激励门，
  不是场景构成；`tools/imgqa/temporal.cpp` 与 `smoke.py` 的键唯一性判据依赖这一点）。
  场景档的 `spin` 只决定「要不要转」，不接管帧驱动门。

### 3.7 判据

| 判据 | 位置 | 拦什么 |
|---|---|---|
| 没有 `scene_profile` 时逐位等于今天 | 单测（`applySceneProfile` 空档 = 不改任何字段）+ 出厂锚 `649ede97…`（`--start-frame 64`） | 新层把默认场景改坏 |
| 选择键拼错 / 场景档不存在 | 单测 + 启动错误点名完整路径 | 静默跑默认场景 |
| 场景档与全局同时写 entities/lights/spin/机位 | 单测（正反两例） | 两个来源无规则地打架 |
| `type = 0` 进场景档 `lights` | 单测 | 太阳被复制成第二颗定向光 |
| 点光数量超上限 | 单测（按 DI / 非 DI 两档） | 第一帧才由渲染器抛 |
| 场景档的 entities 真的进了 registry | 启动日志回显 + 室内截图 | 配置写了、没人读 |
| 附加点光真的改变了画面 | 同机位 A/B（灯关 / 灯开），按区域比 | 灯数组接上了但没进 shader |

场景档解析器建议放 `kdxbase` 的新模块（纯函数，零 VkDevice），与 `scene_config` / `asset_profile`
同一层；判据在 `tests/` 里直接打，不依赖设备。解析器要自带键轨迹与未知键 lint（沿用现成机制），
不能是第二套「只认我认识的键、拼错就静默」的解析。

## 4. bistro 室内接入清单

### 4.1 资产入库（2026-11-21 已拍板：进 LFS）

今天 glb 已从 `build/kdx/models/` 拷进 `assets/` 并 `git add` 进 LFS（433 MB；LFS 对象已生成）。
「自带默认场景」要求干净 checkout 能跑，所以同批做了：

1. `assets/bistro_interior_wine.glb` 进 LFS（`docs/外部资产实测.md` §8 的「LFS 入库范围待定」
   到此收口；后续大资产仍按这条先问再进）。
2. `cmake/KdxRuntimeAssets.cmake` 的 `MODEL_GLB_SOURCES` 加一行。
3. `assets/bistro_interior_wine.kdx.lua`（sidecar）加进 `ASSET_KDX_LUA_SOURCES`。
4. 是否需要 `.meshlets.bin`：不打包也能跑（今天已实测回落），代价是室内没有簇 LOD、阴影
   远级联走全细节。室内只有 1.32M 三角形，先不打包；等阴影开销成为问题时再按
   `cmake/KdxMeshlets.cmake` 的形态加一条（注意 `mustL0Diag` 门槛要按室内尺度重新标）。

### 4.2 sidecar 的值

| 键 | 建议值 | 依据 |
|---|---|---|
| `asset.unitScale` | `1.0` | loader 包围球 r=17.64 m，室内尺度合理；glb 根节点已缩放 |
| `asset.primCount` | `2289` | 引擎 `glTF loaded` 与 python 读数一致 |
| `asset.materialCount` | `74` | distinct materialIndex（不是 AssetTable 的 71，见 §1.1） |
| `asset.aabb` | `min = { -2.9478, 0.2983, -20.3480 }, max = { 19.8801, 10.9407, 8.0135 }` | loader 日志（精确世界顶点 AABB，启动期对账） |
| `materials` | `Plants_plants.DoubleSided` → `vegetation`；7 个透明材质只登记 `glass / wine / water / ice` 显示标签（2026-12-28 重导后透射/ior/volume/doubleSided/粗糙度都在 glb 标准扩展里）；仅 `MASTER_Glass_Exterior` 不在 Wine `.pyscene` 里、保留 `transmission = 1.0 / ior = 1.55` 等兼容覆写 | 材质类别仍走运行时 `od.materialClass`；不需要按名字/style 路由。5 个自发光材质暂不登记 `light`：`light` 类会把自发光 ×0.25；它们的相对强度改由 glb 的逐材质 `emissive_strength` 承载（4.3 / 0.47 / 0.70 / 1.4 / 1.0）。MASK 的 `Plates_Details` / `MASTER_Interior_01_Paris_Lantern1` 按类别语义逐个看 |
| `scene.environment` | 待标定 | 室内不能用外景太阳直照；外景 HDR 只是「不黑」的近似（`docs/外部资产实测.md` §6） |
| `scene.exposure` | 待标定 | 探针用 2.0，只是为了让画面可读，不是 look 定案 |
| `scene.ao.strength` | 待标定 | 室内接触/角落比外景更吃 AO |

🔴 **不要照抄外景 sidecar 的 `scene.light`（intensity 12）**：那是户外太阳。室内如果保留
一颗方向光，它应该在窗户方向、强度低得多；更合理的做法是场景档只放点光，太阳强度由 sidecar
标定到接近 0（或保留一颗很弱的窗口光）。

### 4.3 合成点光（Wine 没有官方灯位）

- **前提**：Wine 版 0 盏 analytic light（§1.5）。这里的点光是**我们加进去的合成照明**，
  不是「恢复官方灯」。它的目标是验证 `lights` 数组、点光照明链与室内可读性，不是复刻
  Falcor 的 Wine 参考图。要复刻官方外观，路是 `emissive ×1000` + 透射/折射，不是点光。
- 可用起点：`Paris_Ceiling_Light_01` 质心 `(13.18, 1.67, 3.24)`、`_03` 质心
  `(5.84, 1.23, -1.42)`；另外两盏吊灯与六盏壁灯的几何都塌在原点附近（§1.5），不可用。
- 建议先摆 **2 盏**（两个可信吊灯位置），强度/范围用 A/B 调；不够再按画面手工补 1–2 盏。
  （历史：2026-12-26 曾标定六盏合成点光；2026-12-27 已**全部移除**——当前 `configs/scenes/bistro_interior.lua` 不声明 `lights` 段，而是写 `emissive_fixture_lights = true` + `rtgi_emissive_scale = 800.0`（2026-12-28 glb 逐材质标定 emissive_strength 后由 600 重标定）：启动期把真实 emissive 图元自动导出为 17 盏点光（`kdx/gfx/backends/rtgi_fixture_light.cppm`，灯位/色度/半径/通量来自几何与 emissiveTexture 采样，不手写合成灯位），阴影走 `configs/shadow.lua` 的 `point_shadows = "rt_ssp"` 多 SSP 光追；室内同时保留真实自发光探针场（烘焙）与窗外天空光（sidecar env=2.0）。读数 → `docs/画面基线.md`。）
- 强度/范围没有物理标定值，必须实测定档。探针里的 120 / 18 m 只是让画面亮起来的起点，
  不是交付值。
- 如果改用 `BistroInterior.fbx`（不是 Wine）当第二场景，才有 4 盏官方灯需要解 binary FBX；
  那是另一个资产决策，不要混进本批。

### 4.4 相机与 spin

- 两个机位见 §1.3；建议主验证机位 = 吧台 `(18,3,-2) → (0,2,-12)`，副机位 = 餐厅
  `(12,2.5,2) → (-2,2,-12)`。
- `spin` 默认 `false`（静止便于排查遮挡与阴影）；要做时域判据时用
  `--set scene:spin_frame_angle=...`（全局激励门，不随场景档走）。

## 5. 验证清单（分阶段，每阶段可独立验收）

| 阶段 | 做什么 | 通过判据 | 今天状态 |
|---|---|---|---|
| 0 | 用临时配置把室内跑起来 | `errors=0`；模型/材质/纹理计数与 sidecar 对账；两个机位出图 | ✅ 已做（§1.2 / §1.3） |
| 1 | 场景档层 + 外景场景档（先搬 lights/spin/机位；entities 见 §5.2） | 外景出厂锚 `649ede97…` 逐位不变；`just test` 新增用例全绿 | 未开始 |
| 2 | `entities` 迁移 + 仪器改走组合结果；室内资产入库 + sidecar + 场景档 | 干净 checkout `just build` 后能直接选室内；`errors=0`；两个机位出图；sidecar 对账通过 | 未开始 |
| 3 | 合成点光曾用于验证点光照明链；2026-12-27 改为真实自发光灯具（emissive 烘焙 + 自动导出点光 + rt_ssp 多 SSP 阴影）+ 窗外天光，交付场景不再声明合成点光 | 同机位真实灯具可见；无 VVL error；无合成点光 | ✅ 已完成（合成灯已移除；场景档新增 `emissive_fixture_lights` / `rtgi_emissive_scale`） |
| 4 | 建立室内截图基线（SSIM）与已知缺口清单 | `--start-frame 64` 两次跑 SSIM ≥ 标定档；缺口逐条挂账 | 未开始 |

### 5.1 截图基线的口径

- 室内档默认 `aa=off`、`rtgi.realtime=true`（出厂），带时域历史 ⟹ **不要用逐位哈希**当判据
  （债-196：同一构建同一帧也会漂末位）。用 `just regress` 的 SSIM 档 + 固定 `--start-frame 64`。
- 如果要逐位锚，必须先关掉时域（`rtgi.realtime=false` 或 `aa` 保持 off 且确认 GI 是静态烘焙），
  那是另一条口径，不要和外景的出厂锚混在一起。

### 5.2 仪器侧的连带改动

`tools/imgqa` 的几个仪器直接读 `configs/scene.lua` 的 `entities` / `model` / `environment.hdr`：

- `rtgi_scene_facts.cpp::loadRtgiSceneFacts`：读 `entities` 建模；场景档搬走后会退化成
  「scene.lua 没有非空 entities 列表」的弱模式。
- `temporal_homography.cpp::deliveryGlb`：读 `model = "...glb"`。
- `rtgi_band_threshold.py`：读 `environment.hdr`（已经因为 sidecar 下沉需要显式环境配置）。

这三处**不能靠人工同步**，否则仪器会安静地量到另一个场景。两条路：

1. **推荐（已落地 `rtgi_scene_facts`）**：让 `imgqa` 也走引擎的组合结果。它已经链接
   `kdxbase`（`tools/imgqa/CMakeLists.txt`），`import scene_config` 调 `loadSceneConfig`，
   再映射成 `RtgiSceneFacts`；这样「场景档怎么合并」只有一份实现。2026-11-21 实测
   `just tools-check` 曾红在「出厂 bistro 没有非空 entities 列表」，本修法落地后 selftest
   0 条失败。**保留原来的严格 Lua 解析**给没有 `scene_profile` 的配置（仪器的坏数据用例
   依赖它更强的严格面）；有 profile 才走引擎组合。闭式解 `analytic.cpp` 仍保持独立第二
   实现，不在这条路里。
2. 过渡：在 `imgqa` 里也实现一遍场景档合并 —— **不推荐**，那是第二个优先级判据，
   迟早漂。

`temporal_homography.cpp::deliveryGlb` 与 `rtgi_band_threshold.py` 仍读 `scene.lua` 的
`model` / `environment.hdr` 镜像：出厂外景档的 `model` 与外景 profile 一致，所以它们今天
量外景是对的；**量室内 profile 会读到外景镜像**，要用显式写了这些键的配置目录跑。等这两条
真正需要量室内时按同一条「读组合结果」改，不要各自再写一份选择逻辑。

## 6. 今天不做的裁决

- **不把 `lights` / 相机 / `entities` 塞进资产 sidecar**：per-asset 不是 per-instance，
  这是 `docs/场景配置下沉_plan.md` §5 的结论，第二条场景只会让它更成立。
- **不在 sidecar 里加「按 entity 选择默认」的键**：那是材质名 pattern 连连看的换皮，
  `docs/资产元数据_plan.md` A6 已经禁止。
- **不新建第二套场景配置合并器**：场景档、sidecar、全局三者的优先级只在
  `loadSceneConfig` 的调用链里实现一次；工具要读就读同一份组合结果。
- **不把透射/折射/自发光 GI 混进本批**：它们各自有账（债-177 与
  `docs/外部资产实测.md` §5），本批的验收不能因为「玻璃像奶白块」被读成场景档失败。
- **不承诺官方的 Wine 版外观**：2026-11-21 入库/探针用的是 baseline 包（`emissiveStrength=1.0`，
  无 transmission/ior/volume），不是 `--pyscene` 产物；**2026-12-28 已用 `--pyscene`
  + 逐材质 `--emissive-strength` 重导**，透射/ior/volume/doubleSided 写进 glb、自发光按灯具
  相对功率标定、法线翻成 OpenGL +Y；仍不承诺与 Falcor 参考图逐像素一致（本引擎自发光灯具
  点光导出与 Falcor 路径追踪不同口径）。

## 7. 已拍板（2026-11-21）

1. **LFS 入库**：进。`assets/bistro_interior_wine.glb` 已 `git add` 进 LFS，cmake 拷贝与 sidecar
   同批落地。
2. **场景档位置**：`configs/scenes/<name>.lua`（跟着配置目录走）。`smoke.py` 的 staging 已改成
   连子目录一起复制。
3. **场景切换入口**：`configs/scene.lua` 的 `scene_profile` 键（真键，`--set` 可替换）。
   `KDX_SCENE` 环境变量**本批不加**——等真有一次性的 A/B 需求再加，避免现在多一个选择来源。
4. **室内验收线**：结构对（模型/材质/实例数对）+ 点光源通（灯开/灯关有可辨差异）+ 透明材质
   没问题（玻璃/酒液真的透出来）。**不要求**接近官方 Wine 版；外景本身也离官方有差距
   （用户 2026-11-21 明确）。
5. **专属 shader 配置**：先做数据层——透明材质按 `glass / wine / water / ice` 登记进
   `configs/material_wiring.lua` 的 routes，并在室内 sidecar 的 `materials` 条目里给
   `alpha / roughness / metallic` 外观覆写（玻璃另给 `transmission/ior` 物理覆写，走既有
   `shadeTransmission`）。**不新增 SPV**：透明族仍走 `transparent` 规格；透射与否吃
   `ObjectMaterialExt::transmission` 数值参数而不是新管线。

### 7.1 实施状态（第一批，2026-11-21）

| 项 | 读数 / 代码位置 |
|---|---|
| 场景档层 | 新模块 `kdx/base/config/scene_config_profile.cppm`；`SceneConfig` 增 `sceneProfileName` / `sceneCamera` / `entitiesOverridden` / `spinOverridden`；机位由 `camera_config::applyCameraPose` 复用 `applyCameraAim` 重算 yaw/pitch/up |
| 单测 | `tests/test_scene_profile.cppm` 8 个用例 + `tests/test_asset_profile.cppm` 3 个外观覆写用例；`just test` = **1363 例 / 523848 断言全绿** |
| 门禁 | `just gates` 五道全绿（build / test / tools-check / checks --strict / rtgi-gate-on）。其中 `tools-check` 曾因 `imgqa` 直读 `scene.lua` 的 `entities` 而红，已按 §5.2 改成「有 `scene_profile` 时吃 `loadSceneConfig` 的组合结果」 |
| 反射产物 | `pbr.slang` / `light.frag.slang` 改了注释与点光阴影分支 ⟹ 已跑 `just reflect`；差异只有 `kdx/generated/reflection_manifest.txt` 的哈希，生成码位级不变 |
| 外景锚 | `649ede97e5f6d2f7…40881d`；点光修复后连拍 3 次，2 次逐位命中，1 次 `8f802842…`（`imgqa diffblock` = **3 px / 1 LSB**，SSIM `0.9999999999`）⟹ 属债-196 已登记的偶发末位漂移，不是点光修复改了太阳路径 |
| 室内 smoke | `scene_profile_int.png`；PASS errors=0；日志 `scene profile: bistro_interior 生效（entities=1 pointLights=0 spin=false camera=yes）`；sidecar 合并且 `lights=false`（场景档 `lights` 段缺省 = 太阳由 sidecar 写、无合成点光） |
| 点光 A/B | 修掉「太阳 CSM 乘到点光」前：灯开/灯关只差 **850 px / 0.092%**（点光被建筑阴影整条杀掉）。修复后（`pbr.slang` 只对定向光乘 `shadowFactor`）强度 2.0：**730,288 px / 79.241%** 像素变化，SSIM **0.8136**，p50 78.6→102.5、p95 184.9→200.8。灯开/灯关配置 = `int_light_on3.png` / `int_light_off3.png`。后续又接了**点光自身的 RT 硬影**（`point_shadows = "rt"`）：门开 `point_shadow_int.png` p50 92.3、门关 `5694f56a…`（= 上面的无阴影图）→ 40.383% 像素差异，SSIM 0.9211；设计与读数 → `docs/点光阴影_plan.md` |
| 透明材质 | 7 个 BLEND 材质的 `baseColorFactor.a` 全 1.0、液体无 baseColor 贴图 ⟹ 原先按 alpha=1 混合。sidecar 逐材质 `alpha/roughness/metallic` 覆写后，A/B（覆盖 vs 覆写）**79,121 px / 8.585%** 变化，集中在右侧酒杯架 `[954,225,326,132]` / `[1122,19,158,165]`、酒瓶 `[1056,456,79,111]` 与吧台酒瓶 `[202,367,79,63]` 等透明材质区；用户目检确认右侧杯子和酒瓶透出背景 |
| 已知 | 点光已有**RT 硬影**（`point_shadows = "rt"`，每点光一条可见性射线，最多 4 个前向灯槽）；未做软影/PCF，透明段第一版不接 —— 边界 → `docs/点光阴影_plan.md` §5。`smoke.py --selftest` 的阳性锚点在 HEAD 上就红（出厂 `rtgi.nrd_shape=true` 请求 velocity，而合成夹具 `vbuiltin()` 仍写「门关无 velocity」）；与本批无关、不在 `just gates` 里，未改判据放行 |

## 8. 指针

- 上游裁决：`docs/场景配置下沉_plan.md` §5（per-asset 不是 per-instance）/ §7（本批清单的来源）
- 资产事实：`docs/外部资产实测.md` §2（室内数字）/ §4（灯与能力缺口）/ §5（材质缺口）/ §6（室内亮度）
- 资产元数据边界：`docs/资产元数据_plan.md` §2 / A6
- 代码：`kdx/base/config/scene_config_profile.cppm`（场景档解析/合并）·
  `kdx/base/config/scene_config.cppm`（entities/lights/camera 类型 + 覆盖标志）·
  `kdx/base/config/scene_config_impl.cppm`（调用链）· `kdx/base/config/camera_config.cppm`（机位应用）·
  `kdx/base/config/scene_sidecar_defaults.cppm`（资产默认合并）· `kdx/app/runtime/main_startup.cppm`（配置加载）·
  `kdx/app/runtime/main_wiring.cppm`（热重载）· `kdx/app/runtime/main_scene.cppm::registerSceneEntities`（灯实体）
- 配置：`configs/scenes/bistro_exterior.lua` / `bistro_interior.lua`（场景档）·
  `configs/scene.lua`（全局 + 选择键）· `configs/camera.lua`（相机控制）·
  `configs/material_wiring.lua`（透明族 routes）
- 资产：`assets/bistro_exterior.kdx.lua`（sidecar 样板）· `assets/bistro_interior_wine.kdx.lua`
- 工具：`tools/smoke.py`（staging / `--set`）· `tools/imgqa/rtgi_scene_facts.cpp`（仪器读场景）
