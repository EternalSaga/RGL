# Shader 变体与风格检查（立项）

## 0. 结论速览

1. **变体的正确形态是编译期泛型特化**：入口写 `void main<V : I某Variant>(...)`，差异住在
   各变体的**实现体**里，构建侧用 `cmake/KdxSlang.cmake::kdx_shader_specialize` 传
   `-entry main -specialize <类型>`。产物名沿用 `<主源>_<档>.spv` ⟹ C++ 侧 registry、配置、
   测试全部一字不改。
2. **`#if` 不是一律不合法，但它只在「接口本身随门变化」时才成立**：binding 声明 / varying
   集合 / 入口签名 / push 块大小。这四样是 Slang 的**全局声明**，定不到类型参数上（§1 事实 1）。
   这类存量按 R8/R9 棘轮管住，新增即 ERROR。
3. **已落地两批**：108 → 71 条条件指令（11 → 6 个文件）、15 → 11 个 `-D` 变体产物；
   交付臂与逐位臂**各自**跨构建 0 像素差（§2.4）。顺带删掉了最后一个 `#define` + `#include`
   的 wrapper 文件。
4. **`if (编译期布尔)` 不是 `#if` 的替代品**：Slang 不折叠它（§1 事实 2），产物里会多一条
   恒假分支。这是本批最容易被"顺手优化"回去的坑，`tests/test_shader_variants.cppm` 钉住了。

## 1. 分界判据：什么该用泛型，什么只能留 `#if`

六条实测事实（2026-11-22，本机 slangc 2026.16），全部有可复现的最小样例：判据不是偏好，
是语言行为。前四条决定"选哪个机制"，后两条决定"判据写在哪一层"。

### 事实 1：全局声明不是泛型 ⟹ 接口随门变化 = 泛型表达不了

`[[vk::binding(N)]] Texture2D ... x;` 是**模块级全局**。泛型的类型参数只在函数/结构体内部
可见，**没有任何语法能让一个全局声明"只在这个特化里存在"**。所以：

- `#ifdef EVSSM_SOFT` 里多声明 `[[vk::binding(15)]] Texture2D momentsAtlas` ⟹ 无法特化。
- `#ifdef SHADOW_ALPHA_TEST` 里 mesh 的顶点输出多 3 个 varying ⟹ 输出结构体的**字段集合**
  是接口，泛型结构体不能条件性地有字段。
- `#ifdef MDI_SHADOW` 里 mesh 入口多一个 `payload MdiShadowPayload` 形参 ⟹ 入口签名是接口。
- `#ifdef SHADOW_SELFCHECK` 里 push 结构体从 4B 涨到 12B ⟹ 块大小是接口（CPU 侧 argsSize 同源）。

**唯一出路**（若要消灭这些 `#if`）= 把接口做成**恒定**的：binding 恒声明 + 恒绑 fallback
（`izbMaskFallback` / `evssm_fallback` 这类占位资源本仓已有先例）；push 块恒 3 word。
代价 = 交付产物的资源接口与 push 大小跟着变，CPU 侧装配要跟着无条件化 ⟹ 独立一刀（§5）。

### 事实 2：`if (编译期布尔)` **不折叠**

```slang
struct Delivery { bool debugOffset() { return false; } }
if (v.debugOffset())      // → 产物里是 OpBranchConditional %false + 一个函数级变量
    nrm = -nrm;
```
即使是特化后已知的常量，Slang 仍发射分支与 Φ 结构（实测 diff：`OpConstantFalse` +
`OpSelectionMerge` + 被赋值的局部升成 `OpVariable Function`）。所以：

- 变体差异**只准住在实现体里**（`struct D { float4 clip(float4 c) { return c; } }`），
  不许写成"泛型常数 + if"。
- 对**偏导早退**（transparent 的 unlit）这条更关键：`if` 存在就说明光照段被编进了同一单元，
  早退要靠驱动去优化 —— 而当年的整个理由就是"不靠驱动，靠编译期"。

### 事实 3：`-specialize` 必须配 `-entry main`

只给 `-specialize X` 而没给 `-entry`，slangc 仍报
`E38014: generic entry point used without specialization arguments`（实测）。这条写进了
`kdx_shader_specialize` 的实现，注释里也留了原因 —— 否则下一个人会以为是 flag 没生效。

