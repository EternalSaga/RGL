// rtgi_geom.cpp —— 场景事实 → 解析几何视图的**唯一装配点**（`rtgi-grid` 与 `gi-gt` 共用）。
//
// ## 为什么单独一个 TU（按“失效形态”切，不是按行数找空位）
// 这段代码本身只有几行，坏法却与“读数据档”（rtgi_scene_facts.cpp）和“用几何算交”
// （rtgi_closed_form.cpp）都不同：它坏在**漏乘实例缩放 / 把球的缝隙带算成 0**，症状是
// 所有几何相关问题一起偏，且两边的读数看起来仍然合理。原先它住在 `rtgi_grid.cpp` 的匿名
// namespace 里，只有一台仪器能看见；`gi-gt` 的直接积分臂需要同一条可见性判据，复制一份
// 就等于给「同一条射线两边判出不同结果」开了一扇门。
//
// 这里只做装配：几何数值的唯一来源仍是 `RtgiInstance`（数据档）与 `rtgiSphereMaxGap`
// （闭式推导），本文件不引入任何新的场景常数。
#include "rtgi_hits.h"

namespace Knodax::imgqa {

std::vector<RtgiInstanceGeom> rtgiBuildGeomView(const RtgiSceneFacts& facts)
{
    std::vector<RtgiInstanceGeom> geom;
    geom.reserve(facts.instances.size());
    for (const auto& inst : facts.instances) {
        RtgiInstanceGeom g;
        g.inst = &inst;
        if (inst.shape.sphere)
            g.gap = rtgiSphereMaxGap(inst.shape.radius, inst.shape.stacks, inst.shape.slices)
                * inst.scale;
        geom.push_back(g);
    }
    return geom;
}

}  // namespace Knodax::imgqa
