# Mesh Shader 工作组规格跨厂商调研（workgroup / preferred / payload / 输出）

> **一句话**：`maxMeshWorkGroupInvocations` 是**硬上限**，`maxPreferredMeshWorkGroupInvocations`
> 才是**性能档**。三家在这两个数上分别是 NV `128 / 32`、AMD `256 / 128`、Intel `1024 / 16` ⟹
> 本仓写死的 `128 线程` 只是"能建出 shader 的可移植下限"，在 NV 上偏离推荐档 4×、在 Intel 上
> 偏离 8×，只有在 AMD 上恰好是推荐档。**结论不是"立刻改成 16"，而是"别再把它当调优目标"。**

- **数据口径**：本机 `gentoo-9950x`（三卡同机），2026-11-25 现读，`vulkaninfo`；
  Mesa 26.3.1（RADV / ANV）、NVIDIA 620.73.04。
- **源码口径**：Mesa `main` 分支 `src/intel/vulkan/anv_physical_device.c`、
  `src/amd/vulkan/radv_physical_device.c`（行号为 2026-11-25 拉取时）。
- **spec 口径**：本地 `Vulkan-Docs` 克隆 `chapters/limits.adoc`。
- **8060S 不在本机**：它的数值只来自 `docs/机器档案/strixhalo-gentoo.md` 与引擎启动日志
  （`max=256`，`preferred=128`），本文不冒充现读。
- **本文只记调研，不改任何代码。** 改造方案在 §6，落地前另行开任务。

---

## 1. 现读矩阵（同机同命令，三卡并排）

| 字段 | AMD Raphael（RADV / RDNA2） | Intel Arc Pro B50（ANV / BMG-G21） | NVIDIA RTX 5090 |
|---|---|---|---|
| `maxMeshWorkGroupInvocations` | **256** | **1024** | **128** |
| `maxMeshWorkGroupSize` | 256³ | 1024³ | 128³ |
| `maxPreferredMeshWorkGroupInvocations` | **128** | **16** | **32** |
| `maxTaskWorkGroupInvocations` | 1024 | 1024 | 128 |
| `maxPreferredTaskWorkGroupInvocations` | 64 | 16 | 32 |
| `maxTaskPayloadSize` | 16 384 | **65 504** | 16 384 |
| `maxTaskSharedMemorySize` | 65 536 | 131 072 | 32 768 |
| `maxMeshSharedMemorySize` | 28 672 | **131 072** | 28 672 |
| `maxMeshPayloadAndSharedMemorySize` | 45 056 | 196 576 | 28 672 |
| `maxMeshOutputMemorySize` | 32 768 | 32 768 | 32 768 |
| `maxMeshOutputVertices / Primitives` | 256 / 256 | 256 / 256 | 256 / 256 |
| `maxMeshOutputComponents` | 128 | 128 | 128 |
| `maxMeshOutputLayers` | 8 | 2048 | 2048 |
| `meshOutputPerVertexGranularity` | 1 | 8 | **32** |
| `meshOutputPerPrimitiveGranularity` | 1 | 8 | **32** |
| `prefersLocalInvocationVertexOutput` | **true** | false | false |
| `prefersLocalInvocationPrimitiveOutput` | **true** | false | false |
| `prefersCompactVertexOutput` | **true** | false | false |
| `prefersCompactPrimitiveOutput` | false | false | **true** |
| `maxComputeWorkGroupInvocations`（对照） | 1024 | 1024 | 1024 |
| `maxComputeSharedMemorySize`（对照） | 65 536 | 49 152 | 49 152 |

复现（本机）：

```bash
vulkaninfo 2>/dev/null | awk '/deviceName/{dn=$0} /maxMeshWorkGroupInvocations|maxPreferredMeshWorkGroupInvocations|maxMeshSharedMemorySize|maxTaskPayloadSize|meshOutputPer.*Granularity/{print dn" | "$0}' | sed 's/^\s*//' | sort -u
```

