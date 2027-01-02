# Multi Draw Indirect / 簇路径（现行状态、判据与挂起项）

> **本文是什么**：命令数轴（真 MDI）与簇化轴（meshlet 簇路径 + 远级 LOD）的唯一载体。
> **怎么读**：§0 = 现行状态（哪条路在跑、挂了什么、重启前先看什么）；§1–§8 = 事实与拍板；
> §9–§19 = 装配批次与交付索引——**每节只留仍被代码 / 判据引用的契约与结论**，
> 逐批过程（子 agent 汇报、变异清单、读数流水）→ `git:docs/mdi_plan.md` §10–§19。
> 代码事实一律实测；性能数字绑本机；`meshlet.enable` 已改名 `meshlet.assets`（本文旧名按此读）。
> task shader 剔除设计稿 → `docs/meshlet_task_cull_plan.md`。

## 0. 结论速览与拍板

**两条轴，别混着读**（§7.5）：**命令数轴**（A–E，收益 = 开发体感 + 结构简化，交付帧时间零）与
**簇化轴**（★0–★3，收益 = 交付帧时间与显存）。

| # | 拍板 | 内容 |
|---|---|---|
| P1 | **起手做阴影段** | 阴影段占全帧命令数 **68%**（§1.2 实测），depth-only、重排风险最低 |
| P2 | **先路径 A 后路径 B** | A = mesh-only shader 直接读 `SV_DrawIndex`；B = 加 task shader（groupCount 进 buffer + per-draw 剔除） |
| P3 | **DGC 的 `@8 PUSH_DATA` 保留不删** | NVIDIA 路靠它取 per-sequence objectIndex，删了就断（根因 §2.2，本线最容易读错的一条） |
| P4 | **LOD 纳入本计划** | 项目此前几何 LOD 为零；★1/★2/★3 从"可行性"升为计划内 |
| P5 | **允许破逐位红线** | 簇化改三角顺序 ⟹ 逐位相同在数学上不可得。**门关 = 逐位不变仍是硬护栏**；门开判据 = 闭式解 + 结构判据 + 统计阈值（债-86 已结案） |
| P6 | **测试面收敛 = CSM only** | 阴影只挑 CSM 一档做验收；PCSS / EVSSM / IZB 不在本轮验收面，但不得编译红 / 启动红；SSR 不作为判据 |
| P7 | **GI 路线不开** | 但 ★1 的簇化顺带满足 RT 资产需求；~~别再为"RT 要不要重转 bistro"重开调研~~ ⟹ ⚠ **P7 已被 `docs/rtgi_plan.md` 翻案并落地**（2026-11-02 获批），RTGI 现在就在用这份簇产物路径之外的资产 |

**必须先纠正的一句旧结论**（`device_generated_commands_research.md` §4.3 / `git:phase7_devlog.md`）：

> ~~`vkCmdDrawMeshTasksIndirectCountEXT` 不可行：该命令无 per-draw push data，mesh shader 拿不到
> per-draw DrawArgs~~

**作用域**：对 DGC 路依然成立（§2.2：DGC 展开成直接 draw，DrawIndex 恒 0，必须有 push），
**对 MDI 路已失效**——Phase 7b+ bindless 化之后 `DrawArgs` 只剩 `objectIndex` 4B，而它可以由
`DrawIndex` 从 buffer 取。**仍然要做的部分**：别据此冻结 DGC（两条路按 §3 的统一公式并存，同源）。

### 0.1 现行出厂档（2026-12-29 按 `configs/runtime.lua` 核对）

键与默认值的唯一真相源 = `kdx/base/config/runtime_config.cppm` 的 meshlet 块 + `configs/runtime.lua`；
下表只作导读，**改默认只改那两处**。

| 键 | 出厂 | 含义 |
|---|---|---|
| `meshlet.assets` | **true** | 资源门：簇条目烘不烘、4 段簇 buffer 与描述符槽在不在（★18-C 翻的） |
| `meshlet.mode` | **"off"** | 主 opaque 段选路：`off` / `overlay`（α 影子叠加）/ `"switch"`（β-1 原位取代）。🔴 **主段簇路径出厂不生效** |
| `meshlet.cull` | **false** | 逐簇视锥剔除（★1-a2-i），宿主 = `assets && mode == "switch"` ⟹ 现无消费者 |
| `meshlet.shadow_lod` | **7** | 阴影段簇路径选级 D（-1 = 关 / 0 = L0 阳性对照）。★18-C 曾定 5，N10 起 7（+ `shadow_proxy`） |
| `meshlet.shadow_lod_near` | **6** | 只作用于 c0 的近级 D（-1 = 继承远级） |
| `meshlet.shadow_lod_fallback` | **"deepest"** | D 超过该 prim 最深级时回落策略（它比 D 更主导成本） |
| `meshlet.shadow_proxy` | **true** | N10 P3 钉段表：给"只有 L0 还留着"的细附属结构补投影；没有它 D=7 配不上 |
| `meshlet.mdi_shadow` | **false** | 阴影段真 MDI（★M-0/M-1/M-3T）。能力在、挂起（§19.20） |
| `meshlet.mdi_shadow_direct` | **"auto"** | 债-140 上游绕行：命中 PCI 1002:1586 时把派发换成等价直派。🔴 **上游已修**（Mesa !46471）⟹ 重启时按 §0.3 ④ 退役 |

⟹ **一句话**：出厂在跑的 = 阴影段簇路径 + 远级 LOD + 钉段表；**主 opaque 段簇路径能力齐全但
出厂关**（`mode = "off"`）；真 MDI 阴影段能力齐全但出厂关。

### 0.2 "已交付" ≠ "出厂开着"

本线每一批都有三态，报账时必须点明是哪一态（§18.11 立的口径，后来踩过多次）：
**已交付**（代码/测试在）/ **出厂默认**（用户拍板翻的）/ **门关**（显式 `--set` 才到得及的对照态）。

- 出厂默认截图锚 = **`95edc8cc…`**（★18-C 翻默认后的态；锚随默认档变，**引用锚必须写明哪一态**）。
- 门关锚 = **`54e40665…`**，到达方式（三脚齐全，少第三脚 gate_lint 出声）：
  `--set meshlet.assets=false --set meshlet.shadow_lod=-1 --set meshlet.shadow_proxy=false`。
- **P5 没有被废掉**，被改掉的只是"门关 = 出厂态"这个前提：每批"门关逐位不变"的验收命令
  **必须显式带 `--set`**，写"出厂默认"就等于没跑这条判据。

### 0.3 挂起项与重启条件（2026-10-14 定案 → §19.20；2026-12-29 按债-140 结案更新）

🔴 **真正的冻结原因是债-140，不是那 0.35ms**：阴影段"真 MDI × mesh 取数链"在 **gfx1151（PCI 1002:1586）**
上**概率性 CP 挂起**，要 MODE2 全 GPU 复位（引擎外复现 **12/14**）。概率性挂死比 0.35ms 净亏严重一个量级
——净亏读数只是"这台机上不划算"，挂死是"这台机上不可用"。§19.18 的净亏读数**保留为事实**，但它从来不是
冻结理由。

**债-140 上游已修并结案**（2026-10-20 立，随上游修复合入而关闭）：根因 = ACO 的 overshoot 回归 + 26.2.x 的
`cac681c9` stale payload 叠加（越界本身不挂，两回归交点才挂）；Mesa #16670 已关闭，修复 MR !46471 已合入
Mesa main，**预期回移植 26.2.9 / 26.3.2**（以发行版为准）。同批另投的 #16671（**无 task** 的 mesh 读
`SV_DrawIndex` 帧 2 固定 VA fault 22/22）由 Mesa `48da0f3a` 修，**26.2.5 起净**——两案已在 26.2.5 上分家。

⟹ **重启门**（满足即可重开本线，不必再等别的）：

| # | 条件 | 判据 |
|---|---|---|
| ① | 出事机（8060S / gfx1151）装上**修复版 Mesa** | `vulkaninfo` 的 driverVersion 对应 26.2.9+ / 26.3.2+（或发行版回移植） |
| ② | 复跑当年挂死的那个工作负载 | 原复现 **12/14** ⟹ 要求 0/N 挂起（长时 soak，不只看一帧） |
| ③ | A3 主判据 | `mdi_shadow=true` vs 不给出，终图**逐位相同**（`95edc8cc…` 态） |
| ④ | 退役绕行 | 绿之后**删掉 `meshlet.mdi_shadow_direct` 的 1002:1586 命中**（或给它加驱动版本门）——它只按 PCI 判、不识版本，修复版上会等价但多余地开着 |
| ⑤ | 重评默认档 | `mdi_shadow` 该不该翻默认，按**这台机重测**的成本读数定（别引 §19.18 那组，那是挂起前的旧机读数） |

**本机那半 ✅ 已跑（2026-12-29）**：债-140 的毒化在 gfx1036 / ANV / NV 上都不复现 ⟹ ①–④ 必须回 8060S；
但 **NVIDIA 引擎级 A3 从未跑过**（债-81 剩下的一半，也是"`mdi_shadow` 该不该开"的唯一翻盘证据），而当年
挡住它的 256 线程超规墙已由 ★M-3T-b 拆除 ⟹ 在 5090 上跑通了：**A3 逐位相同**（三次独立进程同哈希
`7ff715b4…`）、`mdi.count=3 / rows=4299 / tasks=3338`（真走 MDI，`direct_emu=0`）、
**`vkcmd.count` 20879 → 10874（−47.9%）、`drawFrame` CPU 14.674 → 8.869（−39.6%）**，而
**GPU 侧仍净亏 +0.215ms（帧 +6.4%）** ⟹ **"默认档不翻"在 NV 上也成立**。读数 →
`docs/近期实测数据.md` §4。**剩的只有 STRIX 的 ①②③**（等修复版 Mesa），不是"整条线没验过"。

| 挂起项 | 重启条件（满足才重评） |
|---|---|
| **★M-3 模型段 MDI**（阶段 B） | 出现 **CPU-bound** 的场景（模型段命令收益只在 CPU 侧兑现）。~~用户口径「等想起来再说」~~ ⟹ **债-140 已解 ⟹ 这条的"想起来"现在随时可做** |
| **★M-4 GPU 写行表**（阶段 C） | 同上，且先有规模压力档读数（`casterInShadowVolume` 的 O(候选×级联) 逐帧扫描增长斜率）。没有这个数，它的定价仍是空的 |
| **★M-2 三机结案**（债-81 剩余半） | NV 引擎级 A3（现在可跑，见上）+ gfx1151 的 ①②③ |
| **★2 / ★3 相机侧 / 阴影侧 DAG cut** | ★2 必须与剔除耦合（§7.3 的 64% 负收益）；★3 前置 = §7.4 那条 group 级保守问题先破 |

**为什么"再切切 task"救不回来**（防"那就优化一下"的误读）：task 这一级要赚，必须
`它砍掉的 mesh 组发射数 × 每组发射成本 > 它插进来的依赖级 + 它自己的 ALU`。本宿主的剔除率
（CPU 早剔完，mesh 组一个不少）与 fan-out（3.03）同时在最坏端，实测 task 数砍 3.03× 只收回
0.15ms，**残余 0.35ms 与 task 数无关**（= amplification 依赖级本身）。

**"GPU 自己决定少发射 mesh 组"这个真需求的载体不是 task shader**：compute 写 indirect args 把
依赖留在命令流层面（`cull.comp.slang` 已在逐 candidate 覆盖 `meshCmd.x`，缺的只是顺序稳定的
压紧 = ★1-a2-ii）。task shader 在本项目的正确身份 = **绕 gfx1151 `DrawIndex` 毒化的临时代价**。

### 0.4 重启前须知：本文的框架已经过期的地方

用户 2026-12-29 的判断：这条线**只做了一半阴影**，而之后大量渲染特性进来了，重启时该收敛成
规范。下面四条是**已知会绊住重开**的，重启时先处理，别先信本文的旧表述：

1. **"渲染图没有 compute pass 概念 ⟹ 手插图外 dispatch"（§17.2）是 2026-10 的事实**。图内 compute
   已落地（现行姿势 → skill `kdx-render-feature`；历史路线 → `git:docs/渲染图重构_长程计划`）⟹ 重启前别照 §17.2 的手插形态再抄一遍。
2. **命令数轴的收益口径要重测**。§1.3 的定价（交付 GPU-bound 贴地板、省 CPU 换不到帧）是
   2026-10 的帧预算；之后 RTGI / ReSTIR / SSR / TAA / FSR / 点光阴影都进了帧，**编译期与 GPU
   时间的组成已变**，命令数轴的"零收益"结论必须重跑再引用。
3. **本文的分节是"计划 → 交付记录"的时序长成的**，不是按职责切的。收敛成规范时，值得的切法大概是
   「资产与产物契约 / 群集渲染路径状态机（mode × 宿主）/ 阴影簇路径与选级（含钉段）/ 判据与锚 /
   挂起与重启」，而 §10–§19 的编号只在**现行引用有效期内**保留（见下）。
4. **本文件的小节号是活引用面**：代码与 `tools/imgqa/data/judgments.lua` 里有 200+ 处
   `docs/mdi_plan.md §N`。压缩**保留了全部编号**；将来重命名 / 重排时，`just checks` 的判定 ⑦
   （`docs/mdi_plan.md §N` 必须指向现存编号标题）会把漏改的指针直接判红。

## 1. 现状事实基线（作用是别再重查一遍）

### 1.1 每 draw 的命令构成

`kdx/frame/renderer/vkrenderer_passrec.cppm` 的 `Renderer::drawOne`：

```
pushDataEXT(DrawArgs 4B = 仅 objectIndex) → bindShadersEXT → drawMeshTasksEXT(groupCount,1,1)
```

= **3 条 vkCmd / draw**。`kdx/base/debug/profiler.cppm` 的 `kCommandsPerDraw = 3` 就是这个常数
（旧名 `kCommandsPerMeshDraw`、旧路径 `kdx/render/`），改 MDI 必然牵动它（§5 第 4 条）。

`DrawArgs` 现状（`kdx/shaders/material.slang`）：**只剩 `uint objectIndex`**，其余全部住 scene data
per-object 表（`readObjectMvp` / `readObjectDraw`）。这是本线能成立的**前提**——push 里已经没有
"数据"，只剩一个"索引"，而索引可以从 DrawIndex 推出来。

### 1.2 规模（数字来源逐条标注，别当成同一批测量）

| 量 | 值 | 出处 |
|---|---|---|
| 全帧 draw（门关） | 6601 | 本机出厂档实测 2026-10-14（旧记 6942，早于 ★18 两批） |
| 全帧 vkCmd（门关） | 19994 | 同上（= 6601×3 + 固定段） |
| 阴影段 draw | **4517（68%）** | 实测（= `mdi.tasks`，见下表） |
| 模型段 draw | 1591 primitive | `docs/shader_object_组合成本与优化预留.md` §1 |
| 管线条目 / 句柄 | **479 / 958** | 启动日志 `shader_object baseline:` 行（口径权威 = 日志本身） |
| 模型条目去重数 | ~~312（2026-09-28 forward+picking 临时档）~~ | **deferred 下至今未重测**，逐段去重数没有读数口。别拿它当现行值 |
| 阴影条目去重数 | **1** | ★18-B1 把阴影簇条目塌成"全场景 1 条"（簇 buffer 全局单例）；≈30 是旧 shadow 管线的形态 |

**★M-3T-c 后实测取代**（2026-10-14，本机 STRIX_HALO，出厂档 + `--set diagnostics:profiler=16 --frames 20`）：

| 档 | `draw.count` | `vkcmd.count` | `mdi.count` | `mdi.rows` | `mdi.tasks` |
|---|---|---|---|---|---|
| 门关（`mdi_shadow=false`，出厂） | 6601 | **19994** | 0 | 0 | 0 |
| 门开（`mdi_shadow=true`） | 6674 | **6452** | 3 | 4590 | **4517** |

三条读法：

1. 阴影段 draw ≈ 4517 = `mdi.tasks`，**结构式**不是巧合：逐条形态对不可见候选直接 `continue`，
   ⟹ 逐条 draw 数 = 可见候选数 = Σ`gcX` = `mdi.tasks`。
2. `vkcmd.count` 19994 → 6452（−68%）= 命令数轴在阴影段的实际收益，与 §1.3「交付路径省不到帧时间」
   不矛盾（省的是 CPU 侧录制）。
3. 两档 `draw.count` 之差 73 恰等于 `mdi.rows − mdi.tasks` = 空行数 ⟹ `draw.count` 的"逻辑行"
   口径（§19.2 D5）与行表锚互相对上。

⚠ **MDI 一次调用只能有一份 shader state** ⟹ 收益上限 = **去重后的条目数**，不是 1：阴影段实测
= **3 条 MDI 调用**（每生效级联一条）；模型段 ≈ 312 条（对 1591 draw）**仍是推算**（★M 线只做了
阴影段宿主，§19.1）。

### 1.3 收益定价（诚实版：交付路径省不到帧时间）

| 口径 | 读数 | 含义 |
|---|---|---|
| 交付（VVL 关） | frame **10.66** vs gpu.frame **10.30**，cpu 真干 3.70 | **GPU-bound，已贴地板（差 0.36ms）** ⟹ 省 CPU 换不到帧时间 |
| 开发（VVL 开） | VVL = **0.73µs/条 vkCmd** ≈ 15.3ms，占 cpu.record 54% | 命令数 ↓10× ⟹ `default` 臂 15.25ms 逼近 10.7ms 地板 |

⟹ **本线的收益是"开发环境体感提速 + 结构性简化"，不是交付帧时间**。报账时别把 VVL 开销当交付收益
（`docs/cpu_perf_plan.md` §3.1 的教训正是这个）。⚠ 该预算表是 2026-10 的，重启前重测（§0.4 第 2 条）。

**真正的结构性收益 = 消掉"读回重放"这条路的同步等待**：现行 RADV 路要在录 opaque 段之前拿到可见位
⟹ 帧周期 = `cpu + gpu` 而非 `max`（债-30）。compute 剔除 + GPU 压紧 + MDI = CPU 全程不需要知道
可见性。边界：默认档 `cull_replay=cpu` 根本不提交 cull CB，债-30 在默认档已还掉；"背压不消失只搬家"
（帧首 fenceWait = GPU-bound 的合法背压）本线改变不了。

## 2. spec 硬依据（逐条锚点）

### 2.1 DrawIndex 在 task / mesh stage 可用

- `interfaces.adoc` **VUID-DrawIndex-04207**：DrawIndex 只准用于 `Vertex, MeshEXT, TaskEXT, MeshNV,
  TaskNV` ⟹ TaskEXT 与 MeshEXT 都在名单里。
- `interfaces.adoc`：**indirect** 命令下 "DrawIndex begins at zero and increments by one for each
  draw executed"。
- `interfaces.adoc`：task/mesh 同时存在时**只有第一个 active stage 拿得到真值，其它 stage 读到 poison**。
- `pipelines.adoc` **VUID-pStages-09631**：pipeline 同时含 task+mesh 时 **mesh** 的 entry point 不得
  声明 DrawIndex（task 可以）。