### 事实 4：特化后的产物与手写原版**指令流等价**

最小样例（纹理采样 + `exp(-x²/2σ²)`，σ 为 `static const`）：
非泛型原版 vs 泛型特化到"恒等实现"，`spirv-dis` 逐行 diff 只差 `OpEntryPoint` 里接口变量的
**顺序**（无语义），指令序列逐条相同。真实规模的验证 = `meshlet.mesh` 交付臂
（807 → 845 bound 是类型表差异；函数体 413 → 408 行，差异只有独立 load 的先后）。

⟹ "原版逐位不变"的保证形态从「门关预处理后 token 流一字不差」换成
「交付态特化的实现体全是恒等函数，内联后指令流相同」。pixel 面另由 §2.3 的跨构建对拍兜住。

### 事实 5：未使用的全局资源会被 slang **DCE 掉**

把 `g_metalrough` 改成"两臂都声明 + 都读一次"之后实测：逐位臂那份 SPV 里**连声明都没有**
（未使用的全局资源整条被删），而反射表（`-no-codegen`，见事实 6）**恒含它**。所以"接口恒定"
落在**反射表 / descriptor layout** 这一层，不是 SPV 字节层。两个推论：

- 装配层可以无条件烘 mapping（layout 有槽）；反过来"靠 DCE 才不需要 mapping"绝不能依赖。
- 判据不能写成"两臂 SPV 的声明集相同"（那是假命题，2026-11-22 实测红过一次），
  只能写 `OFF ⊆ 交付`。

### 事实 6：反射管线**不需要** `-specialize`

`reflection_tool` 的 compute-access / compute-push 都用 `-no-codegen`：泛型入口不生成代码时
不会触发 `E38014`，全局声明照常可见。因此反射侧一行没改就继续工作，且看到的正是两臂的并集。

### 判据表

| 变体改变了什么 | 机制 | 判据 |
|---|---|---|
| 只有实现体（代码） | `kdx_shader_specialize` + `-specialize <类型>` | 交付态特化指令流与原版逐条相同；产物体差（`tests/test_shader_variants.cppm`） |
| binding 声明 / varying 集合 / 入口签名 / push 块大小 | `#if` + `kdx_shader_defined`（**豁免表**） | R8 源码条数棘轮 + R9 产物棘轮 |

⚠ 事实 5 让"binding 声明"这一类**有条件**变成可泛型的：只要源码恒声明、反射表恒含它、
装配层恒烘 mapping，逐位臂的 SPV 自己会把声明 DCE 掉（`binding 14/15/16/7/4` 都属于这一类）。

## 2. 本轮已落地

### 2.1 `meshlet.mesh`（3 个产物，原 2 个 `-D` 变体）

`IMeshletVariant` 五个 hook（`shadingNormal` / `clipPosition` / `vertexNormal` / `vertexUv` /
`vertexTangent`），三个实现：`MeshletDelivery`（全恒等）/ `MeshletDebugOffset`（翻法线 +
`clip.z *= 0.999`）/ `MeshletTint`（着色输入写常数）。原来的
`#if defined(MESHLET_DEBUG_OFFSET)` ×2 与 `#if defined(MESHLET_TINT)` 全部消失，
`kdx_shader_defined` 两个调用点换成 `kdx_shader_specialize`。

### 2.2 `transparent.frag`（2 个产物，删掉一个 wrapper 文件）

`ITransparentShading` 两个方法（`materialClass` / `shade`）：`TransparentLit` 是整段前向光照，
`TransparentUnlit` 只有一行 `return float4(albedo, alpha)`。

- **删掉原 wrapper 文件**（transparent_unlit.frag.slang，已随本批删除）：它是
  `#define KDX_TRANSPARENT_UNLIT 1` + `#include` 本体的形态 —— skill `kdx-shader-style`
  §2 点名的最后一份。
  旧形态要两个文件，新形态一份源 + 两个特化，产物名仍是 `transparent_unlit.frag.spv`
  ⟹ `configs/material_wiring.lua` / `scene_config_impl.cppm` / 测试一字不改。
