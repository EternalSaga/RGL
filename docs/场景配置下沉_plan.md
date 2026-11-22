# 场景配置下沉（与场景/资产绑定的默认值从全局 scene.lua 搬进资产 sidecar）

> **状态**：现行（2026-11-21 立，同日批 1 落地：`environment` / `light` / `exposure` /
> `ao.strength` 四块搬进 `assets/bistro_exterior.rgl.lua` 的 `scene` 段）。
> 本批的边界改动同时更新了 `docs/资产元数据_plan.md` 的 A1/§2（那份文档原本**禁止** look 参数
> 进 sidecar，本次由用户拍板放宽，见下面 §1）——两份文档不重复论证，判据与裁决以本文为准。
> 台账挂号：本文暂不自立债号（改动自带测试与截图判据，未解决项见 §7）。

## 0. 结论速览

一句话：**「这份资产在场时场景默认长什么样」有了自己的文件，但「这一张图实际用了什么」仍然
由配置目录说了算。**

| # | 决定 | 一句话理由 |
|---|---|---|
| B1 | 四块场景默认（天空 / 主光 / 曝光 / AO 强度）从 `configs/scene.lua` 搬进资产 sidecar 的 `scene` 段 | 它们事实上只服务于 bistro 这一张图，留在通用配置里 = 换模型时整批作废，而"场景=单模型"的现状把错位藏住（与债-161 的动机同一条） |
| B2 | 优先级 = **全局显式键压过 sidecar**；sidecar 是**默认值**不是真相源 | 否则 16 份 `qa/configs/*` 验证配置各要复制一份完整场景，而验证配置改一个键的代价变成改一整套 |
| B3 | 粒度 = **覆盖单元级**：`environment` 是**两个**单元（来源 = `hdr`/`hdr_size`/`dir`/`faces`；强度 = `intensity`），其余三块各一个单元。**来源是主单元**：全局写了来源 ⟹ sidecar 的 environment 整块不参与（含强度）；全局只写 `intensity` ⟹ 来源仍取 sidecar | 一枚 `intensity` 混在来源里实测咬人：`imgqa temporal-homography --env 0` 只表达"这一态关掉 IBL + 天穹"，却顺带把天空来源压掉 ⟹ 出厂 `rtgi.enabled = true` 下引擎拒启动（读数 → §4 第 6 条）。**单元内部仍不做字段合并**（不出现"全局来源 + sidecar 强度"这种第三种天空） |
| B4 | `environment.sh_band_gain` 例外：永远取全局，且**它单独出现既不算来源覆盖、也不算强度覆盖** | 它是债-175 的量具旋钮（可热重载、作用在每帧），归属是全局；出厂全局文件里只剩这一枚，若"表在场即覆盖"就会把 sidecar 的天空整块抑制 = 出厂黑天 |
| B5 | 多份 sidecar 各带 `scene` 段 = **启动错误点名两个文件** | 场景默认有两份时谁赢没有任何规则，"取第一个"把结果绑到 entities 顺序上（静默、不可复现） |
| B6 | sidecar 的 `scene` 是 **per-asset，不是 per-instance** | 见 §5，这条是 B1 的代价，必须写明白而不是等人撞到 |

## 1. 边界：哪些归 sidecar，哪些仍全局

分家判据沿用 `docs/资产元数据_plan.md` §2 的那句测试（"同场景摆两个模型，这条参数各拿一份
是否都成立"），但**结论换了一次**：那篇文档的 A1 与 §2 原本写着 look 参数不许进 sidecar
（"只能有一份"的就不进）。本批的裁决是：**"只能有一份"不等于"必须住在通用配置"**——
它只意味着"同时只能有一个来源生效"，而这正是 §2 的优先级规则能机器保证的事。
放宽的边界与理由已就地改写进那份文档（不留"旧结论 + 更正"双层）。

### 归 sidecar（`assets/<model>.rgl.lua` 的 `scene` 段，批 1）

| 键 | 现值（bistro） | 说明 |
|---|---|---|
| `scene.environment.hdr` / `.hdr_size` / `.dir` / `.faces` **（来源）** 与 `.intensity` **（强度）** | `env/san_giuseppe_bridge_4k.hdr` / 2048 / `skybox/rainbow` / rainbow 六面 ‖ 1.0 | 天空与 IBL 来源与强度；原值与逐条 look-dev 记录（2026-09-29 重标定那批账）一起搬进 sidecar 的注释。⚠ 这五枚**不是一个覆盖单元**：来源与强度各自选边，见 §2 |
| `scene.light.direction` / `.color` / `.intensity` / `.ambient` | `{0.5,-0.75,-0.45}` / `{1.0,0.98,0.95}` / 12.0 / `{0.25,0.25,0.28}` | 定向主光（太阳）与场景共享 ambient |
| `scene.exposure` | 1.0 | tonemap 曝光（ACES 前线性倍率） |
| `scene.ao.strength` | 0.5 | SSAO 施加强度（**只有强度**；施加点是图形态，见下面"仍全局"那栏） |

