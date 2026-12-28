// ssr_trace.frag —— 屏幕空间反射的 **march 本体**（Phase 15 批 15.3 子步 B：自 ssr.frag
// 拆出；march/减法/三条 fade 原样搬，取色加法与粗糙度模糊搬进 ssr_apply.frag）。
//
// ── 形态（为什么拆成 trace + apply 两 pass）──
// 本 pass 只做「反射是什么」：DDA ray march + 命中处置信度（含减 IBL specular），将结果以
// **premultiplied** 形态写进半分辨率的 `ssr_trace`；「反射怎么合成」= 粗糙度感知模糊 +
// 加法，全在 apply pass（`ssr_apply.frag`，全分辨率）。两件事此前长在同一枚全分辨率 pass 里
// （批 15.1 后半的单 pass 形态），拆开买两样东西：
//  ① **成本**：march 的成本 = 每像素采样次数（§1.1 推论①），半分辨率 = 1/4 像素，而反射是
//     低频信号（本来就靠粗糙度模糊看），半分辨率不亏画质；
//  ② **可模糊性**：模糊必须作用在「反射贡献」这张独立图上，且**加法减法必须同源**——
//     premultiplied（rgb 已乘 weight、a = weight）让模糊 = 逐通道均值，加/减两项被同一个
//     权重一起平均，不需要事后重建置信度。
// 输入 = `light` pass 写好的 `scene_hdr`（反射源，全分辨率）+ G-buffer 现成量，输出 =
// `ssr_trace`（半分辨率 RGBA16F）。图内不可能读同帧 SSR 结果（`light` 正在写 `scene_hdr`），
// 所以形态唯一（论证 → `docs/phase15_plan.md` §2.1）。**deferred-only**：权重全从 G-buffer
// 算，当年 forward 图没有 G-buffer（D1 对等豁免 → §0.1；forward 已随刀②.2 删除，装饰器跳过条件保证本 shader 只在带 G-buffer 的图跑）。
//
// ── premultiplied 约定（两 pass 之间的契约，改任何一侧都要同步）──
//     rgb = weight * (F * reflected - iblSpec)      a = weight
// 所有未命中 / 早退路径写 `float4(0, 0, 0, 0)`（= 「本 texel 无贡献」，apply 侧的
// 「trace 采样全零 ⟹ 直接 return hdr」早退据此成立 = 影响域判据的前提）。weight 恒 > 0
// （weight ≤ 0 走早退），所以 a == 0 ⟺ rgb 恒 ±0，premultiplied 不变式自洽。
// 旧形态（单 pass 直接 `hdr.rgb + weight·(…)` 写 ssr_applied）里「未作用像素逐位 = hdr」
// 靠每条早退 `return hdr`；新形态里同样的纪律搬到 apply（早退 return Load 的 hdr），本 pass
// 的早退只是写零——**加法不再发生在本 pass**，`scene_hdr` 的 Load 直通也随之一并移除。
//
// ── 半分辨率对齐口径（确定性约定，别改成过滤）──
// 本 pass 的 viewport = 渲染网格 × 0.5（`RgAttachmentDesc::extentScale`，装配侧
// render_graph.cppm kSsrTraceScale）。三条约定合起来才是「同一个点」：
//   · 半分辨率像素 i 的**代表点** = 全分辨率纹素 2i 的中心 (2i+0.5)/W（**左上纹素**）。
//     G-buffer / depth / 逐像素参数全部 `Load(gpix = 2i)` ⟹ 代表点上恰好一个纹素，无过滤。
//   · 半分辨率像素 i 覆盖全分辨率 [2i, 2i+2)，其几何中心 2i+1.0 **不是**任何纹素的中心
//     （恰在两纹素中心之间）。取块中心只能双线性混合前景/背景——债-171 记的 462 px 边缘
//     偏差正是「LINEAR 读 G-buffer」的形态；取 2i 是确定的最近纹素，接受半像素相位差。
//   · 任何**由代表点导出的 uv** 一律 `(gpix + 0.5) / 全分辨率尺寸`，与 Load 的纹素同一世界点
//     （sampleAlong 的深度纹素是这条的第二个消费者）。本 pass 的 `SsrInput.uv` 是半分辨率
//     像素中心（= 全分辨率 2i+1.0），**不用于任何重建**——march 起点来自 G-buffer 位置；
//     别把它和代表点混起来（那是两个不同的点）。
//   奇数窗口下 traceW = floor(W/2) ⟹ 2·traceW ≤ W，gpix 恒不越界。
//
// ── 算法 ──
// McGuire & Mara, Efficient GPU Screen-Space Ray Tracing (JCGT 2014) 的 2.5D DDA：把反射
// 射线投进屏幕网格逐格走，用深度缓冲判命中。按 §1.3 的裁决**照论文自己实现**，不搬 Filament
// 的移植体（其 BSD-2 声明因此不需要随文件保留）。
//
// 与论文/常见移植的**两处刻意偏离**，都是本项目判据逼出来的，改回去之前先读 §1.3 与 §3.1：
//  ① **投影精确的 λ 参数化**，不做「屏幕坐标线性插值」近似。常见移植（含论文参考实现）把
//     射线两端投到屏幕后**线性**插值 z；而 ndc.z 沿世界直线不是线性的，中点误差量级 ≈ 视深
//     的调和/算术平均之差（本场景 5% 量级 ⟹ 反射位置系统性偏移十几像素）。批 15.0 的闭式
//     反射靶预测的是**精确**几何倒影，线性近似会让判据量到"实现有偏"的假信号。这里改走
//     投影式：clip(t) = C0 + t·Cd 对 t 线性，屏幕坐标是它的有理函数，格边界穿越解
//         t = (A·C0.w − C0.x) / (Cd.x − A·Cd.w)      （A = 目标 ndc 值）
//     一步求出，**精确**。代价 = 每格一次除法。（x,y 本身沿世界直线是线性的——透视把直线
//     映成直线——所以"走哪些格"两种做法相同，差的只是"格处的深度"。）
//  ② **命中判据用世界空间沿射线的有符号距离**，不比 ndc 深度。定义
//         along(t) = dot(Q(s(t)) − P, R) − t
//     其中 Q 是该屏幕像素的深度对应的世界点。along > 0 ⟺ 几何还在射线**前方**（未命中），
//     along < 0 ⟺ 射线已穿到几何**后方**。⟹ `thickness` / `bias` / `maxDistance` 三个参数
//     **直接是世界单位**，这正是 §1.3 那条红线（"世界单位参数一个都不许抄 Filament"）要求
//     的口径——若比 ndc 深度，这三个参数就得随投影参数标定，抄过来的数值含义不明。
//     （批 15.1 收尾：三个量仍走世界单位口径，但定值改从 SceneBounds.radius 与
//     worldPerPixel **导出**——米制常量在 scale=0.01 的交付场景下不可解读，参数区有账。）
//
// ── 纹理空间口径 ──
// ray march 在**本帧抖动空间**求交（深度缓冲与 `readSsrViewProj()` 同为抖动后口径，见
// scene_data.cppm kSceneDataSsrOffset）。本 pass 的 viewport 是半分辨率，但 **uv 空间不变**
// （pos/extent 各自归一化到 [0,1]，march 起点走 uvFromClip、深度采样走全分辨率纹素），
// 抖动网格与全分辨率 pass 同一张。不做 un-jitter——那是下游时域滤波器的活（同 ao_apply 纪律）。
//
// ── 命中处 = 置信度混合（15.2 子步 C 起；本步只把「加法」搬去 apply，减法留本 pass）──
// 命中且 weight>0 的路径写 premultiplied 的 `weight * (F * reflected - iblSpec)`。
// `scene_hdr` 里已含 light.frag 加的 IBL specular，SSR 命中 ⟹ 那一项该被反射内容**顶替**
// 而不是叠加（旧形态双计偏亮，且「反射到暗物」永远无法让像素变暗 = SSR 开/关差分恒 ≥0）。
// `iblSpec` = light.frag 那一项的**同函数重算**：直接调用 `pbr.slang::shadeAmbient`
//（它只算环境镜面），本 pass 不再维护第二份镜像算式。相消条件的推导住
// pbr.slang 那个函数的注释，本文件只负责喂与 light.frag 同口径的输入（mc / ext / 钳制后的
// metallic、roughness，见 main）。
// 减法**留在 trace** 的裁决：premultiplied 均值对「加性两项」一视同仁（同一 weight 一起
// 平均），减法放 apply 反而要 apply 重读 env cubemap + 重算 envBrdf（绑定面翻倍、且相消
// 条件跨 pass 对齐比同 pass 脆弱得多）。
//
// ── 反射源只含不透明场景（本批）──
// trace 的色输入是 `scene_hdr`，图 plan 把它插在 **transparent 之前**（light 之后），所以
// 读到的成片只有不透明光照；透明（玻璃/灯罩）自身的反射不在本批（→ 画质计划 §4.D2）。
// apply 仍在 transparent 之后，透明混合得到的最终色不被改写、只是在它之上加反射和。
// 边界：被透明面盖住的像素仍按**其下方不透明面**的 G-buffer 门控/相减（透明不写深度、
// 不写 G-buffer）——下方若恰是光滑面，减法少算了透明混合对 IBL 项的衰减；出厂村庄
// 玻璃下方是粗石，过不了 roughness 门控，实测不产生可见错位（→ 本批交付单残留）。
//
// ── 绑定面（与 CPU 侧 addSsrTraceEntry 成对；G-buffer 通道号镜像 light.frag）──
//   3 = 空位（批 N+1 起 sceneData 退役；ssrViewProj/ssrParams/ssrGate 走 binding 31；
//       @723776 ssrParams = 尺度锚点 + 三个导出系数；@723792 ssrGate = 粗糙度门控区间
//       （本 pass 只读 x/y，z = blurScale 是 apply 的旋钮）。
//       各槽口径与默认值真相源 → scene_data.cppm / configs/runtime.lua `ssr` 块）
//   4 = scene_hdr（RGBA16F 线性 HDR，反射源；**全分辨率**，命中取色 Sample）
//   5 = gbuffer_normal（RG16_SNORM oct，解法走 scene.slang `octDecode` 单一来源）
//   6 = gbuffer_position（RGBA32_SFLOAT 世界坐标）
//   7 = gbuffer_metalrough（RGBA8_UNORM .r=metal .g=rough）
//   8 = depth（eD32Sfloat 深度图，eDepth aspect；`Load` 直取，不占 sampler）
//   9 = gbuffer_albedo（RGBA8_SRGB，Schlick fresnel 的 F0 要它——金属地面的 F0 就是 albedo，
//       省掉它等于把所有表面当介质，靶的金属地面反射会整个不出来）
//  10 = sampler（共享 LINEAR/ClampToEdge；**只有**命中取反射色用它——其余逐像素自身量全走
//       `Load` 整数纹素。旧单 pass 里「直通 Load 保证未作用像素逐位 = hdr」的判据纪律随
//       直通路径一起搬去 ssr_apply；本 pass 没有直通——输出是新图，早退 = 写零）
//  11 = envMapL(TextureCube) / 12 = envSamplerL(sky sampler)（15.2 子步 C：命中处减 IBL
//       specular 的重算源；light.frag 的 9/10 在本 pass 号接 4-10 之后。env 未上传 =
//       占位 0/0，shader 端 mipRange=0 不采样的契约，light.frag 同款）
//  13 = gbuffer_emissive（RGBA16F；.a = MaterialClass tag，减法要按 light.frag 的分类口径走
//       ——植被镜面归零、光源类强制电介质都在 pbr/light 侧，本 pass 只负责把类别喂进去）
//  另：binding 54 = objectMaterialExtTable 来自 `import scene_tables;`（逐对象 clearcoat/
//       sheen 扩展；槽由 CPU 侧 fillSceneRegionSlots 烘，本 pass 不另加参数）。