---

## 2. Intel 为什么报 1024——源码级证据

ANV 的 mesh 块里**直接把 compute 的上限抄了过来**，不是按 mesh 单独算的：

```c
/* src/intel/vulkan/anv_physical_device.c，VK_EXT_mesh_shader 段 */
const uint32_t max_workgroup_size = 1 << 10;   /* 1024，与 maxComputeWorkGroupInvocations 同值 */
...
props->maxMeshWorkGroupInvocations = max_workgroup_size;
props->maxMeshWorkGroupSize[0] = max_workgroup_size;
```

对照 RADV（同一结构体的同一字段，注释写死了原因）：

```c
/* src/amd/vulkan/radv_physical_device.c */
.maxTaskWorkGroupInvocations = 1024,
.maxMeshWorkGroupInvocations = 256,        /* Max NGG HW limit */
.maxPreferredTaskWorkGroupInvocations = 64,
.maxPreferredMeshWorkGroupInvocations = 128,
```

⟹ **真正的分水岭不是"1024 这个数"，而是"有没有在 compute 上限之上再压一档"**：
1024 是三家的 compute 共同上限；NV 压到 128，AMD 压到 NGG 硬件上限 256，Intel 没压。

> ⚠ 这是最能说明"复用 compute 线程组信封"的一条证据，但**不要**拿"Intel 的 compute 参数和
> mesh 参数长得一样"当论据——共享内存那一半就不一样（见 §5）。论据只成立在 invocations 上。

---

## 3. `preferred` 才是设计档：16 / 32 / 128

`VkPhysicalDeviceMeshShaderPropertiesEXT::maxPreferredMeshWorkGroupInvocations` 的 spec 定义
（`chapters/limits.adoc`）：

> the maximum number of mesh shader invocations in a single workgroup that is **preferred by the
> implementation for optimal performance**. The value is guaranteed to be a multiple of a supported
> subgroup size.

三家的取值与厂商自己给的机理：

| 厂商 | preferred | 依据 |
|---|---|---|
| Intel BMG | **16** | ANV 源码在该赋值上方就写着 `/* SIMD16 */`；Xe2 的矢量引擎原生 512-bit（16×FP32），16 线程 = 一条硬件线程装下整个组，不走 SLM 同步 |
| NVIDIA | **32** | 现读值；恰好一个 warp。**"硬件只有 32 线程"是错的**（见 §7 勘误）——能证的只有"单 warp 是甜点" |
| AMD RDNA | **128** | RADV 显式给 128；NGG 硬件上限 256，preferred 取一半 |

本仓现状对照（`kdx/shaders/meshlet.mesh.slang`、`shadow_meshlet.mesh.slang`）：
`[numthreads(128,1,1)]`，两条 strided 循环步长同为 128。

| 机器 | 我们的 128 相对 preferred |
|---|---|
| AMD（含 8060S） | 1×（恰好命中） |
| NVIDIA | 4×（32 → 128） |
| Intel | 8×（16 → 128） |

🔴 **偏移量 ≠ 性能差。** preferred 是 hint，不是保证；它描述的是"这个形状厂商认为最省"，
不等于"别的形状一定慢"。128 线程在 NV 上可能是 4 个 warp 里有一个在等，也可能是完全打满。
**这条只能实测，不能由本表直接推结论。**

### 3.1 三家的 preferred 各在回答**不同的问题**（机理判定）

横向比数值大小没有意义——它们不是同一个量的三个样本，而是三个不同问题的答案：

