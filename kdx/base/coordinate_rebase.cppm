module;
#include <glm/glm.hpp>
export module coordinate_rebase;

import kdxstd;
import scene_context;  // quantizeShadowDistance（取 2 的幂的算子，本模块复用、不重写那个算式）
import coordinate_space;  // Origin<Tag> / Space*（债-219 刀B：本模块是原点 tag 的主要接缝）

/**
 * coordinate_rebase —— 坐标层的家（kdxbase）：债-85 两条约束的机器判据（相对坐标计划批 1）
 * + 全仓唯一的「绝对 → 相对」换算入口 toRelative（批 3 第一刀；批 4 第二刀起有矩阵/点两个
 * 重载，减法仍只有一处——点版委托矩阵版）
 * + 跨帧原点差的复合 motionWithOriginShift（批 4 第一刀：TAA / velocity 的跨帧簿记）。
 *
 * 债-85（docs/还债总账.md）：origin rebasing（把世界原点搬到相机）2026-10-25 owner 拍板**要做**
 * （门关逐位不变交付），两条约束是施工时必须遵守的硬约束：① 决定 float32 抖动量级的是
 * **相机离原点多远**（不是地图多大）；② 原点 snap 粒度必须取**最粗消费者（阴影图集纹素）的尺度**，
 * 不是相机精度。「下次动原点前先读债-85」这条口头防线已失效两次（docs/相对坐标地基_plan.md §0.3），
 * 本模块把两条约束变成纯函数 + 单测（tests/test_coordinate_rebase.cppm），让防线不再依赖"有人读到"。
 *
 * ## 护栏先于实现（批 1 时的「零消费者是故意的」，现已有消费者）
 * 批 1 落地时本模块零生产调用点 —— 护栏先于实现，是为了让实现一落地就撞上它，
 * 而不是让它自己发明一套规则（docs/相对坐标地基_plan.md §3 批 1b）。批 3 起 toRelative
 * 有了第一个消费者（实例矩阵生产点），批 4 第一刀起 motionWithOriginShift 有了第二个
 * （taaSystem），批 4 第二刀起点版重载有了第三、四个（cameraView 的 eye/target 与
 * fillLightData 的 eyePos/灯位置 —— 「shader 侧世界坐标一律相对原点」这一个不变量的出口）。
 * 🔴 删除本模块或其单测 = 拆掉债-85 ② 的唯一机器防线。
 *
 * ## 分层判据（AGENTS：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是相机位置与纹素步长，输出是标量/向量，纯数学 ⟹ kdxbase，`just test` 毫秒级可跑。
 */

