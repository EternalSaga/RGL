---
name: kdx-shader-style
description: Slang 着色器代码风格——用类型系统表达语义而非魔数、避免十年前 GLSL 写法、偏导一致性。触发词：shader 风格、shader 代码质量、slang 写法、枚举、enum、魔数、开区间、#define wrapper、材质类别、传类别、shader 重构。
---

# Slang 代码风格

只管**代码怎么表达语义**；字节布局 / 反射 / bindless → `kdx-shader-contract`。两者都命中就都读。

## 1 离散状态用 enum + 具名谓词

反面：`float materialClass` + `>0.5 && <1.5` 开区间 + 多文件各抄一份判断。改一处漏一处。

```slang
enum MaterialClass { Pbr = 0, Vegetation = 1, Light = 2, Unlit = 3 }
extension MaterialClass {
    bool isVegetation() { return this == MaterialClass.Vegetation; }
    float emissiveScale() { return isLight() ? 0.25 : 1.0; }
}
```

每个判断有名字，语义只拼写一次，系数从多个消费者收成一处。

落地四条：

- enum 可以进契约 struct：默认 tag = int = 4B，scalar layout 下与 float/uint 同尺寸同对齐，
  尾追加不动既有偏移。
- 反射工具要从 `getFieldByIndex(i)->getType()` 拿 enum 名；`getTypeLayout()->getType()` 会把它
  扁平化成 int32。schema 用 `enums` 段登记名字 + case 值，不裸写数字。
- **别写 `enum X : uint`**（Slang 显式 tag type 当前有 bug），用默认 int。
- C++ 侧 import 同一份生成物，用纯函数派生；不要 C++ 用 int、shader 用 enum 两套。

**失效条件**：只有两个状态的布尔开关（`enabled` / `shadowPass`）用 bool，别为用 enum 而造 enum。

## 2 用 import 共享类型，不用 `#define` + `#include` 造变体

`#define MATERIAL_CLASS 1.0` + include 本体 = 6 个 wrapper 烘 8 个 SPV，改本体要同步 6 个 DEP。

目标形态：一份本体 + 逐物体数据（`od.materialClass`）+ 共享 enum 模块。类别从编译期常量变成
运行时数据，wrapper 全删。

- 需要编译期特化时用真泛型：`interface I...` + `<T : I...>`；入口可 `-entry main -specialize Impl`。
  先问是不是非要编译期——运行时 enum 谓词通常够，且没有陈旧 SPV 风险。
- `kdx_shader_defined` / `-D` 只剩「接口随门变化」那一类（binding 声明 / varying 集合 / 入口签名 /
  push 块大小，泛型表达不了）。默认形态是 `kdx_shader_specialize`。

## 3 偏导前的运行时早退必须编译期折叠

`Sample`（隐式 LOD）、`ddx/ddy` 之前若用运行时 `if (unlit) return`，同一 2×2 quad 里部分 lane
提前 return、其余求偏导 = 未定义行为。规矩：早退在偏导之前 ⟹ 后续整段**不在同一编译单元**。

```slang
interface ITransparentShading { float4 shade(TransparentSurface s); };
struct TransparentLit   : ITransparentShading { float4 shade(...) { ...光照... } };
struct TransparentUnlit : ITransparentShading { float4 shade(...) { return float4(a, alpha); } };
float4 main<V : ITransparentShading>(...) : SV_Target { V v; return v.shade(surface); }
```

🔴 **不要写 `if (V.isUnlit())`**：Slang 不折叠 `if (编译期布尔)`，照样发 `OpBranchConditional %false`
⟹ 光照段仍在单元里。差异只准住在实现体里。

验收 = 体差（unlit 臂 vs 交付臂的 words 数）+ `tests/test_shader_variants.cppm`。
预处理器只认整型字面量宏：`#define X 0.0` + `#if X` 直接 E15201；`#define X 0` 才行。
**失效条件**：早退在偏导算子之后、或整段无偏导 → 运行时 if 安全。

## 4 改动 checklist

1. 有离散状态？→ enum + extension 谓词。
2. 在造 `#define` wrapper？→ 停。先问能否一份本体 + 逐物体 enum；真要编译期折叠用泛型特化。
3. enum 进契约 struct？→ schema `enums` + `just reflect`；确认反射 `case Enum` 路径。
4. 早退在 Sample / ddx / ddy 之前？→ 编译期特化。
5. import 新模块？→ 每个 target 的 DEP 补该 `.slang`（`check_shader_deps.py` R1；漏登 = 吃陈旧 SPV）。
6. 要求逐位不变？→ 截图锚 + `--start-frame`；出厂场景不含该类材质时如实说明，另用专门场景补。

## 5 机器判据

- **R8**：`.slang` 条件指令按文件棘轮，上升即 ERROR（基线
  `tools/checks/slang_preproc_baseline.json`）。
- **R9**：`kdx_shader_defined` 的产物棘轮，新增 `-D` 变体即 ERROR。
- 产物面：`tests/test_shader_variants.cppm`。

分界判据与豁免表住 `docs/shader_style_check_plan.md`；条数与基线数字的唯一真相源是那两个 JSON
与脚本本身。类别语义与"为什么只有 unlit 留特化"→ `docs/材质接线收敛_plan.md` §3/§5。