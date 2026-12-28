#ifndef KDX_IMGQA_FMT_H
#define KDX_IMGQA_FMT_H
// fmt.h —— double → 读数文案的**格式化单点**（实现 = `fmt.cpp`）。只用 `<string>` + `<cstdio>`：
// 不碰 OpenCV、不碰磁盘、不碰引擎，所以纯判据层与 selftest 都能吃它。
//
// ## 为什么这是一条缝（判据 = 改动原因，不是"哪个文件有空位"）
//
// 「把一个 double 打成固定小数位的字符串」此前在 imgqa 里有 43 份逐字节同体的本地函数
// （`%.3f` × 11、`%.4f` × 12、`%.2f` × 8、`%.6f` × 4、`%.17g` × 4、`%.*f` × 3，加 `aa_coverage.cpp`
// 的一个同体 lambda）。它们不是口径——没有任何判据住在这几行里，改它唯一的原因就是"想换个精度"，
// 而正因为没人认为它值得改，**它已经漂了**，两处都有名字为证：
//   ① `temporal_motion_metric.cpp` 的 `d4` 体是 `"%.6f"`、`d2` 体是 `"%.3f"`（名字与精度分家）；
//   ② 四份写 lua 数值的 `luaNum` 曾三份 `"%.17g"`、`shadow_swim_wall.cpp` 那份 `"%.10g"`
//      （同名同签名不同体）。**已统一 17 位（2026-12-07）**：四份现在都是一行 `return g17(v);`，
//      而 imgqa **所有**写进 lua 的浮点一并收到 17 位（`engine_profile.cpp` 的机位/激励/env/ao/
//      spin + taa 调参两处 + `render_scale` + 合成段的 light/ambient/exposure、
//      `engine_profile_gates.cpp` 的 sun_degrees、`probe.cpp` 的 light）——理由是往返：17 位才
//      保证引擎读回来的 double 与工具算出的**逐位同一个**，9/10 位只保证 float；合成段原先还用过
//      `std::to_string(double)`（固定 6 位**小数**），连 `1e-7` 都保不住（打成 `0.000000`）。
//
// ## 这一层只负责什么
//
// 六枚**按格式体命名**的函数（`fx2`/`fx3`/`fx4`/`fx6`/`g17`/`fixedN`）。名字里只有精度，没有语义：
// 语义（"这是存活率" / "这是毫米" / "这是 ‰"）留在调用方的函数名与文案里。各仪器原来的本地函数
// **名字、签名、namespace、inline/static 属性一律不动**，函数体改成一行转发 ⟹ 调用点与输出
// 逐字节不变。为什么保留原名而不改名：`d2`/`d4`/`f3`/`num4` 这类名字散在 60 个调用点上，
// 改名会让这一批的 diff 从"能逐条核对逐字符相同"变成"要信一次编译器"。
//
// ⚠ **不许在这一层加任何判据语义**：NaN → "—"、非有限 → "无定义"、乘 100 带 `%` / ‰、
//   带正号的 `%+.4f`、`%.5f`/`%.1f`/`%.10g`/`%.4g`/`%.3e`/`%.*g` 这些都**不属于六组**，留在各自
//   TU 里（它们各是一条仪器口径，抬上来 = 让别的仪器在不知情的情况下吃这条口径）。
//   要合并它们得先回答"这台仪器的 NaN 该长什么样"，那是判据问题，不是格式化问题。
//
// 用 `snprintf` 而不是 `ostringstream`：与全部 43 份副本一致。`ao_noise_metric.cpp::d3` /
// `judge.cpp::fixed4` / `edge_profile_metric.cpp::num3` / `shadow_edge_metric.cpp::mmStr` 等
// 走 `std::fixed << setprecision` 的副本本批**不动**——换格式化机制换不出任何收益，
// 而"两种机制在极端值上是否逐字节相同"是要实测才能写的结论。
#include <string>

namespace Knodax::imgqa {

/// `snprintf("%.2f", v)`。
[[nodiscard]] std::string fx2(double v);
/// `snprintf("%.3f", v)`。
[[nodiscard]] std::string fx3(double v);
/// `snprintf("%.4f", v)`。
[[nodiscard]] std::string fx4(double v);
/// `snprintf("%.6f", v)`。
[[nodiscard]] std::string fx6(double v);
/// `snprintf("%.17g", v)`：写进 lua、必须能原样读回同一个 double 的那一档。
[[nodiscard]] std::string g17(double v);
/// `snprintf("%.*f", precision, v)`。**参数顺序 = 值在前、精度在后**（与合并前的
/// `dbNum` / `mdNum` / `dsNum` 一致；反过来传会把精度当值打出来，而两个都是 int 编译器不报）。
[[nodiscard]] std::string fixedN(double v, int precision);

}  // namespace Knodax::imgqa

#endif