### 仍留全局（本批刻意不动）

- **`environment.sh_band_gain`**（债-175 量具）：`configs/scene.lua` 里唯一保留的 environment
  键。`tools/rtgi_band_threshold.py` 与 `--set 'scene:environment.sh_band_gain={...}'` 依赖它
  在文件里**存在且唯一**（`patch_lua` 的判据是命中次数 ≠ 1 就 FAIL）——所以出厂文件里必须留着
  这一行，不能只留注释。
- **AO 的施加点**：归 `configs/runtime.lua` 的 `ao.mode`（图形态，2026-11-06 从
  `ao.in_lighting` 改过来的，原因见债-184）。它不是"强度"，不进 sidecar。
- **引擎全局调参**：`taa.*`、`spin*`、`pipelines`、`deferred_styles` /
  `transparent_styles`、`entities`、点光数组 `lights`、相机（`configs/camera.lua`）。
  （`cube` 键已随内建 cube 子系统删除；地面/盒子用场景档里的 proc_* 预设。）
  其中四类的归位见 §7。
- **QA 验证配置**：`qa/configs/*/scene.lua` 各自写着自己的 environment / light / exposure /
  ao，它们靠 B2 继续生效（本批不需要改任何一份 QA 配置，也不改 `configs/` 副本）。

## 2. 优先级规则（谁赢 = 六枚标志，判据只有一处）

`environment` 占**两个覆盖单元**（2026-11-21 用户拍板，取代原先"四块各自整块"的写法），
其余三块一块一个单元。`environment` 的四格：

| 全局写了来源？<br>(`hdr`/`hdr_size`/`dir`/`faces`) | 全局写了<br>`intensity`？ | 最终来源 | 最终 `intensity` |
|---|---|---|---|
| 否 | 否 | **sidecar** | **sidecar**（sidecar 也没写 = 引擎默认） |
| 否 | 是 | **sidecar** | **全局** ← B 要的就是这一格 |
| 是 | 是 | 全局 | 全局 |
| 是 | 否 | 全局 | 全局/引擎默认（**sidecar 的强度不掺**） |

```
environment 的来源  写了 ⟹ 整块用全局来源，且 sidecar 的 environment 连强度一起作废
                    没写 ⟹ 用 sidecar 的来源
environment 的强度  全局写了来源            ⟹ 取全局（现值），不看 sidecar
                    全局没写来源、写了强度  ⟹ 取全局
                    两枚都没写              ⟹ 取 sidecar（sidecar 没写 = 引擎默认）
light / exposure / ao.strength              ⟹ 各按自己那一枚标志整块选边
environment.sh_band_gain                    ⟹ 永远取全局，sidecar 没有这个键
```

- **"写没写"由解析器记**：`SceneConfig` 上的 `environmentOverridden`（来源）/
  `environmentIntensityOverridden` / `lightOverridden` / `lightsOverridden` /
  `exposureOverridden` / `aoStrengthOverridden`（`rgl/base/scene_config.cppm`），置位点在
  `rgl/base/scene_config_impl.cppm` 的对应段里，判据 = **实际出现了该单元的字段**。
- 🔴 **为什么不比对值**：出厂 exposure 两边都是 `1.0`，比一下默认值就会得出"没写"的结论——
  于是同一条规则有两个判据（一个看文件、一个看值），而值那个必然在某个键上给出错答案。
  合并函数（`rgl/base/scene_sidecar_defaults.cppm`）**只读标志**，不碰文件也不碰默认值。
- 🔴 **为什么"表在场"不够**：`light = {}` 这种空块、以及出厂那枚只有 `sh_band_gain` 的
  environment 块，都会把另一来源的整块压掉。B4 就是这条规则的落地。
- 🔴 **为什么第四格不给"全局来源 + sidecar 强度"**：那等于把两张图拼成第三种天空，而这一格
  根本没有量具需要它（写来源的配置必然自带配套强度）。当初否掉"半块合并"的理由在这一格仍然
  成立；被推翻的只是"intensity 也算来源覆盖"那一半。
- **单元内**仍是逐字段 optional（sidecar 没写的字段不动现值）。这与"单元级"不矛盾：
  单元管的是**两个来源之间**怎么选，optional 管的是**同一来源内**没写就别乱动。

## 3. 时序（装配期一次，位置有两条硬约束）

```
loadSceneConfig(configs/scene.lua)          ← 六枚显式标志在这里置位
  → wireSceneEnvContexts(...)               ← SceneEnv ctx 的 exposure / aoStrength 此刻是"裸"值
  → uploadModelAssets(...)                  ← sidecar 在这里被装载（profile 挂在 UploadedModel 上）
  → applySceneDefaultsFromSidecars(...)     ← ★ 合并点（main:assets 里的接线，规则本体在 rlbase）
        · 改写 configs.scene（environment / light / lights[0] / exposure / aoStrength）
        · SceneSidecarDefaults ctx emplace（热重载要重放的那份输入）
        · 补写 SceneEnv.exposure / .aoStrength
  → uploadEnvironment(configs.scene)        ← 读合并后的 environment（含 intensity 与 enabled）
  → bakePipelineEntries / validateBlendSupport
  → registerSceneEntities(...)              ← 读合并后的 lights（灯实体）
```