| 厂商 | preferred 回答的问题 | 判定 |
|---|---|---|
| Intel | **一条矢量引擎装几个线程？** | **对，且最硬**：ANV 在该赋值正上方写着 `/* SIMD16 */`；Xe2 矢量引擎 512-bit（16×FP32）⟹ 16 线程整组落在一条硬件线程里，组内交换走寄存器（subgroup）不走 SLM，也不需要跨线程 barrier。这是驱动作者自己写下的理由 |
| NVIDIA | **一个 warp 装几个线程？** | **观察对、机理错**：`preferred=32` 属实，但"硬件只有 32、>32 靠编译器模拟"没有依据且与现读 `max=128` 矛盾（见 §7-3）。准确说法 = **warp 是自然/高效粒度，不是能力上限** |
| AMD | **一个 meshlet 要几个线程？** | **方向对、因果是推断**：RADV 里 128 是裸常量、**无注释**。`prefersLocalInvocation* = true`（spec：输出下标 == `LocalInvocationIndex` 时最快）支持"一线程一顶点/一图元"，与"凑够一个 meshlet 才填得满 NGG 图元管线"自洽；但 128 **不是"一个 wave"**（wave32 下 4 个、wave64 下 2 个）⟹ 它更像"一个 meshlet 的量"而非"一条 wave 的量" |

**支持"NV 以 warp 为自然粒度"的两条旁证**（能支持方向，不能支持"硬件锁死 32"）：

- `VK_NV_mesh_shader`（NV 自己的旧扩展）的 spec 最小值是 **32**，不是 128 ⟹ NV 当年只肯承诺
  "一个 warp 的量"；
- `meshOutputPerVertexGranularity = 32` ⟹ 顶点输出按 32 个一组分配，与 warp 粒度一致。

⚠ **方法论修正**：用"Intel 的 compute 参数和 mesh 参数长得一样"来破案，结论对、推理不成立——
共享内存那一半根本不像（Intel mesh SMEM 131 072 vs compute 49 152，见 §5-2）。真正破案的是源码里
`maxMeshWorkGroupInvocations = max_workgroup_size`（`1 << 10` 字面量拷贝）这一行，即
**Intel 没有在 compute 上限之上再压一档**（NV 压到 128、AMD 压到 NGG 的 256）。

⟹ 统一说法：**preferred = 厂商宣称的"自然执行单位"，但单位本身随架构而变**（一条矢量引擎 /
一个 warp / 一个 meshlet）。本仓的 128 不追任何一家的粒度，它追的是"能建出 shader 的可移植下限"
——这正是 §4 要拆开两个语义的原因。

---

## 4. 我们为什么写 128——以及这个理由哪里已经过期

`kMeshletMaxWorkGroupInvocations = 128` 的合法出处只有一条：

- `VK_EXT_mesh_shader` 的 `maxMeshWorkGroupInvocations` **spec 最小值 = 128**
  （`limits.adoc` 最小值表；`VK_NV_mesh_shader` 那版最小值是 32）；
- NV 恰好只给 128 ⟹ 128 = 三机硬下限，再大就在 NV 上建不出 shader
  （VUID-RuntimeSpirv-MeshEXT-07295/07298）。

所以 128 是**正确的可移植闸门**，这一点不用改。过期的是**附在它身上的理由**：

| 位置 | 现文案 | 问题 |
|---|---|---|
| `kdx/shaders/meshlet_cull_schema.lua:57-63` | "128 = NVIDIA 的硬上限 … RADV 的 preferred 同为 128 ⟹ 这一档不亏" | 只覆盖两台机器；Intel（1024/16）出现后，"preferred 同为 128"不再成立 |
| `kdx/shaders/meshlet.mesh.slang:118-124` | 同上，注明"三机口径 2026-10-13" | 当时三机 = 8060S + 两 AMD，不含 Intel |
| `kdx/shaders/shadow_meshlet.mesh.slang:152-156` | 同上一份拷贝 | 两处会各自漂 |
| `tools/checks/rules_text.py:1323` | 报错文案"三机最小值 = NVIDIA 的 maxMeshWorkGroupInvocations" | 结论仍对（128 仍是最小），但缺 Intel 这一档，读者会以为 128 是性能档 |

**这三份注释迟早会让人把 128 当"最优"去守**，而它其实只是"下限"。这是本次调研要留下的主要东西。

---

