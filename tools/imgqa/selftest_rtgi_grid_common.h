#pragma once
//
// selftest_rtgi_grid_common.h —— `rtgi-grid` 自检两个 TU 共用的**场景夹具**（RTGI 批 2 刀 5）。
//
//   为什么这是一条缝、而不是「哪个文件有空位」：`selftest_rtgi_grid.cpp` 到 511 代码行（工具侧
//   上限 500）被文件护栏逼出刀。切法沿用该文件头注释里**已经声明过**的那条缝——被测层：
//
//     · `selftest_rtgi_grid.cpp`         = **闭式几何层**（`rtgi_grid_sh.cpp`）：SH 基正交归一与
//                                          分量顺序 / 球面多边形矩三个闭式锚 / 精确系数（对称性、
//                                          独立球冠闭式、对参考求积）
//     · `selftest_rtgi_grid_replay.cpp`  = **累加与判决层**（`rtgi_grid_replay.cpp` +
//                                          `rtgi_grid_inject.cpp`）：重放两套累加对拍手工实现 /
//                                          方差累加器接错源 / 紧容差与逐格判定 / 单调性判决线 /
//                                          反半四条端到端 + 恒等注入识破 + 无靶必抛
//
//   两层的**共同前提**是同一套几何夹具（造一枚盒/球、把它摆到某处、给一个 albedo）。它不属任何
//   一层，留在其中一个 TU 里就得被另一个 TU 抄一份第二实现——而"两份夹具"正是本文件存在的理由
//   （夹具本身错了，两边一起错，对拍就失去意义，同 `selftest.h` 里 Checker 必须单一出处的理由）。
//
//   🔴 这里只准放**构造输入**的辅助，不准放任何判据：判据一旦搬进来，两个 TU 就共享了同一条
//   "什么算对"，跨 TU 的独立性当场失效。
//
#include "rtgi_grid.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace Knodax::imgqa {

/// 自检用的 π（双精度；被测侧的浮点容差都按它算，别混用 float 版）。
inline constexpr double kGridTestPi = std::numbers::pi_v<double>;

/// 归一化（夹具里所有方向都从这条走，避免各处手写长度不同的"单位"向量）。
inline std::array<double, 3> gridTestUnit(std::array<double, 3> v)
{
    const double n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return {v[0] / n, v[1] / n, v[2] / n};
}

/// 一枚轴对齐盒（中心 + 半厚 + 常数 albedo）。`slot` = 命中字节里的实例号（1 基）。
inline RtgiInstance gridTestBox(
    uint32_t slot, double px, double py, double pz, double h, double rho)
{
    RtgiInstance i;
    i.type = "proc_box";
    i.slot = slot;
    i.shape.hx = i.shape.hy = i.shape.hz = h;
    i.px = px;
    i.py = py;
    i.pz = pz;
    i.cr = i.cg = i.cb = rho;
    return i;
}

/// 一枚球（`segs` = stacks/slices；网格化后的**内接**球，所以闭式对它只会"略小"）。
inline RtgiInstance gridTestSphere(
    uint32_t slot, double py, double r, double rho, uint32_t segs = 48)
{
    RtgiInstance i;
    i.type = "proc_sphere";
    i.slot = slot;
    i.shape.sphere = true;
    i.shape.radius = r;
    i.shape.stacks = i.shape.slices = segs;
    i.py = py;
    i.cr = i.cg = i.cb = rho;
    return i;
}

/// 实例表 → 被测接口要的几何表（球才需要"网格化弦高"这一项，盒恒 0）。
inline std::vector<RtgiInstanceGeom> gridTestGeoms(const std::vector<RtgiInstance>& inst)
{
    std::vector<RtgiInstanceGeom> g;
    for (const auto& i : inst) {
        RtgiInstanceGeom one;
        one.inst = &i;
        if (i.shape.sphere)
            one.gap = rtgiSphereMaxGap(i.shape.radius, i.shape.stacks, i.shape.slices) * i.scale;
        g.push_back(one);
    }
    return g;
}

}  // namespace Knodax::imgqa
