export module rtgi_l1_normals;

import kdxstd;

/**
 * rtgi_l1_normals —— RTGI L1 辐照度域读数的 **10 个固定法向**（kdxbase，纯常量零设备）。
 *
 * ## 为什么单独一个模块（单一来源 + 访问路径消费它，AGENTS 哲学第 1 条）
 * 这 10 条法向（±x ±y ±z + 四面体斜向 (1,±1,±1)/√3）此前只有一份实现：`tools/imgqa` 的
 * `rtgiL1Normals()`。GT 同探针 direct pass（引擎 `RtGtProbe`）落盘的 payload 按
 * **(probe, normal) 对主序**排布，而 normals **不落盘**——工具侧必须拿**同一份**法向、
 * **同一个顺序**去解释 payload。两侧各抄一份 = 「同一法向集」这个假设会在无人察觉时漂开，
 * 而漂了之后的读数看起来仍然合理（只是每行配错了法向）。所以数值住这里，两侧都 import 它：
 *  · 引擎（kdxgfx 的 `rt_gt:probe`）填 `g_normals` buffer；
 *  · 工具（imgqa 链 kdxbase）的 `rtgiL1Normals()` 退化成薄包装（本模块是数值唯一出处）。
 *
 * ## 为什么 constexpr 而不是运行时算 `1.0/std::sqrt(3.0)`
 * 斜向分量写的是 `1/√3` 的**最近 double** 字面量（`0x1.279a74590331dp-1`）。它与运行时表达式
 * `1.0/std::sqrt(3.0)` 逐位相同（IEEE-754 正确舍入的 sqrt + 除法；`tests/test_rtgi_l1_normals.cppm`
 * 有一条逐位对账钉住这件事）。constexpr 让引擎侧零静态初始化顺序问题，也让「10 条」这个形状
 * 进类型而不是进注释。
 *
 * ## 顺序即契约
 * 前 6 条 = ±x/±y/±z（逐位轴单位向量），后 4 条 = (1,1,1),(1,-1,-1),(-1,1,-1),(-1,-1,1) 各乘
 * 1/√3（四面体的四个顶点）。改顺序 = 改落盘 payload 的行序 = 引擎与工具必须同时改，判据 =
 * `tests/test_rtgi_l1_normals.cppm` + `imgqa selftest` 的 `checkRtgiL1Normals`。
 */

namespace Knodax {

/** 一条 L1 固定法向（double；消费方按需收窄到 float——收窄只发生在上传边界）。 */
export using RtgiL1Normal = std::array<double, 3>;

/** 法向条数（落盘 payload 的 normalCount 字段与它逐次对账）。 */
export inline constexpr uint32_t kRtgiL1NormalCount = 10u;

/** 1/√3 的最近 double（= 运行时 `1.0/std::sqrt(3.0)` 的逐位值；见文件头）。 */
inline constexpr double kRtgiL1InvSqrt3 = 0.5773502691896258;

/**
 * 10 条固定法向（唯一数值出处）。前 6 条轴向量逐位精确；后 4 条 = 四面体顶点 × 1/√3，
 * 每条都是单位长度（3 × (1/√3)² 在 double 里恰为 1 的邻域，判据见 tests 的单位长度断言）。
 */
export inline constexpr std::array<RtgiL1Normal, kRtgiL1NormalCount> kRtgiL1Normals = {{
    {{1.0, 0.0, 0.0}},
    {{-1.0, 0.0, 0.0}},
    {{0.0, 1.0, 0.0}},
    {{0.0, -1.0, 0.0}},
    {{0.0, 0.0, 1.0}},
    {{0.0, 0.0, -1.0}},
    {{kRtgiL1InvSqrt3, kRtgiL1InvSqrt3, kRtgiL1InvSqrt3}},
    {{kRtgiL1InvSqrt3, -kRtgiL1InvSqrt3, -kRtgiL1InvSqrt3}},
    {{-kRtgiL1InvSqrt3, kRtgiL1InvSqrt3, -kRtgiL1InvSqrt3}},
    {{-kRtgiL1InvSqrt3, -kRtgiL1InvSqrt3, kRtgiL1InvSqrt3}},
}};

/** 只读视图形态的访问函数（消费方拿 span，不各自 `std::span{kRtgiL1Normals}` 拼形状）。 */
export inline constexpr std::span<const RtgiL1Normal> rtgiL1NormalsView() {
	return kRtgiL1Normals;
}

}  // namespace Knodax