import scene;        // readSsrViewProj + readSsrParams + readSsrGate + octDecode + worldFromDepth + uvFromClip + readSceneLight
import ssr_trace;   // 共享 DDA 求交（与水面反射同一份实现）
import material_class; // MaterialClass（emissive.a tag → 具名谓词；减法按 light.frag 的分类口径走）
import pbr;          // shadeAmbient 的唯一算式（减法 = 同一个函数，禁止第二份镜像）
import scene_tables; // readObjectMaterialExt（binding 54）
import material_lobes;  // SurfaceModel / MaterialLobes（W-A3b：与 light.frag 同一条派生路径）

[[vk::binding(4, 0)]] Texture2D<float4> sceneHdrTex;    // 本帧成片（RGBA16F 线性 HDR，全分辨率）
[[vk::binding(5, 0)]] Texture2D<float2> normalTex;      // G-buffer oct 法线（rg16_snorm）
[[vk::binding(6, 0)]] Texture2D<float4> positionTex;    // G-buffer 世界坐标（rgba32_sfloat）
[[vk::binding(7, 0)]] Texture2D<float4> metalRoughTex;  // G-buffer .r=metal .g=rough
[[vk::binding(8, 0)]] Texture2D<float> depthTex;        // eD32Sfloat 深度图（eDepth aspect）
[[vk::binding(9, 0)]] Texture2D<float4> albedoTex;      // G-buffer albedo（rgba8_srgb，F0 用）
[[vk::binding(10, 0)]] SamplerState hitSampler;         // 共享 LINEAR/ClampToEdge
[[vk::binding(11, 0)]] TextureCube<float4> envMapL;     // 环境立方图（GGX 预滤波 mip 链，减法项）
[[vk::binding(12, 0)]] SamplerState envSamplerL;        // sky sampler（maxLod = mipLevels-1）
[[vk::binding(13, 0)]] Texture2D<float4> emissiveTex;   // G-buffer emissive（.a = MaterialClass tag）