namespace Knodax {

/**
 * 「0.5px 可见爬行」的触发相机距离（世界单位）= 7.6e5，债-85 行内量级表的实测读数
 * （|camera|≈625 → 4.1e-4 px；1e4 → 6.6e-3；1e5 → 6.6e-2；0.5px 爬行触发点 ≈ 7.6e5）。
 *
 * 🔴 **不许在本文件重新推导这个数** —— 自己反推一遍 = 造出第二份会漂的副本
 * （AGENTS 哲学第 1 条；反推放大系数实测对不上，理由 → docs/相对坐标地基_plan.md §5 末）。
 * 口径绑**交付档焦距/分辨率**；换焦距/分辨率时**重新实测触发点并改这个常量**，
 * 不做公式换算。出处 = docs/还债总账.md 债-85 行。
 */
export inline constexpr double kVisibleCrawlCameraDistance = 7.6e5;

/**
 * 相机离世界原点的距离 = |cameraPosition|。
 *
 * 债-85：「决定抖动的是相机离原点多远，不是地图多大」—— 这是决定 float32 抖动量级
 * （上界 = ULP(|camera|)）的唯一自变量，coordinateHeadroom 的入参。
 * 输入用 double：rebase 开工的那天 |camera| 就在 1e6 量级，float32 连位置本身都存不准。
 * 非有限分量原样传播（NaN/inf 进 → NaN/inf 出），合法性裁决在 coordinateHeadroom。
 */
export double distanceFromOrigin(const glm::dvec3& cameraPosition) {
	return glm::length(cameraPosition);
}

/**
 * 距离余量（数量级）= log10(kVisibleCrawlCameraDistance / distance)。
 *
 * 返回 < 1 ⟹ |camera| 已进入触发点一个数量级以内 = origin rebasing 的唯一开工凭据
 * （docs/相对坐标地基_plan.md §3 批 1a / §5）。当前交付机位 |camera| ≈ 625 → ≈ 3.08（现在绿）。
 *
 * 边界与非有限输入的行为（明确写死，不靠读者猜）：
 *  - distance == 0（相机恰在原点，**合法**输入，抖动为零）⟹ +∞，不许出 NaN；
 *  - distance < 0 或 NaN（距离不可能为负 = 调用方 bug）⟹ NaN，不假装合法；
 *  - distance == +∞ ⟹ -∞（公式的自然结果：无穷远 → 余量无穷负，照常触发）。
 */
export double coordinateHeadroom(double distance) {
	if (distance == 0.0)
		return std::numeric_limits<double>::infinity();
	if (!(distance > 0.0))
		return std::numeric_limits<double>::quiet_NaN();
	return std::log10(kVisibleCrawlCameraDistance / distance);
}

/**
 * origin rebasing 唯一允许的原点 snap 粒度 = **最粗**级联的纹素世界步长，再取 2 的幂。
 *
 * ## 为什么是最粗一级（债-85 ②）
 * 粒度必须取「最粗消费者」的纹素尺度：阴影级联的半径随级联递增（每级各自从自己的拟合球推），
 * 最粗级的纹素最大 ⟹ 取数组最大值即取最粗级。按相机精度（ULP(|camera|)）取粒度会让吸附格
 * 跟着相机连续滑 ⟹ 等于把已结案的「影子随视角游动」重新引回来（docs/相对坐标地基_plan.md §0.2）。
 *
 * ## 输入从哪来
 * `render_list_impl.cppm` 的 `fillShadowData` 算的 `texelSizes`（语义「2·r/块边长，每级各自
 * 从自己的球推」），契约字段 `ShadowParamsBlock::texelSizes` 在 `kdx/shaders/scene.slang`。
 * 🔴 不要绕回去从 r 重算 —— 那会造出第二份副本。
 *
 * 取 2 的幂**复用** scene_context 的 quantizeShadowDistance（向上取整，幂等），不重写那个算式；
 * 格距为 2 的幂是 snapOriginToGranularity 注释里格点嵌套性质的前提。
 *
 * ## 非法输入行为（🔴 不许返回 0 假装合法 —— 0 粒度会让 snap 退化成不 snap，
 * ## 而这正是本护栏要拦的形态）
 *  - 空输入或全零（没有任何消费者）⟹ NaN；
 *  - 任一分量为负或非有限（上游级联几何坏了）⟹ NaN；
 *  - 恰为 0 的分量**跳过**，不参与「最粗级」。⚠ **口径如实报**：`fillShadowData` 现在把四级
 *    `texels` **全部填满**（循环跑满 `kActiveShadowCascades`，声明处的 `{0.0f}` 只是初值），
 *    所以 0 在**当前**代码里只可能来自 `shadowTexelSize(xyRadius = 0)` 的退化级联——那种情况本应
 *    出声，但它与「将来级联数可配置时的未生效槽」在数据上不可区分，故本函数取宽松侧（跳过）。
 *    **真正的判据在调用方：它才知道生效级数。**
 *    🔴 别把这条与**同一个函数里的 `splits`** 搞混：那边未生效槽**必须写 kNoFar、留 0 会让整个
 *    广场全黑**（实测教训在 `fillShadowData` 注释里）。两个数组同出一个函数，0 的语义正好相反。
 */
export double rebaseSnapGranularity(std::span<const float> texelWorldSteps) {
	float coarsest = 0.0f;
	for (const float step : texelWorldSteps) {
		if (step == 0.0f)
			continue;  // 未生效级联槽
		if (!(step > 0.0f) || !std::isfinite(step))
			return std::numeric_limits<double>::quiet_NaN();  // 负 / NaN / inf：不假装能选粒度
		coarsest = step > coarsest ? step : coarsest;
	}
	if (coarsest == 0.0f)
		return std::numeric_limits<double>::quiet_NaN();  // 空输入或全零：无消费者
	return static_cast<double>(quantizeShadowDistance(coarsest));
}

/**
 * 把期望原点逐轴 snap 到 granularity 的整数倍（恰在半格处向远离零的方向取整）。
 *
 * 除法用 double 算：desired 在 1e6 量级（rebase 开工那天 |camera| 就在那），float32 在 1e6
 * 处的 ULP 是 0.0625 —— 比任何一级纹素步长都粗，float 除法连「该 snap 到哪条格线」都表示不出。
 *
 * ## 格点嵌套性质（债-139 结案时依赖它）
 * granularity 出自 rebaseSnapGranularity ⟹ 是 2 的幂 ⟹ **相邻粗细档的格线重合**（粗格线必落在
 * 细格线上）⟹ 级联跨档时影边最多挪半个粗纹素，而不是两套互不相关的格点随机错位
 * （scene_context quantizeShadowDistance 注释里的同一条性质，原点这一份此前无人写）。
 *
 * ## 🔴 2 的幂倍平移是**精确浮点运算**（判据论证，比上面那条画质论证更硬）
 * ΔO = k × granularity 且 granularity 是 2 的幂 ⟹ `c + ΔO` **不改尾数** ⟹
 * ```
 * round((c + ΔO)/g)·g = round(c/g + k)·g = (round(c/g) + k)·g = snapped(c) + ΔO
 * ```
 * ⟹ 吸附后的光空间盒**恰好平移 ΔO**、与场景几何完全同构 ⟹ **阴影图集内容逐位不变**。
 * 这条就是「rebase 开 / 关可以在**图集级**做零容差逐位比对」的根据（判据分级
 * → docs/相对坐标地基_plan.md §3 批 5）。⚠ **屏幕级做不到逐位**——对象矩阵与 MVP 的平移列
 * 值确实变了、浮点路径不同，那一级的判据只能是「差异落在闭式精度界内」。
 * ⟹ 把 granularity 从 2 的幂改成任意值，代价不只是画质（格点不再嵌套），
 * **而是整条零容差判据失效**——这是本函数不许「顺手换个更细的格距」的真正原因。
 *
 * ## 非法 granularity 行为
 * granularity <= 0 或非有限 ⟹ 返回三分量全 NaN 的向量。**不返回 desired 原样** ——
 * 「0 粒度 = 不 snap」正是 rebaseSnapGranularity 注释点名要拦的静默退化形态，本函数不配合放行。
 */
export glm::dvec3 snapOriginToGranularity(const glm::dvec3& desired, double granularity) {
	if (!(granularity > 0.0) || !std::isfinite(granularity))
		return glm::dvec3(std::numeric_limits<double>::quiet_NaN());
	const auto snapAxis = [granularity](double v) {
		return std::round(v / granularity) * granularity;
	};
	return glm::dvec3{snapAxis(desired.x), snapAxis(desired.y), snapAxis(desired.z)};
}

/**
 * 全仓**唯一**的「绝对 → 相对」换算入口：绝对层世界矩阵减去某消费者的原点，收窄落 float32。
 *
 * ## 原点是参数，不是全局单例（本批的承重裁决）
 * 每个坐标消费者（渲染 / 物理 / 体积光 / 粒子模拟空间）各自携带自己的原点传进来，
 * 加新系统 = 新增一个原点声明，不动别人的签名（docs/相对坐标地基_plan.md §2.1）。
 * 门关态（原点恒为 dvec3(0)）下本函数是恒等：toRelative(A, 0) 与 glm::mat4(A) **逐位相同**
 * （单测钉死，它是「门关逐位不变」主判据的单元级对应）。
 *
 * ## 🔴 两行顺序承重：先在 double 域减，再一次性收窄（不可调换）
 * camera-relative 的精度收益**全部**来自「大数从不进 float32」：
 *  - 先减后收窄：float(c3 − origin) —— 减法在 double 域做，结果量级 = 离原点的相对距离，
 *    float32 的舍入只发生在这一个小量上；
 *  - 先收窄后减：float(c3) − float(origin) —— c3 先被 float32 舍过一道（|c3| ≈ 1e6 处
 *    ULP = 0.0625），丢掉的尾数减原点救不回来。
 * 调换顺序 = 本函数存在的理由消失；单测有专门的阳性用例钉「两种顺序结果必须不同」。
 *
 * ## 只动平移列 c3 的 xyz
 * 基向量三列（旋转/缩放，不含平移）与 c3.w 一律不动。c3.w 的不变不是「没减」而是
 * 「减了个精确的 0」：glm::dvec4(origin, 0.0) 的 w 分量是 0.0，IEEE 下任何数减 +0.0
 * 逐位返回自身（含 ±0 与 NaN 的符号语义）。
 *
 * 🔴 任何绕过本函数、自己拿绝对坐标减原点的写法都违反批 3 契约
 * （「全仓只有这一处做减法」→ docs/相对坐标地基_plan.md §3 批 3）。
 */
export inline glm::mat4 toRelative(const glm::dmat4& absolute, const glm::dvec3& origin) {
	glm::dmat4 rel = absolute;
	rel[3] = absolute[3] - glm::dvec4(origin, 0.0);  // ① 先在 double 域减平移列
	return glm::mat4(rel);                            // ② 再一次性收窄落库
}

export {

/**
 * 矩阵版 `toRelative` 的**带原点身份**重载（债-219 刀B）：`Origin<Tag>` 只是把
 * 「这个原点是谁」搬进类型，算式仍委托上面那一个（减法依旧只有一处）。
 * @param absolute 绝对层世界矩阵
 * @param origin 带身份的原点（`.value` 进算式）
 * @return 相对该原点的 float 矩阵
 */
template <typename Tag>
glm::mat4 toRelative(const glm::dmat4& absolute, const Origin<Tag>& origin) {
	return toRelative(absolute, origin.value);
}

}

/**
 * 唯一换算入口的**点**形态重载（批 4 第二刀：view 的 eye/target、`SceneLight::eyePos`、
 * `GpuLight::position` 三个出口都是点，不是矩阵）。
 *
 * ## 它**不是**第二个做减法的地方
 * 点 p 的坐标恰是平移阵 T(p) 的平移列，而「绝对 → 相对」就是矩阵版 toRelative 对 c3 做的
 * 那一个动作 ⟹ 本函数把 p 装成平移阵后**委托**给上面那个重载，自己一个运算符都不写。
 * 全仓「绝对 − 原点」的减法仍然只发生在矩阵版那两行里（批 3 契约
 * → docs/相对坐标地基_plan.md §3 批 3）；本重载只是给向量形态的消费者加一条访问路径，
 * 算式的唯一来源没有变（AGENTS 哲学第 1 条：单一来源要承重，访问路径必须消费它）。
 *
 * ## 🔴 只有**点**能传，方向不许传
 * 方向量（forward / up / 灯 direction）平移不变，减原点就是把它们改坏——批 4 任务书的
 * 「明确不许改」表逐条列过。本重载的存在不改变那张表的任何一行。
 *
 * ## 输出 float32（与矩阵版同形：double 域先减、一次性收窄，顺序承重）
 * 当前三个消费者全是 float 契约（`glm::lookAt` 的 float 版 / 反射生成物钉的 vec3、vec4 字段），
 * 收窄发生在减完原点**之后** ⟹ 大数从不进 float32（债-85 ① 的精度收益全部来自这一条顺序）。
 * 将来若有人要 double 精度的相对坐标，**另开入口**，别来改本函数的返回类型。
 *
 * ## 门关恒等
 * origin = dvec3(0) ⟹ 矩阵版减法逐位返回自身 ⟹ 本函数 = 对输入做一次收窄，
 * 与改动前各调用点的 `glm::vec3{absolute}` **逐位相同**（判据
 * = tests/test_view_light_rebase.cppm 的门关恒等锚）。
 */
export inline glm::vec3 toRelative(const glm::dvec3& absolute, const glm::dvec3& origin) {
	glm::dmat4 pointAsTranslation{1.0};
	pointAsTranslation[3] = glm::dvec4(absolute, 1.0);
	const glm::mat4 rel = toRelative(pointAsTranslation, origin);  // 减法只在被委托的那一处
	return glm::vec3{rel[3]};  // 收窄已由矩阵版做过（一次），这里只是拆列取回
}

export {

/**
 * 点版 `toRelative` 的**带原点身份**重载（债-219 刀B）：tag 只约束「传进来的是哪个原点」，
 * 换算仍委托上面那一个。方向量不许传（见点版注释：平移不变，减原点就是改坏它）。
 * @param absolute 绝对层点
 * @param origin 带身份的原点（`.value` 进算式）
 * @return 相对该原点的 float 点
 */
template <typename Tag>
glm::vec3 toRelative(const glm::dvec3& absolute, const Origin<Tag>& origin) {
	return toRelative(absolute, origin.value);
}

/**
 * 带原点身份的 **double 精度**点换算入口（债-219 刀C）：`absolute − origin.value`，
 * 返回保留 double、**不做收窄**。
 *
 * ## 与 toRelative 同一契约，只差返回精度
 *  - **减法只在 double 域做**（大数从不进 float32，理由见矩阵版 toRelative 的「两行顺序承重」）；
 *  - **只收点、不收方向量**：方向量平移不变，减原点就是改坏它（见点版 toRelative 注释）；
 *  - 「绝对 − 原点」这个减法仍然**只在本模块发生**：本函数是它的一条访问路径，不是第二个
 *    真相源（AGENTS 哲学第 1 条）。别处要换算就走这里，不许自己拆 `.value` 再减。
 *
 * 供**仍需双精度**的调用方：算完这一刀之后才统一收窄（例如 `fillRtgiParams` 的 `lo`
 * 之后一次性收窄进 scene data 的 float 字段）。点版 toRelative 的注释早就写明「将来若要
 * double 精度的相对坐标另开入口」——这就是那个入口；🔴 别去改 toRelative 的返回类型。
 *
 * @param absolute 绝对层点
 * @param origin 带身份的原点（`.value` 进算式）
 * @return 相对该原点的 double 点（未收窄）
 */
template <typename Tag>
glm::dvec3 toRelativeDouble(const glm::dvec3& absolute, const Origin<Tag>& origin) {
	return absolute - origin.value;
}

}

/**
 * 实例世界矩阵的**唯一生产式**（资产局部 → 本帧渲染世界）= 先绝对域复合 spin，再减原点。
 *
 * ## 为什么它必须和 motionWithOriginShift 住同一个模块
 * 这两条式子是**同一个契约的两半**：本函数定下「第 t 帧的世界坐标长什么样」
 * （`W_t = S_t·A·p − O_t`，枢轴 = 绝对原点），motionWithOriginShift 的推导**以它为前提**
 * （换成旧顺序 `S_t·(A·p − O_t)`，平移项就变成 `prevSpin·ΔO` 而不是 `R·O_t − O_{t−1}`，
 * 两者只差在「spin 的枢轴在绝对原点还是在渲染原点」）。
 * 原本两半分住 render_list_impl.cppm 与 coordinate_rebase.cppm，中间只有一条注释连着
 * —— 那正是 AGENTS 哲学第 4 条点名的形态（注释是最后手段，不是防线）：实测把生产点改回
 * 旧顺序，**全部单测不红**。收进来之后判据 =
 * tests/test_coordinate_rebase.cppm「跨帧契约两半互锁」那条（变异读数见交付报告 M8）。
 *
 * ## 门关逐位不变
 * `origin = 0` ⟹ toRelative 恒等 ⟹ 本函数 = `glm::mat4(glm::dmat4(spin) * absolute)`。
 * 出厂态 spin 恒单位阵（configs/scene.lua `spin = false`）⟹ 与旧的
 * `spin.matrix * glm::mat4(tf.absolute)` 逐位相同（都是「乘单位阵」，累加里的 ±0 处理
 * 两种精度一致）⟹ 交付截图锚不变。⚠ spin **开**时门关也不再逐位相同：本式在 double 域
 * 乘完一次性收窄，旧式在 float 域乘 —— 方向是少一次舍入，但它不是零行为变化，
 * 记账 → docs/相对坐标地基_plan.md §3 批 4。
 */
export inline glm::mat4 toRelativeModel(const glm::mat4& spin, const glm::dmat4& absolute,
                                        const glm::dvec3& origin) {
	return toRelative(glm::dmat4(spin) * absolute, origin);
}

export {

/**
 * `toRelativeModel` 的**带原点身份**重载（债-219 刀B）：生产式仍是上面那一个，
 * 这里只把「这个原点是渲染原点」写进类型。
 * @param spin 全场景自旋（纯旋转）
 * @param absolute 图元绝对矩阵
 * @param origin 带身份的原点（`.value` 进算式）
 * @return 相对该原点的实例世界矩阵（float）
 */
template <typename Tag>
glm::mat4 toRelativeModel(const glm::mat4& spin, const glm::dmat4& absolute,
	const Origin<Tag>& origin) {
	return toRelativeModel(spin, absolute, origin.value);
}

/**
 * 两个**原点**之差（债-219 刀B）：`from − to`，返回裸 `glm::dvec3`。
 *
 * ## 它**不是**点换算
 * 点从 A 空间搬到 B 空间走 `toRelative(point, originB)`（那里有全仓唯一那次减法）；
 * 本函数只回答「两个原点彼此差多少」这个纯平移量——`RenderOrigin − rtOrigin` 要补进 TLAS
 * 对账、`rtgiGridShift` 要送进 shader，都是这个量。把点塞进来是误用：点的换空间要收窄、
 * 要按 toRelative 的 double 域顺序，这里都没有。
 *
 * ## 跨身份差只在这里显式发生
 * 两个参数刻意允许**不同 tag**：这正是「跨空间」这件事唯一被写出来的地方。反过来，
 * 同 tag 也合法（差为零的常见形态）。返回值不带 tag：它是「差向量」，方向量/平移量的
 * 身份由使用它的接缝决定。
 * @param from 被减的原点
 * @param to 减去的原点
 * @return `from.value − to.value`（double 域）
 */
template <typename From, typename To>
glm::dvec3 originDelta(const Origin<From>& from, const Origin<To>& to) {
	return from.value - to.value;
}

}

/**
 * 把「本帧世界坐标」搬回「上一帧世界坐标」的跨帧运动矩阵 = 自旋比 **复合** 两帧渲染原点之差。
 *
 * ## 推导（期望值出处 = 这段闭式，不抄任何被测码）
 * 记第 t 帧的渲染世界坐标 `W_t = S_t·A·p − O_t`，其中 `S_t` = 本帧 spin（绕**绝对原点**的旋转，
 * 锚点裁决 → docs/相对坐标地基_plan.md §3 批 3 末）、`A` = 图元绝对矩阵、`p` = 资产局部点、
 * `O_t` = 本帧渲染原点。于是 `S_t·A·p = W_t + O_t`，左乘 `S_t⁻¹` 得 `A·p = S_t⁻¹·(W_t + O_t)`，
 * 代回第 t−1 帧的世界坐标：
 * ```
 * W_{t−1} = S_{t−1}·A·p − O_{t−1} = R·W_t + (R·O_t − O_{t−1}),   R ≔ S_{t−1}·S_t⁻¹
 * ```
 * ⟹ **motion = T(R·O_t − O_{t−1}) · R**，即「先按 R 转，再平移 `R·O_t − O_{t−1}`」。
 * 复合顺序（先转后移，不是先移后转）由 **spin 的锚点在绝对原点** 决定：相对坐标里那个锚点住在
 * `−O_t`，而绕点 `c` 的旋转是 `x ↦ R·x + (c − R·c)`；取 `c = −O_t` 再补上 `O_t − O_{t−1}`，
 * 化简恰好回到上式。若把 spin 当成绕**渲染原点**（`c = 0`），平移项会退化成 `ΔO` 而与 R 无关 ——
 * 那正是批 3 否掉的形态，本函数不许照它写。
 *
 * ## 三个退化档（逐条有用例钉住）
 *  - **门关**（`O_t = O_{t−1} = 0`）⟹ 平移恰为 0 ⟹ 返回 `spinRatio` **逐位不变**（见下面早退）；
 *  - **静止场景**（`R = I`）⟹ 平移 = `O_t − O_{t−1} = ΔO` ⟹ `W_{t−1} = W_t + ΔO`，
 *    这就是「静止相机 + 移动原点」那条被骗判据的正解（不补这一项 = 静止被判成运动）；
 *  - **原点不动但在自旋**（`O_t = O_{t−1} = O ≠ 0`，`R ≠ I`）⟹ 平移 = `(R − I)·O ≠ 0`。
 *    ⚠ 这一档说明「纯旋转比 `prevSpin·inverse(curSpin)`」在门开态**本来就不够**，不是精度近似问题。
 *
 * ## 🔴 没有绕过 toRelative 自己减原点
 * 本函数**不**做「绝对 − 原点」的减法：它先右乘一个平移 `T(O_t)`（矩阵复合，不是减法），
 * 再把差出来的平移列交给 toRelative 去减 `O_{t−1}`。全仓那一处减法仍然只在那一处
 * （批 3 契约 → docs/相对坐标地基_plan.md §3 批 3）。
 *
 * ## 恒等早退为什么存在（以及它**不**守什么 —— 实测划界）
 * 平移恰为零时直接返回入参，而不是走「复合 + 收窄」那条式子赌它舍回同一个矩阵。
 * 承重的事实是 IEEE 加法语义：`x + 0.0f` 把 `−0.0f` 洗成 `+0.0f`（只有减法 `x − 0.0f`
 * 逐位返回自身），而本函数的复合步用的正是加法（`absolute[3] = r[3] + R·O_t`）。
 * 与 taaSystem 的「门关 = 不调用而不是加 0」同一条纪律：门关逐位不变由**结构**保证，
 * 不靠「这条浮点表达式恰好舍回原值」那种要逐次重验的论证。
 * ⚠ **作用域如实报**（2026-10-25 实测，别把这条读成现网缺陷）：生产入参
 * `prevSpin · glm::inverse(curSpin)` 的那次矩阵乘已经把 `−0.0` 归一成 `+0.0`
 * （20000 组随机旋转比里平移列带 −0.0 的 = 0 组）⟹ 早退当前守的是**函数契约**
 * （本函数不许改动入参里任何一位），不是「现在就在漏 −0.0」。但 `glm::inverse` 单独
 * 是产 `−0.0` 的（一个旋转矩阵的逆，其平移列 4 个分量实测 2 个是 −0.0），少一次乘法
 * 这个输入形态就进来了 —— 所以契约守卫留着，判据在 tests/test_coordinate_rebase.cppm
 * 「恒等早退的专属锚点」那条（删掉早退实测红）。
 * 判据取 `translation`（不是「两个原点是否都为零」）：`T(±0)·R = R` 逐位成立，所以门开态里
 * 原点**没动**的那些帧也走同一条早退，同样精确（且同样不引入新舍入）。
 *
 * @param spinRatio      自旋比 `prevSpin · inverse(curSpin)`（关补偿 / 历史不可用 = 单位阵）
 * @param previousOrigin 上一帧的渲染原点 `O_{t−1}`（TaaState::prevOrigin，带 `SpacePrev` 身份）
 * @param currentOrigin  本帧的渲染原点 `O_t`（RenderOrigin::position，带 `SpaceRender` 身份）
 * 债-219 刀B：两枚原点身份不同 ⟹ `(currentOrigin, previousOrigin)` 传反是编译错误
 * （签名直接吃 tag，内部才 `.value`）。
 */
export glm::mat4 motionWithOriginShift(const glm::mat4& spinRatio,
                                       const Origin<SpacePrev>& previousOrigin,
                                       const Origin<SpaceRender>& currentOrigin) {
	const glm::dmat4 r{spinRatio};
	// R·O_t：w 分量喂 0 ⟹ 只吃 R 的线性部分（自旋是纯旋转，平移列本应为 0，这里不依赖它）
	const glm::dvec4 rotatedCurrent = r * glm::dvec4(currentOrigin.value, 0.0);
	const glm::dvec3 translation = glm::dvec3(rotatedCurrent) - previousOrigin.value;
	if (translation.x == 0.0 && translation.y == 0.0 && translation.z == 0.0)
		return spinRatio;  // 门关 / 原点未动：逐位返回，不引入任何新舍入
	glm::dmat4 absolute{r};
	// absolute = R · T(O_t)：右乘平移只动平移列，其余三列原样（(R·T)[3] = R·(O_t,0) + R[3]）
	absolute[3] = r[3] + rotatedCurrent;
	return toRelative(absolute, previousOrigin);  // 减法仍然只由 toRelative 做那一次
}

/**
 * 湿面图案的**世界锚**（债-152）= 各 entity 根平移的均值（绝对层，逐分量）。
 *
 * ## 为什么需要一枚锚（缺陷本体，钉到行）
 *
 * `kdx/shaders/deferred_geometry.frag.slang` 的水洼掩码 = 低频值噪声，自变量本该是**世界
 * xz**（意图 = 画在场景表面上的图案）。rebase 之后送进着色器的 `P` 是**相对渲染原点**的坐标，
 * 而原点每帧 snap 到级联纹素粒度并跟着相机走 ⟹ 噪声场整片随相机平移（用户肉眼所见）。
 *
 * ## 🔴 为什么不能「把原点加回去」（`q = (P + origin)·freq`）
 *
 * 大坐标工作点上 bistro 的 `freq = puddleFreqRadii / sceneRadius ≈ 10` ⟹ 1e6 处会把 ~1e7
 * 喂进 float32 值噪声：ULP(1e7) ≈ 1 ⟹ **噪声直接被毁**，而且毁在 rebase 专门要支持的那些
 * 坐标上。修法只有一条：图案的自变量换成「世界 − 锚」，只把**渲染原点到该锚的小偏移**传进
 * 着色器（`q = (P + (origin − anchor))·freq`，三项全程是小量）。
 *
 * ## 为什么锚取「entity 根平移的均值」，三个候选的裁决
 *
 * ① **相机无关**（硬要求）：锚若含相机，就是把滑移换个地方藏起来。根平移来自 scene.lua 的
 *   `entities[i].position`，装配期写死、运行期只读 ⟹ 逐帧恒量。
 * ② **出厂工作点上恰为零**（本批红线：门关态三枚截图锚逐位不变，且**没有**重立锚的授权）。
 *   出厂 `entities` 不写 `position` ⟹ 根平移恰 (0,0,0) ⟹ 均值恰 (0,0,0) ⟹ 偏移 = 原点 − 锚
 *   在门关态（原点恒零）是 `0.0 − 0.0` **恰为零** ⟹ 着色器里 `(P + 0)` 与改前逐字同。
 *   候选「场景包围球心」（`SceneBounds.center`）**过不了这条**：它是资产几何的派生量，出厂
 *   bistro 的球心 xz 不保证恰零，一次资产改动就会静默挪动出厂画面。
 * ③ **离场景够近**（精度要求）：偏移 = |origin − anchor| 要小，否则大数又进 float32。远工作点
 *   （整场景 +1e6）下根平移 = 1e6、原点 snap 后 ≈ 1e6 ⟹ 偏移是米量级 ✓；候选 ① 的球心同样
 *   够近，但过不了 ②。
 * 多 entity 场景取**均值**：单 entity（现网全部靶与出厂场景）⟹ 恰等于它自己（`sum/1` 在 IEEE
 * 下精确）；多 entity 时它是各根平移的凸组合 ⟹ 仍落在场景点集包络内，③ 继续成立。
 * 空列表返回 (0,0,0)：无实体可锚（也是「门关逐位不变」要求的那个值）。
 *
 * ⚠ 入参刻意是**裸的根平移列表**而不是 `SceneEntityDesc` 列表：本模块在 kdxbase，而场景配置
 * 类型在 kdxscene 侧——为了两行求和去 import 配置模块，会让「坐标层的纯数学」拖上 lua_config/luacpp 的编译
 * 前置（分层判据 → AGENTS「引擎四库分层」；调用点 = main 的装配层，它两边都认识）。
 *
 * @param entityRootPositions 各 entity 的根平移（绝对层 double，批 2 第一刀起就是 double）
 */
export glm::dvec3 wetSceneAnchor(std::span<const glm::dvec3> entityRootPositions) {
	if (entityRootPositions.empty())
		return glm::dvec3{0.0};
	glm::dvec3 sum{0.0};
	for (const auto& p : entityRootPositions)
		sum += p;
	return sum / static_cast<double>(entityRootPositions.size());
}

/**
 * 送进着色器的**锚定偏移** = 渲染原点 − 场景锚，取 xz 两分量（湿面图案只吃 xz）。
 *
 * 🔴 减法必须在 double 域做完**最后一步才收窄**（与 `toRelative` 同一条纪律，同一条理由）：
 * 先在 float 里各存一份 1e6 再相减，丢掉的尾数救不回来（ULP(1e6) = 0.0625 m，比水洼噪声
 * 特征尺寸粗两个量级）。收窄到 float32 的是**差**本身，它是米量级的小数，表示精确。
 *
 * 门关态（原点恒 (0,0,0)）+ 出厂场景（锚恰 (0,0,0)）⟹ 返回 `(+0.0f, +0.0f)`，着色器里
 * `P.xz + 0.0` 与改前逐位相同（三枚截图锚的逐位不变性由 `just regress` 与 `imgqa
 * material-swim` 的 J3 共同守）。
 *
 * @param origin 本帧渲染原点（`RenderOrigin::position`，绝对层，带 `SpaceRender` 身份）
 * @param anchor 场景锚（`wetSceneAnchor` 的产物，绝对层，带 `SpaceWet` 身份）
 * 债-219 刀B：两枚原点身份不同 ⟹ `(anchor, origin)` 传反是编译错误；内部 `.value` 后才做差。
 */
export glm::dvec2 wetAnchorOffset(const Origin<SpaceRender>& origin,
                                  const Origin<SpaceWet>& anchor) {
	const glm::dvec3 delta = origin.value - anchor.value;  // double 域做差
	return glm::dvec2 { static_cast<float>(delta.x), static_cast<float>(delta.z) };
}

/**
 * 光追（RT 原点空间）侧的同一枚锚定偏移 = `(rtOrigin − wetSceneAnchor).xz`。
 *
 * 与上面的渲染原点重载**只差分谁做被减数**：烘焙里的命中点 `P` 住 RT 原点空间
 * （`P = world − rtOrigin`），故 `world − anchor = P + (rtOrigin − anchor)`。两份命中面
 * 调制（ReSTIR 实时链用渲染原点、烘焙用 RT 原点）因此都在各自空间里得到同一个
 * `world − anchor`，图案不会因两个原点差（债-164 的 snap 偏移）而错位。
 * 减法是 double 域、最后一步才收窄（同上面重载与 toRelative 的纪律）。
 *
 * @param origin RT 原点（`RtAssembly::rtOrigin()`，绝对层，带 `SpaceRt` 身份）
 * @param anchor 场景锚（`wetSceneAnchor`，绝对层，带 `SpaceWet` 身份）
 */
export glm::dvec2 wetAnchorOffsetRt(const Origin<SpaceRt>& origin,
                                  const Origin<SpaceWet>& anchor) {
	const glm::dvec3 delta = origin.value - anchor.value;  // double 域做差
	return glm::dvec2 { static_cast<float>(delta.x), static_cast<float>(delta.z) };
}

// ─────────────────────────────────────────────────────────────────────────────
// RTGI 批 2 刀 3（决定 B 的第三版，债-164）：TLAS ↔ 光栅 首帧对账，**只对残差出声**
// ─────────────────────────────────────────────────────────────────────────────
//
// ## 为什么这三样住在本模块，而 ctx `RtgiTlasSnapshot` 住在 scene_context
// 对账的算式**必须**用全仓唯一那条「绝对 → 相对」减法（本文件的 `toRelative`）——自己再写一遍
// `m[3] -= origin` 就是给"渲染原点怎么参与"开第二个真相源，而这条检查判的**正是它**。
// 而 `coordinate_rebase` 已经 `import scene_context`（复用 `quantizeShadowDistance`），函数若留在
// 那边就得反向 import 本模块 ⟹ 同层循环 import（分层护栏 error）。
//
// ## 空间历史（三版，读旧记录时别拿旧结论套新代码）
// ① 第一版：TLAS 绝对空间、光栅相对空间，判**原始偏差** ⟹ 出厂每次启动必响（恒响警告没有价值）。
// ② 第二版：判「扣掉渲染原点后的残差」，TLAS 仍是**绝对**空间，`origin` = 渲染原点。
// ③ **第三版（债-164 起，现行）**：TLAS 已被 `buildTlas` 搬进 **RT 原点空间**
//    （`toRelative(absolute, rtOrigin)`，`rtOrigin` = 构建时刻的**未 snap** 相机位置），光栅在
//    `RenderOrigin` 空间（**snap 过**的相机位置）。两份的差别只剩
//    `RenderOrigin::position − rtOrigin` 这一个纯平移（量级 ≤ 半个最粗级联纹素）。
//    ⟹ 对账把**这一个平移**作为 `origin` 传进来（`renderOrigin − rtSnapshot.origin`，double 域），
//    函数内部的 `toRelative(tlas, origin)` 就是"把 TLAS 那份搬进光栅空间"的那一次减法。
//    🔴 **不能传零原点**：两个原点不相等（snap 偏移），传零 = 假设它们重合 ⟹ 残差 = snap 偏移
//    （实测 ~1e-3，高于 1e-6 阈值），于是又回到①那种"每次启动必响"。
//    只有当两侧真的同空间（单测的阳性锚点、或将来某刀把 RT 原点换成当帧 RenderOrigin）才传 `{}`。

/**
 * 首帧 TLAS ↔ 光栅 对账的**读数**（每个数各对应一种不同的失效，缺一就没法归因）。
 */
export struct TlasReconcileReport {
	uint32_t compared = 0;  ///< 真正比过的槽数（0 = 判据没跑到，别把"没 WARN"读成"对上了"）
	/**
	 * 光栅侧仍是 `resize` 的单位阵初值、而 TLAS 侧不是 ⟹ 这条实体**没进光栅那条 view**
	 * （缺 MaterialRef/CullSphere，或资产无管线条目 / 0 三角形）。比它只会得到"初值 vs 真矩阵"
	 * 的假残差，所以跳过不比——但**计数进 INFO 行**，"跳过"不是静默的。
	 */
	uint32_t rasterUnwritten = 0;
	/** TLAS 有而光栅表没有的槽数（表长不够 = `kSceneMatrixCapacity` 那条容量契约破了）。 */
	uint32_t beyondRaster = 0;
	uint32_t worstSlot = 0;  ///< 最大**残差**落在哪个槽（可归因到具体实体）
	/**
	 * 🔴 **残差**（WARN 判在它上面）= 逐槽比 `raster[slot]` 与 `toRelative(tlas[slot], origin)`
	 * 的最大分量差。出厂（rebase 开 + spin 关）实测 **1.192e-07**（float32 收窄的噪声底，见下面
 * `kTlasReconcileWarn` 的口径），WARN 判在它上面。
	 */
	double maxResidual = 0.0;
	/**
	 * **两份空间的原始差**（不补 `origin` 那个平移），只进 INFO 行。留它的理由：只剩残差的话，
	 * 将来有人看到"残差 0 但两份数值不同"会以为检查没跑；这个数就是"补掉的那一个已知量"本身
	 * （债-164 起 ≈ |`RenderOrigin::position − rtOrigin`| 的 snap 偏移 + 真分叉）。
	 */
	double maxDeviation = 0.0;
};

/**
 * 逐槽比对两份 per-objectSlot 世界矩阵表，**把 `origin` 这个纯平移补到 TLAS 那份上**再比
 * （纯函数，零设备）。
 *
 * ## `origin` 是什么（债-164 起）
 * = **两份空间的原点之差** `rasterOrigin − tlasOrigin`（double 域算）。TLAS 那份住
 * `RtAssembly::rtOrigin()` 空间、光栅住 `RenderOrigin::position` 空间；`toRelative(tlas, origin)`
 * 把它搬到光栅空间（`(A − tlasOrigin) − (rasterOrigin − tlasOrigin) = A − rasterOrigin`）。
 * 两侧同空间时传 `{}`（函数就是恒等对齐）。🔴 别把 `origin` 读成"渲染原点"——第二版是那个含义，
 * 第三版不是；这个参数保留的唯一理由 = 每个坐标消费者各带自己的原点，对账必须显式说出两份之差。
 *
 * 期望值出处 = 闭式手算（`tests/test_rtgi_tlas` 三组用例：同空间阳性锚点"残差恰 0" / 反向
 * "额外平移 0.25 ⟹ 残差 = 0.25 且槽号对" / 跨空间"传原点差 ⟹ 残差恰 0，传零 ⟹ 残差 = 原点差"），
 * **不取被测码的输出当期望值**。
 *
 * @param raster 光栅那份（`FrameDrawList::sceneData.objectMatrices`，下标 = objectSlot，光栅空间）
 * @param tlas TLAS 那份（`RtgiTlasSnapshot::worldBySlot`，RT 原点空间）
 * @param origin **两份空间的原点之差** `rasterOrigin − tlasOrigin`（调用点 =
 *        `RenderOrigin::position − RtgiTlasSnapshot::origin`）——🔴 必须与两侧**同一帧/同一次构建**
 *        的值，否则补的不是同一个量，残差立刻变成假的
 * @return 读数（调用方据 `maxResidual` 打 WARN、两个数都进 INFO）
 */
export inline TlasReconcileReport reconcileTlasTransforms(std::span<const glm::mat4> raster,
	std::span<const glm::mat4> tlas, const glm::dvec3& origin) {
	TlasReconcileReport report;
	const auto shared = std::min(raster.size(), tlas.size());
	report.beyondRaster = static_cast<uint32_t>(tlas.size() - shared);
	for (size_t slot = 0; slot < shared; ++slot) {
		const glm::mat4& rasterMatrix = raster[slot];
		const glm::mat4& tlasMatrix = tlas[slot];
		if (rasterMatrix == glm::mat4(1.0f) && tlasMatrix != glm::mat4(1.0f)) {
			++report.rasterUnwritten;
			continue;
		}
		++report.compared;
		// 🔴 残差 = 把 TLAS 那份用**origin 这一个已知平移、同一条减法**搬到光栅空间之后再比。
		// float → double 的加宽是无损的，减法在 double 域做完**最后一步才收窄**（与 toRelative
		// 同一条纪律）；光栅那侧本来就是这么算出来的 ⟹ 只差原点时两侧逐位相同。
		const glm::mat4 tlasRelative = toRelative(glm::dmat4(tlasMatrix), origin);
		double residual = 0.0;
		double deviation = 0.0;
		for (uint32_t col = 0; col < 4u; ++col) {
			for (uint32_t row = 0; row < 4u; ++row) {
				residual = std::max(residual,
					static_cast<double>(std::abs(rasterMatrix[col][row] - tlasRelative[col][row])));
				deviation = std::max(deviation,
					static_cast<double>(std::abs(rasterMatrix[col][row] - tlasMatrix[col][row])));
			}
		}
		report.maxDeviation = std::max(deviation, report.maxDeviation);
		// 🔴 严格大于：两槽残差相等时保留**先出现**的那一格（确定性——否则同一条 WARN 两次跑
		// 点名不同实体，读数就没法复现）。
		if (residual > report.maxResidual) {
			report.maxResidual = residual;
			report.worstSlot = static_cast<uint32_t>(slot);
		}
	}
	return report;
}

/**
 * `reconcileTlasTransforms` 的**带原点身份**重载（债-219 刀B）：直接吃两份空间各自的
 * 原点，内部用 `originDelta` 求差后委托上面那个 dvec3 版（对账算式仍只有一份）。
 *
 * 参数身份就是两侧矩阵的身份：
 *  - `rasterOrigin` = 光栅那份的原点（`RenderOrigin::position`，`SpaceRender`）；
 *  - `tlasOrigin` = TLAS 那份的原点（`RtgiTlasSnapshot::origin`，`SpaceRt`）。
 * 🔴 传反 / 传错 tag 是**编译错误**：这正是本重载存在的理由（dvec3 版对两者一视同仁，
 * 上一版只能靠注释和 INFO 读数辨认）。
 *
 * @param raster 光栅那份（光栅空间）
 * @param tlas TLAS 那份（RT 原点空间）
 * @param rasterOrigin 光栅空间原点（带身份）
 * @param tlasOrigin RT 原点空间原点（带身份）
 * @return 读数（与 dvec3 版逐位相同）
 */
export inline TlasReconcileReport reconcileTlasTransforms(std::span<const glm::mat4> raster,
	std::span<const glm::mat4> tlas, const Origin<SpaceRender>& rasterOrigin,
	const Origin<SpaceRt>& tlasOrigin) {
	return reconcileTlasTransforms(raster, tlas, originDelta(rasterOrigin, tlasOrigin));
}

/**
 * 对账 WARN 阈值（世界单位），判在**残差**上。
 *
 * 口径 = "补上两份空间原点之差这一个已知量之后，两份**本该逐位相同**时剩下的那条**噪声底**"。
 * 🔴 实测它**不是 0**：出厂门开态本机实测残差 **1.192e-07**（= 2⁻²³ ≈ 1.0 附近一枚 float32 ULP，
 * 槽 60；那是 TLAS 还住绝对空间那一代的读数，债-164 之后 TLAS 也住相机原点空间，噪声底只会
 * 更小——阈值沿用，不跟着收紧，理由见下），来源是 `VkTransformMatrixKHR` 的 float32 实例矩阵与
 * "double 域减完原点再收窄"两条路径的末位差 —— 不是 spin、不是动态物体。1e-6 给它留了 8.4 倍余量。
 * ⚠ **这条噪声底随 |绝对值| 放大**（float32 ULP(1e6) = 0.0625）⟹ 推到远工作点时 WARN 会因收窄而响，
 * 那是 §1.6 登记的独立债，不是本检查坏了。真分叉（spin / 动态物体）的量级是 1e-2 ~ 1e6。
 */
export constexpr double kTlasReconcileWarn = 1e-6;

}  // namespace Knodax