- **unlit 的早退语义没变**：`TransparentUnlit::shade` 的编译单元里光照段**不存在**
  （产物体差 483 vs 13507 words），而不是"有分支但走不到"。

### 2.3 `rtgi` 三件套（`KDX_NORMAL_ROUGH_OFF`，22 条 `#if` → 0）

- `rtgi_atrous_kernel.slang`：`IEdgeStop` 三个实现（`EdgeStopBaseline` = 逐位档 /
  `EdgeStopRelative` = à-trous 交付档 / `EdgeStopRoughAbsolute` = 湿面滤波与设备探针），
  深度项与法向项各收成**一个函数**（`rtgiAbsoluteDepthWeight` / `rtgiFixedNormalWeight` /
  `rtgiRoughNormalWeight` / `rtgiDepthWeightRel`），臂体只做委托 ⟹ 式子只有一份。
- 入口 `main<S : IEdgeStop>` / `main<U : IUpsampleEdgeStop>`；`g_metalrough` 改成恒声明 +
  装配层无条件烘 mapping（事实 5）。产物名沿用旧后缀，C++ 选路与 `computeShaderKey` 一字不改。
- 逐位臂的验收：产物 **指令流与改前逐条相同**（差异只有两处 `gl_GlobalInvocationID` 的
  load 被 CSE）、`OpFDiv` 数 3↔7 / 5↔6 与改前一致、折叠倒数常量仍在（`-199.999985` /
  `-49.9999962`），且 `split_tail=false` 那一档实测跨构建**逐位相同**。

### 2.4 验收读数（2026-11-22，本机 AMD Radeon 8060S / RADV）

| 判据 | 读数 |
|---|---|
| `just build` | 绿（shader-dep / stride / style / doc 检查全 0 问题） |
| `just test` | 1368 / 1368 通过（新增 2 例 = `test_shader_variants`） |
| `just regress ab --start-frame 30` | A×B 跨构建 **逐位相同**（3+3 帧同哈希，0 像素差）——交付臂 |
| 同上 + `--set rtgi.denoise_split_tail=false --set rtgi.denoise.wet_spec_filter=false` | 跨构建**逐位相同** —— 门关 / legacy 那一档（逐位臂） |
| SPIR-V 指令流 | meshlet 三臂 + unlit 臂 + rtgi 两枚逐位臂 = 指令多重集相同，差异只有独立 load 的先后与接口变量顺序 |
| 变异（unlit 目标改特化 Lit） | `test_shader_variants` 正好红 1 条（§4） |
| 变异（OFF 臂 σ 换运行时值） | 「B′ 产物面」的除法数关系红（这是该用例主要要拦的形态） |

### 2.5 条数账（两批累计）

| 项 | 开工前 | 批次 1 后 | 批次 2 后（2026-11-22） |
|---|---|---|---|
| 条件指令 | 108 条 / 11 个文件 | 93 条 / 9 个文件 | **71 条 / 6 个文件** |
| `-D` 变体产物 | 15 个 | 13 个 | **11 个** |
| `#define` + `#include` wrapper | 1 个 | 0 个 | 0 个 |

I2 Phase 2（2026-12-21，点光策略变体）在此之后另加两个 `-D` 产物：条件指令 71 → **91** 条
（`point_shadow.frag` 13 / `rtgi_di_final.comp` 7），`-D` 变体 11 → **13** 个；接口差为
binding 73 的声明与使用（原版不声明，`strings` 实测两臂 SPV 一个有 `pointShadowPolicy`、一个没有），
理由见 §3 末两行。

I2 Phase 3a（2026-12-21，点光 EVSSM face 深度变体）再加两个 `-D` 产物：条件指令 91 → **94**
条（`shadow.mesh.slang` +3：#ifdef/#else/#endif），`-D` 变体 13 → **15** 个；接口差只有
「面 view-proj 从 binding 74 读」（原版读 binding 28 的级联 VP，两者都恒声明），但**旧 `"rt"` 档
的 shadow.mesh SPV 必须逐位不变**，运行时分支会把它并进旧 SPV 编译单元，故仍走变体。
两份变体（普通 / 双定义 alpha test）共用同一份 `SHADOW_POINT_FACE` 分支。