- **必须在 `uploadModelAssets` 之后**：`scene` 段的输入是装载期产物 `UploadedModel::profile`，
  在那之前它还不存在。
- **必须在 `uploadEnvironment` 与 `registerSceneEntities` 之前**：那两步是唯一真正消费
  `environment` 与 `lights` 的地方。合并放它们后面 = 上传一个黑天、注册三盏白灯，而日志说
  "已合并"（配置写了、没人读）。
- **`SceneEnv` 要补写两枚**：`wireSceneEnvContexts` 跑在更早（建后端之前，它必须在
  `uploadEnvironment` 之前吗？不需要，但它在 `wireStartupContexts` 里，比资产上传早得多），
  拿的是尚未合并的 cfg。漏了补写 = 出厂 `ao.strength` 停在引擎默认 **0.0**（sidecar 值是 0.5）
  ⟹ 截图锚必红。`intensity` / `shBandGain` 不归这里管：`uploadEnvironment` 稍后会回填。
- **热重载**：改 `configs/scene.lua` 会热载（`main_wiring.cppm` 的 scene.lua 回调），而重解析
  出来的 cfg 是"裸"的 ⟹ 回调里**重放**一遍同一个合并函数（输入 = 启动期存进
  `SceneSidecarDefaults` ctx 的那份）。不重放的后果很具体：出厂文件已经没有 `ao.strength`，
  重解析后它是引擎默认 0 ⟹ 运行中碰一下那个文件就静默把 AO 关掉，而日志喊"已套用"。
  ⚠ **改 sidecar 本身不热载**：热重载链只监视配置目录里的文件，sidecar 属资产，
  要生效得重启（它的对账与风格合并本来就发生在装载期）。

## 4. 六个容易静默出错的点（都已机器化，判据见 §6）

1. **`environment.enabled` 会误开**：它不是配置能直接写的字段，而是"有没有可加载的天空来源"
   的派生量。本批起 `environment` 块可以只含诊断旋钮，若沿用"表在场即 true"，
   `uploadEnvironment` 会拿空 dir + 六个空面名去建 cubemap。判据 = 非空 `hdr` / `dir` /
   任一 `faces`（全局解析与合并两处**同一条**判据）。
2. **`lights[0]` 是最容易漏的一格**：注册灯实体读的是 `SceneConfig::lights`，而全局没写
   `lights` 数组时那一格是解析器由 `light` 段**合成回落**的 `[light]`。只改 `cfg.light`
   不改 `lights[0]` ⟹ sidecar 的太阳根本没进场景。同步条件 = 全局既没写 `light` 也没写
   `lights`（写了就一格都不动）。
3. **两层键的未知键检查会静默失明**：`scene.environment.hdr` 是两层点分键，而采集器
   （`collectPresentKeys`）原先只钻一层 ⟹ 键表里那 6 条两层键永远不会被比对，拼错
   `hdrX` 也不会出声。修法 = 下钻深度由键表决定（`declaresDeeper`），同一个判据顺便回答
   "`scene.environment` 这个中间路径算不算已知键"（算——它是采集器为了再钻一层而记下的名字，
   不是用户写的键，喊它会让用户一装载就吃一串假未知键）。
4. **`hdr_size` 与相对路径**：`hdr_size` 必须是 2 的幂（与全局解析同一条校验，两处各验各的，
   因为两条路径都可能单独出现）；`hdr` / `dir` / `faces` 是 **CWD 相对路径**（引擎 CWD =
   `build/rgl/`），与全局 scene.lua 里的写法完全同一套解析——sidecar 不另开第二条加载路径，
   素材仍然由 `cmake/RglRuntimeAssets.cmake` 拷进 `build/rgl/{models,env,skybox}/`。
   ⚠ 校验口径有一处 sidecar **比全局严**（刻意的）：`faces` 在场必须恰好 6 个非空串，
   而全局是"逐位覆盖、缺的留默认"。理由 = sidecar 是显式登记，登记错格式要炸在登记处；
   全局那一半是合并语义下的宽容。别把它读成两边规矩不一致。