- `shaders.adoc` **VUID-vkCreateShadersEXT-pCreateInfos-09632**（shader object 形态的权威一条）：
  mesh 创建时**未设** `NO_TASK_SHADER_BIT_EXT` ⟹ mesh 不得声明 DrawIndex；反过来设了该 bit ⟹ 可以。

⟹ 两条互斥且都合法的路径：

| 路径 | mesh 创建 flags | 谁读 DrawIndex | 本项目现状 |
|---|---|---|---|
| **A**（P2 先做） | **保留** `NO_TASK_SHADER_BIT_EXT` | mesh 自己 | ✅ flag 已在设（`kdx/gfx/pipeline/shader.cppm`）⟹ 零 flags 改动 |
| **B**（已落地） | **去掉**该 bit | task（mesh 读 = poison） | ✅ ★M-3T-a/b/c：task 槽从 null 变实句柄（§19.16–§19.18） |

路径 A 顺带满足 `VUID-None-08695`（mesh 带 NO_TASK bit ⟹ task stage 不得绑实句柄）。

### 2.2 为什么 DGC 的 PUSH_DATA 不能删（P3 的根因）

`generatedcommands.adoc` 的参考展开：`DRAW_MESH_TASKS_EXT` → `vkCmdDrawMeshTasksEXT(...)` = **直接
draw，不是 Indirect**。配合 §2.1 那条"直接 draw 的 DrawIndex 恒为 0" ⟹ **DGC 每条 sequence 的
DrawIndex 都是 0，`@8` 那 4B PUSH_DATA 是它唯一的 per-sequence 数据源**。删掉 NVIDIA 路全瞎。

**这条是本线最容易读错的地方**：MDI 与 DGC 的"per-draw 数据从哪来"**机制不同**（MDI 靠 DrawIndex
递增，DGC 靠 push），必须用 §3 的统一公式让一份 shader 同时满足两边。

### 2.3 MDI 的命令面约束

- **VUID-drawCount-02718**：`multiDrawIndirect` feature 未启用 ⟹ drawCount 只能 0 或 1（现行已启用）。
- **VUID-drawCount-07088**：drawCount>1 时 `stride` 必为 4 的倍数且 ≥ `sizeof(VkDrawMeshTasksIndirectCommandEXT)`
  = 12B ⟹ 允许 16B / 24B 步长（§3 与 §19.2 的方案靠这一点）。
- **VUID-buffer-02709**：args buffer 必带 `INDIRECT_BUFFER` usage。
- **VUID-MeshEXT-07091**：绑定的 pipeline/shader 必须含 MeshEXT stage。
- `groupCountX = 0`：**没有**"必须 > 0"的 VU ⟹ 0 workgroup 在 spec 层合法（驱动是否干净归 §6 实测）。

### 2.4 本机限额与 feature 现状（实测）

`multiDrawIndirect = true`、`maxDrawIndirectCount = 4294967295`、`maxMeshWorkGroupCount = 65535 × 3`、
`maxMeshWorkGroupInvocations = 256`（STRIX）。`multiDrawIndirect` 已进 required 链。

🔴 **设备能力的唯一现读口** = `python3 tools/smoke.py smoke` 摘要里的 `设备规格` 行（本体 =
`kdx/gfx/vk/utils.cppm::logMeshTaskDeviceCaps`，选完设备**无条件**打）。**别手抄进文档**——这类数字
换机就漂（三机轮换 + `run-igpu/dgpu/intel`）。它第一次跑就给出过改变设计取向的结论：STRIX 的
`maxPreferredMeshWorkGroupInvocations` 只有 **128**（硬上限 256）⟹ 降 128 线程不只是迁就 NV。

## 3. 统一形态：`push.base + DrawIndex`（一份 shader 喂两条路）

本线的设计核心，也是 P3「双路同源」的**构造性**实现——不是纪律承诺，是公式本身让两边读到同一份数据。

**每帧一张 per-draw 参数表**，16B 行（阴影段 24B 行，§19.2 D1），**同时是 MDI 的 args buffer**：

```
行 i = [ groupCountX | 1 | 1 | objectIndex ]     ← 前 12B 恰是 VkDrawMeshTasksIndirectCommandEXT
          └── GPU 读（§2.3 VUID-07088 允许 stride=16）──┘└── shader 读 word[3] ──┘
```

**shader 侧取 objectIndex 的公式（两条路共用）**：

```hlsl
uint slot  = drawArgs.objectIndex + drawID;   // drawID：路径 A 在 mesh 读、路径 B 在 task 读后经 payload 传
uint objIdx = drawParamsBuffer.Load(slot * 16u + 12u);
```

| 路 | `drawArgs.objectIndex` 的含义 | `drawID` | 结果 |
|---|---|---|---|
| **MDI** | 本次调用的**桶基址**（该 pipeline 条目第一个 draw 的行号） | 0..drawCount−1 | 命中桶内第 drawID 行 |
| **DGC（NVIDIA）** | 本 sequence 的行号（逐 sequence push） | **恒 0**（§2.2） | 命中那一行，一个字节不用改 |
| CPU 逐 draw（现行/重放） | 本 draw 的行号 | 恒 0 | 同上 |

⟹ **DGC 序列布局（120B stride、@8 PUSH_DATA、@108 DRAW_MESH_TASKS）完全不动**；改的只是"push 那
4B 现在解释成行号"，尺寸不变 ⟹ NV 驱动那条"push 字节数 × 序列数挂死"的红线不受影响。

**桶基址为什么必须走 push**：一次 MDI 调用内 push 区是共享的，但"基址"在一次调用内本来就是常量
——变化的部分交给 DrawIndex。所以障碍不是"per-draw push 不存在"，而是"per-draw 里只有 drawID 那一项，
而 DrawIndex 免费给了它"。

## 4. 阶段划分

> 两条轴别混着排期（§7.5）：**命令数轴**（A/B/C/D/E，收益 = 开发体感 + 结构简化，交付帧时间零）与
> **簇化轴**（★0-★3，收益 = 交付帧时间与显存）。★1 不依赖 A/B/C，A/B/C 也不依赖 ★1。三条贯穿红线：
> ① **门关逐位不变**（P5）；② 门开判据 = 闭式解 + 结构判据 + 统计阈值；③ 验收只跑 **CSM**（P6）。

| 阶段 | 内容 | 状态 |
|---|---|---|
| **0 spike** | `tests/test_mdi_drawindex.cppm` 七条用例 + 三个探针 shader（§6） | ✅ 2026-10-10（前提全部坐实） |
| **★0 离线打包工具** | `tools/meshlet_pack/`：glb → 簇资产；`--verify` 自检；构建期产物不进 git；产物缺失 → 回落现行路径 | ✅ 2026-10-12 |
| **★1 簇路径 + 簇剔除** | 门 = "该资产有簇资产吗"；新 mesh shader 读簇描述；层级遍历 → 逐簇可见性；**选级恒 L0** | 🔶 主体已交付（★1-a0…a2-i + ★1-b）——🔴 **主段出厂 `mode="off"` 不生效**（§0.1） |
| **★2 DAG cut 选级（相机侧）** | 屏幕误差选级；🔴 **必须与剔除耦合** | 计划内（§7.3） |
| **★3 DAG cut 选级（阴影侧）** | 按图集纹素预算选级；**前置未解**（§7.4 group 级保守） | 计划内 |
| **A 阴影段** | 阴影走 §3 公式 | ✅ 已交付（★M-1b + ★M-3T-c）；🔴 **出厂关**（GPU 净亏 +0.35ms）；★M-3/★M-4 挂起（§0.3） |
| **B 模型段** | 牵 `material.slang` 的 DrawArgs 语义 + DGC `@8` 的解释（按 §3 不动布局） | 挂起（★M-3，§0.3） |
| **C 压紧上 GPU** | compute 剔除直写 args/params（atomic 紧凑），消掉 CPU 读回 | 挂起（★M-4） |
| **D task shader** | 路径 B：groupCount 也进 params、per-draw 剔除 | 🔶 阴影段宿主已交付（★M-3T-a/b/c） |
| **E 路线级** | mapping 换 `HEAP_WITH_INDIRECT_INDEX_ARRAY` | ✅ 定案走 INDIRECT_INDEX → `docs/shader_object_组合成本与优化预留.md` §1.0/§5 |

## 5. 风险与坑（逐条带出处）

1. ~~驱动是否真按 indirect 语义填 DrawIndex~~ **本机已结案**（§6.2）+ 三机机制级已验（§19.10–§19.12）。
   **仍欠**：NVIDIA 引擎级 A3 从未跑过 ⟹ 别读成"驱动无关"（债-81）。
2. **NVIDIA Xid 13 家族（阶段 D）**：mesh 不带 NO_TASK bit + task 绑 null → 驱动查空指针 → engine
   reset（`docs/nvidia_compatibility_report.md` §十 根因）。VVL 查不出的原因是 `taskShader` feature
   当年没启用；现在该位已启用 ⟹ 这条 VVL 会管，但仍须三平台实跑。
3. **对账契约要跟着改（阶段 C）**：`checkCullAlignment`（`kdx/frame/services/cull_driver_impl.cppm`）是
   **顺序**比对（candidate 序 = CPU opaque 段序）。GPU 压紧后顺序变 ⟹ 该自检得降级成多重集
   （`reportReconcile` 本来就是多重集）。
4. **`kCommandsPerDraw` 与 draw.count 口径**会变——CPU 账本靠它，改完不更新就是把"命令数下降"读成
   "draw 数下降"。
5. **重排的图像安全性**：阴影段 `shadowState` = `depthWrite` + `eLess`（`kdx/gfx/pipeline/state_kit.cppm`）
   ⟹ 只存最近深度，draw 顺序不改图集结果；IZB mask 是置位（单调）⟹ 也不改。**模型 opaque 段则不是
   纯 depth-only**（deferred 写 5 张 G-buffer），重排在深度恰好相等的片元上有先后歧义 ⟹ 阶段 B 必须
   实测 regress，别套用阴影段的推理。
6. **heap 绑定会被 `vkCmdBindDescriptorSets` 作废**（`docs/DESCRIPTOR_HEAP_SPEC.md` 坑 9，FSR 现例）
   ⟹ 每帧 FSR dispatch 之后必须重绑。
7. **§7 的百分比是离线几何模拟，不是引擎内实测**——它能定"量级与方向"，不能当验收判据。落地判据必须
   在引擎内重取（draws 计数 + gpu zone 逐 pass）。§7.4 的级联体积是"子视锥外接球"近似，比引擎真实
   光空间盒**小** ⟹ 那栏绝对值偏乐观（已被 §7.4 的引擎内复核取代）。
8. **簇化把债-86 从"将来可能"变成"必然"**：已结案（P5），载体 = `docs/还债总账.md`。

## 6. spike：`tests/test_mdi_drawindex.cppm`（`TEST_SUITE("gpu")`）

**为什么放这里**：项目体量已不允许从头手写 instance→device→heap 引导（`tests/test_device_primitives.cppm`
已记过一次改主意：自造裸引导 = 把引擎已经做对的结论重新赌一遍）。`tests/` 的 gpu 套件链全部四层库、
有真设备夹具、自带探针 SPV 目录（`tests/shaders/`）、且遵守"无设备 FAIL 不 SKIP"。

**探针设计（闭式解，不依赖基线图像）**：RT = 12 列 R32_UINT。args buffer **16B 行** =
`[groupCountX | 1 | 1 | tag]`，前 12B 恰是 `VkDrawMeshTasksIndirectCommandEXT`、word[3] 是只有探针
会读的载荷 ⟹ **一张 buffer 两个读者**，这正是 §3 手法本身。

### 6.1 七条用例（实跑形态）

| 用例 | 判据 | 角色 |
|---|---|---|
| `capability` | `multiDrawIndirect` 真进 required 链 + 限额 ≥ 12 | 前置 |
| `control_drawCount1` | 只第 0 列 = `tag_0`，其余保持哨兵 | **harness 阳性锚点** |
| `drawindex_increments` | 12 列逐一 = `tag_0..11` | **本线成败门** |
| `base_plus_drawindex` | `push.rowBase=6` + drawCount=6 ⟹ 只有列 6..11 有值 | §3 公式"均匀基址 + 递增"那一步 |
| `zero_groupcount_noop` | 行 5 的 x=0 ⟹ 列 5 保持哨兵，**且列 6..11 不错位** | 阶段 C 孔洞流前提 |
| `per_draw_groupcount` | 四行 x = 1/2/3/1 ⟹ 每 draw 只覆盖自己那 n 列 | 阶段 A 的"1591 种 groupCount" |
| `shader_object_variant` | 引擎绑定形态（shader object + `applyDynamicState` + NO_TASK flag）重跑门判据 | 补"测的不是引擎那条路" |

`stride12_vs_16` 对照用例**没实现**：换 stride 就没有 word[3] 可放载荷；而"GPU 逐行读自己的 x"被
`per_draw_groupcount` 与 `zero_groupcount_noop` 更强的形式覆盖住了。

### 6.2 实测结果（本机 RADV STRIX_HALO / Mesa 26.2.3，2026-10-10）

| 问题 | 答案 | 对本线的意义 |
|---|---|---|
| MDI 下 DrawIndex 是否逐 draw 递增 | **是** | §3 公式成立，阶段 A 前提坐实 |
| `groupCountX=0` 是否干净空转 | **是** | 0 workgroup 合法（§2.3） |
| 零计数 draw 会不会让 DrawIndex **跳号** | **不跳** | **孔洞流设计成立**，不必改紧凑流 + atomic 前缀和 |
| 16B stride 的 indirect buffer 能否被 shader 当 SSBO 同读 | **能** | 一张 buffer 两个读者 |
| 均匀 push 基址 + DrawIndex 相加 | **成立** | 一桶一次 MDI 调用的形态可用 |
| 每 draw 是否读自己那行的 groupCountX | **是** | 1591 draw 各自数量不同的现实形态可用 |
| shader object（引擎形态）下同样成立 | **是** | 不是只有管线形态能用 |

**未覆盖（别把这次的绿读成"整条引擎路径已验"）**：① **descriptor heap**（探针走经典 descriptor set +
`vkCmdPushConstants`，引擎走 heap + `vkCmdPushDataEXT`）；② 只有本机一个驱动。① 后来由 ★M-1 的
A3/A4 判据补上（heap + pushDataEXT + shader object + MDI 四者同时在场），② 归债-81。

### 6.3 变异验收（六条全部实测，不是声明）

`M1` 丢 `drawID` → 四条红、control 仍绿 ✅ · `M2` tag 偏移 `+12→+0` → control 立刻红 ✅ ·
`M3` 孔洞行 x 改回 1 → 只有孔洞用例红 ✅ · `M4` drawCount/stride 互换 → 三条红 ✅ ·
`M5`/`M6` workgroup 间无差异 / 挤同一列 → groupcount 用例红 ✅ · 回滚后 7/7 复绿 ✅

⚠ **`M4` 首版"测不出东西"暴露了一个真陷阱**：当时 `kCols == kRowBytes == 16`，而参数序写成
`(buffer, offset, stride, drawCount)`（真实签名 `..., drawCount, stride`），两个数相同 ⟹ 互换后
**假绿**。修法 = 参数序收进唯一具名入口 + `kCols` 改 12 让任何用例的两个数都不相等
（文件头有"别顺手凑回 16"的红线注释）。

**沉淀**：`TEST: tests/test_mdi_drawindex.cppm`（语义全成断言）·
`DOC:` 参数序假绿**判定不可机械化**（静态只能判"同一变量传给相邻两形参"，真出事是两个不同变量换位；
要判只能要求实参值两两不等 = 激励侧约束）。现在真在守它的是三件事：`vkCmdDrawMeshTasksIndirectEXT`
全项目只有一处调用（收在 `recordMeshTasksIndirectEXT`）、四个实参两两不等、设备侧自证回路 + A4 阳性对照。

## 7. bistro 簇化转换可行性（2026-10-11 实测）

### 7.1 家底与依赖裁决（别再重查一遍）

| 项 | 事实 |
|---|---|
| 库 | **meshoptimizer 1.3**（MIT，纯 C++，无 CUDA），vcpkg 有 port ⟹ 满足工具语言纪律 |
| 簇 LOD DAG | **`demo/clusterlod.h`（962 行，同仓 MIT）= BTO 式现成实现**（`clodBuild` / `clodBuildHierarchy`）；vcpkg port 不装 demo ⟹ vendored 进仓 |
| 消费侧参考 | `demo/nanite.cpp`：`boundsError`（0..1，乘屏幕高 = px）+ BVH cut 遍历（§7.3 的选级即抄它） |
| 出局项 | NVIDIA NVMT：CUDA-only，离线工具不能长这样 |
| 耗时 | 全场景（1591 prim / 2.83M 三角）纯簇化 **0.66s** / 含 12 级 DAG **2.8s**（本机 CPU 单线程） |

### 7.2 产物布局与数据面账

**布局** = 全局顶点池（源顶点 48B/顶点）+ 逐簇描述（包围体 + 材质/索引偏移）+ 簇内 8bit 三角索引 +
簇内顶点重映射表 + 簇 LOD DAG + 空间层级。下表 = `tools/meshlet_pack/` 对 `assets/bistro_exterior.glb`
的实测（配置钉死 `clodDefaultConfig(128)` 全默认）：

| 量 | 实测（工具口径） |
|---|---|
| L0 簇 | **27,487**，平均 **103.0 三角/簇**，中位填充率 **94.5%** |
| L0 簇包围球半径 | p50 **0.38m** / p90 1.52m / p99 7.92m / max 32.11m |
| DAG | **12 级**、**61,518** 簇、**7,596** group、层级 **8,699** 节点 |
| 各级三角（精确） | 2,832,120 / 1,402,098 / 690,188 / 334,293 / 162,928 / 77,556 / 35,693 / 13,935 / 6,059 / 2,432 / 389 / 60 |
| **L0 无损** | L0 三角多重集 = 输入多重集，**2,832,120 逐位一致** |
| **LOD 不增顶点** | 简化只在原顶点集上产索引表 ⟹ 全部 12 级共用一份顶点池（2,883,709 顶点） |
| 数据面合计 | 顶点池 138.4 + L0 索引 8.5 + L0 重映射 11.9 + 其余级索引 8.2 + 其余级重映射 14.3 = **181.3MB**，vs 现行去索引 **407.8MB** = **2.25×** |
| UV 手性 | **逐三角 82.00% 为负**（2,322,319 / 2,832,120）。🔴 顶点池存的是 `tangent.w = +1` 占位 ⟹ mesh shader **必须逐三角重算手性**，否则 82% 的面法线翻错 |

#### 7.2.1 🔴 簇 DAG 对构建浮点标志敏感（实测，影响测试怎么写）

同一份源、同一份 `clusterlod.h`、同一份钉死配置，**只改 meshoptimizer 自身的构建标志**：
全 `-O2` = 61,547 簇 / 7,598 group；**工具的组合**（调用方 `-O2` + vcpkg 库 `-march=native`）=
61,518 / 7,596；全 `-O2 -march=native` = 61,604 / 7,601。

- **L0 完全稳定**；**depth1 起每级都有抖动**，量级 ≤0.35%（根因 = 深层 simplify 的误差比较出现 ULP
  级平局）。
- **对测试的直接后果**：任何"总簇数 / 各级三角数 == 常数"的断言**必须带容差**；只有 **L0 不变量**
  可以写死。判据噪声必须远小于要检测的信号（噪声 0.35%）。
