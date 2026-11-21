---
name: rgl-shader-style
description: Slang 着色器代码风格——用类型系统表达语义而非魔数、避免十年前 GLSL 写法、偏导一致性。触发词：shader 风格、shader 代码质量、slang 写法、枚举、enum、魔数、开区间、#define wrapper、材质类别、传类别、shader 重构。
---

# Slang 着色器代码风格

> 关注点：**shader 代码怎么表达语义**。与 `rgl-shader-contract`（布局 / 反射 / bindless）正交——
> 那边管"字节对不对"，这边管"代码写得像不像现代 Slang"。两者都命中时都读。

这份 skill 来自一次真事故：材质类别（PBR/植被/光源/unlit）被写成 `float MATERIAL_CLASS` 宏 +
`>0.5 && <1.5` 开区间判断 + 6 个 `#define` wrapper 文件烘出 8 个 SPV。Slang 有 enum、有
extension 方法、有 import、有泛型，却一个没用，"写成了十年前的 GLSL"。下面的规矩是那次
返工换来的，每条都带**为什么**——不知道为什么的规矩三个月后会被当成可选项绕开。

## 1. 类别 / 模式 / 状态用 enum + 具名谓词，不用魔数 + 开区间

**反面**（真实存在过的形态，别再写）：
```slang
float materialClass = emis.a;
bool isVeg  = materialClass > 0.5 && materialClass < 1.5;
bool isLamp = materialClass > 1.5 && materialClass < 2.5;
bool isUnlit = materialClass > 2.5;
```
问题：值是没名字的魔数；区间端点 `0.5/1.5/2.5` 是编码细节不是语义；同一套判断散在多个文件
（这次是 `light.frag` 和 `transparent.frag` 各一份拷贝）——改一处漏一处，正是 AGENTS 哲学第 1 条
点名的"两份实现 + 严格同源注释"。

**正面**：
```slang
// material_class.slang —— 类型真相源
enum MaterialClass { Pbr = 0, Vegetation = 1, Light = 2, Unlit = 3 }
extension MaterialClass {
    bool isVegetation() { return this == MaterialClass.Vegetation; }
    bool forcesDielectric() { return this.isVegetation() || this.isLight(); }
    float emissiveScale() { return this.isLight() ? 0.25 : 1.0; }
}
// 消费处
MaterialClass mc = od.materialClass;
if (mc.isUnlit()) ...;
color += emis * mc.emissiveScale();
```
每个判断有名字；语义只在类型定义处拼写一次；`emissiveScale()` 把"×1/4"从两个消费者收成一处。

### enum 落地的三个实测坑（2026-11-21，slangc 2026.16 + 反射工具）
- **enum 字段进契约 struct 是支持的**：默认 tag = int = 4B，scalar layout 下与 float/uint 同尺寸同
  对齐，尾追加只长尾、不动既有偏移。这次 `ObjectDraw` 尾加 `MaterialClass` → stride 48→52，
  既有字段偏移 0/4/8/16/32 一位没动。反射工具已能生成真正的 C++ `enum class`（见下）。
- **反射工具拿 enum 类型名要绕一层**：`getTypeLayout()->getType()` 会把 enum **扁平化成 int32**
  （实测 kind=5/scalar=3/name=int），必须走 `TypeReflection::getFieldByIndex(i)->getType()`
  才报 `kind=Enum(20)/getName()=="MaterialClass"`。`tools/slang_reflect.cppm::typeToCppType`
  已有 `case Enum`，新增契约 enum 字段时确认走的是这条。schema 侧用 `enums` 段登记名字 +
  case 值，反射模板生成 `enum class`；case 值用 `static const uint` 锚点经反射面 3 对账，**不裸写**。
- **别写 `enum X : uint`**：Slang 文档明写"显式 tag type 当前实现有 bug"，用默认 int。
- **C++ 侧消费同一生成物**：C++ 侧也 import `scene_forward_types_generated` 的那个 enum，
  通过纯函数（这次是 `material_class.cppm::classFromStyle`）派生；不要 C++ 用 int、shader 用 enum
  两套。case 值的机器判据 = 反射面 3 + 单测钉 `static_cast<uint32_t>(X)` 四项。

**失效条件**：这是"有 ≥3 个离散状态、且判断散落在 >1 处"时的结论。只有两个状态的布尔开关
（`enabled` / `shadowPass`）用 bool 就行，别为了用 enum 而造 enum。

## 2. 用 import 共享类型，不用 `#define` + `#include` 造变体

这次删掉的形态：
```slang
// deferred_geometry_vegetation.frag.slang
#define MATERIAL_CLASS 1.0
#include "deferred_geometry.frag.slang"
```
6 个这样的 wrapper 文件烘出 8 个 SPV，改本体要同步 6 个 DEP，错一处 = 吃陈旧 SPV。

**正面**：一份本体 + 逐物体数据（这次 `od.materialClass`）+ 共享 enum 模块 `import material_class;`。
类别从编译期常量变成运行时数据，wrapper 全删，SPV 8→3。

- 需要编译期特化时，Slang 有真泛型：`interface I...` + `<T : I...>`（仓内先例
  `ddgi_irradiance_core.slang:58` 的 `IDdgiAtlasFetch` + 两个实现）；入口泛型可用
  `-entry main -specialize Impl`（有 conformance 测试）。但**先问是不是非要编译期**——
  运行时 enum 谓词通常够，且没有陈旧 SPV 风险。