5. **工具侧也读那份出厂配置**（本批实测撞出来的，不是推测）：`tools/imgqa` 的
   `envIntensity` / `aoStrength` 覆写门原先要求出厂 `configs/scene.lua` 的 `environment` 块里
   **写着** `intensity`、顶层**有** `ao` 表（它是"替换旧值"的原语）。两枚键搬走后会直接抛
   ⟹ 已改走新的 `forceValueInTable`（**表跨度内的缺席即插**；判据同
   `overrideValueInTable`，只有未命中那一支不同）。为什么插进全局配置是对的动作：门的语义
   本来就是"这次运行显式用这个值"，而写进 `scene.lua` 正是让引擎置对应的 `*Overridden` 标志
   （强度门置 `environmentIntensityOverridden`，**不压来源** → §2 第二格）；回去改 sidecar
   是错的（那是默认值不是覆盖）。
   判据 = `imgqa selftest` 的 `testLuaEditBlockBoundary`（前提守卫 + 两枚键各落进自己的表 +
   严格版仍抛三条，可红性见 `tools/imgqa/selftest.h` 的计数流水）。
   ⚠ 另一条**没改、要知道**的：`imgqa rtgi-grid` 之类仪器读的是配置目录里 `scene.lua` 的
   `environment.hdr` 原文（`tools/imgqa/rtgi_scene_facts.cpp`）——出厂那侧现在没有这枚键，
   所以这类仪器要天空就**用显式写了它的配置目录**跑（各 `qa/configs/*` 都写着），
   别拿 `configs/` 跑然后奇怪闭式侧怎么少了天空。工具去读 sidecar = 再造一份优先级判据，
   本批刻意不做。
6. 🔴 **块级覆盖曾把量具的一条臂打死（已按 B 方案解决）**：`imgqa temporal-homography` 的
   A/B 口径（`--env 0`，bistro 组以**交付配置**为基底）把 `environment.intensity` 覆写成 0
   来表达「天穹 + IBL 这一态不参与」。B 之前出厂文件里没有这枚键，插入 ⟹ 全局 environment
   成为「只有强度、没有来源」的显式块 ⟹ 整块压过 sidecar ⟹ 天空资产根本不加载；实测引擎
   **响亮失败**：`rtgi: 网格烘焙输入非法（skyHdrPath 为空：miss 射线必须有天空回落）`
   （出厂 `rtgi.enabled = true`）。拍板 = **B**（来源/强度两个单元，§2 第二格），而不是让仪器
   自带一份来源：它表达的语义本来就是「天空照旧、这一态不照明」，自带来源等于让量具决定场景长相。
   用法与读数 → §6.1 的「env-off 臂」两行。

## 5. per-asset 不是 per-instance（B1 的代价，写明白而不是等人撞）

`scene` 段跟着**模型文件**走（`models/<name>.rgl.lua` 与 glb 一对一，A6 裁决）。
所以：**同一个 bistro 摆进两张场景，两张场景拿到的是同一份天空与太阳。**
今天没有"每场景各一套"的需求（场景 = 单模型的现状正是本批能动手的前提）；真需要时，
正确形态是另开一层按场景命名的档（`configs/scenes/<name>.lua`，在 `loadSceneConfig` 之后
合并；具体形态与验收 → `docs/场景档_plan.md`），**不是**往 sidecar 里加"按 entity 位置 /
索引选哪份默认"的东西——那等于把刚杀掉的材质名 pattern 连连看（按名字猜哪个资产该拿哪份
配置）换个键再请回来。

多份 sidecar 都带 `scene` 段的现状处置 = **启动错误**，消息点名两个文件（§0 B5）。
这不是保守，是因为此时任何选择（取第一个 / 取最后一个 / 逐字段合并）都没有规则可言。

## 6. 判据（谁能拦住了什么）

| 判据 | 位置 | 拦什么 |
|---|---|---|
| sidecar `scene` 段的解析、类型/值域、faces 恰 6、`hdr_size` 2 的幂 | `tests/test_asset_profile.cppm`（scene 组五条） | 登记错了静默通过 |
| 两层键的未知键出声 + 中间路径不误报 | 同上（「lint 能看见 scene 的两层键」） | 采集器只钻一层导致这一段没人管 |
| 出厂 sidecar 的 scene 数值逐条钉住 | 同上（「出厂草稿」用例，与 unitScale/primCount 同一段） | 有人改出厂值而没有任何测试变红 |
| 六枚显式标志能区分"没有块 / 只有 sh_band_gain / 只有 intensity / 有来源字段" | `tests/test_scene_config.cppm` | 把"表在场"当覆盖 → 出厂黑天；把 intensity 当来源 → 量具的 env-off 臂打死 |
| `environment.enabled` 的派生判据（三源各一条） | 同上 + `tests/test_scene_sidecar_defaults.cppm` | 只有旋钮的块把环境误开 |
| 合并优先级四块 × 正反两例、`sh_band_gain` 不被动、`lights[0]` 同步正反两例、多 sidecar 冲突点名两个文件、空 sources 门关 | `tests/test_scene_sidecar_defaults.cppm` | 优先级规则被改坏、或第二份判据混进来 |
| 出厂截图锚不变 | `python3 tools/smoke.py shot --name scene_defaults_anchor --start-frame 64` | 搬家过程中值或时序出错（本批验收见 `docs/还债总账.md` 与本轮报告） |
| QA 显式配置仍然覆盖 sidecar | `--config-base qa/configs/rtgi_night` 与 `qa/configs/di_point` 两次出图（PASS + 非黑 + 日志用夜景 HDR） | B2 失效——那会让所有验证配置静默跑在 Bistro 天空上 |