- 产物**构建期生成、不进 git** ⟹ 跨机不逐位不构成问题；将来若提交进 LFS，再回来钉 port 构建标志。

⚠ **限制地板的资产事实**：bistro 源网格 **2,883,709 顶点 / 2,832,120 三角 = 1.02 顶点/三角**
（摄影测量 + UV 缝拆分）。⟹ "再按位置焊接顶点还能省"**不成立**，138.4MB 就是地板，2.25× 全部来自
"停止去索引"。

### 7.3 运行时定价：几何与带宽（离线几何模拟）

机位 = `configs/camera.lua` 现值；保守包围体测试（primitive 用 AABB，簇/DAG 用包围球）。⚠ 各行聚类
口径不同源（现行去索引布局 / `buildMeshlets` 26,316 簇 / `clodBuild` 27,487 簇），**别当成同一次聚类**。

| 提交几何 | 占全场景三角 | 绝对量 |
|---|---|---|
| 现行：primitive 粒度剔除、无 LOD | **42.6%**（748/1591 primitive） | 1.21 M |
| 簇粒度剔除（无 LOD，`buildMeshlets` 26,316 簇） | **1.30%**（327 簇） | 36.9 K |
| 同上，**工具 L0 27,487 + 引擎 CPU 参考剔除器**（独立第二实现） | **1.08%**（290 簇） | 30.7 K |
| 簇 + DAG cut @1px（逐簇球测试） | **2.14%**（589 簇） | 60.7 K |

- **33× 提交几何下降**（42.6% → 1.30%）。两条独立实现（1.30% vs 1.08%）互证。
- 🔴 **推翻旧结论"LOD 在这个机位是免费的"**：DAG cut @1px 比纯 L0 剔除**多提交 64% 三角**。机制 =
  粗级簇的包围球大 ⟹ 保守视锥测试通过率上升，省下的三角被多留下的簇吃回去。⟹ **★2 的选级必须与
  剔除耦合**（先剔后选级，或选级时用细级簇的紧包围体）。
- **带宽账**：现行每三角取 3 顶点 × 48B = **144B**；簇布局 **50.7B/三角**（2.8×）⟹ 与 33× 相乘
  ≈ **70× 顶点流量下降**。
- **帧不绑像素绑几何**（`scale-half` 臂像素 ÷4 只让 gpu.frame −11%）⟹ **本线第一次有交付帧时间可谈**。

### 7.4 阴影段定价（阴影 = GPU 6.28ms = 帧 61%）

- ~~**簇粒度剔除对阴影段 = 3.2× 几何下降**~~ 🔴 **已被引擎内实测推翻（2026-10-12）**：那个比值是
  模型盒偏小造出来的。实测（默认机位，逐级联投影体数 + 包围球被级联盒子**严格包含**的占比）：

  | 级联 | 投影体数 | 球被严格包含 | 占比 | GPU (ms) |
  |---|---|---|---|---|
  | c0 | 341 | 255 | 74.8% | 0.832 |
  | c1 | **1591**（= 全部候选） | 1567 | **98.5%** | 1.959 |
  | c2 | 1571 | 1545 | **98.3%** | 1.901 |
  | c3 | 1524 | 1486 | **97.5%** | 1.591 |

  **包含性论证（不是跑分）**：投影体包围球被级联盒子严格包住 ⟹ 其全部簇必在盒内 ⟹ 簇粒度对它一个
  都剔不掉。按 GPU 时间加权、假设边界投影体几何能被全部删掉（骗人的上界）：
  `0.832×25.2% + 1.959×1.5% + 1.901×1.7% + 1.591×2.5% ≈ 0.31ms = 阴影的 5%`。
  ⟹ **阴影段的回报不在"剔更多几何"，在"少画几遍"（债-82 时序摊销）与"换粗级几何"（LOD）**。
  根因：`casterInShadowVolume`（`kdx/base/model/scene_context.cppm`）是光空间 box 测试且做得没问题，远级联
  盒子本来就罩住大半个场景 ⟹ c1 一个不剔是**物理正确**的。
- **未拿到的收益（负知识，带三件套）**：按图集纹素预算做 **group 级** DAG cut 实测**退化到 L0**。
  根因 = 选级在 group（~16 簇）粒度、group 误差取分区内**最大值**，而簇误差是长尾分布（depth4 p50
  2.4cm / **p90 18cm** / max 1.6m）。**作用域**：只否"拿现成 group 级 cut 直接换远级联 LOD 收益"，
  **不否 LOD 本身**——uniform 整级上界 = depth4 5.8% / depth7 0.5%。**仍然要做**：查米级误差离群簇
  （`nanite.cpp` 有 "stuck clusters" 可抄）、试小 `partition_size`、逐簇（而非逐 group）选级。
  **什么实验推翻本条**：上述任一改动后按纹素预算重跑，落到 uniform 上界附近 ⟹ 本条作废。

### 7.5 谁阻塞谁（正面回答"bistro 不是 meshlet 严重吗 / 要不要重转"）

| 轴 | bistro 非簇布局阻塞吗 | 硬依据 |
|---|---|---|
| **命令数轴** | **完全不阻塞** | 最大 primitive 82,015 三角 → `groupCount` 8,202 ≪ 65,335；1591 个 primitive 全在限额内；行/孔洞/DrawIndex 语义已由 §6 放行 |
| **簇化轴** | **这才是阻塞**，而它是唯一能改交付帧时间的轴 | §7.3/§7.4 的量级全部以"簇 = 可剔除/可选级的几何单元"为前提 |

**一句裁决**：**没有簇，MDI 只是 vkCmd 变少；有了簇，MDI 才第一次有资格改交付帧时间。**

**要不要重转 bistro**：要，但**正确单位不是"这个资产"而是"这条管线"**——转换是 2.8 秒的事，
所以形态 = 通用离线工具 + 新资产格式。且它可以**与旧路径并存、门切换**。

**附带红利（推断，未实测）**：单一全局顶点池会消掉条目的"30 个 16MB 顶点块"那一维 ⟹ 条目数下降、
启动创建同降。**标推断**：条目数由 binding mapping 的实际组合决定。

### 7.6 纠正一条台账论据（推翻即改，不留双层）

台账"上 task shader ⟹ 立刻补足 LOD"那条，论据写的是"每 group = 连续 10 个三角形 ⟹ 连续三角形
**无空间邻接性** ⟹ per-cluster 剔除几乎剔不掉"。**实测为假。**

- **口径**（2026-10-12 重测钉死）：逐 primitive 量「primitive 包围盒对角线 ÷ 连续 10 三角包围盒对角线
  的中位数」，取按三角数排序的 top12。**实测 19-254×，中位 38×**（体积比口径是另一个数，别混）。
  12 个里有 1 个只 2× ⟹ 相干性是**统计性质不是逐 primitive 保证**。
- 🔴 **旧写的"比 1024³ Morton 排序后的同级还紧 3-10×"作废**：重测**源序 ≈ Morton 序**（中位 1.00×）
  ⟹ 相干性是真的，但不是源序独有的恩赐，这反而**加强**对原论据的推翻。
- **作用域**：只对 bistro 成立（摄影测量）；手工/程序化几何不保证。**仍然成立的部分**：缺的仍是
  "逐单元包围体 + 低于 primitive 的剔除粒度"，而这两样在有簇索引格式之后才划算。
- **什么实验推翻本纠正**：对 kyoto / cottage 跑同一测量若不相干，则把作用域收窄到 bistro。

### 7.7 风险（按会不会翻车排序）

1. **属性感知简化未测**（头号画质风险）：本轮只喂位置。不配 `attribute_protect_mask` 保护 UV 缝，
   简化会跨缝滑顶点 ⟹ 着色撕裂。API 有，要一次真 A/B 才能立项。
2. **债-86 正面撞上**：簇化改顶点聚类与光栅顺序 ⟹ 截图不可能逐位相同（已结案，P5）。
3. **MASK 抠花 / 植被 / doubleSided**：需逐材质配置（`simplify_dilate_borders` 文档明写"foliage
   最有用"）；61 个 doubleSided primitive 现在靠"不接管"绕开（§16.2）。
4. **group 级选级保守 + 簇误差长尾**（§7.4）。
5. **运行时才是工作量主体**：GPU 层级遍历 + DAG cut + 压紧 + 新 mesh shader + 新资产格式 + importer。
   **离线工具是简单的那 10%。**

### 7.8 拍板结果（2026-10-12）与剩余待拍板

| # | 待拍板 | 结果 |
|---|---|---|
| 1 | 先做哪条轴 | **簇化轴**；命令数轴 A-E **挂起不删** |
| 2 | 工具落库位置/形态 | `tools/meshlet_pack/`（C++ + vcpkg），**必须进 `just build-tools`**（不进就编译红没人发现）；`clusterlod.h` vendored 进 `third_party/meshoptimizer/` + PATCHES.md |
| 3 | 资产格式与门形态 | 门 = **逐资产**"有没有簇产物"；产物构建期生成、不进 git（缓存键 = 源 glb SHA1 + 工具版本）；🔴 **引擎不链 meshoptimizer**；产物缺失 → **回落现行路径** |
| 4 | 债-86 判据分区 | **已结案**（P5） |
| 5 | 逐级联真实投影体数 | 已测（§7.4 表） |

**剩余待拍板（不阻塞）**：① 属性感知简化的画质验收口径（★2 前置）；② MASK / 植被 / doubleSided 的
逐材质配置表。

## 8. 明确不做

- **不给带历史时域档立位比闸门**（skill `kdx-verify`：TAA/FSR-temporal 不逐位确定）——A/B 的 regress
  只在 `aa=off` 档做。
- **不把 VVL 关掉当基线报**（`docs/cpu_perf_plan.md` §6）。
- **不在阶段 A 顺手做 E**（push-index mapping）：那是条目数的根因，但会把 per-draw 解析成本带回来，
  与"交付 GPU-bound、CPU 有余量"的现状反方向，须独立拍板（后由 E 行定案走 INDIRECT_INDEX）。

## 9. 实施编排（2026-10-12 开工，簇化轴）

**串行推进、一步一验收**：一次只派一个子 agent，主 agent **亲验产物本体**（生成物数字自己复核，
不采信汇报）。每批一次 commit。**"判据"列是入账的唯一标准**——判据不绿就不进下一步。
逐批交付记录 → §10.5（簇化轴）/ §18.8–§18.11（阴影 LOD）/ §19.x（命令数轴），全文 → git 历史。

| 批次 | 内容 | 状态 |
|---|---|---|
| **★0-a 打包器** | `tools/meshlet_pack/` + vendored `clusterlod.h` + CMake 与 `just build-tools` 接入 | ✅ 2026-10-12。引擎链接面零 meshoptimizer（`nm` 验）；四条自检 = L0 三角多重集 / 8bit 索引可解 / 逐簇包围体 / **DAG 结构不变量**（只保 L0 时"最深级整段不产出"会是绿的 ⟹ 结构断言必须单列） |
| **★0-b1 读取侧** | `kdx/base/assets/meshlet_asset.cppm`（kdxbase，纯 CPU）+ 24 用例 | ✅。**写侧段间 16B 对齐填充 ⟹ 判据必须是 `Σ ≤ 段字节 < Σ + 16`**（写死严格相等第一次加载就炸） |
| **★0-b2 构建期接入** | `cmake/KdxMeshlets.cmake` + 装配层加载 | ✅。门开真加载 184MB 产物 = 与门关**同一哈希** ⟹ 加载路径惰性 |
| **★0.5-a CPU 参考剔除器** | `kdx/base/assets/meshlet_cull.cppm`（线性扫描，故意与 GPU 层级遍历算法不同） | ✅。统计锚：真产物 1.08% vs spike 1.30%（两条独立实现互证） |
| **★0.5-b 图像侧仪器** | imgqa `diffblock`（形态判据）+ 共面双臂判据 | ✅。b2 当场抓出 packer 切线 bug（§15） |
| **★1-a0…a2-i** | 簇 buffer 上传 → `ObjectClusterRange` → 新 mesh shader → 逐簇剔除 | ✅（§10.5 逐行状态）。🔴 **主段出厂 `mode="off"`** |
| **★1-b 阴影段接入** | 阴影走簇路径（只 CSM 档，P6） | ✅（§18.8/§18.9）。🔴 **出厂开**（★18-C 翻默认） |
| **★2 相机侧选级** | 屏幕误差 DAG cut，🔴 必须与剔除耦合 | 计划内 |
| **★3 阴影侧选级** | 按图集纹素预算选级 | 计划内，前置未解（§7.4） |

## 10. ★1-a 设计定案（2026-10-12 主 agent 拍板，实现前照做）

### 10.1 per-draw 的"我这个 primitive 的簇区间从哪来"

产物里簇是**全局一张表**，而 ★1-a1 沿用逐 primitive 提交。三个候选：`ObjectDraw` 加字段（改所有 shader
热路径整读的结构，门关逐位只靠"没人读"保证 = 弱）；**新增独立表 `ObjectClusterRange`（构造性成立）**；
push constant 加 `clusterBase`（把 per-draw CPU 成本带回来）。**采用独立表**。

🔴 **产物结构不变量**（真产物实测，★1-a1 直接依赖，别再重推）：

| 量 | 实测 | 含义 |
|---|---|---|
| group 表按 prim 的分段数 | **1591 = primCount** | 每个 prim 的 group 是连续区间 |
| 每 prim 的簇区间被拆成多段的 prim 数 | **0 / 1591** | ⟹ 全部簇 = 单一 `[base, count)` |
| 按 prim 序拼出的区间是否铺满 `[0, 61518)` | **是，0 重叠 0 空洞** | ⟹ 表就是"按 prim 序的连续分块" |
| 每 prim 的 **L0 簇**是否其区间**前缀** | **1591 / 1591** | 🔴 恒 L0 档只要 `(base, l0Count)`；**全局 L0 不是 `[0,27487)` 前缀**，别拿全局前缀偷懒 |

- 区间由引擎加载时扫一遍算出（61,518 簇 / 7,596 group，一次线性扫）；**不抬 `kFormatVersion`、
  不改工具**。上表四条**同时是扫描的断言**：任一不成立 = 工具漂了，加载期报错回落（不砖引擎）。
- 表布局 `ObjectClusterRange{ base, count, l0Count, _reserved }` stride 16（`count` 给全级档、
  `l0Count` 给恒 L0 档、补齐位后来转正为 `cullBase`，见 §17.2）。写入走 `scene_data` 生成路径（`just reflect`）。

### 10.2 管线条目与绑定

- 现行条目按 **(顶点块, 纹理集)** 键控。簇路径**只有一份顶点池** ⟹ 条目退化成按纹理集键控，
  **不要**给每个簇再开条目。
- 4 个簇 buffer（顶点池 / 簇表 / Tris / Remap）是**全局单例** ⟹ 放**固定 binding 下标**（binding 17-20，
  可见标志 21，MDI 行表 34），**不进** per-entry 描述符，避免条目数再涨。
- 新 mesh shader 只多读这几样 + 现有 `ObjectDraw`/材质绑定；MVP 仍从 scene data 读。

### 10.3 🔴 两条硬前置（漏一条 = 图像静默错，不是编译错）

1. **`tangent.w` 必须逐三角重算**：产物顶点池存的是 `w = +1` 占位，而 bistro **逐三角 82.00% 为负**，
   `normalmap.slang` 消费 `worldT.w`（`B = cross(N,T) * w`）⟹ 不重算 = 82% 的面法线翻错。公式与 loader
   同式（`uvTriangleHandedness`），mesh shader 里每三角 ~10 FLOP。**别存逐顶点 w**：共享池里一个顶点
   被多三角引用，逐顶点存是**近似**（§12.2 量化过）。
2. **`triCount ≤ 128` 的 8bit 契约**在 shader 侧要有断言形态（`numthreads` / `out indices` 上限与产物
   契约对账），否则越界产物会静默画错（读取侧已拦，shader 侧是第二道）。

### 10.4 剔除接法（★1-a2，先定形态再写码）

- **★1-a2 采用"逐 primitive 分段压紧"**（最终落地形态是标志位早退，§17.2）：可见簇按 primitive 分段，
  材质绑定与提交结构不变，改动面最小。
- **单 draw + bindless 材质**（6942 draw → 1）是真正的奖品，但它要 bindless 材质表 + 逐簇材质解析 ⟹
  **归 ★1-b/★3 之后**，那正是命令数轴与本轴合流处——别在 ★1-a2 顺手做。
- 对账伙伴 = ★0.5-a 的 `cullClustersLinear`（线性扫描，与 GPU 层级遍历算法不同）。GPU 侧另加诊断：
  逐帧比对两个可见集，不一致**告警不中断**。
- 🔴 **★2 的选级必须与剔除耦合**（§7.3：不耦合时 @1px 反而多提交 64% 三角）。

### 10.5 批次切法（把 ★1-a 再切细，每步都能单独验收）

> 🔴 **"已交付"和"出厂开着"是两件事**：键与默认值的唯一真相源 = `kdx/base/config/runtime_config.cppm` 的
> meshlet 块；现行出厂档 → §0.1。

| 步 | 内容 | 状态 / 出厂 |
|---|---|---|
| ★1-a0 | 4 个簇 buffer 上传 GPU（`kdx/gfx/resources/meshlet_geometry.cppm`） | ✅。判据含"设备侧回读校验和"（合成小产物，无设备必须 FAIL 不 SKIP） |
| ★1-a1i | scene data 新增 `ObjectClusterRange` 尾区 + 逐 prim 区间扫描（四条不变量当探测器） | ✅。门开日志三数 = 1591/61518/27487 |
| ★1-a1ii | 新 mesh shader + 条目 + 逐 prim 提交 → 最终形态 = **原位取代**（§16），逐三角手性精确（§12/§13 逼出来的） | ✅。判据面 = §11 全套；交付 GPU −4.6%（§16.1）。🔴 出厂 `mode="off"` |
| ★1-a2 | **i** = 逐簇视锥剔除（compute + 标志位早退，§17.2）；**ii** = 压紧 + GPU 写 groupCount（§17.3 挂号） | i ✅ 2026-10-13（§17.4）；ii 未做。🔴 出厂 `cull=false`，宿主 = `assets && mode=="switch"` |
| ★1-b | 阴影段走簇路径 = ★18-B1（全场景 1 条目）+ ★18-B2（接线）+ 选级 D | ✅（§18.8/§18.9）。🔴 **出厂开**：`shadow_lod=7` + `shadow_lod_near=6` + `shadow_proxy=true` |

## 11. ★1-a1ii 验收判据定案（2026-10-12 主 agent 拍板）

★1-a1ii 是 P5 放行破逐位后**第一个要判"差异可不可接受"的批次**。这一节把判据做成机制，不留"主 agent
看一眼觉得没问题"的环节。

### 11.1 先立一条被忽略的事实：G-buffer 各通道的**精确性不同**