## 5. 差得比线程数更远的几项

线程数只是第一眼。下面这些量在三家之间差 2–8 倍，直接影响设计取舍：

1. **Task payload**：Intel 65 504 B vs NV/AMD 16 384 B（4×）。
   ⟹ 同一套 task 驱动的 LOD / 剔除，在 Intel 上可以把**整簇候选列表**塞进 payload，
   在 NV/AMD 上只能塞索引或指针。若将来要做 payload 化的剔除，这是个 per-vendor 分支点。
   （ANV 源码：`max_urb_size = 64*1024`，payload = URB 减去 32 B 保留。）
2. **Mesh 阶段可用共享内存**：Intel 131 072 B vs NV/AMD 28 672 B（4.6×）。
   注意它**不等于**各家 compute 的 SMEM（Intel 49 152、AMD 65 536、NV 49 152）⟹
   "mesh 复用 compute 的 SMEM 池"这个说法在三家都不成立。
3. **输出分配粒度**：NV 32、Intel 8、AMD 1。本仓 `kTaskTris = 85` ⟹ 255 顶点，NV 上补齐到
   256 刚好卡住上限；`86` 就是 258 > 256（也 > 补齐后的 256）。**85 这个数是被 NV 粒度
   二次加固过的**，改它要连 `maxMeshOutputVertices` 一起看。
4. **`prefersLocalInvocation*` / `prefersCompact*` 三家不一致**（AMD 两个 true、NV 只
   compact-primitive、Intel 全 false）⟹ 本仓"strided 循环 + 输出下标 ≠ LocalInvocationIndex"
   的写法**谁都不最优、但谁都不违规**。这是当前设计在可移植性上的真实代价，不是 bug。
5. **`maxMeshOutputLayers`**：AMD 8 vs 其余 2048 ⟹ 多层（multiview/立方体阴影）在 AMD 上是硬墙。

---

## 6. 改造方案（**未实施**，供后续任务取用）

核心动作：**把一个量拆成两个语义**。

| 语义 | 谁来承载 | 取值 |
|---|---|---|
| 可移植硬下限（建 shader 的闸门） | 保留 schema 常量 `kMeshletMaxWorkGroupInvocations` | 128（不动） |
| 调优目标（`numthreads` 选哪个） | 新增：按设备 `maxPreferredMeshWorkGroupInvocations` 钳到 `[16, 128]` | NV 32 / Intel 16 / AMD 128 |

障碍与选项：

- **障碍**：`[numthreads]` 是编译期常量，运行时改不了。
- **选项 A（多 variant）**：同一份源编 16 / 32 / 128 三个 SPV，pipeline 创建时按 preferred 选。
  可行性已被现设计背书——strided 循环让"覆盖集与线程数解耦"，256→128 降档实测三锚逐位不变；
  三个变体同理应逐位不变（这条要实测，不是推理）。
  成本：SPV 数量 ×3、shader 编译时间、CI 面扩大。
- **选项 B（单 variant，先只改文档与出声）**：保留 128，把 §4 那三处注释改对；
  `checkMeshletDeviceFit` 增加一条**非阻断 warn**（`preferred < numthreads` → 出声"当前不是推荐档"）。
  先拿到 NV/Intel 上 128 vs 32 vs 16 的真实差，再决定值不值得做 A。
- **建议路径**：先 B 的出声 + 一次实测（NV 上 128/32、Intel 上 128/16 各一组同场景计时），
  读数显著再上 A。**没有读数就上多 variant，是把可移植性成本换成一个猜测。**

另外两处应同步（也在未实施清单里）：

- `rules_text.py::meshlet_spec_checks` 的报错文案补上 Intel 一档，避免"128 是最小值"被读成
  "128 是推荐值"；
- 两枚 mesh shader 的注释收敛到一处（现在是两份拷贝，必然漂）。

---

## 7. 对既有调研的勘误