值域口径与全局 scene 解析**逐条对齐**（只校验类型 + 上面那两条结构性判据），不额外加范围
钳制：同一枚量两套规矩 = 迟早多出一个没人写在文档里的启动错误。

### 6.1 本批落地的实测读数（本机 = AMD Radeon 8060S / RADV STRIX_HALO，2026-11-21）

| 判据 | 命令 | 读数 |
|---|---|---|
| 出厂截图锚逐位不变 | `python3 tools/smoke.py shot --name scene_defaults_anchor --start-frame 64` | `sha256 = 649ede97e5f6d2f7…40881d` = 文档记录的当代出厂锚；与**改动前**同命令拍的 PNG `cmp` **逐字节相同**（落盘：`build/rgl/screenshots/scene_defaults_anchor.png`） |
| 合并真的发生了（不是"两边都没值"） | 同上的 `build/rgl/smoke_run.log` | `scene defaults: ← models/bistro_exterior.rgl.lua 已合并（全局显式标志 envSrc=false envInt=false light=false lights=false exposure=false ao=false）→ env.enabled=true env.hdr='env/san_giuseppe_bridge_4k.hdr' env.dir='skybox/rainbow' intensity=1 sun_intensity=12 exposure=1 ao.strength=0.5`（日志同时打**六枚标志**与**最终来源**，"sidecar 有值但被全局压掉"一眼可辨）。锚能对上本身就是"合并生效"的证据：出厂 `ao.strength` 的引擎默认是 **0**，漏合并的形态是 AO 关掉 = 图变 |
| QA 显式配置仍压过 sidecar | `python3 tools/smoke.py shot --name scene_defaults_di --start-frame 64 --config-base qa/configs/di_point` | PASS（errors=0，warnings=2 是该档自带的）；日志：`envSrc=true envInt=true light=true lights=true exposure=true ao=true`（六枚全 true）、→ `env.hdr='env/night_sky_2k.hdr'` + `env hdr: env/night_sky_2k.hdr (2048)`、`scene: lights 段生效（2 灯）`、画面 纯黑 28.847% / p50=4.5 ⟹ 用的是 DI 自己的夜景与点光，sidecar 一格都没进 |
| 同上（夜景档，**直接跑那份 QA 配置**） | `python3 tools/smoke.py shot --name scene_defaults_night --start-frame 64 --config-base qa/configs/rtgi_night` | PASS（errors=0，warnings=0）；日志：`envSrc=true envInt=true light=true lights=false exposure=true ao=true` → `env.enabled=true env.hdr='env/night_sky_2k.hdr'`（**不是** san_giuseppe）+ `env hdr: env/night_sky_2k.hdr (2048)`；画面 纯黑 9.616% / p50=2.9 / p95=11.0（夜景，非全黑）。该配置在 HEAD 上起不来（缺两枚键），补齐后才跑通 → §7 第 7 条 |
| **B 的关键格端到端**：全局只插 `environment.intensity = 0` ⟹ 来源仍来自 sidecar | `cp -a configs /tmp/opencode/qa_envoff_probe` 后在 `environment = {` 之后插一行 `intensity = 0.0,`（探针配置只有 `sh_band_gain` + `intensity` 两枚键，`hdr = nil`），再 `python3 tools/smoke.py shot --name envoff_probe --start-frame 64 --config-base /tmp/opencode/qa_envoff_probe` | PASS（errors=0）；日志 `envSrc=false envInt=true` → `env.enabled=true env.hdr='env/san_giuseppe_bridge_4k.hdr' … intensity=0` + `env hdr: … (4096) → 重投影+上传`⟹ **天空照旧加载、强度归零**。B 之前同形态 = 退出 255（`skyHdrPath 为空`）→ §4 第 6 条 
| **量具本身恢复**：`imgqa temporal-homography --env 0` | `build/tools/imgqa/imgqa temporal-homography --target doorframe --env 0 --frames 16`（最终二进制重跑一遍 = `/tmp/opencode/homo_envoff_v3.log`，rc 与两臂采集同前两轮） | rc=**0**，两臂（`homo_off` / `homo_on`）都采到并出表（该命令打的 `⚠ **A/B 口径**（不是交付配置）：env.intensity = 0` = 覆写门真的开了）；落盘的臂配置 `build/imgqa_homo_homo_off/scene.lua` 第 143 行 = 插进 `environment` 表体的 `intensity = 0`（键原先不在出厂文件里 = 走 `forceValueInTable`）；把那份臂配置再喂给 smoke 复跑 = PASS（errors=0）+ `envSrc=false envInt=true` + `env hdr: san_giuseppe…`。⚠ 同一条命令换成默认 `--target edge`（合成 profile）仍 255，那是 §7 第 8 条的既有窟窿，不是这条臂|
| 只有 `sh_band_gain` 不算覆盖 + 量具链仍活 | `python3 tools/smoke.py shot --name scene_defaults_band --start-frame 64 --set 'scene:environment.sh_band_gain={ 1.0, 2.0, 1.0 }'` | PASS（errors=0）；`patch_lua` 命中唯一（≠1 会 FAIL）；日志 `全局显式标志 envSrc=false envInt=false` 且 `env.hdr='env/san_giuseppe_bridge_4k.hdr' intensity=1` ⟹ **sidecar 的天空没被那枚旋钮压掉**（两个单元都没被压）；下一行 `env SH 带增益已注入 l0=1 l1=2 l2=1` ⟹ 旋钮确实生效（受控偏差档，不作基线） |
| 单测 | `just test` | **1334 例 / 523499 断言全绿**（`tests/test_scene_sidecar_defaults.cppm` 从 13 条到 **14 条**：原「全局显式 environment 整块不用」那条拆成格② + 格④ 两条）；`just gates` 五道逐条退出码 → §6.5 |
| 附带：`env/*.hdr` 供给对账的扫描面补 `assets` | 计数：`find configs qa/configs assets -name '*.lua' -exec grep -H 'hdr = "env/' {} +`；用例：`build/tests/rgl_tests -tc="环境贴图供给对账*"` | 引用分布 = `configs` **0** 处（值已搬走）/ `qa/configs` 15 处 / `assets` 1 处。用例绿（断言 22；把 `assets` 从扫描面拿掉是 21，**两者都绿**）⟹ 这格扫描面本批**没有**独立会红的判据：出厂那张 `san_giuseppe_bridge_4k.hdr` 同时被 15 处 QA 引用兜着。它挡的是未来的形态——只有 sidecar 引用的图。口径与该判断写进 `tests/test_env_asset_contract.cppm` 的 `collectEnvRefs` 注释 |