| 源 | RT 格式 | 落盘处理 | 精确性 | 能当什么判据 |
|---|---|---|---|---|
| `gbuffer_albedo`(0) | `rgba8_srgb` | 原样 memcpy | 🔴 逐字节精确 | **零阈值逐字节对拍** |
| `gbuffer_metalrough`(3) | `rgba8_unorm` | 线性 clamp | 🔴 逐字节精确 | **零阈值逐字节对拍** |
| `object_id` 附件 | `r32_uint` | raw id 无损进 RGB24 | 🔴 整数无损 | ⚠ 要 `diagnostics.picking=true`，而那条门**会在编译期追加 pass**（改渲染图）⟹ 拍出来不是交付档。给的是**归属**不是**检出** |
| `gbuffer_normal`(1) | `rg16_snorm` | oct → 8bit | ⚠ 8bit 有损 | 只能做**形态**判据（§11.2） |
| `gbuffer_position`(2) | `rgba32_sfloat` | 世界坐标 clamp 显示 | ❌ 不可比对 | 弃用 |
| 最终截图 | swapchain sRGB | — | 8bit | 用户视角，形态判据 |

**两条直接结论**：① **"整块错"根本不需要判**——少画一个簇 / 材质接错在 albedo / metalrough 上是
**精确不等**，`sha256sum gbuffer_0_A.png gbuffer_0_B.png` 就是判据本身。② **"边缘差异可接受"只在
两条有损通道上成立**（normal 与最终图像）⟹ 需要一条形态判据（§11.2）。

### 11.2 形态判据：腐蚀测"有没有内部"（imgqa `diffblock`）

用户口径「UV 缝边缘有差异我能接受，整块不行」翻译成几何语言 = **差异集是否处处薄**；薄 = 没有内部 =
腐蚀后消失。

```
M = { p | |luma(A) − luma(B)| ≥ τ }      τ 默认 = 1 个 sRGB 量化步长（并报 τ=0 的计数）
U = area( erode( M, 圆盘半径 r ) )       默认 r = 2
判据：U == 0                             ⟺ 差异处处厚度 ≤ 2r 像素
```

- **为什么是腐蚀而不是"到边缘的距离"**：腐蚀**自洽**（只吃两张图，不需要 G-buffer 边缘图当第二判据源，
  也就没有"边缘图自己算错了怎么办"的回归），且 `r` 的语义直接可读——"差异必须处处不超过 4 像素厚"
  就是用户那句话的形式化。
- **必须同时输出**（让阈值看得见）：① 厚度分布 p50/p90/p99/max；② `U(r)` 随 `r = 0,1,2,4` 的曲线
  （`r=4` 才归零 ⟹ 判据被稀释）；③ 每个连通域的 `area / bbox / 厚度`，按面积降序前 K 个。
- **阳性锚点（`imgqa selftest`，缺任一条本算子不许入账）**：(a) 沿边缘 1px 线 → PASS；(b) 平坦区
  20×20 实心块 → FAIL 且报 bbox；(c) 3px 粗线 → `r=1` FAIL / `r=2` PASS（钉住"`r` 是半径不是直径"）；
  (d) 对角 1px 阶梯线 → PASS（8-连通/结构元经典坑）；(e) **整幅平移 1px → FAIL**（"整块错"最真实
  形态之一）。
- **解释（不是判据）**：通过形态判据后，才用 G-buffer 边缘图给薄差异**归类**（深度边 = 轮廓、法线边 =
  缝/折边、材质边 = 材质边界）。归类只写进报告，不参与 PASS/FAIL。

### 11.3 混淆项隔离：几何段判据天然不带阴影

★1-a1ii 只改几何段（G-buffer 的产出），阴影在光照段 ⟹ **G-buffer 对拍天然无阴影混淆**。最终图像那一路
跑**两档**：`shadow.mode="csm"`（P6 验收档）与**阴影关**各一次。两档都 PASS ⟹ 差异与阴影无关；只有
csm 档 FAIL ⟹ 差异在阴影路径，**本批不修**（阴影走簇路径是 ★1-b 的事），但必须落一条账——**不许**用
"历史问题"当免检理由。

### 11.4 判据清单（★1-a1ii 交付必须逐条给证据）

| # | 判据 | 阈值 | 抓什么 |
|---|---|---|---|
| A1 | 门关截图 = 基线锚 `54e40665…` | 逐字节 | 旧路径一行没动 |
| A2 | 门开 `gbuffer_albedo`(0) / `metalrough`(3) 与门关**逐字节相同** | **零** | 少画簇、材质接错、UV 缝顶点位置错 |
| A3 | 门开 `gbuffer_normal` 过 `diffblock`（r=2） | U=0 | 法线/切线（含 `tangent.w` 手性）整块错 |
| A4 | 门开最终截图（csm 档 + 阴影关档）过 `diffblock`（r=2） | U=0 | 用户视角的整块错 |
| A5 | 提交三角数落到 §7.3 的 1.08-1.30% 量级（恒 L0 档改看簇数/顶点数口径） | 量级 | 路径真在走簇，不是偷偷回落 |
| A6 | `just test` / `test-all` / `checks` 全绿 | — | 常规 |

🔴 **A2 是本批的主判据**：零阈值、无解释空间，覆盖"整块错"的全部形态。A3/A4 只处理有损通道上的薄差异。

⚠ **A3/A4 的已知盲区（`diffblock` 自己写在判据契约里）**：自然图像**整体平移 1px** 只产生 1-2px 薄带
⟹ 形态判据**放行**。所以"几何整体错位"只能由 A2 抓，不许拿 `diffblock` 单独当平移闸（合成棋盘靶才会红，
那条锚点钉的是仪器不是自然图）。

### 11.5 挂号（★1-a1ii 之前不必做，但别忘）

- **`imgqa selftest` 的断言条数护栏只是文档约定，没有机器执行**（`selftest.h` 那条计数被改漂过一次，
  两个人数出三个数）。🔴 **已记债 = 总账 债-123**。做的时候**别选"运行期计数 vs 写死常量"那条看着
  最省的设计**：运行期计数会把循环内断言按执行次数计，循环上界随数据变时护栏会在合法改动下变红——
  静态调用点口径虽然土，但它**与激励无关**。
- **报告面要有自己的判据**：判据 U 对了不代表报告对（分位数统计域漂成全图、连通域排序翻转，都不动 U，
  **全绿而把人引到错的框上**）。已补 `testDiffBlockReportSurface`。推广：**任何"给人看的定位输出"
  都当作判据面对待**。

## 12. ★1-a1ii-α 落地与 tangent.w 的接口上限（2026-10-12）

### 12.1 α 的形态选择：影子叠加，把验收留在零阈值

α **不替换**旧路径，而是在同一几何 pass 的 opaque 段之后、用**同一 objectIndex**把 L0 簇再画一遍 ⟹
同一几何画两遍，像素必须一位不变，"差异多大算可接受"这道判断题本批不需要。

🔴 但叠加自带一个假绿：**绕序/剔除错 ⟹ 第二遍一个像素都不画 ⟹ 图像同样"逐字节不变"**。所以阳性对照
（`meshlet.instrument="offset"`：clip.z 拉向相机 + 翻法线）与位比判据**同等重要，缺一即不成立**。

实测：A1 两臂 = 基线锚 `54e40665…`；阳性对照与门开非 debug 臂差 **34.27%** 屏 ⟹ 真在画；A2
`gbuffer_albedo`/`metalrough` 两臂逐字节相同。

### 12.2 🔴 逐顶点接口装不下逐三角量——近似被量化，β 前必须换 per-primitive

§10.3 的"逐三角重算 `tangent.w`"**必要但不充分**：mesh shader 的**顶点**输出接口决定了共享顶点只能带
一个 `w`。误差面由 `tools/meshlet_w_mixed.py` 精确量出（三条自检锚：L0 三角和 == `l0TriangleCount`、
负手性 == 2,322,319/2,832,120、float32 忠实性；**锚点已变异验证可失败**）：

| 读数 | 值 |
|---|---|
| 负手性三角 | 2,322,319 = **82.00%** |
| 🔴 **混合手性顶点** | **14,347 局部槽 / 14,076 全局顶点 / 1,582 簇（5.76% 的 L0 簇）** |
| 占 L0 顶点引用 | **0.1689%** |
| float32 精度风险 | 27,956 条退化三角中 **0** 条两种精度手性相反 |

⟹ **β 之前换成 per-primitive 输出**。可行性实测：`out primitives POut prims[N]` 可编译、SPIR-V 带
`OpDecorate … PerPrimitiveEXT`、`spirv-val` 通过。爆炸半径小（只有 4 个 FS 消费 TBN）。但**§13.1 撞了
上游缺口，最终没走这条**——结论仍保留：**逐顶点近似不可接受**（\(\beta\) 的图像地板会烘进一个已知错）。

### 12.3 `format.h` 的 L0 判据口径（2026-10-12 复核改写）

引擎口径 = `refined == -1`（`isL0Cluster`）——它是 `MeshletDiskCluster` 注释里 L0 的**定义**，且不依赖
group 二次跳转。**两条口径在真产物上是同一个集合**：`refined == -1` 与 `groups[c.group].depth == 0` 都是
**27,487 簇 / 2,832,120 三角**，且三角和**恰等于** `header.l0TriangleCount`（闭式锚）。
🔴 本节旧版写的「`depth==0` 只有 2,518 簇」**复现不出来**（口径方向对、数字错），已删。

**教训两条（都还在生效）**：① 真相源里每条"判据"必须有一条闭式量对上并写进注释，否则错到真正依赖
depth 语义的 ★2/§18 选级才暴露。② **量产物字段的脚本自己要有阳性锚点**——`DiskCluster.refined` 是
**int32**，脚本按无符号读 ⟹ `== -1` 恒假 ⟹ 命中 0，而"0 命中"读起来像"这条口径不成立"。
`GUARD: kdx/base/assets/meshlet_lod.cppm` 的 invariant 3 把两条口径的一致性钉成机器判据。

## 13. per-primitive 撞上游缺口 → 改走"簇路径去索引"（2026-10-12 拍板）

### 13.1 α′ 尝试与它撞的墙（结论：slang 发不出 FS 侧装饰，源码级确认）

α′ 按 §12.2 做 per-primitive 手性输出，实现全绿，但**主判据（门关逐位 = 基线锚）红**。根因不是设计错：

- mesh 侧 slang **能**发 `PerPrimitiveEXT`；**FS 侧发不出**（指**用户自定义**逐图元属性）。三重独立证据：
  ① **源码级**：装饰只在 `kIROp_GLSLPrimitivesRateDecoration` 时发出，该装饰唯一添加点是
  `declarator->flavor == meshOutputPrimitives`（输出侧），`GlobalVaryingDeclarator::Flavor` 枚举**只有
  输出侧三种** ⟹ 输入侧不存在这条路径。② **行为级双版本对拍**：pinned 2026.16 与系统 2026.18.3 字符串集
  与行为完全相同，FS 侧五种写法装饰数全为 0（mesh 侧同脚本能查到装饰 ⟹ 判据本身有效）。🔴 且
  `[[vk::perprimitive]]` 只报 `warning[E31000]: unknown attribute`、rc 仍为 0 ⟹ **只看退出码的构建会
  静默产出错着色器**。③ **上游**：issue #7019 正文复现形态与我们逐字相同，修复 PR #8821 仍 open。
- 缺该装饰的后果不是"精度略差"而是**读未写过的 location** ⟹ 图像 ≠ 基线。用 SPIR-V 后置补装饰验证过：
  **补上后门关逐位 = 基线锚**、VVL 干净 ⟹ 设计与旧路径语义等价**已被证明**，只是编译器给不出产物。

### 13.2 三条路的取舍（为什么既不修补也不接受近似）

| 路 | 忠实性 | 代价 | 裁决 |
|---|---|---|---|
| A 构建期 SPIR-V 后置补装饰 | ✅ 精确 | 改**编译器产物**（仓库新物种，三驱动都要重验） | 缓做，留触发条件 |
| B 接受逐顶点近似 | ❌ 0.1689% 顶点引用错 | 零 | 🔴 **拒** |
| C **簇路径去索引发射** | ✅ 精确 | 顶点输出 2.85×（**但等于现行路径**） | ✅ **做** |

**C 的关键事实**：🔴 **现行 mesh 路本来就是去索引的**（每 group 10 三角 / 32 顶点 = 每三角 3 个私有
顶点）。簇路径若也去索引，顶点输出 = 3 × 三角数 = 8,496,360，与现行路径**逐位相等** ⟹ **C 相对现状
零回归**，只是放弃了"共享顶点"这个我们本来就没在用的优势。收益仍全部来自逐簇剔除（§7.3 的 33×）。

代价：L0 簇中位 **121 三角**、max 128，而 `maxMeshOutputVertices = 256` ⟹ 每任务 ≤ 85 三角，
**71.2% 的 L0 簇需要拆成 2 个任务**（空任务早退）。

**C 的额外红利**：去索引后簇路径的属性语义与旧路径**结构同构** ⟹ β 的验收判据可以从"diffblock 形态
地板"升级成"门开逐位 = 基线锚"的零阈值判据。

**A 的重开触发条件（写死）**：当簇路径的顶点发射成为可测瓶颈，或 slang 上游实现 FS 侧 `perprimitive`
时，回到 A。🔴 **但顺序变了**：真到那天**先试 §13.4 的路线 D**（不碰编译器产物），A 降为 D 也不可行
时的备胎。

### 13.3 α′ 的产物处置

α′ 的 9 文件契约改动**全部 revert**（旧路径一行不动 = 位锚零风险）。它不是白做：证明了 per-primitive
路线可行且旧路语义等价，并把上游缺口钉死到源码级。

### 13.4 纠正：`SV_PrimitiveID` 是一条**今天就能用**的逐图元通道

§13.1 的结论对**用户自定义**逐图元属性成立，但"此路只能等上游"这句**是错的**。

**① 先记探针陷阱（后来者必踩）**：slang 只在 system-value 语义写成**独立入口参数**时才映射成 SPIR-V
内置量；写成 **struct 字段**时退化成普通 `Location`（第一版探针把 `SV_Position` 塞进 struct，得到
`Location 0` 而非 `BuiltIn Position`）。改成独立参数后：`SV_Position` → `BuiltIn FragCoord`、
`int primitiveId : SV_PrimitiveID` → `BuiltIn PrimitiveId` + `Flat`、`SV_IsFrontFace` → `BuiltIn FrontFacing`。
旁证：项目本来就在用的 `SV_IsFrontFace`（四处）全是独立参数形态。

**② 于是 `SV_PrimitiveID` 两端都通**：mesh 侧写进 `out primitives` ⟶ `BuiltIn PrimitiveId` **+**
`PerPrimitiveEXT`；FS 侧独立参数 ⟶ `BuiltIn PrimitiveId`——**它是系统值，不需要那个我们拿不到的装饰**。

⟹ **路线 D**：mesh 把**全局逐图元下标**写进 `SV_PrimitiveID`，FS 读出来索引一张全局逐图元属性表。
只携带一个整数、任意数据靠查表 ⟹ 不受上游缺口影响。🔴 **需要的产物侧改动**：现有
`ClusterHeader.primBase` 是簇内相对偏移，**不是全局图元序号**；D 要打包期新分配全局 per-primitive 序号
（2,832,120 个图元 → 4B/个 ≈ 11MB + 属性表）。🟡 **未验**：驱动是否真采用**写入值**而非自动顺序编号。

**③ 对既有裁决的影响**：不改本轮结论（C 已落地、零代价、−4.6% GPU；D 要为 0.1689% 的 UV 冲突面加整张
全局表）。但 §13.2 的"A 的重开触发条件"要改：将来真需要精确逐图元数据时**先试 D**。**doubleSided 正解
（§16.2）的着色器半边今天就有**：`SV_IsFrontFace` 可用 ⟹ 背面在 FS 里翻法线即可，不必在产物侧复制副本。

## 14. ★1-a1ii-α″ 去索引发射落地（2026-10-12）

只改 2 个文件（`meshlet.mesh.slang` + `render_list_impl.cppm` 的 taskCount），旧路径一行未动。每任务
≤ **85** 三角（3×85 = 255 ≤ 256），**每簇固定 2 槽**（`cluster = base + (groupID.x>>1)`、`half =
groupID.x & 1`，空槽早退）；每三角形发射 3 个私有顶点、三个都带**该三角形自己的** `tangentOS.w` ⟹
插值常量 ⟹ 精确。

主 agent 独立复现：A1 两臂 = 基线锚；A2 ch0/ch3 逐字节同；阳性对照 **34.267%、单一域、bbox 与 α
逐位相同**（去索引只改发射方式，覆盖集一个像素没动 = 切分没漏画/重画）。

### 14.1 🔴 一条被两条变异钉死的性质：位比判据对叠加形态**全盲**

主 agent 自跑（与子 agent 形态不同）：**绕序翻转** → A1 位比**仍绿**、阳性对照 −22.2% ✅ 抓到；
**半区退化**（两槽都画前 85）→ 位比**仍绿**、阳性 −7.4% ✅ 抓到。

**这是设计而非缺陷**：叠加不可见 ⟹ 它画错也改不了像素 ⟹ 位比结构上抓不到。⟹ **α/α″ 这一族的真判据
是阳性对照，位比只是"旧路径没被碰坏"的护栏**。写下来防止后来者把"A1 绿"当成"簇路径对了"。

### 14.2 绕序正确性的间接证据（β 前唯一的可用论证）

debug 档只把 `clip.z` 拉向相机 0.1%（相对量）。若簇路径画的是**背面**，那些像素的深度在正面之后，0.1%
的相对量**不可能**赢下深度测试 ⟹ M 会塌到接近 0。实测 M = 34.27% 屏 ⟹ 画的是正面。

### 14.3 两处口径修正与一笔账

- **"手性每三角形算一次"这句不准确**：实现是同一三角形的 3 条线程各算一次**同一个值**（`SetMeshOutputCounts`
  之后活跃线程数可小于 `numthreads`，mesh stage 跨线程同步是发散同步 = UB；该式是三个 uv 的纯函数 ⟹
  三次求值逐位相同）。语义上仍是"每三角形一个值"。
- **28.8% 的槽是空任务**（triCount ≤ 85 的簇），任务数上界 54,974；实测最大单 prim 1,364 槽 ≪ 65535。
  出口：★1-a2 接逐簇剔除后若这部分固定开销相对放大，换前缀和压紧（★1-a2-ii）。**别靠调小 85 绕**。

## 15. ★0.5-b2 共面双臂落地，并当场抓出一个产品级 bug（2026-10-12）

### 15.1 这把尺子长什么样

叠加用 `eLess` 且与底共面 ⟹ **全拒、零写入** ⟹ α/α″ 的 A1/A2 位比绿只证明"旧路径没被碰坏"（§14.1）。
本批利用 **`depthCompareOp` 在本引擎是动态状态**这一事实，只给叠加那几条 draw 换比较函数：

| 档 | 深度比较 | 判据 | 实测 |
|---|---|---|---|
| `off` | `eLess`（现行） | 与门关逐位同（**构造性**：nullopt ⟹ 连一条 `setDepthCompareOp` 都不发） | ✅ = 基线锚 |
| `equal` | `eEqual` | 共面像素写回的内容与底逐位同 ⟹ 属性/材质/手性全对 | 🔴 首跑红 → 修后 **U(2)=0 通过** |
| `ne` | `eNotEqual` | 🔴 **不是判据**（§15.4，设计错） | 恒红 |
| `tint` | SPV 变体（只把 normal/uv/tangent 写常数、**不动深度**） | 双臂的**阳性对照**：equal+tint 必须变 ⟹ 同时是 equal 臂的**非空洞证明** | ✅ 放行 31.94% 屏 |