struct SsrInput
{
    float4 position : SV_Position;  // **半分辨率** framebuffer 坐标（×2 = 全分辨率左上纹素）
    float2 uv       : TEXCOORD0;    // light.mesh 产出 = 半分辨率像素中心；本 pass 不用于重建（见文件头）
};

// ── 参数（**全部来自 scene data 尾区**，配置面 = configs/runtime.lua `ssr` 块）──
// 本 shader 里**没有一枚画质旋钮的默认值**：默认值的唯一真相源 = C++ 侧 `RuntimeConfig`
// 成员初始化值（两处定义迟早漂移，这是本项目反复登记的反模式）。缺块/缺键 = 结构体默认，
// 走的是同一条填充代码 ⟹ 「门关」与「门开但参数默认」共用同一条路径。
// 旧版这里是三枚按闭式靶（米制）调的世界单位常量，而交付场景 bistro 是 scale=0.01
// （世界包围球 r≈1.16）⟹ 同一常量不可能同时服务两者（2026-10-10 实测：靶
// SceneBounds.radius=31.06 / bistro radius=1.16）⟹ 三个量全部改从引擎已有的量导出，
// 系数本身进配置面。导出量：maxDistance = sceneRadius·maxDistanceRadii，
// thickness/bias = 像素数 × worldPerPixel（采样点口径，见 sampleAlong）。
//
// ⚠ **退化系数一律不 clamp**（自己定并写理由，2026-10-10）：
//   · `thickness_px = 0` 与 `bias_px >= thickness_px` 是**合法消融档**（判据 = 闭式覆盖率
//     恰为 0），clamp 掉它们 = 把反向消融静默改成另一档 = 消融失效；
//   · 逐条查过每条除法，**没有一条会 NaN/除零**：maxDistance ≤ 0 ⟹ tMax ≤ 0 ⟹ 循环里
//     `tStop > tCur` 恒假 ⟹ 永不命中（`tHit/maxDistance` 那条除法根本到不了），而
//     `tSing/maxDistance` 的 ±inf 被 `saturate` 收成 [0,1]；
//   · 系数为负 = 命中窗口 [−thickness, −bias] 变空或变宽，两种都"照字面执行"，
//     比"看起来正常其实被悄悄改过"好。
//
// ⚠ **两条 shader 侧不变式**（配置层不校验，理由 → `SsrTuning` 字段注释与
//   `readSsrBlock`）：
//   `biasPx < thicknessPx`（否则命中窗口为空 = 永不命中）、`roughFull < roughCutoff`
//   （否则门控**反向**：e0 > e1 时除数为负 ⟹ 光滑面 gate=0、粗糙面 gate=1；e0 == e1 时
//   仅 roughness 恰等于 e0 的像素出 0/0 = NaN，其余按 ±inf 被 clamp 收成 0/1）。违反都是
//   **可见**失效（实测反向档：凸包内覆盖率**恰 0**、凸包外泄漏 0 = "SSR 整个不起作用"）
//   且 `just ssr-check` 判据 A 直接红，不是静默漂移。
//
// 下面四个**刻意留在 shader 里当常量**：`kCellPx`（DDA 格边长）、`kMaxSteps`（步数上界）、
// `kRefineIters`（二分次数）、`kEdgeFadePx`（屏幕边界淡出宽度）。前三个是 **shader 形态与
// 成本决策**（循环上界与网格边长进配置 = 编译器拿不到常量 ⟹ 循环展开/提前退出全废，
// 且"步数上限"根本不是画质旋钮而是兜底保险丝）；第四个是屏幕像素域的经验常数，
// 与场景尺度无关，本批没有要扫它的人。
// DDA 格边长（**半分辨率**像素，15.3B 起）。2 = 半分辨率格 = 全分辨率 4px：格按本 pass 的
// 像素网格走（cellSize 换算见 main），步数与全分辨率时代比再减半——**这就是半分辨率的
// 成本来源**。靶的倒影边界是硬边，格粗于 2 会把边界量化出来（半分辨率下边界量化误差本身
// 已有 2 全分辨率 px，格不再加第三层）。
static const float kCellPx = 2.0;
// 步数上限。**刻意不抄 Filament 的 max(res)**（§1.3 红线：那是移动端小分辨率的宽松上界）。
// 行程上限 = kMaxSteps·kCellPx = 1024 **半分辨率** px = 全分辨率 2048 px（≥ 整屏宽）——
// 它是**兜底**不是预算：真实行程先被 maxDistance / 出屏 / 命中截断，只有横穿全屏的射线才
// 可能把步数走完（靶的倒影需要 ~240 px 行程里的大部分：射线只需走到"被反射内容的像"，
// 不必走完整个倒影区）。扫描表见 §3.2。
static const int kMaxSteps = 512;
// 命中点二分细化次数（在 [上一格穿越 t, 本格穿越 t] 上解 along=0）。
static const int kRefineIters = 4;
// 命中点离屏幕边界多近开始淡出（**全分辨率**像素——edgeFade 用全分辨率 px 算，视觉宽度与
// 拆 pass 前一致）。边界外的内容根本没画，越靠边反射越不可信。
static const float kEdgeFadePx = 24.0;
// 天空判据：深度 = 远平面清值（天穹像素无几何，深度停在 clear 值；原 forward skybox 机制
// 已随刀②.2 删除）。阈值与 rtao.frag 同值同因——两处必须一起改，否则 AO 当天空而 SSR 当几何（或反之）。
static const float kFarDepth = 0.9999;