## 3. 剩余 `#if` 的豁免表（8 个文件 / 94 条）

每行的「接口差」不是形容词，是它为什么进不了泛型（§1 事实 1）。**归零前提**一列 = 要消灭它
必须先动什么；写不出前提的行 = 只能留 `#if`，或者付运行时代价（列在最后）。

| 文件（条数） | 门 | 改变了什么接口 | 归零前提 |
|---|---|---|---|
| `light.frag.slang`（5） | `IZB_CONSUME` | 新增 `[[vk::binding(14)]] ByteAddressBuffer izbMask` | binding 14 恒声明 + 恒绑 fallback（`izbMaskFallback` 已在） |
| `shadow.slang`（12） | `PCSS_SOFT` | 代码 + `import glsl` 取 `gl_FragCoord`（builtin） | PCSS 档本身可泛型化；`gl_FragCoord` 未被引用时不进接口（待实测） |
| `shadow.slang`（同上） | `EVSSM_SOFT` | 新增 binding 15 / 16（矩图集 + sampler） | 恒声明 + 恒绑 `evssm_fallback`（已在） |
| `shadow.mesh.slang`（7） | `SHADOW_ALPHA_TEST` / `SHADOW_POINT_FACE` | alpha test：顶点输出**多 3 个 varying**；point face：换读 binding 74 的面 VP（接口不变、代码路径不同） | **无解**（varying 集合就是接口；面 VP 那条见 §2.5 的 Phase 3a 说明）。运行时化的代价见 §3.1 |
| `shadow.frag.slang`（3） | `SHADOW_ALPHA_TEST` | frag 入口签名 + 新增 binding 1 / 2（baseColor 纹理 + sampler） | 同上 |
| `shadow_meshlet.mesh.slang`（34） | `MDI_SHADOW` | 入口多 `payload MdiShadowPayload` 形参 + struct | **无解**（入口签名）；非 MDI 管线没有 task 阶段，payload 不可能恒声明 |
| `shadow_meshlet.mesh.slang`（同上） | `SHADOW_SELFCHECK` | 代码（latch-once 副本） | 可泛型化，但它嵌在 MDI 分支里 ⟹ 先解决 MDI |
| `shadow_meshlet.task.slang`（13） | `SHADOW_SELFCHECK` | push 块 4B → 12B + `printf` 诊断 | push 恒 3 word（要连 CPU 侧 argsSize 一起改） |
| `shadow_meshlet.task.slang`（同上） | `MDI_DIRECT` | 入口形参 `SV_DrawIndex` ↔ `SV_GroupID` | **无解**（入口签名） |
| `point_shadow.frag.slang`（13） | `POINT_SHADOW_POLICY` | 策略变体读 binding 73（`PointShadowPolicyBlock`）并换成多 SSP 采样腿；原版不声明它 | **无解**：旧 `"rt"` 档 SPV 必须逐位不变（I2 任务红线），运行时分支会把策略代码留在旧 SPV 编译单元里 |
| `rtgi_di_final.comp.slang`（7） | 同上 | 同上（DI final 同读 binding 73，可见度项换多 SSP；reservoir/target/PDF 不动） | 同上 |

### 3.1 三类"无解"如果硬要消灭，代价是什么

- **alpha test（阴影 pass 采 baseColor）**：并进运行时分支 = 每个不透明片元多一次纹理采样
  + 顶点输出多 12B varying。阴影 map 是大面积覆盖的 pass，这是实打实的带宽开销，
  当年就是为了不给不透明图元付这笔钱才做成变体的。**不建议动**。
- **MDI payload / `SV_DrawIndex` ↔ `SV_GroupID`**：入口签名没有运行时等价物。
  真要统一只能选一种派发形态，那会改变 MDI 的机制本身（`docs/mdi_plan.md` §19 有实测代价）。
- **SELFCHECK 的 push 块**：可以恒 3 word（多 8B push 对阴影 MDI 可忽略），
  但要同步 `kdx/base/render_math/mdi_rows.cppm` 与执行器的 argsSize 契约 —— 收益只是少 10 条 `#if`，
  优先级排在 §5 批次 3 之后。

## 4. 机器判据（本轮落地）