四道护栏让"模式静默回落 off"不可能发生：未知值启动 fail-fast + 每臂 INFO 打印生效档 + 仪器位互斥时
warn + 门关日志 `grep -ci meshlet` = 0（**键静默回落 ⟹ 所有臂照样全绿 = 整批假绿**）。

### 15.2 🔴 equal 臂第一次运行就抓到一个真 bug：packer 覆掉了每个顶点的切线 z

首跑 equal 臂 **M = 17.114% 屏**、最大连通域 128,038 px——大块，不是噪声。证据链（值得完整记）：

1. **哈希不同 ≠ 三通道都错**：逐通道逐像素比 → albedo 差 64 px、metalrough 差 340 px = 等同；🔴 **normal
   差 142,289 px（15.4%）**。我据"三通道全漂"否掉切线假设是**错的**；子 agent 只写"只有 normal 漂"是对的。
2. 平均只差 5-6 个量化步长这个量级本身是线索：不是几何错（那会整面翻转），是**法线贴图扰动变了**。
3. 池里切线非零、源 glb 1591 个 primitive 全带 TANGENT ⟹ 排除"缺属性走兜底"。
4. 打印原始 float：`tan = (0.7345, 0.2048, 1.0, 0.0)`——**z 恒 1.0、w 恒 0.0**，全量抽样 100%。
5. 对代码：`glb_source.cpp` 写 `reinterpret_cast<float*>(...)[10] = 1.0f`，注释写"tangent.w"；但
   `kVertexStride` 是**字节**，转 `float*` 后下标 10 = 字节 40 = **tangent.z**；w 是下标 **11**。

**根因**：packer 逐顶点把真实切线 z **覆写成 1.0**，`w` 留在零填充的 0。后果 = TBN 切线轴方向错。
`w = 0` 没造成更大事故（0 会把 bitangent 整个清零）**只因为 α″ 已改成 shader 端逐三角重算手性——纯属运气**。

**修法两层**：值 = 下标 10 → 11（equal 臂 M 从 157,724 → **691（0.075%）**）；结构 = `format.h` 引入
`struct ModelVertexLayout`，所有字段偏移改由 **`offsetof` 算** + `static_assert(sizeof == kVertexStride)`
（`float[10]` 写法下差一**看不出来**，offsetof 下**写不出来**）；重构对产物 no-op（sha 前后同为
`317ae76e…`）= 它自己的判据。

**修后残留 691 px**：333 个连通域、最大 16 px、p50 厚度 0.96 px、**U(2) = 0**，全部落在 normal ⟹ 按既定
口径判通过。

### 15.3 这批真正值得沉淀的三条

1. **判据要能"写回"，不能只"不改变"**。α 族的位比判据结构上抓不到叠加画错；一个动态状态开关（`eEqual`）
   就把"看不见"变成"逐位可验"，成本约等于零。
2. **红了先做通道级定位再归因**。"三通道全漂"和"只有 normal 漂"指向完全不同的根因，而 sha256 只告诉你
   "不同"。**归因错误比不归因更贵**——我自己就先归错过一次。
3. **产物侧的字段错，单测抓不到**（单测在引擎侧，产物是黑盒二进制）。真正能抓的是**渲染侧的逐位对拍**
   ——哨兵要放在"错能发生的那一侧"。

### 15.4 `ne` 臂是我设计错的（记下来别再来一次）

我想用 `eNotEqual` 验"位置逐位同 + 覆盖集同"，前提是"叠加覆盖集 = 旧路径覆盖集"。**前提错了**：叠加画的是
该资产的**全套 primitive，含被遮挡面**，被遮挡面深度永远 ≠ buffer 里那个正面 ⟹ NOT_EQUAL 在被遮挡区
**恒放行**（实测 29.6% 屏），链式写到最后画的 primitive 赢。**叠加形态下它不可能绿。** 配置注释已就地
改成"不是判据，只能人工看"并写明出口。"位置逐位同"改由 **equal 臂的放行集**承担（32.74% ≈ debug 覆盖
足迹 34.27%）。

### 15.5 现在的状态

**β 的核心命题——"簇路径 = 旧路径"——已在 G-buffer 层面被证明**：equal 臂 U(2)=0、albedo/metalrough
逐位同、normal 只剩亚 4px 边缘点。产物 sha 基准 `fa189554…` → **`317ae76e…`**（切线修复抬的；UV 类锚点
`total=2832120 / negative=2322319 (82.00%)` 逐位不变）。

## 16. ★1-a1ii-β-1 原位取代落地：簇路径第一次接管真实渲染（2026-10-12）

### 16.1 形态与实测

`meshlet.mode`（当时是两个布尔 `overlay`/`switch`，债-129 S2 已合并成三值 `mode`）的 `"switch"` 档 =
**opaque 段内 1:1 原位取代**（同 `objectIndex`、同 `pushData`、同段内位置，只换管线条目与 task 数）。
取代点 = `render_list_impl.cppm::makeOpaqueCall` 一条 return。

本机亲验（8060S / RADV，`aa=off`）：门关 = 基线锚 `54e40665…`（`grep -ci meshlet` = 0）· 🔴 **取代档 vs
门关 = 65 px = 0.007%**，50 个连通域、**U(1)=0**（全孤立单像素）· 阳性对照各改 32% 屏 · 反证
`assets=false + switch` = 基线锚 · 连跑三次同哈希 · VVL 三档 errors=0 · **draws / cmds 两臂逐条相等**
（= 1:1 原位的直接读数）。

🔴 **性能（交付路径 no-vvl，两次独立测量）**：GPU 帧 **8.816 / 8.881 → 8.447 / 8.433 = −4.6%**。帧墙钟单跑
噪声达 3%，**不足以支撑任何单跑结论**——本批只报 GPU。这 −4.6% **不含任何剔除收益**，来源是簇路径顺序读
138MB 顶点池取代旧路径流式读 408MB 去索引顶点缓冲的内存局部性。**接管本身就是净增益**。

### 16.2 🔴 主 agent 查出的正确性缺口：doubleSided 的背面副本不在产物里

β-1 报"loader 三角数比产物 L0 多 9%"时我以为是缺几何。逐层查：glb 源三角 = **2,832,120 = 产物 L0，
差 0**；多出来的是 `duplicateForDoubleSided` 给 doubleSided 材质**追加的绕序翻转 + 法线取反的背面副本**：
6 个材质 × **279,210** 三角，`2,832,120 + 279,210 = 3,111,330` **恰等于** loader 报的数。（引擎从**材质**
读 doubleSided，而 glTF 规范放在 **primitive** 级——本 glb 由 `bistro_pack.py` 生成、写在材质上，两边
自洽；换标准 glb 这条口径要重看。）

⟹ **簇产物里没有那 279,210 个背面**，取代它们 = 背面直接消失。**处置**：取代条件加 `!mat.doubleSided`
（`makeOpaqueCall` 与 `auditMeshletSwitch` **同一条判据、两处必须同步改**），装配期审计把不接管的数量打进
INFO。实测引擎报 **61 个**，与从 glb 独立算出的 61 逐位吻合；gated = 1530 = 1591 − 61。

**正解（另立批次）**：产物侧复制副本，或 shader 端按 `SV_IsFrontFace` 翻法线 + 不剔背面（后者更省，且与
loader 的副本语义等价）——后者今天就能做（§13.4）。

### 16.3 本批故意不做的边界（都是真缺口，不是遗漏）

- 🔴 **picking / highlight 静默失血**：`replayClonedPass` 逐 draw 调 `cloneEntryFor`，meshlet 条目在
  `cloneRemap` 里是 `kNoClone` ⟹ 取代档开时 **1530 条 draw 在 picking/highlight pass 里一条都不重放**
  （表现 = 这些面点不中）。picking 默认关，**VVL 冒烟抓不到它**。
- 阴影 / CSM、IZB mask 重放、透明排序仍走旧路径（阴影后来由 ★18 接管）⟹ "两条管线深度是否逐位同"
  当时未测。
- 只在 `cull_replay=cpu` 生效（DGC 重放路走不了簇 draw）；非默认档不切并 warn。

### 16.4 两个坑（都咬过我，写下来）

1. **`--set diagnostics:cull_replay=gpu_sync` 是无效的**：写进 Lua 是 `cull_replay = gpu_sync`（右端是
   全局 nil）⟹ 静默回落默认档。字符串值必须 `--set 'diagnostics:cull_replay="gpu_sync"'`。
   **判据关键的键都该 fail-fast**（`meshlet.coplanar` 有，`diagnostics.cull_replay` 当时没有）。
2. **`smoke.py` 的 gbuf 通道解析曾对 `dump_gbuf=0` 返回 None**，而 0..4 都是合法通道 ⟹ ch0 采集每次报
   "没拿到截图"。⚠ 截图通路收敛后该键与旧辅助函数已整体删除，今天入口是具名旗标 `--gbuf N`（0 合法）
   → `POST /shot {"gbuf": N}`；本条留作"0 是合法值"的历史出处。

## 17. ★1-a2 逐簇剔除：定价实测与设计定案（2026-12 拍板）

### 17.1 定价：β-1 的 −4.1% 全部来自主 pass，阴影一分未动

`profiler=120` / `--frames 130` / 单实例串行 / 本机 8060S。GPU 时间戳取 `n=117` 那组（`n=119` 是 CPU zone，
两组同名，**读错组会把 CPU 录制时间当成 GPU**）。

| GPU pass | 门关 | 取代档（β-1） | Δ |
|---|---|---|---|
| `geometry`（G-buffer） | 2.322 ms | **1.966 ms** | **−15.3%** |
| `shadow` + `shadow1..3` | 6.608 ms | 6.587 ms | 0（β-1 只切主 opaque 段） |
| `gpu.frame` | 9.212 ms | 8.834 ms | −4.1% |

三条推论：① **★1-a2 在主 pass 上的绝对天花板 = 1.966 ms**，现实预期 1.3–1.7 ms。② ~~阴影是主 pass 的
3.4 倍 ⟹ β-2 期望更高~~ 🔴 **已被 §7.4 引擎内复核推翻**（可证上界只有 0.31ms = 阴影的 5%）⟹ **β-2 按
原形态（逐簇剔除进阴影段）不做**。真正的两条杠杆 = **① 远级联 LOD**（★18，前置 = 阴影段先走簇路径）、
**② 债-82 时序摊销**（少画几遍，不需要簇路径）。③ 阴影侧的账现在就有 per-pass 读数。

### 17.2 设计定案：标志位早退（★1-a2-i），不做压紧、不做 indirect

**为什么不需要 indirect**：每个 primitive 本来就是独立 draw、taskCount 由 CPU 给 ⟹ "少画"有两种实现
（CPU 改 taskCount 要 GPU→CPU 读回 = 卡帧；或 GPU 让空任务自己早退），选后者。

| 件 | 内容 |
|---|---|
| 剔除项表 | 启动期一次性上传，**object 主序**逐 L0 簇一项：`{clusterIdx, objectSlot}`（8B × 27,487 ≈ 220 KB） |
| `ObjectClusterRange` | 复用 `reserved` 承载 **`cullBase`**（object 前缀和）。🔴 **不用 `base + local` 做下标**：同资产被两个 object 复用时两者撞同一槽 ⟹ 一个对象的可见性替另一个决定 = **几何凭空消失** |
| 剔除 compute | `meshlet_cull.comp.slang`，一线程一剔除项；球变换与 6 面保守测试**逐式复用** `cull.comp.slang`；写 `RWByteAddressBuffer` 的 u32 标志 |
| dispatch 位置 | 主 CB 内、`recordFixedDataPath` **之后**、pass 循环**之前**（渲染图当时没有 compute pass 概念 ⟹ 手插图外数据通路；⚠ 现状见 §0.4 第 1 条） |
| mesh shader | `if (flag[range.cullBase + localCluster] == 0) { SetMeshOutputCounts(0,0); return; }` |
| 门 | `meshlet.cull`（默认 false）。门关 = 不 dispatch、mesh 不读 = 与 β-1 逐位同 |

**确定性**：标志位方案**无 atomic、无顺序依赖** ⟹ 天然逐帧确定（压紧方案要 atomicAdd，会引入提交序
抖动）。

🔴 **本批最值钱的判据**：保守视锥剔除**按构造不可能改变交付图像** ⟹ 主判据是零阈值的
**`cull=on` 逐位 = `cull=off`**。配套三条，缺一条就是假绿：**阳性对照**（强制全剔必须把主 opaque 段整个
抹掉，否则"剔除器根本没跑"也满足上式）；**反向对照**（`assets=false` 仍 = 门关锚）；**收益判据**
（`geometry` 的 GPU 时间戳必须降——图像判据对"剔了个寂寞"全盲）。

### 17.3 ★1-a2-ii（挂号，本批不做）：压紧 + GPU 写 groupCount

标志位方案仍要发射 2×27,487 = 55K 个任务，被剔的只是早退。若实测早退开销吃掉收益，再做压紧：
`cull.comp.slang` 已在**逐 candidate 覆盖 `meshCmd.x`**，GPU 写 groupCount 的通路**现成**，缺的只是
**顺序稳定的压紧**（两趟：先 per-object 计数、再前缀和写紧凑表）——不能用裸 atomicAdd，那会让同 object
内可见簇顺序逐帧抖，深度平局像素跟着抖。

### 17.4 ★1-a2-i 交付记录（2026-10-12，两批；子 agent 实现 + 主 agent 亲验）

形态照 §17.2 定案。四条值得留的：① 🔴 **compute 的布局契约也走反射**（本批是全仓**首个** compute 反射
样板 = 第 8 条管线；仓库里 `cull.comp.slang` + `gpu_cull.cppm` 那套手写字节偏移是**遗留形态，勿效仿**）。
② 🔴 **下标空间红线**（= `cullBase` 那条，两条变异各被 3 条用例抓住，含专杀归一例）。③ **图像判据对
"保守剔除"天然零阈值** ⟹ 必须配阳性对照才有意义（把 compute 的 Store 强制写 0 → 独立实现同 sha = 既证明
标志真驱动渲染也证明确定性）。④ **门关零新命令是量出来的**：`vkcmd.count` 每帧 19994 == 门关 19994；
`cull=true` → 19999（+5 与 `recordDispatch` 实发的 5 条逐条对上）。

**收益读数（口径带作用域）**：逐帧配对在**部分可见区间** geometry **−21.7%**（单帧最高 −66%）。
🔴 **默认机位下建筑全在视锥内，读数落在噪声内** ⟹ 收益判据必须配**旋转激励**口径，别拿默认机位的
"没差别"当"没收益"。

**顺手撞出来的一条**：spike 全程用的就是 `StructuredBuffer`，它没触发 R3 只因为 R3 只扫 `kdx/` 树、不扫
`tests/shaders/`——**spike 是绕着红线跑的，不是红线认可了它**。R3 后来已窄化放行（元素类型未走反射契约
才 ERROR），但 `meshlet_cull.comp.slang` / `meshlet.mesh.slang` 挂着逐位锚点，改回类型化载体是**单独一批**，
至今未做。

## 18. 远级联 LOD：阴影段的主杠杆（2026-10-12 立项）

用户拍板：β-2 原形态（簇粒度剔除进阴影段）被 §7.4 复核否掉后，**阴影走 LOD**。

### 18.1 为什么是"换粗级几何"而不是"剔更多几何"

簇剔除在阴影段的**可证上界只有 0.31ms（阴影的 5%）**，根因是远级联盒子本来就罩住大半个场景。LOD 不剔
几何、**换粗一级**，不受包含性限制。

### 18.2 产物 LOD 结构事实基线（**别再重查一遍**）

- **簇表排序 = (primitive, DAG 级, group 序)**，每个簇恰好在其出生级被输出一次 ⟹ **L0 是每 object 区间
  的前缀，每一级在同一 object 内也是连续子区间**。真产物 1591/1591 复核。
  ⚠ 引擎读侧四条常驻不变量（`kdx/base/assets/meshlet_ranges.cppm`）**不含"级内连续"**——第一刀依赖它，已在
  `meshlet_lod` 补成 invariant 2（失效 = 工具口径变了，同现有四条的可归因错误串纪律）。
- `DiskCluster.group` = 本簇所属 **group 的全局下标**；`.refined` = 产出本簇的**更细 group** 下标（DAG 边，
  -1 = L0）。**不是 partition id、不是父簇下标**。L0 口径取 `refined == -1`（§12.3）。
- **各级实测**（`meshlet_pack --stats` 亲跑复核）：

  | depth | 0(L0) | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 |
  |---|---|---|---|---|---|---|---|---|---|---|---|---|
  | 簇 | 27487 | 15525 | 8588 | 4787 | 2573 | 1354 | 694 | 291 | 146 | 62 | 9 | 2 |
  | 三角 | 2832120 | 1402098 | 690188 | 334293 | 162928 | 77556 | 35693 | 13935 | 6059 | 2432 | 389 | 60 |

- 🔴 **回落级才是成本主导项，比 D 选几更重要**：**561/1591 个 object 的 DAG 停在 L0**，
  **1097/1591（69%）的 maxdepth < 4**。所以"uniform 整级上界"那行只覆盖有该级的 object，做预算不能直接
  引。按"每 object 画 `min(D, maxD_自己)`"重算：

  | D | 画簇数 | 三角 | 占 L0 | 若回落改成"回落 L0" |
  |---|---|---|---|---|
  | 3 | 5,791 | 388,677 | 13.72% | — |
  | **4** | 3,670 | 223,130 | **7.88%** | 11.83% |
  | **5** | 2,566 | 144,448 | **5.10%** | — |
  | 7 | 1,759 | 94,072 | 3.32% | **34.97%（比现状全量重画还贵）** |

  ⚠ 该表用**独立第二实现**（Python 直接读产物本体）逐行复算，全部逐项相等。`kdx/base/assets/meshlet_lod.cppm`
  的 `costTable` 是它的**常驻机器版**（启动日志打，§18.6 判据 6）。

### 18.3 可寻址性：能，且第一刀不用扩任何表

每 object 的第 D 级 = 单一连续区间，`(base, 级内起始偏移, 簇数)` 可精确表达。三条扩法：① **偏移走 push
constant**（选它：零 scene data 变更、零反射重跑、旧 shadow 管线一字节不动）② 追加 scene data 尾区
③ 扩 `ObjectClusterRange` stride 16→24（最大，且 `reserved` 已转正为 `cullBase`，`scene.slang` 明写
"★2 若要选级请另开字段/另表，勿与此争用"）。

### 18.4 uniform 整级**不受** §7.4 那条负知识影响（已确认）

§7.4 否的是 group 粒度**自适应**选级（根因链第一环 = 选级在 group 粒度、读 group 误差与阈值比）。uniform
整级 = 画第 D 级全部簇：**不读 error、不比阈值、不做 per-group 判决** ⟹ 长尾离群簇进不了判决路径。

### 18.5 阴影段走簇路径的前置清单（现状：零交集）