### 6.2 搬移无损证明（四枚块的值**逐条**比对，不是"看起来一样"）

命令 = `git show HEAD:configs/scene.lua` 落到 `/tmp/opencode/scene_head.lua`，再用 `lua5.4` 把
HEAD 全局的 `environment/light/exposure/ao` 与 sidecar 的 `scene` 段各自**展平成"键路径 → 值字符串"**
（数组下标也进键，如 `light.direction.2`），做双向差集。读数（2026-11-21 本机）：

- 参与比对键数 = **22**（`environment.sh_band_gain` 的三个标量按 §2 的裁决留在全局，不计入）；
  **差集 / 值不同 = 0 条**（两个方向都查：HEAD 有而 sidecar 无 = 0，sidecar 多出 = 0）。
- 出厂 `configs/scene.lua` 现状（同一份 lua5.4 读数）：`environment` 键数 = **1**（只有 `sh_band_gain`），
  `light = nil`、`exposure = nil`、`ao = nil` ⟹ **没有两边都留值**。
- 影子/闭式侧的既有前提「太阳方向 = (0.5, −0.75, −0.45)」仍然成立（对账里 `light.direction.1/2/3` 逐值相同）。

### 6.3 指针清扫（出厂文件的键搬走后，还指着老地方的注释与报错文本）

`just reflect` 后 `rgl/generated/reflection_manifest.txt` 的差异 = 21 对行，**非纯哈希行数 = 0**
（`git diff -U0 … | grep -vE "^[+-][0-9a-f]{40,64} "` 计数 0）⟹ 四份 shader 只改了注释、
布局生成物一字未动；锚 `649ede97…` 在清扫后复测仍逐位相同。被改的指针：

| 位置 | 原指向 | 现指向 |
|---|---|---|
| `rgl/app/main_assets.cppm` 的**运行时报错文本**（BLEND 图元无 env 时抛） | 「给 scene.lua 配 environment 段」 | sidecar 的 `scene.environment` 段 或 全局块，并写明「全局写了来源才整块压制；只写 intensity 不压来源」 |
| `rgl/shaders/{scene,ao.frag,rtao.frag,tonemap.frag}.slang` 共 5 行 | `configs/scene.lua ao.strength / exposure` | 键名本身 + 出厂值来自 sidecar；`rtao`/`ao` 顺带把「缺省即关」写准（引擎默认 0 = 关，出厂 0.5 = 开） |
| `rgl/base/scene_config.cppm` / `_impl.cppm` 的 environment 段头注释 | "可选缺段 = 不启用" | 来源两个（全局块 / sidecar 块，覆盖单元级二选一）+ `enabled` = 非空 hdr/dir/任一 faces 派生 |
| `rgl/frame/shader_registry_fullscreen.cppm` | `configs/scene.lua exposure` | `exposure` 键（出厂值在 sidecar） |
| `tools/qa_scenes.py` 17 处 `configs/scene.lua` 提及 | 同 | 其中 **15 处**改指 `assets/bistro_exterior.rgl.lua` 的 `scene.light` 段，2 处保留（一处是"不读 scene.lua"的否定句、一处与四枚键无关） |
| `tools/imgqa/{shadow_edge_ruler,cli_table_edge}.cpp`、`tests/test_{render_origin,shadow_caster_aabb,shadow_texel_absolute,shadow_texel_grid}.cppm` 共 7 处 | `configs/scene.lua` 的 `light.direction` | sidecar 的 `scene.light.direction`（数值不变 ⟹ 这些闭式/影子判据的前提不破） |
| `tests/test_env_asset_contract.cppm` 扫描面 | `configs` + `qa/configs` | 加 `assets`（见上一行） |
| B 方案落地时同步的文案（第二轮，2026-11-21）：`configs/scene.lua` 与 sidecar 的优先级注释、`rgl/base/scene_config.cppm` 标志注释、`rgl/base/scene_sidecar_defaults.cppm` 文件头与 `mergeEnvironment`、`rgl/app/main_assets.cppm` 报错文案、`tools/imgqa/engine_lua_edit.cpp` / `tools/imgqa/engine_lua_edit.h` / `tools/imgqa/engine_profile.cpp` | 「块级覆盖 / 整块压过 sidecar」 | 「覆盖单元级：来源为主单元，只写 `intensity` 不压来源」 |

