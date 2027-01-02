// rtgi_signal_grid.slang —— RTGI **信号网格 ↔ 渲染网格**的映射本体（纯函数、零绑定、叶子模块）。
//
// ## 为什么这是一条缝（不是"又一份工具函数"）
//
// 实时 GI 链有一族附件（`rtgi_signal` / `rtgi_accum` / `rtgi_fixed` / à-trous 三张 / 去噪尾那
// 十三张）住在**信号网格**上，而它们逐格读的 G-buffer（depth / normal / metalrough / velocity）
// 住在**渲染网格**上。于是链上每一个 pass 都要做一次"格坐标 ↔ 格坐标"的换算。本刀之前它被写成
// **字面量 `* 2`**，散在 13 个文件里（trace / skynee / temporal / à-trous / history-fix /
// upsample / denoise_pack / denoise_temporal / restir_init /
// restir_resolve / restir_spatial / restir_temporal 等）。字面量的后果不是"不好看"，是**换档时只能
// 全链一起改对**：CPU 的 `kRtgiSignalScale` 一改，任何漏掉的那一处都表现为"读错一格的表面"，
// 而它不报错、不出 VVL、静态截图照样看着正常（症状 = 边缘一圈的滤波半径被深度项悄悄改掉 /
// 越界 Load 返回 0 被当成贴脸表面）。这正是本项目"单一来源不承重、**访问路径必须消费那个来源**
// 才承重"那条哲学点名的形态：常量在 CPU 侧确实只有一份，但访问路径吃的是抄下来的 `2`。
//
// 判据只有一个：**这段换算需不需要知道"信号网格比渲染网格小几倍"**。需要 → 只能从这里取。
// 不需要的一律不进来（`restir_temporal::reprojectToHalf` 只做 `uv → 格下标`，尺度无关，留在原地）。
//
// ## 拆的边界在哪（数据流方向 / 输入输出类型 / 生命周期）
//
//   · **输入输出类型**只有两种：格坐标（`int2`）与 UV（`float2`）；没有第三种，所以它不会长成
//     "什么都能塞"的公共工具文件（那是把职责不符的代码挪进有余量的文件，不是拆分）。
//   · **数据流方向**单一：信号格 → 渲染格 → UV，反函数在同一处（`rtgiSignalGridPixAt`），
//     生产侧与消费侧因此**结构上**共用同一对式子。
//   · **生命周期**：无状态、同帧、纯函数 ⟹ 与 `rtgi_units.slang` 同族的**叶子模块**——
//     不 import 任何其它 shader 模块，任何着色器 import 它都不引入新的绑定/依赖边
//     （`import scene` 那类会带出 22 起整段 binding，这里一条都不带）。
//
// ## 单一来源与两侧对账（🔴 改档的人必读）
//
// CPU 侧唯一真相源 = `kdx/scene/render_graph/render_graph_contracts.cppm::kRtgiSignalScale`，它派生出
// `kRtgiSignalDownscale`（= 本文件那枚常量的对偶），附件尺寸经 `resolvedRtExtent` 落成 extent。
// shader 侧这份常量**必须与 CPU 那份同值**，对账不是注释：
//   · **数值对账**（两侧字面量比数值 + 全链换算行必须吃 helper、行内不许有字面 2）
//     = `tests/test_restir_gi.cppm` 的源树锚（`just test`，无设备）；
//   · **算式对账**（D=1 与 D=2 两档下格坐标 / 样本点 UV / 落点量化各自算得对不对）
//     = 同一批函数的设备探针 `tests/shaders/restir_gi_algebra.comp.slang` op23
//     （`just test-gpu`；探针调的就是这里，不是测试副本）。
// 只改一侧的形态 = 生产按 D=2 写样本、消费者按 D=1 找样本 ⟹ 错位量级从 0.25 格变成**整格**，
// 而且**静态档读不出来**（2026-11-14 那处 0.5 全像素错位是同一族病，读数与判据 →
// `rtgi_denoise_shape.slang` 的「对齐口径」那节）。
//
// ## 名字为什么不叫 half
//
// 类型与函数一律叫 **grid**（信号网格）而不是 half：倍数是常量、不是语义。出厂档当前是 2
// （= 半分辨率），而实验/降级档（1.0 = 满渲染网格、0.25 = 四分之一）下 "half" 会直接变成假话，
// 比假数字更容易骗到下一个读代码的人。历史名 `halfW/halfH`（push 字段）与 `halfExtent`
// （C++ 变量）留作既有事实不改——**值**都是从 `kRtgiSignalScale` 现算的，改档不会漂。