阴影原来走 `shadowPipelineIndex` 旧 mesh 管线（去重键 = vertexSlot，≈8 条目），不查任何簇表。要新建：
`kTailSpecs` 加 `"shadow_meshlet"` + `addShadowMeshletEntry`（**全场景 1 条目**；bindings 3 + 17-20，
depth-only 不烘 texture/sampler）+ 资产字段 + 新 gate 默认关 + doubleSided/blend 排除 + 装配期对账
（`auditMeshletSwitch` 形态，半切状态启动期机器查掉）。

**不需要动**：渲染图（4 个 shadow pass 已存在）、执行器（`drawOne` 对 push 大小通用）、采样端、c0 pass、
scene data 布局（偏移走 push）。簇四段 GPU buffer + 描述符槽**已存在**，直接复用槽号。

### 18.6 第一刀形态与验收

**形态**：~~c0 保持旧路径~~ ⟹ 🔴 **2026-11-01 修订：c0 不再例外 —— 四级同源（可切即切，含 c0）。**
原「c0 零改动」制造了一个用户可见缺陷：钉段（N10 P3 的细遮体 L0 补画）只挂在簇支路里，于是 c1..c3 有那批
细遮体的影子、**c0 没有**；而 c0/c1 的分界是**等视深面** ⟹ 两侧"没影 | 有影"成一条**随相机前后平移的硬缝**
（用户报障原文：「这里你前后移动，会有一个很奇怪的接缝在前后移动」）。实测定因：关掉 `shadow_proxy`，
那条影带在 c1..c3 上整条消失；关掉 `shadow_lod`（全级联走旧路径）同样没有 ⟹ 旧 mesh 支路画不出那段几何。
修法 = 级号不再参与判据。读数：c0 vs c1 分歧像素 **16.44% → 10.15%**（与 c1/c2 的 9.50%、c2/c3 的 7.80%
同量级 = 只剩纹素尺寸差），交界带逐值相同。代价 = c0 吃选级 D（近级影边略粗，故有 `shadow_lod_near`）
+ 每级多一条钉段 draw。

🔴 **同日追加第五条可切判据 `!mat.alphaModeMask`**：MASK 材质要靠 frag 采 baseColor 的 alpha 后 discard
才画得对，而簇路径的三个 mesh 变体**都不带纹理** ⟹ 让 MASK 进簇路径 = 叶子卡片又变回实心。代价 = MASK
图元失去阴影段 LOD（bistro 104 prim）。

改动面 = CPU 启动期扫描加一个纯函数（kdxbase，`just test` 可钉）+ 每帧 `emitShadowCasters` 换 task 数与
push + 新 shader 里 `cluster = base + levelDStart + (groupID.x>>1)` **一个偏移量**。`meshletTaskCount` 函数体
零改（入参语义从"L0 簇数"放宽为"本 draw 要画的簇数"，🔴 那条"α 叠加段与 β-1 取代段必须同式"的漂移红线
注释要扩到第三个消费者 = 阴影段）。

**验收（阴影图必变 ⟹ 逐位只保留在"不该变的地方"）**：

1. ~~**构造性逐位**：c0 阴影图逐位~~（2026-11-01 起不再成立——c0 也切簇，这正是修法的目的）。仍成立的
   一半 = **主 pass 输出不因本功能而变**；终端级验收改用「级间一致性」：`force=c` 与 `force=c+1` 在交界带
   上逐值相同，且全图分歧 ≤ 相邻级纹素尺寸差所解释的量级。
2. 🔴 **阳性对照 L0 臂**（先于信任 level D）：同一新管线配 `levelDStart=0, count=l0Count` ⟹ 与旧路径同几何
   （深度内容非逐位，光栅序不同 = 债-86 口径；但覆盖像素数在容差内）。**先证明管线画的是对的几何，再谈 LOD。**
3. **区域归因**：终图 diff 非空（防"没画成假绿"）。🔴 **原判据「diff ⊆ 阴影区」写错了**：以「关掉全部
   阴影」定义被影响区 `S`，则**任何让影子变大的改动，新增的影缘按构造就在 S 之外**——这条判据对 LOD 永远
   不成立。改写成两条有判别力的：① **越界像素到 S 的距离分布**（贴边 = 影缘生长；散落全屏 = 画错东西）；
   ② **diff 规模随 D 单调不减且随成本表饱和**（漏画/区间错位会让这条失稳）。实测表 → §18.9。
4. **覆盖稳定性**：逐级"被阴影像素数"新旧在容差内（允许影缘微缩，不允许影子大面积消失）。
5. **性能实测记账**：逐级 GPU 时间降到与三角比一致的量级；draw 数不变 ⟹ 省的全是光栅 + 顶点处理。
6. **启动期机器对账**：Σtask = 2×Σ簇数、per-object 最大 task < 派发上限、doubleSided/blend 排除数 == 已知值；
   **并把 §18.2 那张成本表打成日志**（把一次性读数变常驻输出）。

### 18.7 待拍板与已记欠账

- ✅ **D 已定（2026-10-12 用户拍板「做成配置」）**：D 与回落策略**都是配置旋钮**。
  `meshlet.shadow_lod`（**-1 = 关** / **0 = 阳性对照 L0 臂** / **N≥1 = uniform 选级 D=N**）+
  `meshlet.shadow_lod_fallback`（`"deepest"` / `"l0"`，未知值 fail-fast）。
  ⚠ 本节写的"出厂 = 关"是当批记录；**现行出厂 = 7 + deepest + near 6 + proxy**（§0.1）。门关要三枚键显式给。
- 欠账 ①：**部分还**——"逐 c1..c3 分立 D"的**近/远分立**已落地：`meshlet.shadow_lod_near`（**6 出厂** /
  -1 = 继承 / 0 = c0 画 L0 前缀 / N≥1 = c0 画 D=N）。表侧 = `MeshletShadowLodTable::Entry` 的
  `nearStart/nearCount`（`nearCount == 0` = 跟随远级；**这套判定只在 `collectShadowCasters` 一处做**）。
  动因 = 近级纹素最细，粗 LOD 的投射体与它要落到的真实面不是同一个面 ⟹ 街面机位在路缘/排水沟成片
  假自遮挡（实测 LOD 0/3/5/6 干净、7 跳变）。**选档读数**（假条纹能量以 D=7 为 100%）：D=6 → 9.5%
  / D=5 → 7.2% / D=3 → 3.5% / D=0 → 0%。**逐 c1/c2/c3 各一档仍未做**（债-107）。
- 欠账 ②：🔴 主 opaque 段若将来也切 depth-D，`clusterVisible` 的剔除标志下标体系会错——剔除项表按 **L0**
  铺。第一刀只动阴影段（阴影管线不读该表）不受影响，但推广到主段前必须按所选级重建下标空间（债-109）。

### 18.8 ★18-A 交付记录（2026-10-12）

交付 = `kdx/base/assets/meshlet_lod.cppm`：`scanMeshletLod(asset, ranges, D, fallback)` → 逐 prim
`(start, count, level, triangles)` + 聚合锚 + **`costTable`**（§18.2 表的常驻机器版）。`start` 是**相对
`MeshletPrimRange::base` 的偏移**；🔴 本模块**不乘 task 槽数**——`2×` 的唯一真相源是 `meshletTaskCount`。
五条不变量各带两两不同的错误串（invariant 3 = 两条 L0 口径同数、invariant 2 = 级内连续）。

主 agent 亲验的三条：① 数字自己复核（独立 Python 探针直读产物，成本表逐行相等）。② 🔴 **探针自己先错了一次
而它恰好复现了文档里那条错读数**（`refined` 按无符号读 ⟹ 命中 0，靠 `l0TriangleCount` 闭式锚才发现）
⟹ 教训：**量产物字段的脚本自己要有阳性锚点**。③ **等价变异不当缺口，但也不能只凭"看起来等价"收工**：
MC 全绿被判等价变异后，另补三条非等价替代全红，才确认锚点各有判据。

### 18.9 ★18-B1/B2 交付记录（2026-10-12，第一刀落地）

B1 = 管线侧基础设施（`shadow_meshlet.mesh.slang` + `addShadowMeshletEntry` 全场景 1 条目 + 两枚配置键），
B2 = 选级接线（`MeshletShadowLodTable` ctx + 装配层建表/对账/常驻日志 + `collect/emitShadowCasters` 按级换
管线）。顺带把建表半区拆成 `main_meshlet_tables.cppm`。

关键读数：**B1 主判据 = 基础设施必须可证明惰性**（门关 = 基线锚且 `grep -ci meshlet` = 0；门开截图**仍逐位
= 同一锚**）· **阳性对照 L0 臂比预期更强**（`shadow_lod=0` 的终图与门关**逐位相同**——depth-only pass 的每
纹素深度 = 覆盖它的所有图元的 min，**与图元序无关**；且逐级 GPU 时间非零 = 确实在画）⟹ 这条同时是**寻址
正确性的证明**：D=0 与 D≥1 唯一差别是画哪一级，故任何 D>0 的差异只能来自 LOD 面本身 · **draw 数不变**用
运行期计数器钉（`+switch` 清掉叠加段后回到 6601）。

**画质/成本对照表**（D 是配置旋钮）：

| D | 画簇数 | 三角占 L0 | 终图 diff（px / 占阴影区） | c1..c3 合计 |
|---|---|---|---|---|
| 0（对照臂） | 27487 | 100% | **0** | 4.007ms（0.74×） |
| 3 | 5791 | 13.72% | 1908 / 2.89% | — |
| 5 | 2566 | 5.10% | 3655 / 5.53% | 1.366ms（**0.252×**） |
| 7 | 1759 | 3.32% | 5597 / 8.47% | — |
| 11 | 1591 | 3.00% | 6184 / 9.35% | — |

**区域归因**：`|S| = 7.174%` 全幅；越界 101 px 不是 bug（两条独立证据：挤在一个 56×35 连通块且门关 == 无影
⟹ LOD 面凸出多挡一点；它们在 D=3/5/11 **逐字节相同**而同期全图 diff 从 1908 涨到 6184 ⟹ 该遮挡体被
`min(D, 自身最深级)` 钳位）。

🔴 **本批抓到一条静默失效（已修）**：`shadow_lod = 5` 而 `assets = false` 时 **errors=0 / warnings=0 /
日志零行**——用户会以为功能开着。已在门关早退处就近告警（只在偏离默认时喊）。根因 = **gate_lint 的 `Ctx`
不认整个 `meshlet` 块** ⟹ 记欠账 ③（§18.10）。

### 18.10 欠账 ③：让 gate_lint 接管 `runtime.lua` 的 `meshlet` 块

§18.9 第 9 条。现状 = `Ctx` 只吃 `DiagnosticsConfig` + `ShadowConfig`，`meshlet` 块的**孤立组合**（子键开、
宿主关）全部静默。修法 = `Ctx` 加 `RuntimeConfig` + 它的 defaults、`test_gate_lint.cppm` 的覆盖率闸门同步扩、
**一次覆盖整块**（只接管一个键会让"申报表 = 门的全集"这条覆盖率判据失去意义）。债-106。

### 18.11 ★18-C 翻默认：`meshlet.enable = true` + `shadow_lod = 5` 出厂（2026-10-12 用户拍板）

问「D 取几」时用户答「为什么不能做成配置」，配置面落地后追问「出厂默认怎么定」→ **「默认开 D=5」**；
把耦合代价摆出来再问一次 → **「就要现在翻默认（overlay 一起开）」**。本节记这次翻动与**翻默认这件事本身
的方法论**（比翻哪个值更值得留）。

**翻了什么**：`meshletEnable` `false → true`、`meshletShadowLod` `-1 → 5`（成员初始化 = 唯一真相源），
`configs/runtime.lua` 同步。两键必须同时翻：只翻 `shadow_lod` 会正好落进 §18.9 第 9 条那条孤立门告警。

**两个锚**：出厂默认 = **`95edc8cc…`**（什么都不给）；门关 = **`54e40665…`**（三枚 `--set`，§0.2 给了命令）。
🔴 **P5 没有被废掉，被改掉的是「门关 = 出厂态」这个前提**。⚠ 只关 `assets` 会看到一条 WARNING（"`shadow_lod
` 但 `assets = false` —— 不会生效"）——**不是 bug**，它说的就是事实，别为了让它闭嘴把告警删掉或降级。

**已明写接受的代价（读数绑本机 8060S）**：显存 **+175.5 MiB**（4 段簇 buffer，顶点池 138MB 占大头）· 启动
**+1.2s** · 🔴 **连带打开 α 影子叠加段 = 白付 1.59ms/帧**（债-105：α 是验证脚手架却绑死产品路径的开关）。
顺带：阴影只要位置，顶点池 48B/顶点里 36B 浪费，加一份 12B position-only 池可把 138MB 降到 34.6MB（债-108）。

⚠ **本节的 D=5 已被取代**：N10 起出厂 **D=7 + `shadow_proxy = true` + `shadow_lod_near = 6`**（2026-10-20
用户拍板，依据 = `docs/shadow_proxy_plan.md` 数 8 四臂实测：D=7 + 钉段比 D=5 快 0.121–0.140ms，画质判据
全套不劣化）。**两个锚（`95edc8cc…` / `54e40665…`）仍有效**，但引用锚的判据必须同时写明是哪一态。

#### 🔴 翻默认的纪律：**默认翻方向，探针就得翻方向**

翻默认最坏的失效不是断言写错，而是**探针值恰好等于新默认** ⟹「键被读到」与「键被静默忽略」得到同一个
结果 ⟹ 用例失去判别力却照样绿。本次两条扁平键用例的探针原本都取 `true` / `5`，翻默认后必须改成
`false` / `7`。实测坐实：M1 默认翻回 false → 红 1；M2 默认翻成 0 → 红 1；M3 键名打错 → 红 2；
**M5 = M3 + 探针方向改回** ⟹ `meshlet` 块用例**整条绿**（兜住假绿的是一条无关用例，正是"那是运气不是
护栏"）。`TEST: tests/test_meshlet_overlay.cppm` / `test_gate_lint.cppm` 一族。

### 18.12 欠账 ↔ 还债总账挂号对照（2026-10-12 记账）

**债号是唯一句柄，细节仍以本文件为权威载体**——总账只留一行 + 指针指回这里；两边都写细节 = 两边一起漂。

| 本文件 | 总账 | 一句话 |
|---|---|---|
| ④ | 债-105 | 给 α 叠加段一枚自己的门（已结案：`meshlet.overlay` + 后来的 `mode` 三值） |
| ③ | 债-106 | gate_lint 的 `Ctx` 接管整块 `meshlet`（别只挑新键） |
| ① | 债-107 | 逐 c1..c3 分立 D（同表加列） |
| ⑤ | 债-108 | 产物加 12B position-only 顶点池（175 → 71MiB） |
| ② | 债-109 | opaque 段若切 depth-D，`clusterVisible` 下标空间须按所选级重建 |
| ⑥ | 债-110 | D 扫描画质判据是一次性脚本、未入库 ⟹ 画质读数不可一键复现 |
| — | 债-111 | 文档指针护栏不查反引号内的文件名 / 符号名（已由判定 ③④ 机器化） |

#### 🔴 记账时的自查：凭记忆写指针 = 编造（2026-10-12 当场抓到 4 个）

给本节挂号时**凭记忆**写出处指针，`just checks` 全程零警告地放过了 **4 个根本不存在的名字**（工具、目录、
产物名、函数名），外加一个不存在的 imgqa 子命令；同时**性能逐级拆分记错了**，而**总和恰好对得上**。

**三条可复用的判据**：① **写指针前先 `grep -r` / `ls` 一次**——"我记得它叫 X"不是指针，是愿望。
② **对产物重算，不对摘要复述**（同一目录里躺着多轮四臂 JSON，混在一起就会写出"和对了、拆错了"的表；
挂号必须点名是哪个文件）。③ **同名 zone 有 cpu / gpu 两侧**，取错侧不报错只出歪数。

§18 第一刀四批本身 = 结案账目 **债-104**。同货币的 **债-82**（阴影段无时序摊销）**未结案**——本刀是
"减几何量"，"改更新率"那条独立可叠加的收益原样还在。

## 19. 命令数轴开工：真 MDI 的落地计划（2026-10-13）

> 本节为什么存在：§7.8 拍板 1 把命令数轴"挂起不删"，簇化轴 ★18 第一刀落地后它的前置变了 ⟹ 2026-10-13
> 恢复推进；2026-10-14 又挂起（§19.20）。代码事实全部当日读本体核对。

### 19.1 宿主改判：起手做"阴影段簇路径"，不是 §4 原写的旧 shadow 管线

三条硬依据（都是 ★18 落地之后才存在的事实）：① **条目已塌成 1**（★18-B1 全场景 1 条目）⟹ §1.2 给阴影段
算的"≈30 桶 ×4 = 120 条 MDI 调用"**作废**，簇路径下每级联 **1 次调用**，收益上限是确定数 ⟹ 阶段 A 不再
需要先测桶数。② **不经 cullDriver / DGC**（阴影走 `executePassDraws` 的通用 `segmentSpan + drawOne` 分支；
`shadowCalls` 是独立向量，注释明写"不拼进 calls 是为了不打破 GPU culling 候选序对账"）⟹ 🔴 **P3 的 `@8
PUSH_DATA` 红线（§2.2）在本刀根本够不着**。③ **depth-only ⟹ 逐位不变近乎构造性**（图集每纹素深度 = 覆盖
它的所有图元的 min，与图元序无关）⟹ 主判据可以是**零阈值逐位**。**模型段拿不到这条**（deferred 写 5 张
G-buffer，深度平局有先后歧义，§5 第 5 条）。

⚠ **改判作用域**：只改"起手宿主"，§4 的阶段划分原样。**什么实验推翻本改判**：行序不变的前提下，若 MDI
形态的阴影图**不**逐位等于非 MDI 形态 ⟹ MDI 展开与逐条 draw 在光栅/深度上不等价。

### 19.2 设计定案（实现时别再讨论）

**D1 行布局 = 24B**

```
行 i = [ gcX | 1 | 1 | objectIndex | clusterStart | meshGroupCount ]     共 24B（6 word）
        └──── 前 12B 恰是 VkDrawMeshTasksIndirectCommandEXT ────┘└ word[3] ┘└ word[4] ┘└ word[5] ┘