| # | 说法 | 判定 | 依据 |
|---|---|---|---|
| 1 | "AMD Linux RADV 的 `maxMeshWorkGroupInvocations` = 1024" | **错**，是 **256** | RADV 源码 `/* Max NGG HW limit */`；Raphael 与 8060S 两台现读都是 256 |
| 2 | "Intel 的 compute 与 mesh 参数几乎一模一样（SMEM 都 65 536）" | **半错**：invocations 同为 1024 成立；SMEM 不成立 | 现读 Intel mesh SMEM = 131 072、compute SMEM = 49 152；NV/AMD 的 mesh SMEM 也都不等于各自 compute SMEM |
| 3 | "NVIDIA 硬件锁死单 warp（32 线程），>32 靠编译器模拟" | **不可证实且与现读矛盾**（机理判定见 §3.1） | 现读 `max=128`、`maxMeshWorkGroupSize=128³`；能确证的只有 `preferred=32`。"4 warp 是否协同执行"属未公开微架构，别当事实引用 |
| 4 | "Intel 在 Windows 驱动上把 `maxMeshOutputVertices/Primitives` 报成 1024" | **未核**（本文不背书） | Linux ANV 现读 256/256，且源码注释解释了为什么只报 spec 最小值："spec 的输出尺寸公式与硬件不符（per-vertex/per-primitive 属性有对齐限制），只能报最小值以免溢出" |
| 5 | "AMD preferred = 128、`prefersLocalInvocation*=true`" | **对** | 现读一致 |
| 6 | "Intel preferred = 16" | **对**，且 ANV 源码注释 `/* SIMD16 */` 直接给了机理 | 现读 + 源码 |

---

## 8. 未决 / 候选债

1. **候选债**：`maxPreferredMeshWorkGroupInvocations` 目前只被**记录**（`utils.cppm` 已打进
   `Mesh/task device caps` 日志），**没有任何判据消费它**。按仓规"写不出判据就开债"，这条应登记：
   判据形态 = "引擎选中的设备 preferred < 当前 numthreads 时出声（不拦）"。
2. **待实测**：128 线程在 NV（preferred 32）与 Intel（preferred 16）上相对本档的真实差——
   同场景、同机位、锁频、报分布；无读数前不改 `numthreads`。
3. **待核**：Intel Windows 驱动的 `maxMeshOutputVertices`（§7-4）——需要那台 Windows 机器
   的 `vulkaninfoSDK.exe` 现读，本文不给结论。
4. **待定**：如果走多 variant，变体维度会与现有"泛型特化 3 变体"叠加，需先算 SPV 数量与
   `just reflect`/CI 时间账。
5. **文档同步**：`docs/机器档案/gentoo-9950x.md` 的设备能力表目前只列了 mesh/task 的
   `max*Invocations`；本文件 §1 是更全的同机快照，两者迟早要收敛（档案表加一行 preferred 即可，
   避免第二份全表）。

---

## 9. 出处

- 现读：本机 `vulkaninfo`（2026-11-25，gentoo-9950x 三卡）。
- spec：`Vulkan-Docs/chapters/limits.adoc`（`maxPreferred*` 定义、EXT 最小值 128、NV 最小值 32）。
- 驱动源码：Mesa `anv_physical_device.c`（mesh 段 2252–2340 附近）、`radv_physical_device.c`
  （`VK_EXT_mesh_shader` 块 2250–2285 附近）。
- 仓内现状：`kdx/shaders/meshlet_cull_schema.lua:41-87`、`kdx/shaders/meshlet.mesh.slang:114-128`、
  `kdx/shaders/shadow_meshlet.mesh.slang:152-156`、
  `kdx/app/render_features/main_meshlet_tables.cppm:219-278`、`tools/checks/rules_text.py:1300-1330`、
  `kdx/gfx/vk/utils.cppm:237-290`。
- 历史读数：`docs/mdi_plan.md §19.11 / §19.12 / §19.16`、`docs/机器档案/strixhalo-gentoo.md`。