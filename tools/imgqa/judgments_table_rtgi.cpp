// 判据契约表 · **RTGI 逐像素闭式对拍段**（`rtgi-hits`，10 条，RTGI 批 2 刀 4b-1）。
//
// 缝按**仪器**切（先例 = judgments_table_block.cpp 等）：本台仪器的判据族是「闭式追交 vs
// GPU 命中事实」，与阴影族/时域族无共享口径。族全部是 **Foundation**：单帧启动期事实、
// 不涉时域比值口径；成立条件 = 「给定引擎 dump 的射线，GPU 的命中事实与独立第二实现一致」。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()。
//
// 容差理由的三条硬话（§1.10.2 决定 C）：① 盒/墙/地面只吃 float32 舍入（rtgiFloatTol，
// 2⁻¹⁶ 相对 + 1m 地板，推导在该函数注释）；② 球吃**逐像素推导**的弦高界（rtgiSphereMaxGap
// + 闭合根式），全程无手调数；③ 两类容差不共享任何常数——混成一个全局 tol = 把盒的
// 那一半也放宽了（本判据最容易做坏的形态，变异「球的界改固定大数」由
// `rtgi-hits-inject-sphere` 抓，链条见 rtgi_hits_inject.cpp 头注释）。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& rtgiHitsJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"rtgi-hits-solid", JudgmentFamily::Foundation,
            "盒/墙/地面 = 精确几何（网格面与 OBB 六面重合，无「网格 vs 解析」缝隙）⟹ 容差只吃 "
            "float32 舍入：2⁻¹⁶ × max(1m, t)（GPU 全链 float32：实例矩阵 + slab 求交 ~10–20 "
            "次浮点运算累积 ≤ 2⁻²⁰ 相对，再留 16 倍余量；1m 地板盖住小 t 的绝对项）。它比球的"
            "几何缝隙（本机 ≈1.7 mm）小两个数量级 ⟹ 没有把盒的那一半跟着球的界放宽。\n"
            "· 比较项 = (hitKind, instanceIndex, distanceT)（决定 B：primitiveIndex 不承重）。",
            {"docs/rtgi批2_场景TLAS.md §1.10.2 决定 B/C（主 agent 拍死：盒不给网格容差）",
             "变异实跑 M1（盒 slab 的 entry/exit 符号写反）：本条红 83743 格——盒从闭式候选里"
             "消失，GPU 报的命中全数 reason=instance（want=哨兵 got=slot2@6.82… 点名像素），"
             "同时 rtgi-hits-nontrivial 红（地面/盒/墙 0 像素）",
             "tools/imgqa/selftest_rtgi.cpp：OBB 闭式锚（正入/45°/旋转 90°/内含原点/平行面）+ "
             "「rtgiFloatTol(10) < 0.5·G(0.5,32,48)」两类容差不混断言"}},
        {"rtgi-hits-sphere", JudgmentFamily::Foundation,
            "GPU 打的是 makeUVSphere 内接网格、闭式解析理想球 ⟹ 偏差非负且有可算上界。界逐像素"
            "推导（决定 C，全程无手调数）：G = max_face(r − 平面距离)（rtgiSphereMaxGap 按生成器"
            "参数化逐三角形枚举，精确最大径向缝隙；本机 r=0.5/32/48 ≈1.67 mm，brief 引的经度弦"
            "矢高 1.071 mm 是它的下界——三角形沿对角线剖开，最远点在面内）；Δ ≤ Rc−√(R²c²−2RG+G²)"
            "（c=|dot(dir,N)|，N=闭式命中法向；一阶展开 = brief 的 G/c，掠射自动放宽）。读数打"
            "「最大 实测/界 比值」，> 1 才是红。\n"
            "· b ∈ (R−G, R) 的缝隙带格（网可漏射线）**不判** hitKind，打中时距离被弦长 2Rc 卡住。",
            {"docs/rtgi批2_场景TLAS.md §1.10.2 决定 C（「纯几何上界不闭合 ⟹ 界逐像素算」原文）",
             "变异实跑 M2（界改固定大数 0.05）：正半**保持全绿**（Δ≤21mm 被 50mm 吞掉——这正是"
             "「放宽过头」的形态），但 rtgi-hits-inject-sphere 红（判据红格数=0，δ=6.4mm 被吞）"
             "+ selftest 界锚红（0.050 vs G=0.0017）；M2b（界改 0）：本条红 6202 格（Δ 最大 21mm "
             "> ftol）——两个方向的做坏各有一条线红",
             "tools/imgqa/selftest_rtgi.cpp：球求根闭式（正入/偏心/相切/内含）+ G 的上下界夹逼 + "
             "bound ≤ 2·G_chord/c 逐 c 档（保证注入 δ=3× 必越界）+ 实现的 bound(c=1)=G+ftol 直钉"}},
        {"rtgi-hits-miss", JudgmentFamily::Foundation,
            "miss 判据双向：闭式有「网格必中」候选（盒，或穿过内接球 ball(R−G) 的确定球）而 GPU "
            "miss ⟹ 红；GPU miss 而闭式只有缝隙带候选或无候选 ⟹ 绿。「proc 场景 miss=0」不是独立"
            "断言，是本条 + 闭式侧共同兑现的读数（换场景 miss 就不是 0，判据不赌场景）。\n"
            "· 容差不适用（这是计数线）；缝隙带像素数单独出读数，不许拿它抵红格。",
            {"docs/rtgi批2_场景TLAS.md §1.10.3「追交完全没跑 / TLAS 空 ⟹ 逐像素大面积红，不是靠"
             "命中数=0 这种聚合量」+ §1.10.6「只跑一个场景等于没测到 miss 那一半」",
             "变异实跑：M3（闭式恒判命中）与 M4（闭式恒判 miss）的红落在 solid/sphere/nontrivial"
             "（proc 场景 GPU miss=0，本条的靶在实机场景上量不到——如实写明）；本条的直接靶由"
             "反半 HitToMiss 注入兑现（reason=miss 恰红一格，实跑）与 selftest 合成场景",
             "tools/imgqa/selftest_rtgi.cpp：合成两实例场景的 miss 半边（确定盒在前 = GPU miss 必"
             "红；只有缝隙带球 = GPU miss 合法）"}},
        {"rtgi-hits-nontrivial", JudgmentFamily::Foundation,
            "反「空集上的绿」：地面/墙/盒/球(确定) 四类**各须 >0 像素**（否则 solid/sphere 两条"
            "判决线的绿不构成结论——对空集合的断言恒真，本批点名的假绿形态）+ 命中 instanceIndex "
            "在 TLAS 实例数组内 + primitiveIndex 落在该实例的三角形合法区间 [0, triCount)（决定 B "
            "的信息位：与三角形顺序无关的性质）。triCount 公式出处 = procedural_geometry 接口文档"
            "（盒 12 / 球 2·slices+(stacks−2)·slices·2），非抄来的数。",
            {"skill rgl-test-discipline「对空集合的断言要加前提守卫」+ docs/rtgi批2_场景TLAS.md "
             "§1.10.2 决定 B（primitiveIndex 只作信息位）",
             "变异实跑：M1（盒求交写反）与 M4（闭式恒 miss）均 ⟹ 地面/盒/墙 0 像素 ⟹ 本条红"
             "（读数行「🔴 有类别 0 像素（对应判决线的绿是空集上的绿）」）",
             "tools/imgqa/selftest_rtgi.cpp：triCountOf 闭式（盒=12、32×48 球=2976 与预设注释"
             "对账）"}},
        {"rtgi-hits-inject-instance", JudgmentFamily::Foundation,
            "反半（§1.10.4）：把一个盒命中格的 instanceIndex 改成「该像素解析不出交点」的另一枚"
            "合法实例的 slot（合法值才测得出 index 承重），判据必须**恰红一格**、红在注入格、"
            "reason=instance。本条的绿不是「命中事实对了」的证据，是「判据有牙」的证据；它红 = "
            "判据或注入器坏了。无容差概念（判的是「必须红」）。",
            {"docs/rtgi批2_场景TLAS.md §1.10.4（本批第三次栽在只钉一半）+ §1.10.3「实例排布错 ⟹ "
             "index 逐像素错而距离可能对——只比距离抓不到」",
             "变异实跑：注入器停用（返回原字节）⟹ 本条红（字节改动=否）——反半对注入器的依赖是"
             "实测的，不是注释里的",
             "tools/imgqa/selftest_rtgi.cpp：合成场景上同一条注入的端到端红 + 恒等注入必被"
             "rtgiInjectionChanged 识破"}},
        {"rtgi-hits-inject-distance", JudgmentFamily::Foundation,
            "反半：把一个盒命中格的 distanceT 挪 +5cm（≫ float 容差：t=24m 处容差 3.7e-4 m，"
            "5cm 是它的 135 倍；且改的是盒——不碰球的界），判据必须恰红在注入格、reason=distance。"
            "无容差概念（判的是「必须红」）。",
            {"docs/rtgi批2_场景TLAS.md §1.10.4「把一个 distanceT 挪出容差」原文",
             "变异实跑：盒容差被改成球的缝隙带宽度（两类混用）⟹ 5cm 仍红，但 selftest 的"
             "「rtgiFloatTol ≪ G」断言先红，归因不混",
             "tools/imgqa/selftest_rtgi.cpp：合成场景上同一条注入的端到端红"}},
        {"rtgi-hits-inject-miss", JudgmentFamily::Foundation,
            "反半：把一个**确定命中**格改成 miss 哨兵四元组（t=−1/kind=0/idx=0xFFFFFFFF/prim="
            "0xFFFFFFFF，探针 shader 的写侧契约），判据必须恰红在注入格、reason=miss。选格谓词"
            "排除缝隙带（那里 miss 是合法读数，红不了）。无容差概念。",
            {"docs/rtgi批2_场景TLAS.md §1.10.4「把一条命中改成 miss」原文 + §1.10.3「TLAS 空 ⟹ "
             "全 miss」的微观形态",
             "变异实跑：闭式恒判 miss ⟹ 正半 rtgi-hits-miss 大面积红；注入器停用 ⟹ 本条红",
             "tools/imgqa/selftest_rtgi.cpp：合成场景上同一条注入的端到端红"}},
        {"rtgi-hits-inject-sphere", JudgmentFamily::Foundation,
            "反半（决定 C 的守门人）：把一个确定命中球格的 distanceT 挪 δ = 3×经度**弦**矢高/|dot|"
            "（δ 由注入器从数据档参数**独立**推导，不调用被判据的界函数）。正确的界下 δ 必越界"
            "（selftest 钉 bound ≤ 2·G_chord/c，δ 取 3×）⟹ 恰红在注入格；界被改成 ≥δ 的固定大数 "
            "⟹ 判据不红 ⟹ **本条红**——「把球的容差写死成一个大数」这条失效形态的唯一机器判据。"
            "选格要求 |dot| ≥ 0.5（掠射格 δ 与界同时发散，归因不干净）。",
            {"docs/rtgi批2_场景TLAS.md §1.10.3 末行「容差被写死成一个大数 ⟹ 人造的球贴边用例必须"
             "仍绿（说明放宽过头了）」+ §1.10.2 决定 C 末段",
             "变异实跑：界改固定大数（0.05 m）⟹ 本条红（判据红格数=0）；界改 0 ⟹ 正半球判据红",
             "tools/imgqa/selftest_rtgi.cpp：bound(c) ≤ 2·G_chord/c 逐 c 档 + G_face/G_chord 比值"
             "夹逼（δ 的越界性是推导不是赌）"}},
        {"rtgi-hits-weak-format", JudgmentFamily::Foundation,
            "弱模式（场景含 glb：闭式侧无模型，🔴 不判「该打中什么」）的格式一致性：hitKind ∈ "
            "{0,1}；命中 ⟹ 距离 ∈ (0, tMax + float 容差]（tMax = camera.lua 的 far，探针 push 的"
            "远界）且 instanceIndex < TLAS 实例数（日志回显）；miss ⟹ 哨兵四元组逐字段等于探针 "
            "shader 写侧的常数。容差只出现在 tMax 上界一处（float 比较的舍入），其余是离散量。",
            {"docs/rtgi批2_场景TLAS.md §1.10.6「两个场景都跑，只跑一个等于没测到 miss 那一半」+ "
             "任务边界「bistro 的闭式对拍只能对射线打了什么」",
             "变异实跑：selftest 四臂合成（哨兵坏 t=−2 / 超 tMax / idx 越界 / kind=7）各计 1；"
             "同一算子被 bistro 实跑直接调用（四计数全 0 的绿 = 真机数据过）",
             "tools/imgqa/selftest_rtgi.cpp：读盘往返（编码→解码逐字节）+ 弱格式三臂 + 哨兵常量对账"}},
        {"rtgi-hits-weak-nontrivial", JudgmentFamily::Foundation,
            "弱模式的非平凡性：hits>0 且 miss>0（既不是「全空 = 追交没跑」也不是「全中 = 背景被"
            "错误几何糊住」）+ distinct instanceIndex 计数出读数。bistro 的 miss ≈ 5.9 万是**读数**"
            "不是判据（绑机器绑场景，写死它 = 未来的假红）。不跑反半：没有可违反的闭式期望，"
            "「必须红」在这里无从定义——这条边界写进 observed，不许被下游读成全量通过。",
            {"rgl/rtgi_probe.cppm logProbeSummary 头注释（「全空/越界」两条 WARN 的场景无关性同源）"
             "+ docs/rtgi批2_场景TLAS.md §1.10.4（反半的定义域 = 有闭式期望的场景）",
             "本条的失效形态 = 「全中/全空被放行」= hits>0 && miss>0 两个计数各守一边；bistro "
             "实跑读数 hits=30849 miss=59151（两边都非零，实机过）",
             "tools/imgqa/selftest_rtgi.cpp：合成 hits 三臂钉住 hits/miss 计数口径（全中 4/0、"
             "全空 0/4、正常混合）——非平凡性线的两个分量都有独立读数"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