```

- VUID-07088：stride 必为 4 的倍数且 ≥ 12 ⟹ 24 合法（`sizeof`/`offsetof` 均当日实测）。
- 🔴 **本节原图是计划作者写错的**（画了 8 个 word 却标 24B）：执行者**发现后上报而不是照图硬填** ⟹ 只剩一枚
  `reserved0`，它后来被 ★M-3T-c 用掉（word[5] = `meshGroupCount`，§19.18）⟹ **★M-3 若要加"材质/顶点块"
  那一维得把行扩到 32B**。教训：**ASCII 布局图必须能反向数回字节数**。
- **为什么 24 不是 20**：`clusterStart` 逐 object 不同，16B 的单个 word[3] 装不下两个索引。
- 🔴 **`cascadeIndex` 不进行、走 push**：一次 MDI 调用 = 一个级联 = 一个常量。push 结构体**尺寸仍是 12B**
  ⟹ `static_assert(sizeof(ShadowMeshletDrawArgs)==12)` 不动。
- **§3 的统一公式在此就是 word0 的语义切换**：非 MDI 路 word0 = objectIndex、MDI 路 word0 = **行基址**。

**D2 门 = 新键 `meshlet.mdi_shadow`（默认 false）+ 新 SPV 变体，不是运行时 flag**

纪律出处 = §12/§13"门 = 选 SPV 变体 / 选管线条目"。编译条目 = `kdx_shader_defined(... MDI_SHADOW ...)`
（先例 = `MESHLET_DEBUG_OFFSET`）⟹ **门关用的还是今天那份 SPV 与那条条目，一字节不动** = P5 硬护栏的
构造性成立。**binding 22 → 34**（`import scene` 把 `sceneHeader` UBO 带进同一 SPV，22 重复声明 =
`vkCreateShadersEXT` mapping 冲突，实测首跑现形）。

**D3 执行器形态 = 给 `DrawCall` 加两字段，不引入 variant**

```cpp
uint32_t argsOffset = 0;   // 行表字节偏移
uint32_t drawCount  = 1;   // >1 = 一次 MDI 调用（groupCount 忽略，GPU 从行表读）
```

默认值 = 现行行为 ⟹ 既有全部聚合构造点零改动。🔴 **参数序红线**：真实签名是
`(..., offset, drawCount, stride)`（`vulkan_core.h`）。spike §6.3 的 M4 正是栽在"两个数相等 ⟹ 互换测不出
东西"⟹ 本刀把这条调用收进**唯一具名入口**，且行步长（24）与任何用例里的行数/偏移**都不相等**。

**D4 行表载体 = 每帧 CPU 填 + ring×2 host 映射**

CPU 侧行表住 `FrameDrawList`；GPU 侧由 `MeshletShadowArgsService`（kdxscene）持有 **ring×2** host-visible |
coherent buffer，usage = `INDIRECT_BUFFER | STORAGE_BUFFER`（VUID-buffer-02709）。🔴 **为什么 ring×2 而不是
"单份 + 写前依赖 barrier"**：那套的写者是 GPU，本表写者是 CPU——barrier 排不开主机写与 GPU 读，只有分帧
轮转。每帧量 ≈ 114KB，一次 memcpy（scene data 每帧拷 787KB，同量级）。**不可见行写 `gcX = 0` 而不是删行**：
行序 = 候选序恒定 ⟹ 逐位不变的前提成立；0 计数不跳号已实测 ⟹ 孔洞流合法，**不需要压紧、不需要 atomic**。

**D5 profiler 口径**：`draw.count` 改为"**逻辑 draw 条数（含 `gcX=0` 空行）**"；新增 `mdi.count`（MDI 调用
次数）/ `mdi.rows`（经 MDI 提交的行数）；`vkcmd.count` 对一次 MDI 调用记 **3 条**（不是 3N）。
**不给新口径就不许报"命令数下降"**。

**D6 本刀顺手还掉债-81 的一半**：★M-1 的 A3/A4 判据（heap + pushDataEXT + shader object + MDI 四者同时
在场且逐位/阳性对照成立）**就是"探针没走 heap"那一半的结案证据**。

### 19.3 批次与判据

| 批次 | 内容 | 判据（入账条件） |
|---|---|---|
| **★M-0 行表构建器** ✅ | `kdx/base/render_math/mdi_rows.cppm`（kdxbase 纯 CPU）：候选 + LOD 选级 + 逐级可见性 → 24B 行数组 + 聚合锚；**零消费者** | 行大小与前 12B 对账由 `static_assert` + 用例**双钉**；行序 = 候选序（打乱输入必须红）；不可见行 `gcX=0` **且其余字段照写**；出厂/门关两锚不变 |
| **★M-1 GPU 载体 + shader 变体 + 执行器** ✅ | `MeshletShadowArgsService`（kdxscene，ring×2 + heap 槽）；`MDI_SHADOW` 变体（binding 34 + `SV_DrawIndex`）；`addShadowMeshletMdiEntry`（多烘一槽）；`DrawCall` 两字段 + `drawOne` MDI 分支；profiler 新口径 | 🔴 **A3 主判据 = `mdi_shadow=true` vs 不给，终图逐位相同**；A4 阳性对照（强制全剔 ⟹ c1..c3 影子消失）；A5 收益判据（`mdi.count` = 生效级联数、`mdi.rows` = 启动对账闭式锚）；A6 `cull_replay` 三档 + `--sync` syncval errors=0。🔴 **A3 在 STRIX 上当时不可达**（毒化）→ 由 ★M-3T-a 转绿 |
| **★M-2 三机结案** | 换 NVIDIA / Intel anv 各跑一遍 ★M-1 判据 + 债-81 剩余半 | 三机 `just test-gpu` 绿 + A3 逐位；债-81 改"三机已验"。**未做**（NV 引擎级从未跑过） |
| **★M-3T-a task 化** ✅ | `SV_DrawIndex` 声明处从 mesh 搬进 task + 纯中继 task shader + 引擎侧可选 task stage | **A3 在出事机由红转绿**；门关 mesh SPV 与 HEAD 重编逐字节同 |
| **★M-3T-b mesh 循环化 ≤128** ✅ | 两枚 meshlet mesh `numthreads` 256→128 + 两段输出 `if` 改 strided 循环 + schema 常量降档 + 新护栏 | 三锚全不变 ⟹ **无需重锚**；代价 = 0 |
| **★M-3T-c task 真干活** ✅ | task 读行表拿身份 + mesh 组数，一次 `DispatchMesh(meshGroupCount,1,1)`；`gcX` 单位改 task；word[5] 用掉保留位 | 三锚全不变；task 数 13684 → 4517（**3.03×**）；syncval 三档 hazard 0。🔴 **负收益如实记**：残余 +0.35ms 不随 task 数缩放 |
| **★M-3 模型段（阶段 B）** | 🔴 **前置 = 先测 deferred 下真实桶数**（§1.2 的 312 是 2026-09-28 旧档读数）；按 §3 改 `material.slang` 的 DrawArgs 语义（**不动 DGC 布局**） | 破逐位（P5 门开档）：闭式解对拍 + `diffblock` + 红线 A 主动重锚。**挂起**（§0.3） |
| **★M-4 GPU 写行表（阶段 C）** | 级联体积测试进 compute、直写 `gcX`（消 CPU 侧 `casterInShadowVolume`） | 与 CPU 构建器**逐元素对账**（照 `meshlet_hand` 的"序，不是计数"口径）。**挂起**（§0.3） |

⚠ **A3 的诚实边界**：门关逐位是**构造性**的（那份 SPV 一字节没动）；门开逐位是**强判据而非构造**——MDI
变体是另一次编译。若 A3 红：先按 §15.3 做**通道级定位**，再区分"MDI 语义与逐条 draw 不等价"与"变体编译
漂移"。

### 19.4 与既有账的关系

**不新立债**（★M-3 的前置 = §1.2 桶数，★M-2 = 债-81）· 债-86 已结案且本刀**用不到**（阴影段主判据是零
阈值逐位）· 债-105 与本刀正交但比整条命令数轴便宜一个数量级（用户拍板插队先还，§19.7）· §8「不在阶段 A
顺手做 E」继续有效。

### 19.5 ★M-1 接缝实测（2026-10-13 主 agent 当日读本体，实现前照做，别再重查）

本节记**行表载体与 MDI 命令的规格接缝**（`spirv-dis` / `vulkaninfo` / spec 三方对读，全部当日实测）：

- **stride 合法性**：VUID-07088 要求 4 的倍数且 ≥ 12 ⟹ 24 合法；**VUID-07089（stride 覆盖）与 07090
  （drawCount 与 offset/stride 的边界）在 `drawCount == 1` 时重合** ⟹ 一条闭式判据同时守两个 VUID。
  🔴 **`drawCount == 0` 必须早退取起点**，否则 `drawCount − 1` 无符号回绕成 `2^32−1` 个 stride。
- **行容量口径 = 上界**：容量按 `3 × 1591`（每级联的候选上界）算，**收益读数按实际可切 1530**。把容量算子
  绑到 `collectShadowCasters` 的判据上 = **第三处真相源**。
- **行号语义**：`cascadeIndex` 不进行（一次调用 = 一个级联 = 常量，走 push）；行基址走 push word0；
  shader 侧 `slot = rowBase + drawID`。word[3] = `objectIndex`、word[4] = `clusterStart`
  （★M-3T-c 起 word[5] = `meshGroupCount`）。
- **旧的 ×2 口径**：`2×`（每簇 2 槽）**只准拼在 C++ 侧** `meshletTaskCount` 一处——行里直接带成品数，
  shader 里不出现 ×2。

### 19.6 ★M-0 交付记录（2026-10-13，子 agent 实现 + 主 agent 亲验）

交付 = `kdx/base/render_math/mdi_rows.cppm`(+`_impl`) + `tests/test_mdi_rows.cppm`（10 用例）+ 门 `meshlet.mdi_shadow`
（默认 false）+ CMake 登记。🔴 **零消费者、渲染路径零改动**（三档锚：出厂 `95edc8cc…` / 门关 `54e40665…`
/ `mdi_shadow=true` = `95edc8cc…`）。

三条要记住的：① 🔴 **两个写入者都假设自己是唯一的，双方各错一次**（它的还原 harness 抹掉过主 agent 注入的
变异，主 agent 又据此错判"改名没落地"）⟹ 硬前置：跑独立变异前 `pgrep -af "ninja|kdx_tests|mutate_"` +
`grep -rn MUTANT kdx/ tests/` **双检**；子 agent 的 harness 一律带"进场校验 + 还原后复核"闸门。
② **计划的图要能反向数回字节数**（D1 的 32B/24B 就是画错的）。③ 🔴 **`rowFor` 是构建器与对账器共用的唯一
映射公式**（防两侧各写一遍漂成"构建器写 gcX=0 而对账器期望 gcX=taskCount"）。代价 = **共用公式 ⟹ 任何发射
形态漂移两侧同变，`validate` 链结构上抓不到** ⟹ 对 ★M-4 有直接后果：**对账伙伴若与生产者共用公式，就不是
独立第二实现**。

**挂号（已收，§19.19）**：`checkRowCount` 的"多一行"方向（`rows > candidates` 放过 ⟹ `checkRowOrder` 是
`std::span` 上的越界读 = UB）· `meshlet.mdi_shadow` 是 `meshlet` 块里第一枚"生效条件不依赖 `assets`"的键。

### 19.7 债-105 交付记录（2026-10-13，插在 ★M-1 前，用户拍板"先还债"）

交付 = `meshlet.overlay`（默认 false，严格 bool）+ ctx 标记 + `collectMeshletOverlay` 判据进函数 +
`pickMeshletMeshVariant`（overlay 关 ⟹ 变体一律 base）+ `warnMeshletVariantInstruments` + 9 用例。
读数：两臂 counters 6601/19994 vs 8172/24707、同批差 **1.541ms**、三锚逐位命中。债-105 已结案。

四条要记住的：① 🔴 **"关 overlay" ≠ "关条目"**：叠加条目同时是 β-1 原位取代的宿主 ⟹ 把 `bakeMeshletEntries`
一起挪到 overlay 门下 = **switch 静默失去宿主**（取代变零、回到旧路径、无任何错误信号）。② 🔴 **叠加仪器是
"条目级"SPV 变体位 ⟹ 它本来就能改掉产品取代路的几何**（`debug` 变体把 clip.z 拉向相机）⟹ overlay 关时
**强制 base + 告警**。推广：**凡是"条目级"的位，都要问它的宿主被谁共用**。③ **主 agent 的 A6 判据写错了一格**
（`overlay=true + tint=true` 物理上不可能变图——TINT 不动深度、共面、`eLess` 零写入）；执行者**没有为凑绿
放宽判据**而是上报换正确口径（`+coplanar=equal`）⟹ 给"叠加形态"立阳性对照时，**先问该变体改不改深度**。
④ **变异必须"能编过、只坏语义"**；"构建红"不是抓到了，是没测。

**★M-1 接线前的三条新前置**：🔴 **新增管线条目必须纯追加**（插到旧条目之前 ⟹ `shadowMeshletPipelineIndex`
指向的条目变了 = 护栏静默破）· `renderListSystem` 贴着 120 行红线（要扩 `meshletActivations` 的返回或再抽
函数，别直接加行）· `test_shadow_lod_emit` 那条覆盖缺口已就地更正。

### 19.8 ★M-1a 交付记录（2026-10-13，子 agent 实现 + 主 agent 亲验）

交付 = `kdx/scene/scene_runtime/meshlet_shadow_args.cppm` 环层 + 服务层 + `mdi_rows.cppm` 补四个纯算式
（含 🔴 `RowLocation` = 同源 pair 唯一产地）+ 设备用例 5 条 + 测试专用 SPV。**零消费者**。

四条要记住的：① **容量口径被执行者纠正**（按上界 `3 × 1591`，收益读数按实际可切 1530；见 §19.5）。
② **07089 与 07090 在 `drawCount == 1` 时重合**，且 `drawCount == 0` 必须早退取起点（这两点定案时都没写）。
③ **设备侧的"自证回路"不等于债-81 结案**：用例真发了一次 `vkCmdDrawMeshTasksIndirectEXT`，但走的是**测试
自己的**描述符形态 ⟹ **heap 那一半仍归 ★M-1b 的 A3/A4**。④ 🔴 **本批留下的唯一新坑 = 启动时序接缝**
（`argSlot()` 要等注册之后才有，而条目烘焙在注册之前）⟹ 正确解法 = **领槽前移、buffer 与描述符留后**，
别为了凑槽号去猜启动期算不出的行数。

**挂号（已收，§19.19）**：共享 gpu 夹具 `ai.allocationSize = bytes` 取的是入参而不是
`req.size` ⟹ 非 64 倍数尺寸踩 bind VU、症状是**回读全 0**（收账时普查发现同形态有 **4 处**）。

### 19.9 ★M-1b 交付记录与**根因**：`SV_DrawIndex` 在 mesh stage 毒化后续 mesh draw（2026-10-13）

**状态：代码面六件全部落地且构建/检查全绿，但 A3 主判据红 —— 根因已定位到驱动。**

已实测为**正确**的部分（下一个人别再查）：条目纯追加（新 475 / 旧 474 / `entries_total=476`）· 段与行
（`segments=3`，每级联 `rowCount=1530`，`row0` 真值非零）· 同源 pair（`argsOffset = rowBase × 24` 三级联全对）·
上传 · 命令数口径自洽（门关 19994 / 开档 6452 / `draw.count` 6674）· 门关逐位不变。

**根因（单变量二分矩阵，同一次构建）**：只要 mesh 入口**声明**了 `DrawIndex`，同提交里后续所有
`vkCmdDrawMeshTasksEXT` 直接 draw 就**不产出任何像素**（主视图 bistro 整块消失，`diffblock` 34.27% 像素、
单个 315,692px 连通域、最厚 150px = "整块没了"）。不声明 ⟹ 正常；夹住行号无效 ⟹ **不是越界读**。
🔴 **不是我们的用法错**（`DrawIndex` 在 mesh/task 阶段的内置清单里；drawCount 相关 VUID 只有 07088/07089/
07090 已核）⟹ **驱动缺陷**（RDNA3 无硬件 mesh shader，走仿真路）。

**连带发现（对判据设计有直接影响）**：`--set meshlet.shadow_lod=-1` 与出厂只差 **3670 px = 0.398%**（600 个
碎连通块、无整块）⟹ 那才是 c1..c3 簇阴影在交付机位的真实可见足迹。所以：① A3「逐位不变」**不是空判据**；
② 但它被 bistro 整块消失（34%）完全淹没，A3 红的时候**看不出阴影对不对**；③ A4 阳性对照在本批**必然只出
3670 px 量级**的差。

**下一步三选一**（当时的）：① 门保持默认关 + 提 Mesa issue + 等 ★M-2；② 改走 **task shader 路**；③ 换宿主。
**②已判毕成立（§19.15）**。

### 19.10 ★M-1b ANV 验证（2026-10-13，Intel Arc Pro B50 / Mesa 26.2.3）

**结论：M-1b 在 ANV 上工作 —— RADV 那条红坐实为驱动缺陷，代码面没有机器相关的潜在问题。**
A3 逐位相同（`56f2ff18…` = `56f2ff18…`）· A5 读数与 8060S 机**逐字同**（`vkcmd=6452 mdi.count=3
mdi.rows=4590 draw.count=6674`）· A4 形态（碎差无整块）· A6 syncval errors=0 · `test-gpu` 32/32。

⚠ **两条机器绑定读数**：行表 heap 槽号（8060S = 8258、本机 = 8234）与 LOD 细节足迹（3670 vs 46 px）
**都只作单机对照锚，不是跨机契约**；跨机只比形态。

### 19.11 ★M-1b NVIDIA 验证（2026-10-13，RTX 5090 / driver 615.71.09）

两条相互独立的结论：① **MDI 状态在 NVIDIA 上工作**（`test-gpu` MDI 族 12/12，含自证回路真发
`vkCmdDrawMeshTasksIndirectEXT`）⟹ NV 没有 RADV 那味毒化。② **引擎级 A3 在 5090 上当时跑不了，且与
上屏/离屏无关**：两枚 mesh shader 声明 `numthreads(256)`，而 NV `maxMeshWorkGroupInvocations = 128` ⟹
`vkCreateShadersEXT` 被 VVL 点名 **VUID-RuntimeSpirv-MeshEXT-07295/07298 真超规**，调用照进 ICD 后在
`libnvidia-gpucomp.so` 内 SIGSEGV ⟹ **崩点在任何 draw 之前**（后由 ★M-3T-b 拆除该墙）。

连带：`VK_EXT_headless_surface` NV ICD 不提供 ⟹ 5090 上离屏冒烟当时不可用（**2026-11-24 更新**：现在
`headless_backend="auto"` 会退 surface-less、`just smoke-dgpu-wsi` 用 vendored Mesa WSI Layer 伪造 headless
surface；两条 NV 离屏路的 `/shot` 逐位相同 → `docs/机器档案/gentoo-9950x.md`）· NV 的 DGC
`graphicsIndirect=true`（三机唯一）⟹ ★M-2 execute 路前提成立 · 5090 的 `test-gpu` 28/32，红 4 条全是既有
Mesa golden 换机（无一条 MDI 族）⟹ ★M-2 的"三机绿"要先把那四条改成**设备相对断言**。

### 19.12 四机矩阵与 §19.9 根因**修正**：RADV 毒化 = STRIX_HALO 特有（2026-10-13）

本机核显 **RAPHAEL（gfx1036，同 Mesa 26.2.3）上 ★M-1b 逐位绿**（diff = 0 px，MDI 真在跑，读数与 §19.9 逐字
同）⟹ **§19.9「RDNA3 仿真路驱动缺陷」定性过宽，修正为：同版本 Mesa 在 gfx1036 仿真路上正确、gfx1151 上
毒化 = STRIX_HALO 特有的仿真路径缺陷**。给 Mesa 提 issue 时**靶要钉 gfx1151 + DrawIndex-in-mesh**，并附
RAPHAEL 绿作对照。

> 🔴 **能力列的唯一现读口** = `smoke` 摘要的 `设备规格` 行（§2.4）。别把四机上限手抄进文档——换机就漂。

**对"走 task 传统路能否三家都过"的分析**：NV 的墙是 mesh 线程数（与 task 无关）⟹ 只靠 task 救不了 NV；
真正要救的只有 STRIX ⟹ 唯一可能"三家都过"的形态 = **task 化 + mesh 循环化 ≤128**。🔴 **原本写"一次重做
两件事"是错的**：两件事耦合点为零，而 ≤128 影响面大一个量级（动主 pass + schema + 闸门）⟹ **拆两批**
（★M-3T-a / ★M-3T-b），两批都已落地。

**前置①（机制探针）**：`tests/test_mdi_task_probe.cppm` + 三枚 SPV（task/mesh 分模块编译规避 slang#10123 的
NV 越界读坑；`numthreads(1,1,1)` 全档 ≤128）⟹ 四条用例 × 三设备 = **12/12 绿**。判据骨架 = task 侧
DrawIndex 递增 + payload 通路同源自证 + 孔洞不跳号 + **守卫探测器**。变异验红两条（含一条"control 也红"的
可分辨签名）。**证据边界**：本机三设备的守卫绿只证"机制无障碍"，STRIX 的裁决必须去出事机跑。

### 19.13 STRIX 复跑裁决：`task_probe_poison_guard` 的绿是**空的**（rig 层测不出这种毒化）

**裁决：rig 层的"绿"与"失明"不可分辨。** 4/4 passed 成立的前提从未被量过：守卫绿只说"这次提交里后面的
draw 画出来了"，而这个 rig 到底测不测得出这种毒化，从没验过。

**两条阳性对照（新增，长在 `test_mdi_drawindex.cppm`）**：同提交 MDI → 直接 draw、**跨 render pass** 两种
形态 ⟹ STRIX 上**都复现不出**毒化。四条结构假设（经典管线 / 1 线程 / 同 pass / 同管线）逐一排除；
**唯一没量的结构差 = descriptor heap**（补它基本等于把引擎机制搬进测试，不划算）。

🔴 **纪律沉淀（跨用例形态的阳性锚点）**：**守卫型用例的"绿"必须配一条"本设备测得出"的阳性对照**，否则
"绿"与"失明"不可分辨。锚点不能只锚"数据通路通"，还要锚"**探测器会响**"。写不出反向断言时，至少把读数
`MESSAGE` 出来并把"绿不等于通过"写进用例头注释与裁决卡。

**下一步 = 引擎级最小 task 探针**（比"组合手术"便宜一个量级，只回答那一个会决定一整批去向的问题）。

### 19.14 ★M-3T 引擎级最小 task 探针（**实现就绪规格**，当日已在出事机执行 ⟹ 结论 §19.15）

**唯一要回答的问题**：`DrawIndex` 声明在 **task** stage 是否也毒化后续 mesh draw？
**唯一判据**：主视图那栋 bistro **在不在**（不是逐位相等——阴影在这个探针里故意错的）。

**为什么"最小"**：task 恒发 1 个 mesh group、不读行表；mesh 变体**不声明** `DrawIndex`、继续读 push 的
`rowBase` ⟹ 行表 / 执行器 / 采集侧 / profiler / A5 闭式锚**全部零改动**。

⚠ **探针的两个可复用规矩**（后来都验证过）：① 🔴 **本探针唯一的假绿来源 = DCE**——必须先用 `spirv-dis`
确认 task SPV 里真有 `BuiltIn DrawIndex`（`grep -c` = 1），否则"编译过了"什么都证明不了。② **mesh 侧
payload 必须真读一次**（否则 slang 会把资源从入口接口整个裁掉）。

**处置（用户拍板：全部 revert，知识只留文档）**：下一批尚未拍板，留一套无消费者、无测试、且已把
`RenderPipeline` 构造顶过样式阈值的死代码不划算；可重做的知识（slang 拼写、payload 两侧真读、DMI、
NO_TASK 反向 VUID、nextStage 链）全部落在本节 + §19.15。

### 19.15 ★M-3T 执行记录与裁决：**task 入口声明 DrawIndex 不毒化** ⟹ 选项② 成立

**裁决**：`DrawIndex` 声明在 **task** 入口（mesh 入口不声明），同提交后续 mesh draw 正常产出像素，主视图
G-buffer **逐 bit 未动** ⟹ §19.9 的毒化收窄到"**在 mesh 入口**声明"。

**前提自检（全过；任一不过则结论不成立）**：① task SPV 里有 `BuiltIn DrawIndex`（`grep -c` = 1）· ①′ 三枚
mesh SPV 的 builtin 面没漂（非 MDI 那份 = 0、MDI = 1、带 task 那份 = 0 且 payload 在入口接口里）· ② MDI 真在
下发（`mdi.count=3 / mdi.rows=4590`）· ③ 条目序没漂 · ③′ **task 句柄真建了**（`handles` 958 → 961，多的那枚
正是 task）· ④ 图必须不同于毒化那格。

**读数**：探针臂终图 = **`da768bfb…`**（= "门开 + 不发 MDI 命令"那一格 = "bistro 在"），成因自洽：task 恒发
1 组 + 🔴 `SV_GroupID` 在 task 之下是**本 task 内的局部 id** ⟹ 恒 0 ⟹ 每 draw 只画第一个簇。`diffblock` 无
bistro 消失签名。🔴 **探测器会响**：同 session 用改前构建复现，`diffblock` 打出的正是 §19.9 记录的三个数
⟹ 响与不响可分辨。**零阈值仪器定案**：`gbuffer_albedo`/`metalrough` 两臂**逐字节相同**
（`ea84ed5e…` / `7df898fd…`）⟹ 主视图几何一 bit 未动。**task 真跑了的阳性对照**：shadow1/2/3 GPU 时间戳高于
同次出厂对照（多出来的正是每 mesh 组一次 task 调用）。

**附加实验（超出规格，主判据不受污染）**：把 mesh 的 `drawID` 换成 payload 值 ⟹ 终图与出厂只差
**2721 px = 0.295%** ⟹ **task→mesh 的 payload 通路在 gfx1151 上通，`SV_DrawIndex` = 正确段内行号**。
⚠ 证据边界：这不是 A5 级闭式判据，只证"行号对到让阴影几乎复原"。🔴 **流程账**：先按规格出主判据 → 再追加
实验，**主判据没有被追加实验回头改写**；红线当时防的是"把探针做成手术"。

**给 Mesa issue 的再收窄**：排除"`DrawIndex` builtin 本身在 gfx1151 仿真路上坏了"，嫌疑钉在 **mesh 阶段的
DrawIndex 取值路径**；叠加 §19.13 的"唯一未排除结构差 = `VK_EXT_descriptor_heap`"；gfx1036 逐位绿 = 家族对照。

### 19.16 ★M-3T-a 落地：**task 化上线，A3 主判据在出事机由红转绿**（2026-10-13）

**一句话**：把 `SV_DrawIndex` 的声明处从 **mesh** 入口搬进 **task** 入口之后，`mdi_shadow=true` 与门关
**终图逐位相同**（`95edc8cc…`）——§19.9 那张"门开 = bistro 整块消失"的红判据转绿。一条零阈值判据同时证明
两件事：**没毒化** + **MDI 语义等价**。

**形态：`gcX` 的「单位」变了、数值没变** ⟹ 行表/执行器/采集侧/A5 锚零改动（改前单位 = mesh 组数，改后 =
task 数，每 task 恰好发 1 个 mesh group）。🔴 **task 不是"多余的一层"**：spec 里 mesh 阶段的 `WorkgroupId` =
"position within the current mesh task"，每 task 只发 1 组 ⟹ mesh 侧 `groupID.x` **恒 0**，旧派发契约里它承担
的那一维**必须**由 task 的 `SV_GroupID` 经 payload 转交，否则每个 draw 只画第一个簇（§19.15 探针"阴影故意
画错"的根因就是这条）。

改动 7 处（task shader 纯中继 / mesh 改收 payload / CMake task target / `PipelineSpec::taskSpv` +
`ShaderEffect::taskStageSpv`（末尾追加 + `= {}`）/ `loadShaderEffect` 非空才读 / `RenderPipeline` 可选第三句柄
+ `NO_TASK_SHADER_BIT` 条件化 + `bindShaders` 第 5 槽 / 管线表加第四元素）。另：`shader_hot_reload_impl.cppm`
**跳过带 task 的条目**并出声（否则 mesh 在等的 payload 无生产者 = 静默画错）。

**判据**：A1/A2 不变 · **A3 门开 = `95edc8cc…` 逐位相同** · 门关 SPV 与 HEAD 重编**逐字节相同**（`cmp` 过）·
task 产物 `BuiltIn DrawIndex` + `BuiltIn WorkgroupId` 计数 = **2** · **A4 构造性成立**（task 若没跑就没有
mesh 组 ⟹ 影子消失 ⟹ 必不等于出厂）· A5/A6/A7 全中 · `handles` 960 → 961。

**变异验红两条**：`p.slot = 0u` → `0d0a17fc…`、`p.drawID = 0u` → `da768bfb…`，两个维度各退化成一个**此前
已独立观测到**的形态 ⟹ 实现路径没有第三条歧途。

🔴 **代价口径**：本机 `frame_p50` 同一份代码连续两跑能差 0.69ms（GPU zone 只差 0.014ms）⟹ **A/B 判据只能用
直接消费者的 GPU zone，`frame_p50` 在本机不可用**。**本形态买到的是"能用"，不是"更快"**（+0.57ms GPU）。

**三条纠错/教训**：① §19.14 那条"必须加不可折叠守卫防 DCE"是**多余的**（payload 输出存储本身足以让两个
builtin 留在接口里；生产形态因此是干净中继）。② 🔴 **"没有这个 stage"和"这个 stage 解析失败"不能用同一个
值表示**（落地时都写 `std::nullopt` ⟹ 全部 479 条条目误判成解析失败、退回全烘、启动刷屏，而**终图逐位不变**
⟹ **A3 照样绿，唯一信号是人眼扫到 `warnings=479`**）⟹ **可复用的判据学结论：逐位图像判据对"启动面/性能
回归"和"朝正确方向失效的过滤"天然失明 ⟹ 验收必须同时看 smoke 的 `warnings` 计数**。`TEST:
tests/test_shader_mapping.cppm`。③ **纯函数就该在 `just test` 里测**（按分层判据从构造函数抽成具名函数导出，
顺带把复杂度降到阈值内）；判据产物 `tests/shaders/mapping_task.task.slang` 的唯一职责 = 声明一个 tests 里所有
mesh/frag 都不声明的 binding（**否则"task 的声明进不进并集"两种实现给出同一个集合，测不出来**）。

⚠ **一条未归因的单像素离群**（`DOC:`，别再当新账）：门开首跑出现过一次 1 个像素 / 1 字节的差异（不足 1 个
sRGB 台阶，U(2)=0 PASS），此后 20 次复跑全部回到出厂锚。**处置**：A3 撞哈希不符时先 `imgqa diffblock` 看
厚度分布再定性；单像素亚台阶属未归因环境级离群，成片/成域差异才算真红。不立债。

### 19.17 ★M-3T-b 落地：两枚 meshlet mesh 线程数 256→128 + strided 循环（2026-10-13）

**一句话**：`meshlet.mesh.slang` 与 `shadow_meshlet.mesh.slang` 的 `[numthreads(256)]` 降到 **128** 并把两段
输出 `if` 改成 strided 循环，schema 常量同步降档 ⟹ NV 的 `vkCreateShadersEXT` 超规墙拆除，而**三枚逐位锚
全部不变**（出厂 `95edc8cc…` / 红线 A `54e40665…` / 门开 = 出厂），**代价 = 0，无需重锚**。

**为什么拆两批跑**（b1 阴影 / b2 主 pass）：改法同构但风险面差一个量级——b1 只改阴影那一枚，**唯一目的**是用
最小面把"128 线程循环化会不会引起 slang fp 重排漂移"隔离实测；b1 三锚全中 ⟹ b2 照抄的风险已被前置证明压低。
（b1 若漂，b2 就要换方案，例如降 `kTaskTris` 让线程数 ≥ 输出元素数。）

**改法要点**：`numthreads` 直接吃 schema 常量（`kMeshletMaxWorkGroupInvocations`，`meshlet_spec_checks` 规则 1
自动把 `numthreads` 与 schema 绑住）；新护栏「任一 `.mesh.slang` 的 `numthreads` ≤ 设备下限」（三条失效路径
出声）；五枚 SPV 全 `LocalSize 128 1 1`。

⚠ **顺带纠正一条旧口径**：本机 STRIX 的 `maxPreferredMeshWorkGroupInvocations` 只有 128（硬上限 256）
⟹ 降 128 **不只是迁就 NV**，RADV 自己的推荐档也是 128。

### 19.18 ★M-3T-c 落地：task 从"每 mesh 组一枚"收成"每 draw 一枚"（2026-10-13）

**一句话**：task 不再只当中继，它现在**读行表**拿身份与 mesh 组数、一次 `DispatchMesh(meshGroupCount,1,1)`
发完整批 ⟹ 每级联 task 数 **4724 → 1530（3.03×）**，三枚逐位锚全部不变。

**形态（三处协同，中间态是坏的，故一批做完）**：行表 word[0] `gcX` 单位从 mesh 组变 **task**（`可见 ? 1 : 0`）·
word[5] `reserved0` → **`meshGroupCount`**（与可见性无关照写）· task 读 word[3]/[4]/[5]、payload 只带
`{objectIndex, clusterStart}`、**不再声明 `SV_GroupID`** · mesh 派发序号**回到 `groupID.x`**（spec 语义 =
"position within the current mesh task"，取值域逐值等于旧 mesh 组号）、**不再声明 binding 34**。

两个设计收益比原计划更干净：① mesh 的 `groupID.x` 复活 ⟹ **MDI 与非 MDI 两条路径的算式完全同形**，两段
`#ifdef` 收成一行；② **行表契约的 shader 侧拼写从两份收成一份**。🔴 ×2 仍只拼在 C++ 侧 `meshletTaskCount`
——行里直接带成品数，否则就是第三个真相源。