`docs/archive/**` 里的旧指向**不改**（历史文档按状态行读）。

### 6.4 变异验证（判据有没有牙）

工装 = 备份 `cp`（不带 `-p`，不保留 mtime）→ 改坏 → 显式建 `rgl_tests` 目标并核退出码 →
`-tc` 跑指定用例并核**命中数 > 0**（命中 0 = 过滤串没打到，那条变异不作数）→ 还原 → 复跑该用例
→ `cmp` 与备份逐字节一致。两轮都在本机 2026-11-21 跑（第一轮 = 块级语义，第二轮 = 拆成两个
覆盖单元之后重跑，落盘 `mut_readings.txt` / `mut_readings2.txt` / `mut_readings_b.txt`）。

| 变异 | 变红的用例（按名字对账，行号会漂故不抄） | 结果 |
|---|---|---|
| B1 强度单元的 `!environmentIntensityOverridden` 门拆掉（= 把「intensity 独立」退回整块覆盖） | `格②（B 的关键格）全局只写 environment.intensity ⟹ 来源取 sidecar、强度取全局`（intensity 那条红：变成 sidecar 的 0.75） | 红 ✓ 还原后 rc=0 |
| B2 来源早退 `if (cfg.environmentOverridden) return;` 改成恒假（允许「全局来源 + sidecar 强度」混合） | `格④ 全局写了来源、没写强度 ⟹ sidecar 的 environment **整块**不参与（含强度）`（hdr/dir/hdr_size/intensity 四条全红） | 红 ✓ 还原后 rc=0 |
| B3 `parseEnvironment` 的来源判据退回「表在场即覆盖」（拆掉排除 `sh_band_gain`） | `scene_config：environmentOverridden 分得清「没有块 / 只有 sh_band_gain / 有来源字段」`（②③两态 + ④ 表的 ov_int 行 + ⑤ 各红，共 4 处） | 红 ✓ 还原后 rc=0 |
| M2 删掉 `mergeLight` 里的 `lights[0] = cfg.light`（只改 `cfg.light`） | `全局没写 light/lights ⟹ sidecar 的 light 同步进 lights[0]（注册灯读的就是那格）`（四枚字段全红） | 红 ✓ 还原后 rc=0 |
| M4 键采集退回"只钻一层" | `🔴 未知键 lint 能看见 scene 的**两层**键（采集器多钻一层；只钻一层 = 本用例红）`（拼错键没被点名 + present 里没有两层名） | 红 ✓ 还原后 rc=0 |

第二轮还原后的整轮基线 = **1334 例 / 523499 断言**全绿（与变异前逐字相同，
`/tmp/opencode/mut_baseline_b.log`）；本轮改到的两份文件（`scene_sidecar_defaults.cppm` 两处、`scene_config_impl.cppm` 一处）`cmp` 与各自备份一致，`grep -rn MUTANT` 无残留。
其余判据（faces 恰 6 / `hdr_size` 2 的幂 / 类型错点名键 / 冲突点名两个 sidecar）的变异由主 agent
按 `rgl-test-discipline` 用不同形态复核。

### 6.5 门禁与工具侧读数（最终二进制，2026-11-21 11:13 这一轮）

| 项 | 命令 | 读数 | 落盘 |
|---|---|---|---|
| 五道门禁 | `just gates` | `ok build` / `ok test` / `ok tools-check` / `ok checks --strict` / `ok rtgi-gate-on` → `[gates] 全绿`（本轮中途 checks --strict 曾红一次：新文档写了 2 处隐喻用词被黑话棘轮点名，改写成白话后复绿） | `/tmp/opencode/gates_b_last.log`（最终一轮 11:13，下面所有出图与量具读数都用它的二进制）、`gates_b_final2.log`、`gates_b_final.log`、`gates_b.log`（11:0x 的三轮；中间有一轮 `checks --strict` 红过一次：新文档写了 2 处隐喻用词被黑话棘轮点名，改写成白话后复绿） |
| 严格检查各项 | `just checks --strict` | `.cppm` 0 警告 / 294；反引号指针对账 命中 66 = **基线 66**；对话黑话棘轮 基线存量 **733**（未涨）；工具侧 0 警告 / 256 TU；doc-check 0 警告；imgqa selftest 对账 断言 **1698**（grep / 剥注释 / 注释三路口径一致） | 同上（该轮 stdout 记在对话与 gates 日志） |
| 出厂锚 | `python3 tools/smoke.py shot --name scene_defaults_anchor --start-frame 64` | `649ede97e5f6d2f731214ac678658658871d3e2f150fecd83e9d7a9a2440881d`，与改动前基线 PNG `cmp` 逐字节相同 | `build/rgl/screenshots/scene_defaults_anchor.png`、`/tmp/opencode/anchor_before_scene_sink.png` |