[shader("fragment")]
float4 main(SsrInput input) : SV_Target
{
    // 半分辨率像素 → 全分辨率**左上纹素**（对齐口径 → 文件头「半分辨率对齐」）。本 pass 里
    // 所有对全分辨率资源（G-buffer / depth）的逐像素 `Load` 一律走 gpix。
    const int2 gpix = int2(input.position.xy) * 2;

    uint pxW, pxH, mLvl;
    depthTex.GetDimensions(0u, pxW, pxH, mLvl);
    // px = **全分辨率**尺寸（depth/G-buffer/scene_hdr 都是全分辨率）：worldPerPixel、
    // edgeFade、sampleAlong 的深度纹素、DDA 格换算全部用它——拆半分辨率后这些口径**不变**，
    // 变的只有 DDA 格（cellPx 乘 2，见下）。
    const float2 px = float2(float(pxW), float(pxH));

    // 天空不反射（它已经是"整个环境"，再叠一层 SSR 是双重计数且会糊掉天顶渐变）。
    if (depthTex.Load(int3(gpix, 0)) >= kFarDepth)
        return float4(0.0, 0.0, 0.0, 0.0);

    const float4 mr = metalRoughTex.Load(int3(gpix, 0));
    const float roughness = mr.g;
    // 粗糙度门控早退（**性能与正确性双重**：粗糙面本就不该有镜面反射，且这条早退让绝大多数
    // 像素根本不进 ray march —— 门控关掉的是整段 march 的成本，不是一个乘数）。
    // 门控区间 = scene data @723792（configs/runtime.lua `ssr.rough_full / rough_cutoff`）：
    // 低于 x = 满强度、高于 y = 完全不反射、中间 smoothstep 过渡（硬切会在材质边界出现可见的
    // 开关线）。⚠ 要求 x < y：反了 = 门控反向（光滑面全关、粗糙面满反射，实测靶上覆盖率恰 0），
    // x == y 时只有 roughness 恰等于该值的像素会 0/0 = NaN（其余被 clamp 收成 0/1）。
    const float4 gate = readSsrGate();
    const float roughGate = 1.0 - smoothstep(gate.x, gate.y, roughness);
    if (roughGate <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);

    // 材质类别（G-buffer emissive.a 的 tag，与 light.frag 同一个读取面）。
    // unlit 显式排除：light.frag 对 unlit 直接出 albedo、**一点 ambient 都不加** ⟹ 没有可被
    // 反射顶替的镜面项，减法是负数（会把亮的 unlit 面压暗），反射也不该作用在它上面。
    const MaterialClass mc = MaterialClass(uint(emissiveTex.Load(int3(gpix, 0)).a + 0.5));
    if (mc.isUnlit())
        return float4(0.0, 0.0, 0.0, 0.0);

    const float4 posSample = positionTex.Load(int3(gpix, 0));
    const float3 P = posSample.xyz;
    const float3 N = octDecode(normalTex.Load(int3(gpix, 0)).xy);
    const float3 eyePos = readSceneLight().eyePos;
    const float3 V = normalize(eyePos - P);      // 表面 → 相机（与 light.frag 同向口径）
    const float3 R = reflect(-V, N);             // 反射射线方向（|R| = 1 ⟹ t 就是世界距离）
    if (dot(R, N) <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);       // 退化（数值上不该发生）：宁可不反射

    // 共享 DDA 求交（本文件只保留 SSR 专属的粗糙度门控 / IBL 相减 / premultiplied 输出）。
    const ObjectMatrix vp = readSsrViewProj();
    const float4 ssrParams = readSsrParams();
    SsrTraceShape traceShape;
    traceShape.cellPx = kCellPx * 2.0;   // 半分辨率格 → 全分辨率像素（文件头半分辨率口径）
    traceShape.maxSteps = kMaxSteps;
    traceShape.refineIters = kRefineIters;
    traceShape.edgeFadePx = kEdgeFadePx;
    traceShape.farDepth = kFarDepth;
    const SsrTraceResult tr = traceSsrRay(depthTex, vp, ssrParams, P, R, px, traceShape);
    if (!tr.hit)
        return float4(0.0, 0.0, 0.0, 0.0);

    const float2 hitUv = tr.hitUv;
    const float weight = roughGate * tr.edgeFade * tr.distanceFade * tr.singularityFade;
    if (weight <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);

    // ── 命中处减 IBL specular（15.2 子步 C；15.3B 裁决：减法留在 trace，见文件头）──
    // iblSpec = light.frag 加进 scene_hdr 的镜面项，**由同一个函数重算**：
    // `pbr.slang::shadeAmbient`（砍旧退化链后它只算环境镜面，没有漫反射项可减）。相消的推导、
    // 为什么不能只截「基础镜面」、mipRange=0 的回落全部住那个函数的注释。
    // 这里只保证**输入与 light.frag 同口径**（任何一条不同 = 减的不是同一项）：
    //   · N / V / albedo / P 都来自同一 G-buffer 纹素（gpix）；
    //   · metallic = clamp(mr.r, 0, 1) 再被 `forcesDielectric()` 归零（light.frag 的两次赋值）；
    //   · roughness = clamp(mr.g, 0.04, 1.0)（light.frag 的钳制；**门控**用的是未钳制那份，
    //     两口径别混）；
    //   · ext = 逐对象材质扩展（binding 54），clearcoat/sheen/模型 tag 靠它才相消；
    //   · 与 light.frag 走**同一条**派生路径（deriveObjectLobes + 水膜恒零），不在这里手算 F0。
    const float3 albedo = albedoTex.Load(int3(gpix, 0)).xyz;
    const EnvParams env = readEnvParams();
    const ObjectMaterialExt ext = readObjectMaterialExt(uint(posSample.w + 0.5));
    const float metallicLight = mc.forcesDielectric() ? 0.0 : clamp(mr.r, 0.0, 1.0);
    const float roughClamped = clamp(roughness, 0.04, 1.0);
    const SurfaceModel model = surfaceModelFromTag(ext.surfaceModel);
    // emissive 不参与派生（MaterialLobes 只管光瓣），给零不影响相消。
    const MaterialLobes lobes = deriveObjectLobes(
        canonicalFromExt(albedo, metallicLight, roughClamped, float3(0.0), ext), ext);
    const float3 iblSpec = shadeAmbientResolved(P, N, V, lobes, model, env, envMapL, envSamplerL);
    // 加法项的 Fresnel F0 = 同一份 specBase（不再是未强制电介质的 lerp(0.04, albedo, mr.r)）。
    // 角度仍用 `saturate(abs(dot(N,V)))`：abs 只服务加法（背面像素的 fresnel 不该塌成 1），
    // 减法必须镜像 light，两条口径别混。
    const float3 F0 = lobes.specBase;
    const float NoV = saturate(abs(dot(N, V)));
    const float3 F = F0 + (1.0 - F0) * pow(1.0 - NoV, 5.0);

    // premultiplied 输出（契约 → 文件头）：rgb 已乘 weight、a = weight。加法在 ssr_apply。
    // 命中取色用**显式 LOD 0**：scene_hdr 是单 mip 的 HDR 附件，隐式 `Sample` 的 mip 由 2×2 quad
    // 偏导决定，而本 pass 控制流按射线长度发散（同 quad 邻 lane 可能已早退）⟹ 偏导未定义、选级
    // 不可依赖。显式 0 把「半分辨率格保持确定性」写进代码而不是写在采样器的 mip 数上。
    const float3 reflected = sceneHdrTex.SampleLevel(hitSampler, hitUv, 0.0).rgb;
    return float4(weight * (F * reflected - iblSpec), weight);
}