**判据**：三锚全不变、三次 smoke `warnings=0` · task SPV `BuiltIn DrawIndex` = 1 / `WorkgroupId` = **0**（本批
改判据，★M-3T-a 是 2）· mesh MDI 侧 binding 34 引用 = 0 · `draw.count` 口径自洽 · syncval 三档 hazard 0。

**收益实测**：c1/c2/c3 行数 1530 各，task 数 1530/1511/1476，Σ = **4517**；`sumMeshGroupCount`（13684）是
**跨形态对账量**（逐条形态的 Σ groupCount 必须等于它）。

🔴 **负收益：task 化在 GPU 侧仍是净亏，且残余不随 task 数缩放。** 门关 1.519/1.504 → 门开 **1.851/1.864**
= **+0.35ms**（★M-3T-a 形态是 +0.50ms）。task 数降 3.03× 只收回 0.15ms ⟹ 残余是 amplification 阶段本身插进的
**依赖级**。结论落定：**本机（GPU-bound）上 MDI+task 的阴影段比逐条 draw 慢 0.35ms**；门保持默认关的理由
从"没量过"变成"**量过了：GPU 侧净亏**"。★M-3T-c 原定的量化目标**没达成**，如实记，别读成"再优化一下就好"。

**两条被当场抓出的错（不骗逐位判据，但会骗人）**：① **`sumMeshGroupCount` 口径写错**（第一版按全部行求和 ⟹
一位不变 = 死数）⟹ **新加聚合锚必须当场看它会不会随它声称要反映的那个量动**。② **收益没有运行期计数器**
（`mdi.count`/`mdi.rows` 有，task 数没有，只能靠一次性探针取数）已挂 **债-113**。

**测试面**：`reserved0 == 0` 那类断言在新语义下是错的 ⟹ 换成"word[5] = 候选的 meshGroupCount 且不可见行照
写"。三条新用例：`Σ gcX == rowCount − emptyRows`、`sumMeshGroupCount` 只算可见行、**只换 word[5] 的两行互换**
必须红 invariant 4。🔴 **tag 公式的单射性不是天生的**（`obj×16 + start×4 + groups` 会进位）——主 agent 补断言
时当场撞出一格碰撞，故把覆盖面写成"单字段错位 + 整体错一格 word"并写进注释。**一条如实申报的存活**：M23
（3b 判据短路）红 0 条 ⟹ **3b 目前是哨兵不是判据**，组合变异 M24 红 10 条说明哨兵短路不静默。

**边界**：本机不是 NV ⟹ "NV 上现在能跑 MDI"仍是**推定**（墙拆了，但没人替 NV 跑过 A3）→ 债-81。

### 19.19 收尾批交付记录（2026-10-14：收 §19.6 / §19.8 两条挂号 + 债-113 计数器 + 文档纠状态）

不动渲染。① §19.6 的"多一行"挂号：`checkRowCount` 已是 `!=`，补"锚诚实 + 多一行"用例与显式前置。实测
结论 = 旧判据面对 `!=`→`<` 漂移**完全静默**（㉔ 红 1 条），而前置的价值是**归因**不是检出。② §19.8 的共享
夹具尺寸挂号：普查发现**同形态 4 处**，同批改完，未编号即结案。③ **债-113**：`mdi.tasks` 等计数器进
profiler。④ **文档纠状态**：§4/§10.5 的"计划内"改成交付状态（"已交付 ≠ 出厂开着"这条口径就是本批立的）。

### 19.20 命令数轴去向定案（2026-10-14 用户拍板：★M-3 / ★M-4 挂起）

**裁决**：阴影段 MDI（★M-0 / ★M-1 / ★M-3T-*）**已交付的部分保留**，门 `meshlet.mdi_shadow` **保持默认关**；
**★M-3（模型段 MDI）与 ★M-4（GPU 写行表）挂起**，不排期；Mesa issue 暂缓。

**🔴 定案依据不是"bistro 上 GPU 净亏 0.35ms"**——用户明确**不按 bistro 帧时间计价**，在意的是「这套架构能否
适配更复杂模型」。§19.18 那条净亏读数**保留为事实**，但它**从来不是冻结理由**：**真正把它按死的是债-140**
——六天后（2026-10-20）查实的"阴影段真 MDI × mesh 取数链在 gfx1151 上概率性 CP 挂起、要 MODE2 全 GPU 复位"
（引擎外复现 12/14）。概率性挂死不是"这台机上不划算"，是"这台机上不可用"。
另外，task-economics 那段（剔除率 × fan-out 两个乘数同时最坏、残余依赖级不随 task 数缩放）解释的是**另一件事**
——"别再往 task 方向优化"，不是"为什么冻结"。

**债-140 已随上游修复结案 ⟹ 本线的重启门改成一组可执行判据（①–⑤）→ §0.3**，别再拿"等想起来再说"当条件。

**挂起项与重启条件** → §0.3（唯一载体，别在两处各写一份）。**优先级换轨的触发点**：普查规模上限发现三堵
写死的墙（对象矩阵表 4096 / bistro 用掉 39% ⟹ 最多装 2 个 bistro；纹理段与对象表两处常量注释自陈按 bistro
反推）。用户裁决 = **不处理**（"直接 throw 是最好查的"，撞上是启动期报错而非静默错）——登记为**降级项**
（触发条件 → 总账 §3「规模上限清单」），优先级让给**把 compute shader 纳入声明式渲染图**。