## 7. 第二批（已移交，本节不再维护执行状态）

第二批 = 点光数组 `lights`、相机、`spin` / `entities`、以及第二个自带默认场景要用的
`scenes/` 层。触发条件已到（bistro 第二场景 = BistroInterior_Wine），清单、实测读数、裁决
与验收线全部搬进 **`docs/场景档_plan.md`**（2026-11-21 立）。

本节只留四条**当时的结论**，避免下一位读者把「尚未做」误读成「还没裁决」：

1. 点光数组 `lights` 是"场景里有哪些灯"，属场景构成，**不该**进 sidecar；归场景档。
2. 相机机位是**实例级**（换机位不改资产），归场景档；`camera.lua` 继续管速度/键位/光学。
3. `spin` / `entities` 同理归场景档；`spin_frame_angle` / `spin_axis` 保留全局可注入形态
   （`--set` 的键唯一性判据），搬迁时先想清楚量具链。
4. 按场景档裁决，不要在本文件或 sidecar 里加第二条优先级。

### 第一批的余项（与第二批无关，留在这里收尾）

5. **`docs/还债总账.md` 挂号**：债-161 那行记的"look 参数不进 sidecar"边界已随 §1 更新，
   本批落地的读数与验收由主 agent 复核后入账（本文不自立债号，避免与债-161 重复挂号）。
6. ~~**块级覆盖 × 工具只写一枚字段**~~ ⟹ **已按 B 方案解决**（2026-11-21 用户拍板：§0 B3 /
   §2 四格表 / §4 第 6 条的实测报错）。留一句归因，免得下位读者重推一遍：当时的形态 = 全局只插
   `environment.intensity` 也会连来源一起压掉，出厂 `rtgi.enabled = true` 下拒启动；选「拆两个
   覆盖单元」而不是「让仪器自带一份来源」，因为后者等于让量具决定场景长相。
   恢复后的读数 → §6.1 的「env-off 臂」两行。
7. ~~`qa/configs/rtgi_night/` 起不来~~ ⟹ **已补**（同批顺手做）：给 `qa/configs/rtgi_night/runtime.lua`
   显式写了 `rtgi.nrd_split_tail = false` 与 `rtgi.denoise.wet_spec_filter = false`（后者蕴含前者），
   该盒的 `restir` / `nrd_shape` 保持关、没翻别的开关。**归因**：这是**既有**不一致、与本批无关——
   那两枚键的交付默认 2026-11-19 才翻成 `true`，而这份 QA 配置是更早从 `configs/runtime.lua` 抄的
   副本、没跟着补键；失败发生在 `compileRenderGraph` 的门自检阶段（早于资产装载），与场景默认无关。
   现在这份配置直接跑通（读数 → §6.1）。
8. **同类形态还有一处，本批没动**（不在范围内，记一句免得再撞）：`imgqa` 的**合成** profile
   （`engine_profile.cpp` 从零写的那份，里面没有 `rtgi` 块）会吃到 `rtgiRestir = true` 的引擎默认，
   而合成 profile 里没有实时链 ⟹ 蕴含门拒启动。实测：`imgqa temporal-homography` 默认
   `--target edge` 采集第一臂就 255，报的正是那条蕴含判据（本批没碰 `runtime_config.cppm` 的默认，
   也没碰合成 profile 的生成）。要么给合成 profile 写一份 `rtgi` 块，要么让跑在它上面的探针场景显式关 `restir`
   ——属仪器侧的既有窟窿，且**不在任何门禁里**（`just gates` 不跑这类命令）。

## 8. 指针

- 规则本体 `rgl/base/scene_sidecar_defaults.cppm` · 类型与解析 `rgl/base/asset_profile_scene.cppm`
  · 装载器 `rgl/base/asset_profile.cppm` · 标志置位 `rgl/base/scene_config_impl.cppm`
  · 接线与时序 `rgl/app/main_assets.cppm::applySceneDefaultsFromSidecars`
  · 热重载重放 `rgl/app/main_wiring.cppm`（scene.lua 回调）
- 出厂值 `assets/bistro_exterior.rgl.lua`（`scene` 段）· 全局剩键 `configs/scene.lua`
- 上游裁决（原边界，本批放宽的那份）`docs/资产元数据_plan.md` §2 与 A1/A6