| 判据 | 位置 | 阳性锚 / 失效出声 |
|---|---|---|
| **R8** 条件指令棘轮 | `tools/check_shader_deps.py`（每次 `just build` 跑） | 基线按**文件**记（全局总数会让"A 删 3 条、B 加 3 条"互相抵消）；上升 ERROR、下降 WARN + 收账命令；基线缺失/坏 JSON ⟹ ERROR「本次未做任何对账」；漂移自检 = 扫描面有 `#` 行却解析不出指令即 ERROR。变异实测：给 `rtao.frag.slang` 加 `#if 1/#endif` → 该文件 0→2 条，ERROR 点名行号 |
| **R9** `-D` 变体产物棘轮 | 同上 | 键 = `<主源>::<宏1[+宏2]>`（= SPV 基名的抽象），新增键 ERROR。变异实测：给 CMake 加一条 `kdx_shader_defined(rtao.frag ...)` → ERROR 点名调用行；`kdx_shader_specialize` 不计数（目标形态不设上限） |
| **产物体差** | `tests/test_shader_variants.cppm` | unlit 臂 < 800 words 且 < 交付臂的 1/5（实测 483 vs 13507）⟹ "光照段没进去"是量出来的。变异实测：unlit 目标改特化 `TransparentLit` → 正好红 1 条 |
| **不折叠的 `if`** | 同上 | 交付态产物不许出现 `OpConstantFalse`（`meshlet.mesh` 两臂实测 = 0）。变异：交付态实现体里加 `if (编译期常量)` → 红 |

**已被编译器覆盖、不单独立规则**：`#define X 0.0` + `#if X` 会报
`E15201: syntax error in preprocessor expression`（真编译错误，编译器当场点名文件行），
按 doc-placement 第 1 条（编译器管得住的不再写规则）不重复立规则。

**承认没覆盖的**：R9 数的是产物、不是理由 —— "这个接口真的该随门变吗"是裁决，机器判不了；
§3 那张表就是判定它们的地方，改表要在 PR 里说明。`Interlocked*` 那类 R5 盲区同理（不在本规则的检查范围内）。

## 5. 后续批次（按收益/风险排序，未排期）

1. **批次 3：EVSSM + IZB 的 binding 恒声明化**（共 17 条）。fallback 资源已在，改的是
   装配层"无条件烘 mapping"。验收 = 门关图逐位（这两条本来就是 IEEE 精确旁路）。
   ⚠ 按事实 5，逐位臂的 SPV 会把没读到的声明 DCE 掉 ⟹ 这里可以照搬 rtgi 的做法
   （源码恒声明 + 无条件烘 mapping），而不必让两臂真去读同一批资源。
2. **批次 4：PCSS 泛型化**（12 条里的一部分）。先做一个小实测：`import glsl` 而不用
   `gl_FragCoord` 时，产物接口是否真的零变化 —— 事实成立才排期。

不排期：§3.1 那三类。它们是**接口即语义**的形态，硬改是拿带宽/机制换条数。

## 6. 不做什么

- **不把 `#if` 改写成 `if (编译期常数)`**（事实 2）：产物多一条恒假分支，偏导早退的语义也
  跟着从"编不进去"退化成"编进去但走不到"。
- **不给 `kdx_shader_specialize` 设数量上限**：泛型特化是目标形态，变体多不是病，
  "变体无法解释自己是哪一种接口差"才是病。
- **不把 `-D` 变体当性能开关的默认手段**：每多一个产物就多一份陈旧 SPV 风险
  （`check_shader_deps.py` 的 R1 DEP 闭包与 `just reflect` 的 SHA1 守卫都在替这件事兜底，
  但它们兜的是"重编没重编"，不是"该不该有这个变体"）。

## 7. 相关

- `docs/风格检查规则.md`：C++ 侧规则全景（本文是 shader 侧，规则主体住
  `tools/check_shader_deps.py` 的 R8/R9 与两份基线 JSON）。
- skill `kdx-shader-style`：写 shader 时的表达纪律（enum 谓词、不用 `#define` 造变体、
  偏导早退必须编译期折叠）；本文是它的**机器判据层**。
- `docs/mdi_plan.md` §19：MDI 变体的实测代价（§3.1 引用）。