- `rgl_shader_defined` / `-D` 是本仓现成的编译期变体家法（给"门开/门关各一份 SPV"用），
  但它发的是宏名、不是值，且每变体一份 SPV；别拿它当类型系统的替代品。

**失效条件**：如果类别真的必须编译期折叠（见 §3 偏导），那一份 wrapper 是合理的——但那是
**有理由的例外**，要在文件头写明理由，不是默认形态。这次 8 个里只留了透明 unlit 一个。

## 3. 运行时 if 早退若跨偏导算子，必须编译期折叠

这是"为什么 unlit 不敢并入 base SPV"的根因，也是最容易被忽略的正确性坑：

`transparent.frag` 的 unlit 早退位于 4 处依赖屏幕偏导的算子之前——`ormTexture.Sample` /
`normalTexture.Sample`（隐式 LOD）、`normalFiltering` 里的 `ddx/ddy`、`emissiveTexture.Sample`。
如果早退是**运行时** `if (mc.isUnlit()) return`，当 unlit 图元与普通图元落在同一个 2×2 quad
时，会出现"部分 lane 提前 return、其余 lane 求偏导"的未定义行为（GPU 偏导按 quad 计算）。
同一个 bug 类型在 `light.frag` 的天空/几何混 quad 上真实发生过。

**规矩**：早退若在偏导算子之前，用编译期 `#if` 把后续整段变成死码：
```slang
#ifndef RGL_TRANSPARENT_UNLIT
#define RGL_TRANSPARENT_UNLIT 0
#endif
#if RGL_TRANSPARENT_UNLIT
    return float4(albedo, alpha);   // 后面的偏导算子全成死码
#else
    ... orm/normal Sample, normalFiltering, emissive Sample ...
#endif
```
验收：unlit SPV 1.9KB vs base 53KB——体差证明光照段确实没编进去，不是靠注释说"应该没了"。

### Slang 预处理器的硬约束
`#if` 只认**整型字面量**宏。`#define X 0.0` + `#if X` 直接报 `error[E15201]: syntax error in
preprocessor expression`（这次实测踩到）。要用 `#if` 的宏一律写 `0`/`1`，别写 `0.0`/`1.0`。
普通 `if (X > 2.5)` 里的浮点宏是 C 表达式，不走预处理器，那个可以。

**失效条件**：早退在偏导算子**之后**、或整段无偏导，则运行时 if 安全，不必上编译期折叠。

## 4. 新增 / 改动 shader 时的检查清单

按这次返工的顺序，做 shader 改动前后逐条过：

1. **语义里有离散状态？** → 用 enum + extension 谓词，不写魔数/开区间（§1）。
2. **在造 `#define` wrapper？** → 停下。先问能否一份本体 + 逐物体 enum 数据（§2）；只有偏导早退
   这类真需要编译期折叠的才留 wrapper，并在文件头写理由。
3. **enum 进契约 struct？** → schema 加 `enums` 段 + `just reflect`（契约改动必做，见
   `rgl-shader-contract`）；确认反射工具 `case Enum` 路径、C++ 侧用同一生成物。
4. **有早退在 Sample / ddx / ddy 之前？** → 用编译期 `#if`，宏写整数（§3）。
5. **import 新模块？** → 每个 `rgl_shader` target 的 DEP 补上该 `.slang`（`check_shader_deps.py`
   R1：漏登 = 改了文件不重编 = 吃陈旧 SPV，这次一次补了 46 个 target）。
6. **逐位不变是硬要求**：这类改动要钉"改动前后逐位不变"的截图锚，且**必须 `--start-frame` 钉帧号**
   （采集口径见 `rgl-verify`）；出厂场景若不含该类材质（如这次透明段 0 BLEND），锚证明不了
   该类的正确性，要如实说明并用专门测试场景补。

## 5. 之后要上 style check（本 skill 的机器判据化方向）

目前 `tools/checks/` 对 `.slang` 只查文档指针和 shader deps（R1–R7 布局/字节），**没有代码风格
规则**——所以上面这些现在靠人读 skill 遵守。要机制化时，候选规则（按"能检、误报低"排序）：

- **检测 `MATERIAL_CLASS` / `isVeg` / `isLamp` 这类旧魔数标识复发**：grep `rgl/shaders/**.slang`
  的 `> 0.5 && .* < 1.5` 模式或旧标识符名 → warn（先做 warn 基线棘轮，别一上来 error）。
- **检测 `#define <X> ...` + `#include "*.frag.slang"` 的 wrapper 形态新增**：现有 wrapper 数是基线，
  新增一条即出声（与 `byte_offset_baseline.json` 同款棘轮思路）。
- **检测 `#if` 用了浮点宏**：扫 `#define\s+\w+\s+\d+\.\d` 且同文件有 `#if` 引用 → error
  （这是真编译错误 E15201，编译器已经会报，按 doc-placement 第 1 条不必写规则——列在这里只是
  说明它被覆盖了）。

落规则时读 `docs/风格检查规则.md` 与 `tools/checks/config.py`（规则参数唯一真相源），别在 skill
里抄规则清单或基线数字——副本会漂。

## 相关
- `rgl-shader-contract`：布局 / 反射 / bindless / `just reflect`（本 skill 讲代码表达，那份讲字节契约）
- `rgl-test-discipline`：逐位锚 / 故意做坏必须变红的用例 / `--start-frame` 采集口径
- 本刀完整读数与裁决 → `docs/材质接线收敛_plan.md`