/// 信号网格 → 渲染网格的**整数倍数**（shader 侧唯一字面量）。
/// 🔴 = CPU 的 `kRtgiSignalScale` 的倒数（`render_graph_contracts.cppm`）；对账见文件头。
/// 档位记号：2 = 半分辨率（出厂）；1 = 满渲染网格（信号分辨率实验档）；4 = 四分之一。
static const uint kRtgiSignalDownscale = 2u;

/// 信号格 → 渲染格：**取块左上那个渲染纹素**（不是块中心，也不做过滤）。
/// 🔴 这条口径是**链级**的：生产侧（trace / skynee / restir_init / restir_resolve / denoise_pack）
///   按它写样本，消费者（à-trous / history-fix / upsample / denoise_temporal 的重投影）必须按同一
///   条找样本，否则「这个 texel 的 L」与「我重建的这个表面点」不是同一个点。
///   把它挪到块中心（`+1` 或对 2×2 取平均）会把一张图的 radiance 与它的 guides/velocity 拆成
///   两个世界点 —— 2026-11-14 判过一次，理由全文在 `rtgi_denoise_pack.comp.slang` 文件头。
/// @param downscale 显式倍数档（**只有测试探针该用这一枚**；产品侧一律用不带 d 的同名包装，
///        那样调用点在语法上就没有"传错倍数"的能力，钉两档的正确性由 op23 负责）
int2 rtgiSignalFullPixAt(int2 gridPix, uint downscale)
{
    return gridPix * int(downscale);
}

/// 产品侧入口：信号格 → 渲染格（倍数取本模块的常量，调用点无法给错）。
int2 rtgiSignalFullPix(int2 gridPix)
{
    return rtgiSignalFullPixAt(gridPix, kRtgiSignalDownscale);
}

/// 渲染格 → 信号格（`rtgiSignalFullPix` 的左逆：块内任意渲染纹素都归到那一格的样本上）。
int2 rtgiSignalGridPixAt(int2 fullPix, uint downscale)
{
    return fullPix / int(downscale);
}

/// 产品侧入口：渲染格 → 信号格。
int2 rtgiSignalGridPix(int2 fullPix)
{
    return rtgiSignalGridPixAt(fullPix, kRtgiSignalDownscale);
}

/// 信号格 `i` 的**样本点** UV（在信号网格归一化域里）。
/// 样本不住在块的几何中心：生产侧取块左上纹素 ⟹ 半 texel `i` 的样本点在渲染网格里是
/// `i·D + 0.5`，换成信号格单位就是 `i + 0.5/D`。D=2 时 = `i + 0.25`（2026-11-14 那条
/// "重投影原点必须减 0.25 而不是 0.5" 的错位就是这个数），D=1 时退化回通常的纹素中心
/// `i + 0.5`——**同一族口径在满分辨率档的自然退化**，不需要第二条式子。
/// ⚠ 与 `rtgiSignalFullPix` 的区别只在归一化用的分母：这里除**信号网格**尺寸（调用点的 push 里
///   就有），因此不需要"渲染网格 == D × 信号网格"这条前提成立到最后一个奇数列。
float2 rtgiSignalGridSampleUvAt(int2 gridPix, float2 gridSize, float downscale)
{
    return (float2(gridPix) + 0.5 / downscale) / gridSize;
}

/// 产品侧入口：信号格 → 样本点 UV。
float2 rtgiSignalGridSampleUv(int2 gridPix, float2 gridSize)
{
    return rtgiSignalGridSampleUvAt(gridPix, gridSize, float(kRtgiSignalDownscale));
}
