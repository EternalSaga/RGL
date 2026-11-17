module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <limits>       // std::numeric_limits（sanitize 用例的 NaN/Inf 输入）
#include <algorithm>     // std::min（M1-B 的「球面点互不重合」判据取最近邻间距）
#include <initializer_list>  // modules 坑：`for (x : {a, b})` 要 GMF 里有真 STL 头才推得出类型
#include <set>
#include <string>
#include <string_view>  // DdgiEnableResult::refusal 是 const char*，判空/找子串走 string_view
#include <utility>

/**
 * test_ddgi_volume —— DDGI 移植里**纯 CPU 那一层**的判据（零设备、零窗口，`just test` 就跑）。
 * 规格 = `docs/ddgi_plan.md` §2/§3（M1-A 地基）+ §M1-B「现状与已知边界」（接管线后新增的函数）。
 *
 * ## 被测对象
 * `rgl/ddgi_volume.cppm`（CPU 侧唯一真相源：体积参数推导 + 三条校验 + 着色器纯函数的对账伙伴）。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰（分流判据 = 「需不需要一个 VkDevice
 * 才能跑」；资源**分配**要设备，那是 M1-B 的消费者模块）。
 *
 * ## 为什么这几条必须钉在毫秒级（截图与实机冒烟都看不见的那一类）
 * M1-A 刻意**不接渲染管线** ⟹ 没有任何图像判据能发现这一层错了：出厂四枚截图锚在整层全错的
 * 情况下照样逐位不变。而它错了之后 M1-B 的症状全是"看起来对"：
 *  · **八面体折叠乘子写反**（`sign(0)=0` 而不是 SignNotZero）→ `-z` 轴与赤道带方向被折到对侧，
 *    探针图上出现一条接缝，而"接缝"读起来像正常的光照相隔；
 *  · **tile 铺法转置**（U/V 与 x/z 对调）→ 出厂 16×8×16 下 `countsX == countsZ`，**图集尺寸
 *    一位不变**，只有采样读到隔壁探针的方向 ⟹ GI 糊成一团而没有任何尺寸判据红（本文件用
 *    **非对称**网格钉轴向，见「非对称网格」那格）；
 *  · **spacing 少减那个 1**（`/res` 而不是 `/(res−1)`）→ 网格整体不覆盖 AABB，边界探针落在
 *    体积外；闭式侧若抄了同一个错公式就双双绿着（期望值全部手算，见每条 TEST_CASE 的出处行）；
 *  · **校验被删**（`res = 1` 放行）→ spacing 除以 0 得到 inf，探针坐标 NaN，画面全黑而
 *    启动 errors=0（NaN 不进 VVL）。
 *
 * ## 期望值的出处（红线：不抄被测码）
 * 全部来自**解析事实**：八面体的几何（±Z 落在正方形中心/角点、(1,1,1) 方向落在 (1/3,1/3)）、
 * 均匀格点的定义（角点 = AABB 角、中心 = AABB 中心）、以及**计数论证**（tile 互不重叠且
 * `probeCount · tile面积 == 图集面积` ⟹ 恰好铺满，一条不多一条不少）。没有一条断言把
 * `ddgi_volume.cppm` 的公式再抄一遍当期望。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `ddgiOctEncode` 的 `z<0` 折叠支删掉 → 「±Z 的解析锚点」红（-Z 退化成 (0,0) = +Z 的坐标）。
 *   M2 折叠乘子从 SignNotZero 改成 `sign()`（0 给 0）→ 「-Z → (1,1)」红 + 往返红。
 *   M3 `ddgiOctDecode` 折叠时 `abs(dir.yx)` 写成 `abs(dir.xy)`（该交换的没交换）→ 往返红 +
 *      「逐 texel 走一遍」里 `encode(decode(uv)) == uv` 红。
 *   M4 `ddgiProbeWorldPos` 的 `counts−1` 写成 `counts` → 「八个角探针 = AABB 八角」红。
 *   M5 spacing 的 `/(res−1)` 改成 `/res` → 角点红 + 「相邻探针差 = spacing」红。
 *   M6 `ddgiProbeTileOrigin` 的 U/V 与 z/x 对调（转置）→ **非对称**网格那格红（出厂网格测不出来，
 *      这正是本条变异的存在理由）。
 *   M7 带偏移 `coord.y * countsX` 改成 `coord.y * countsZ` → 非对称网格的「y 走一带」红。
 *   M8 `ddgiProbeUv` 的 interior 改成 numTexels → 「采样点永不跨进隔壁 tile」红（同用例里的
 *      反向半边同时给出「这条判据确实有区分力」的证据）。
 *   M9 三条校验任一删掉 → 对应的「非法输入必须抛且点名」红；把合法下界一起挡掉 → 反向半边红。
 *   M10 `ddgiBaseProbeCoords` 的上界钳制从 `counts−2` 改成 `counts−1` → 「base+1 恒在体积内」红。
 *   M11 `ddgiAtlasTexels` 的高度少乘一个 counts → 「恰好铺满」的计数论证红 + 非对称那格红。
 *   M12 L1 归一化改成「除以 z」（透视投影而不是八面体）→ 对角方向 (1/3,1/3) 红 +
 *      「缩放不变」红。
 *  M13 `ddgiBorderSourceTexel` 的紧邻档写成 `src.x = 0`（取源自己也是 border）→
 *      「取源恒在 interior 区内」红（这条一错，相邻探针互相污染，画面只是"GI 有点糊"）。
 *  M14 行/列那两支的 `interiorTexels` 写成 `last`（取到 border 自己）→ 四角那格 + 区内不变式红。
 *  M15 把 x/y 两轴的分支合并（`if (edgeX || edgeY) src = ivec2(...)`）→ 四边那四条红。
 *  M15b 🔴 **沿边那根轴不翻**（`last − x` 写成 `x`，= 退化成"复制本边"，也就是本函数改之前的
 *      写法）→ 四边/四角坐标红 + 阳性锚的「沿边坐标恒不等于自身」红（实测：变异下 602/603/618/621
 *      四处同时红）。⚠ 这条判据**不是**数"几枚边界读到非零"——镜像与复制是共轭规则，
 *      同一张合成 tile 下枚数相同（实测都是 3 枚），计数分不出二者；原先写的就是计数，
 *      拿旧实现做变异自检时它不红，才换成"坐标换没换"。
 *  M15c 角那支写成"取最近的角"（`(0,0) → (1,1)`）→ 四角那四条红 + 阳性锚 ① 的取源坐标红。
 *  M16 `ddgiProbeIndex` 的 y 项系数从 `counts.x` 改成 `counts.z` → 非对称网格的互逆性红。
 *  M17 `ddgiProbeCoord` 的 `index / band` 写成 `index / counts.x`（z 与 y 混）→ 互逆性红 +
 *      「线性号 == tile 行 + 列×带行数」红（后者才是抓"trace 与 blend 对不上号"的那条）。
 *  M18 `ddgiRayDataTexels` 的 x/y 写反 → 「面积 == probeCount·raysPerProbe」在**非对称**那格红。
 *  M19 `ddgiMaxRayDistance` 取 `spacing` 的最大分量（或漏 `sqrt`）→ 各向异性那格红。
 *  M20 `ddgiSphericalFibonacci` 的 `cosθ` 少那个 `+1`（极区缺点）→ 「首点 z>0、末点 z<0」仍绿，
 *      但「同集合互不重合」在 n=32 那格跌破 1e-3（重合点先出现）。
 *  M21 `ddgiRayRotation` 改成不读帧号（恒等四元数）→ 「不同帧号必须不同」红。
 *  M22 四元数忘了归一化 → 单位长那格红（方向进 shader 后被放大，GI 亮度随帧抖）。
 *  M23 `ddgiCheckEnabled` 的 `!rtgiEnabled` 那条删掉 → 「拒且点名 rtgi.enabled」红。
 *  M24 三条判据任一写成恒真 → 反向半边「三条全过必须放行」红。
 *  M25 没选 DDGI 也返回拒绝理由 → 「refusal 为空」红（装配层会把出厂默认报成配置错误）。
 *  M26 调参常量任一处手改（如 hysteresis 0.97→0.9）→ 对照参考实现默认值那格红。
 *  M27 `ddgiShadowRayTMaxDir` 取某个分量 / 取 spacing 而不是**体对角线** → 「非对称盒的解析期望」
 *      红 + 「≥ 最长边」红 + 「盒内随机两点的距离 ≤ 它」（Lcg 写死种子）红。三条各挡一种弱化：
 *      分量 = 沿最长轴会中途停、spacing = 小两个数量级、`sqrt` 漏了 = 量纲错。
 *  M28 `kAlbedoEnergyCap` 改成 1.0（= 取消能量上限）→ 「严格小于 1」红。⚠ 这条**不是**对照
 *      参考实现的数值格能替代的：0.9 那个数由「递归必须是压缩映射」这个性质撑着，
 *      1.0 在数值上仍然"看起来对"（画面只是慢慢变亮），只有性质断言拦得住。
 *  M29 `kShadowNormalBias` 退化成地板（0.001 = 抬了等于没抬）→ 「严格大于地板」红。
 *  M30 `kShadowNormalBias` 改到大于 `kNormalBias`（阴影偏置比采样偏置还大）→ 同一条相对量级红
 *      （薄几何不再挡光 = 阴影漏，而画面只是"阴影短了一点"，没有 errors）。
 *  M31 `ddgiSanitizeIrradiance` 去掉下界钳（`return finite;`）→ 「负值 → +0」红。
 *  M32 把 `std::isfinite` 换成 `v != 0.0f` 或「只判 Inf」→ NaN 那格红（NaN 既不是 Inf 也不是 0，
 *      两种写法都放过它）。
 *  M33 只处理 x 分量（y/z 漏写）→ 「逐分量独立」红。
 *  M34 返回 `std::abs(v)`（把负值翻正而不是归零）→ 「负值 → +0」红（-5 变成 5 而不是 0）。
 *  ⚠ **M35 是有意登记的"不覆盖"**：把两步合并成 `glm::max(linearE, 0.0f)`（去掉非有限那一步）
 *     在 CPU 侧**不会红**——`glm::max(a,b)` 按 `a > b ? a : b` 展开，NaN 比较为假 ⟹ 恰好返回
 *     `b` = 0，与两步写法同值。而 **shader 的 `max(a,b)` 按 `b > a ? b : a` 展开，NaN 时返回
 *     NaN**，那边顺序是承重的。所以这条 CPU 判据抓不到该变异，GPU 侧只能靠**贡献方向**判据
 *     （DDGI 帧 64 均值 > 采样恒 0 的参照 67.1083，配方 → `docs/ddgi_plan.md` §8.13）。
 *     写成"红点"就是假声明，故登记为已知缺口。
 * 每条还原后重跑全量基线全绿（防线④）。
 *
 * ## 🔴 本文件**不**覆盖的部分（别把绿读成"DDGI 采样已验过"）
 *  1. 着色器侧那几份 `.slang` 与 CPU 镜像**逐式同形**这件事，本文件测不到（`just test` 不跑
 *     GPU）。M1-B 接上 pass 之后必须补的对账 = 同一组方向两侧各算一遍逐位比（先例 = `imgqa`
 *     的天空表两级对账 / `rtgi_probe_grid.slang::skyCellOf` 的两侧共用）。
 *     **M1-B 新增的镜像对**（本文件测的是 CPU 这一侧，GPU 那一侧靠渲染级验收）：
 *     `ddgiBorderSourceTexel` ↔ `ddgi_volume.slang::ddgiBorderSourceTexel`、
 *     `ddgiProbeIndex` ↔ `ddgi_sample.slang::ddgiSampleProbeIndex`、
 *     `ddgiProbeCoord` ↔ `ddgi_trace.comp.slang` 从 `tid.y` 反解那三行、
 *     `ddgiSphericalFibonacci` / `ddgiRayRotation` ↔ `ddgi_rays.slang` 同名两函数。
 *  2. GPU 上**实际执行**的 hysteresis / 切比雪夫可见性 / 距离 Chebyshev 混合、混合核的
 *     「背面占比超阈值 ⟹ 整枚探针不更新」分支、以及历史链的收敛速度 = 需要多帧 + 真设备，
 *     归渲染级验收（命令见 `rgl/ddgi_volume.cppm` 头注释与 `docs/ddgi_plan.md` §M1-B）。
 *  3. 三张图与射线数据的**设备侧**分配、以及 atlas 坐标映射落到真实纹理上的采样结果 =
 *     要 VkDevice，属设备级（`just test-all`），本刀未写设备级用例。
 */
export module test_ddgi_volume;

import rlstd;
import ddgi_volume;
import test_support;  // Lcg（确定性采样器，种子写死）

namespace RGL {
namespace {

/** 出厂 `configs/runtime.lua` 的 `rtgi.grid`（债-168 实测定下来的那份，逐字抄自配置文件）。 */
constexpr glm::dvec3 kFactoryMin{-1.1626, -0.1, -1.1626};
constexpr glm::dvec3 kFactoryMax{1.1626, 1.1626, 1.1626};
constexpr glm::ivec3 kFactoryRes{16, 8, 16};

/** 标量对账（默认绝对容差 1e-4 = 任务书给八面体往返的那条）。 */
void checkClose(double actual, double expected, double tol = 1e-4) {
	INFO("actual=" << actual << " expected=" << expected << " diff=" << actual - expected);
	CHECK(std::abs(actual - expected) <= tol);
}

void checkClose(const glm::vec2& a, const glm::vec2& e, double tol = 1e-4) {
	checkClose(a.x, e.x, tol);
	checkClose(a.y, e.y, tol);
}

void checkClose(const glm::vec3& a, const glm::vec3& e, double tol = 1e-4) {
	checkClose(a.x, e.x, tol);
	checkClose(a.y, e.y, tol);
	checkClose(a.z, e.z, tol);
}

/** double 三元组对账（体积参数是 double 域，容差按解析量的舍入级给，不给"看起来松"的 1e-6）。 */
void checkClose(const glm::dvec3& a, const glm::dvec3& e, double tol = 1e-12) {
	INFO("actual=(" << a.x << "," << a.y << "," << a.z << ") expected=(" << e.x << "," << e.y
				   << "," << e.z << ")");
	CHECK(std::abs(a.x - e.x) <= tol);
	CHECK(std::abs(a.y - e.y) <= tol);
	CHECK(std::abs(a.z - e.z) <= tol);
}

glm::vec3 unit(glm::vec3 v) { return glm::normalize(v); }

/** 一类图集的 UV 落点判据（辐照度与距离共用；参数只有 tile 边长与 interior 不同）。 */
void expectUvStaysInOwnTile(const DdgiVolumeDesc& d, const glm::ivec2& atlas, int32_t texels,
	int32_t interior) {
	for (int32_t ix = 0; ix < d.counts.x; ++ix)
		for (int32_t iy = 0; iy < d.counts.y; ++iy)
			for (int32_t iz = 0; iz < d.counts.z; ++iz) {
				const glm::ivec3 coord(ix, iy, iz);
				const glm::ivec2 origin = ddgiProbeTileOrigin(coord, texels, d.counts.x);
				const float kCorners[3] = {-1.0f, 0.0f, 1.0f};
				for (const float ox : kCorners)
					for (const float oy : kCorners) {
						const glm::vec2 uv = ddgiProbeUv(coord, glm::vec2(ox, oy), texels, interior,
							d.counts.x, d.counts.y, d.counts.z);
						const glm::vec2 tex = uv * glm::vec2(atlas.x, atlas.y);
						// 双线性吃 2×2 texel：左/下沿不越过 border 外沿，右/上沿不跨进隔壁 tile。
						CHECK(tex.x >= origin.x + 1.0f - 1e-3f);
						CHECK(tex.y >= origin.y + 1.0f - 1e-3f);
						CHECK(tex.x <= origin.x + texels - 1.0f + 1e-3f);
						CHECK(tex.y <= origin.y + texels - 1.0f + 1e-3f);
						if (ox == 0.0f && oy == 0.0f) {  // 八面体原点 = tile 正中心（闭式）
							checkClose(tex.x, origin.x + 0.5f * texels);
							checkClose(tex.y, origin.y + 0.5f * texels);
						}
					}
			}
}

}  // namespace

// ─── 八面体：往返 + 解析锚点 ────────────────────────────────────────────────

TEST_CASE("八面体往返：±轴 / 对角 / 32 条 LCG 随机方向，decode(encode(d)) ≈ d") {
	// 期望值出处 = 往返性本身（八面体映射是双射，-z 那个退化点除外——它单独用解析锚点钉，
	// 见下一条用例）。随机集用写死种子的 Lcg（rgl-test-discipline：禁 rand/random_device，
	// 失败必须可重放）。
	const std::vector<glm::vec3> named{
		glm::vec3(1.0f, 0.0f, 0.0f),  glm::vec3(-1.0f, 0.0f, 0.0f),
		glm::vec3(0.0f, 1.0f, 0.0f),  glm::vec3(0.0f, -1.0f, 0.0f),
		glm::vec3(0.0f, 0.0f, 1.0f),  unit(glm::vec3(1.0f, 1.0f, 1.0f)),
		unit(glm::vec3(1.0f, 1.0f, -1.0f)),  unit(glm::vec3(1.0f, -1.0f, 1.0f)),
		unit(glm::vec3(-1.0f, 1.0f, 1.0f)),  unit(glm::vec3(-1.0f, -1.0f, 1.0f)),
		unit(glm::vec3(-1.0f, 1.0f, -1.0f)), unit(glm::vec3(1.0f, -1.0f, -1.0f)),
	};
	// 12 条命名方向：6 个轴向里 -Z 是退化点（不进往返集，见上一条注释）+ 6 条对角。
	CHECK(named.size() == 12u);  // 空集合守卫：下面的遍历不许在空表上恒真
	for (const auto& d : named) {
		INFO("dir=(" << d.x << "," << d.y << "," << d.z << ")");
		checkClose(ddgiOctDecode(ddgiOctEncode(d)), d);
	}

	testing::Lcg rng(20261106u);  // 种子写死（M1/M2/M3 的红点之一：折叠错了，随机集里必有一发命中）
	int randomCases = 0;
	for (int i = 0; i < 32; ++i) {
		// 立方体内取点再归一化（不是球面均匀，但往返性对方向分布不敏感；八面体是**逐点**双射）。
		glm::vec3 v(static_cast<float>(rng.uniform(-1.0, 1.0)),
			static_cast<float>(rng.uniform(-1.0, 1.0)), static_cast<float>(rng.uniform(-1.0, 1.0)));
		if (glm::length(v) < 1e-3f)
			continue;  // 退化点（归一化会 NaN），概率 0，但绝不让它悄悄进统计
		v = glm::normalize(v);
		INFO("i=" << i << " dir=(" << v.x << "," << v.y << "," << v.z << ")");
		checkClose(ddgiOctDecode(ddgiOctEncode(v)), v);
		++randomCases;
	}
	CHECK(randomCases == 32);  // 阳性锚点：随机集真的跑了（一条都没跑 = 假绿）
}

TEST_CASE("八面体解析锚点：±Z 落在正方形中心/角点、(1,1,1) 落在 (1/3,1/3)（M1/M2/M12 红点）") {
	// 期望值出处 = 八面体的几何定义，**不是**被测码：
	//  · +Z 是正方形中心（它投到 L1 球就是原点）；
	//  · −Z 是**退化点**，整个下半锥折到一个角上（参考实现同形）。折叠乘子取 SignNotZero 才落在
	//    (1,1)；取 `sign()` 会让 0 分量乘出 0，塌回 (0,0) 与 +Z 撞在一起 ⟹ 双射破了（M2）；
	//  · (1,1,1) 归一化后每分量 1/√3、L1 范数 √3，相除 = 1/3（闭式，无舍入链）。除以 z 的
	//    「伪八面体」（M12）在这里给出 1/√3 ≈ 0.577，直接分家。
	checkClose(ddgiOctEncode(glm::vec3(0.0f, 0.0f, 1.0f)), glm::vec2(0.0f, 0.0f));
	checkClose(ddgiOctEncode(glm::vec3(0.0f, 0.0f, -1.0f)), glm::vec2(1.0f, 1.0f));
	checkClose(ddgiOctEncode(glm::vec3(1.0f, 0.0f, 0.0f)), glm::vec2(1.0f, 0.0f));
	checkClose(ddgiOctEncode(glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec2(0.0f, 1.0f));
	checkClose(ddgiOctEncode(glm::vec3(-1.0f, 0.0f, 0.0f)), glm::vec2(-1.0f, 0.0f));
	checkClose(ddgiOctEncode(glm::vec3(0.0f, -1.0f, 0.0f)), glm::vec2(0.0f, -1.0f));
	checkClose(ddgiOctEncode(unit(glm::vec3(1.0f, 1.0f, 1.0f))),
		glm::vec2(1.0f / 3.0f, 1.0f / 3.0f));
	// 反向：正方形中心 → +Z；角点 (1,1) → −Z；边中点 (0.5,0.5) 落在 z = 0 平面上
	// （闭式：1−|0.5|−|0.5| = 0），归一化后 = (1/√2, 1/√2, 0)。
	checkClose(ddgiOctDecode(glm::vec2(0.0f, 0.0f)), glm::vec3(0.0f, 0.0f, 1.0f));
	checkClose(ddgiOctDecode(glm::vec2(1.0f, 1.0f)), glm::vec3(0.0f, 0.0f, -1.0f));
	checkClose(ddgiOctDecode(glm::vec2(0.5f, 0.5f)), glm::vec3(0.70710678f, 0.70710678f, 0.0f));
	checkClose(ddgiOctDecode(glm::vec2(-1.0f, 0.0f)), glm::vec3(-1.0f, 0.0f, 0.0f));
	// L1 归一化的定义性质：**缩放不变**（除以 z 的伪八面体不满足——除以 z 也缩放不变？满足，
	// 所以这条**不**是 M12 的判据，M12 由上面 (1/3,1/3) 那条钉。本条钉的是"忘了归一化"）。
	const glm::vec3 v(0.3f, -0.6f, 0.2f);
	checkClose(ddgiOctEncode(v), ddgiOctEncode(7.5f * v));
	checkClose(ddgiOctEncode(v), ddgiOctEncode(0.001f * v));
}

TEST_CASE("八面体是划分：逐 texel 走一遍 tile，decode 回来的方向再 encode 回同一坐标（M3 红点）") {
	// 期望值出处 = 「tile 内第 i 个 texel 的中心在 [-1,1) 上均匀铺开」这条闭式：
	// 中心 = −1 + (2i+1)/numTexels。这是 blend pass 逐 texel 写、sample pass 逐方向读的**共用
	// 前提**；它比单纯往返多抓一类错——采样侧的坐标是 interior 缩放过的，interior 与 tile 的
	// 关系错了这条会红而上面那条往返还绿。
	for (int32_t n = 0; n < kIrradianceTexels; ++n)
		for (int32_t m = 0; m < kIrradianceTexels; ++m) {
			const glm::vec2 uv = ddgiOctTileUv(glm::ivec2(n, m), kIrradianceTexels);
			const float expectU = -1.0f + (2.0f * n + 1.0f) / kIrradianceTexels;
			const float expectV = -1.0f + (2.0f * m + 1.0f) / kIrradianceTexels;
			checkClose(uv, glm::vec2(expectU, expectV));
			const glm::vec3 dir = ddgiOctDecode(uv);
			checkClose(glm::length(dir), 1.0);  // 单位长度（normalize 被删则红）
			checkClose(ddgiOctEncode(dir), uv);
		}
	// 距离图集那档也走一遍（tile 更大，取模周期不同；只钉中心公式与往返）
	for (int32_t n = 0; n < kDistanceTexels; ++n) {
		const glm::vec2 uv = ddgiOctTileUv(glm::ivec2(n, 3), kDistanceTexels);
		const glm::vec3 dir = ddgiOctDecode(uv);
		checkClose(ddgiOctEncode(dir), uv);
	}
	// 取模口径（参考实现同形）：图集全局下标与 tile 内下标给同一个八面体坐标。
	CHECK(ddgiOctTileUv(glm::ivec2(0, 0), kIrradianceTexels)
		== ddgiOctTileUv(glm::ivec2(kIrradianceTexels, 2 * kIrradianceTexels), kIrradianceTexels));
}

// ─── 体积参数：推导 + 校验 ──────────────────────────────────────────────────

TEST_CASE("体积参数：出厂 16×8×16 的 origin / spacing / probeCount / 两类图集（期望值全手算）") {
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes);
	// origin = AABB 中心：((−1.1626+1.1626)/2, (−0.1+1.1626)/2, 0) = (0, 0.5313, 0)
	checkClose(d.origin, glm::dvec3(0.0, 0.5313, 0.0));
	// spacing = 跨度 /(res−1)：x/z = 2.3252/15，y = 1.2626/7（含两端点口径，与
	// rtgi_bake::gridProbePosition 的 t = i/(n−1) 同一份事实；M5 的红点）
	checkClose(d.spacing.x, 2.3252 / 15.0);
	checkClose(d.spacing.y, 1.2626 / 7.0);
	checkClose(d.spacing.z, 2.3252 / 15.0);
	// probeCount = 16·8·16 = 2048（手算，不取被测码的乘积）
	CHECK(d.probeCount == 2048);
	// 每条射线一个 float4 = 16B ⟹ 2048·256·16B = 8 MiB（docs §3 表；256 的来历 → ddgi_plan §8.12）
	CHECK(d.rayDataCount == 2048 * kRaysPerProbe);
	// 辐照度图集 = (countsZ·8, countsX·countsY·8) = (128, 1024) —— 与 docs/ddgi_plan.md §3 逐字同。
	CHECK((d.irradianceAtlas == glm::ivec2(128, 1024)));
	// 距离图集 = (countsZ·16, countsX·countsY·16) = (256, 2048)。
	// ⚠ docs/ddgi_plan.md §3 把宽写成 128（沿用了辐照度那一行的数），按**铺法定义**应为 256；
	//   本断言吃的是铺法（tile 恰好铺满图集），不吃文档抄数——差异已随 M1-A 上报主 agent。
	CHECK((d.distanceAtlas == glm::ivec2(256, 2048)));
	// 计数论证（M11 的红点）：tile 面积 × 探针数 == 图集面积。与下面「互不重叠」那条合起来
	// ⟹ 恰好铺满（无空洞、无浪费、无越界）。
	CHECK(static_cast<int64_t>(d.irradianceAtlas.x) * d.irradianceAtlas.y
		== d.probeCount * kIrradianceTexels * kIrradianceTexels);
	CHECK(static_cast<int64_t>(d.distanceAtlas.x) * d.distanceAtlas.y
		== d.probeCount * kDistanceTexels * kDistanceTexels);
}

TEST_CASE("探针世界位置：八个角探针 = AABB 八角、中心 = origin（M4/M5 红点）") {
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes);
	const glm::ivec3 hi = kFactoryRes - glm::ivec3(1);
	// 期望值出处 = 「网格含两端点」这条定义本身：coord=0 那层贴在 aabbMin 上、coord=res−1 那层
	// 贴在 aabbMax 上。spacing 少减一个 1（M5）或世界位置式里 counts−1 写成 counts（M4）都会
	// 让角点离开角点。八个角逐个钉（少钉一个 = 单轴错可能漏网）。
	for (const int32_t ix : {0, hi.x})
		for (const int32_t iy : {0, hi.y})
			for (const int32_t iz : {0, hi.z}) {
				const glm::dvec3 want(ix == 0 ? kFactoryMin.x : kFactoryMax.x,
					iy == 0 ? kFactoryMin.y : kFactoryMax.y,
					iz == 0 ? kFactoryMin.z : kFactoryMax.z);
				INFO("corner=(" << ix << "," << iy << "," << iz << ")");
				checkClose(ddgiProbeWorldPos(d, glm::ivec3(ix, iy, iz)), want);
			}
	// 出厂 res 三个方向都是**偶数** ⟹ 没有任何一枚探针正好坐在中心上。中心这个事实由两条一起钉：
	//  ① 最中间那 8 枚的均值 = origin（格点对称，闭式）；
	//  ② 换成奇数 res 时，正中间那枚探针**逐位**落在 origin 上。
	const glm::dvec3 mid = (ddgiProbeWorldPos(d, glm::ivec3(7, 3, 7))
							   + ddgiProbeWorldPos(d, glm::ivec3(8, 4, 8)))
		* 0.5;
	checkClose(mid, d.origin);
	const DdgiVolumeDesc odd = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, glm::ivec3(5, 3, 7));
	checkClose(ddgiProbeWorldPos(odd, glm::ivec3(2, 1, 3)), odd.origin);
	// 等距性：沿某一轴走一格，**只有那一轴的分量**前进 spacing 的对应分量（其余分量为 0）。
	// 这条比"差 == spacing"强：它同时钉住「x 的步进只动 x」——分量串了（比如 spacing 用了
	// 另一个轴的数）只有这种逐轴形态能发现。（首轮本行写成"差 == spacing"，被自己的判据抓住：
	// 三条里只有 z 那条对得上，另两条红 ⟹ 期望值出处必须是定义本身，不是"看起来合理"。）
	const glm::ivec3 c(5, 5, 5);
	const glm::dvec3 z3(0.0);
	checkClose(ddgiProbeWorldPos(d, c + glm::ivec3(1, 0, 0)) - ddgiProbeWorldPos(d, c),
		glm::dvec3(d.spacing.x, z3.y, z3.z));
	checkClose(ddgiProbeWorldPos(d, c + glm::ivec3(0, 1, 0)) - ddgiProbeWorldPos(d, c),
		glm::dvec3(z3.x, d.spacing.y, z3.z));
	checkClose(ddgiProbeWorldPos(d, c + glm::ivec3(0, 0, 1)) - ddgiProbeWorldPos(d, c),
		glm::dvec3(z3.x, z3.y, d.spacing.z));
}

TEST_CASE("三线性：探针自身处 alpha=0、中点 0.5、体积外饱和；base+1 恒在体积内（M10 红点）") {
	// 🔴 逐位判据（alpha 恰为 0 / 恰为 0.5）在**出厂 AABB** 上写不得：spacing = 2.3252/15 不是
	// 二进制精确数，`worldPos → grid` 的往返会把 grid 落在整数**下方** 1 ulp，floor 直接差一格
	// （这是 floor 的固有间断，不是被测码的错）。所以逐位那几条用**间距恰为 1** 的盒子
	// （[-2,2]³ / res 5 ⟹ spacing = 1.0，往返逐位精确），出厂网格只跑**不受间断影响**的那条
	// （base+1 在体积内 + alpha ∈ [0,1]）。
	const DdgiVolumeDesc exact = makeDdgiVolumeDesc(glm::dvec3(-2.0), glm::dvec3(2.0), glm::ivec3(5, 5, 5));
	CHECK(exact.spacing == glm::dvec3(1.0));  // 前提守卫：这条用例的成立依赖间距逐位为 1
	glm::dvec3 alpha{};
	// 内部格点：base = coord、alpha = 0。
	const glm::ivec3 c(1, 2, 3);
	CHECK(ddgiBaseProbeCoords(exact, ddgiProbeWorldPos(exact, c), alpha) == c);
	checkClose(alpha, glm::dvec3(0.0));
	// 沿 x 走半格：base 仍是 c、alpha = (0.5, 0, 0)（三线性权重的**定义**，不是被测公式）。
	// 🔴 只动 x 一个分量——首轮本行写成 `+ 0.5 * spacing`（三分量一起动），期望值 (0.5,0,0) 与
	// 实际 (0.5,0.5,0.5) 分家，被自己的判据抓住。逐轴单独钉才有区分力：alpha 三分量串了才红。
	CHECK(ddgiBaseProbeCoords(exact, ddgiProbeWorldPos(exact, c)
		+ glm::dvec3(0.5 * exact.spacing.x, 0.0, 0.0), alpha) == c);
	checkClose(alpha, glm::dvec3(0.5, 0.0, 0.0));
	// 沿 y、z 各走半格：alpha 只有那一个分量是 0.5（三条合起来 = alpha 逐轴独立）。
	CHECK(ddgiBaseProbeCoords(exact, ddgiProbeWorldPos(exact, c)
		+ glm::dvec3(0.0, 0.5 * exact.spacing.y, 0.0), alpha) == c);
	checkClose(alpha, glm::dvec3(0.0, 0.5, 0.0));
	CHECK(ddgiBaseProbeCoords(exact, ddgiProbeWorldPos(exact, c)
		+ glm::dvec3(0.0, 0.0, 0.5 * exact.spacing.z), alpha) == c);
	checkClose(alpha, glm::dvec3(0.0, 0.0, 0.5));
	// 体积外：钳到边界，alpha 饱和到 0（**不许**外推出负权重——那会把体积外的探针混进来）。
	CHECK(ddgiBaseProbeCoords(exact, glm::dvec3(-3.0), alpha) == glm::ivec3(0));
	checkClose(alpha, glm::dvec3(0.0));
	// 上界那一侧的体积外：alpha 饱和到 1（反向半边——只钉下界的话「alpha 恒 0」也全绿）。
	CHECK(ddgiBaseProbeCoords(exact, glm::dvec3(3.0), alpha) == glm::ivec3(3));
	checkClose(alpha, glm::dvec3(1.0));

	// 🔴 base+1 必须是合法格点（参考实现钳到 counts−1，那会让 base+1 越到**下一带**的第一枚，
	// 图集上就是往下绕一格；本条把 M10 钉死）。出厂网格逐点走，含八个角。
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes);
	int32_t visited = 0;
	for (int32_t ix = 0; ix < d.counts.x; ++ix)
		for (int32_t iy = 0; iy < d.counts.y; ++iy)
			for (int32_t iz = 0; iz < d.counts.z; ++iz) {
				const glm::ivec3 b =
					ddgiBaseProbeCoords(d, ddgiProbeWorldPos(d, glm::ivec3(ix, iy, iz)), alpha);
				CHECK(b.x >= 0);
				CHECK(b.y >= 0);
				CHECK(b.z >= 0);
				CHECK(b.x + 1 <= d.counts.x - 1);
				CHECK(b.y + 1 <= d.counts.y - 1);
				CHECK(b.z + 1 <= d.counts.z - 1);
				CHECK(alpha.x >= 0.0);
				CHECK(alpha.x <= 1.0);
				CHECK(alpha.y >= 0.0);
				CHECK(alpha.y <= 1.0);
				CHECK(alpha.z >= 0.0);
				CHECK(alpha.z <= 1.0);
				++visited;
			}
	CHECK(visited == 2048);  // 空集合守卫 + 「真的逐点走了」
}

TEST_CASE("参数校验三条各自抛且点名；合法下界不许一起挡掉（M9 红点）") {
	// res 每维 ≥ 2：res=1 时 spacing 要除以 0（→ inf），三线性还要 counts−2 < 0。
	for (int axis = 0; axis < 3; ++axis) {
		glm::ivec3 res = kFactoryRes;
		res[axis] = 1;
		INFO("axis = " << axis);
		CHECK_THROWS_AS(makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, res), std::invalid_argument);
		bool named = false;
		try {
			makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, res);
		} catch (const std::invalid_argument& e) {
			named = std::string(e.what()).find("rtgi.grid.res") != std::string::npos;
		}
		CHECK(named);  // 点名到键（读消息就知道改哪一项）
		glm::ivec3 ok = kFactoryRes;
		ok[axis] = 2;  // 反向半边：恰好 = 2 是**合法**的最小值，不许被上面那条一起挡掉
		CHECK_NOTHROW(makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, ok));
	}
	// aabbMax > aabbMin 逐分量：退化盒（相等）与反向盒都算非法——两者都给出非正 spacing，
	// 探针阵镜像/塌缩，而画面照样有 GI。
	for (int axis = 0; axis < 3; ++axis) {
		glm::dvec3 degenerate = kFactoryMax;
		degenerate[axis] = kFactoryMin[axis];
		INFO("degenerate axis = " << axis);
		CHECK_THROWS_AS(makeDdgiVolumeDesc(kFactoryMin, degenerate, kFactoryRes),
			std::invalid_argument);
		glm::dvec3 reversed = kFactoryMax;
		reversed[axis] = kFactoryMin[axis] - 1.0;
		CHECK_THROWS_AS(makeDdgiVolumeDesc(kFactoryMin, reversed, kFactoryRes),
			std::invalid_argument);
	}
	{  // 消息**可归因**：三条各点名自己的项（读消息分得清是哪一条，不必再猜）
		std::string resMsg;
		std::string aabbMsg;
		std::string capMsg;
		try {
			makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, glm::ivec3(0, 4, 4));
		} catch (const std::invalid_argument& e) {
			resMsg = e.what();
		}
		try {
			makeDdgiVolumeDesc(glm::dvec3(1.0), glm::dvec3(0.0), glm::ivec3(4, 4, 4));
		} catch (const std::invalid_argument& e) {
			aabbMsg = e.what();
		}
		try {
			makeDdgiVolumeDesc(glm::dvec3(-8.0), glm::dvec3(8.0), glm::ivec3(64, 64, 65));
		} catch (const std::invalid_argument& e) {
			capMsg = e.what();
		}
		CHECK(resMsg.find("rtgi.grid.res") != std::string::npos);
		CHECK(aabbMsg.find("aabb_max") != std::string::npos);
		CHECK(capMsg.find("上限") != std::string::npos);
		// 三条消息两两不同（同一条消息 = 归因失效，本项目反复登记的"读不出根因"形态）
		CHECK(resMsg != aabbMsg);
		CHECK(aabbMsg != capMsg);
		CHECK(resMsg != capMsg);
	}
	// probeCount 上限：res 写成 128³ 级别时在启动期出声，不在分配期炸。
	CHECK_THROWS_AS(makeDdgiVolumeDesc(glm::dvec3(-8.0), glm::dvec3(8.0), glm::ivec3(64, 64, 65)),
		std::invalid_argument);
	// 反向半边：恰好在上限之内的最大合法值不许抛（64·64·64 = 262144 = 上限）
	CHECK_NOTHROW(makeDdgiVolumeDesc(glm::dvec3(-8.0), glm::dvec3(8.0), glm::ivec3(64, 64, 64)));
	// 阳性对照：出厂参数**不许**抛（这条红了说明校验写错方向，上面全是假绿）
	CHECK_NOTHROW(makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes));
}

// ─── 图集铺法：不重叠、恰好铺满、轴向钉死 ──────────────────────────────────

namespace {

/** 一类图集的铺法判据（辐照度与距离共用；参数只有 tile 边长不同）。 */
void expectTilingIsExact(const DdgiVolumeDesc& d, const glm::ivec2& atlas, int32_t texels) {
	std::set<std::pair<int32_t, int32_t>> origins;
	for (int32_t ix = 0; ix < d.counts.x; ++ix)
		for (int32_t iy = 0; iy < d.counts.y; ++iy)
			for (int32_t iz = 0; iz < d.counts.z; ++iz) {
				const glm::ivec2 o = ddgiProbeTileOrigin(glm::ivec3(ix, iy, iz), texels, d.counts.x);
				// 插入失败 = 两枚探针共用同一枚 tile（数据互相覆盖，无声）
				const auto inserted = origins.insert(std::make_pair(o.x, o.y));
				CHECK_MESSAGE(inserted.second, "tile 左上角重复（两枚探针共用同一枚 tile）");
				// 整枚 tile 落在图集内（越界 = 写到图集外，采样读到未初始化 texel）
				CHECK(o.x >= 0);
				CHECK(o.y >= 0);
				CHECK(o.x + texels <= atlas.x);
				CHECK(o.y + texels <= atlas.y);
			}
	CHECK(origins.size() == static_cast<size_t>(d.probeCount));
	// 计数论证：互不重叠 + tile 面积 × 枚数 == 图集面积 ⟹ **恰好铺满**。
	CHECK(static_cast<int64_t>(atlas.x) * atlas.y
		== static_cast<int64_t>(d.probeCount) * texels * texels);
}

}  // namespace

TEST_CASE("tile 铺法：出厂网格互不重叠且恰好铺满两类图集（计数论证，M11 红点）") {
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes);
	expectTilingIsExact(d, d.irradianceAtlas, kIrradianceTexels);
	expectTilingIsExact(d, d.distanceAtlas, kDistanceTexels);
}

TEST_CASE("tile 铺法：非对称网格钉死轴向 —— 出厂 16×8×16 **测不出**转置（M6/M7 红点）") {
	// 🔴 本用例是整个 M1-A 里唯一能抓「U/V 与 x/z 对调」的判据：出厂 countsX == countsZ == 16，
	// 转置后图集尺寸与 tile 数**一位不变**，上面那条计数论证照样全绿。故意用 countsX ≠ countsZ
	// 的网格，让「z 走列 / x 走行 / y 走带」三件事各给出互不相同的期望值。
	const glm::ivec3 res(2, 3, 5);  // countsX=2, countsY=3, countsZ=5
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(glm::dvec3(-1.0), glm::dvec3(1.0), res);
	CHECK(d.probeCount == 30);
	// 铺法定义（`ddgi_volume.slang` 文件头）：宽 = countsZ·T、高 = countsX·countsY·T。
	CHECK((d.irradianceAtlas == glm::ivec2(5 * kIrradianceTexels, 2 * 3 * kIrradianceTexels)));
	expectTilingIsExact(d, d.irradianceAtlas, kIrradianceTexels);
	const glm::ivec2 a = ddgiProbeTileOrigin(glm::ivec3(0, 0, 0), kIrradianceTexels, res.x);
	const glm::ivec2 bz = ddgiProbeTileOrigin(glm::ivec3(0, 0, 1), kIrradianceTexels, res.x);
	const glm::ivec2 bx = ddgiProbeTileOrigin(glm::ivec3(1, 0, 0), kIrradianceTexels, res.x);
	const glm::ivec2 by = ddgiProbeTileOrigin(glm::ivec3(0, 1, 0), kIrradianceTexels, res.x);
	CHECK((a == glm::ivec2(0, 0)));
	CHECK((bz == glm::ivec2(kIrradianceTexels, 0)));          // z → **列**（U 轴）
	CHECK((bx == glm::ivec2(0, kIrradianceTexels)));          // x → **行**（V 轴）
	CHECK((by == glm::ivec2(0, res.x * kIrradianceTexels)));  // y → 一整带（countsX 行）
	// 带与带之间不重叠：最后一带的右下沿正好是图集尺寸（不多不少）。
	const glm::ivec2 last = ddgiProbeTileOrigin(res - glm::ivec3(1), kIrradianceTexels, res.x);
	CHECK(last.y + kIrradianceTexels == d.irradianceAtlas.y);
	CHECK(last.x + kIrradianceTexels == d.irradianceAtlas.x);
}

TEST_CASE("探针 UV：八面体映射到 interior，采样点永不跨进隔壁 tile（M8 红点）") {
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(kFactoryMin, kFactoryMax, kFactoryRes);
	expectUvStaysInOwnTile(d, d.irradianceAtlas, kIrradianceTexels, kIrradianceInterior);
	expectUvStaysInOwnTile(d, d.distanceAtlas, kDistanceTexels, kDistanceInterior);
	// 🔴 反向半边：把 interior 换成 numTexels（M8 的变异本体）会跨出 tile 右边界——用同一条
	// 判据当场证伪，免得"通过"被读成"这条判据本来就没有区分力"。
	const glm::vec2 bad = ddgiProbeUv(glm::ivec3(0, 0, 0), glm::vec2(1.0f, 1.0f),
		kIrradianceTexels, kIrradianceTexels, d.counts.x, d.counts.y, d.counts.z);
	const float badTex = bad.x * static_cast<float>(d.irradianceAtlas.x);
	CHECK(badTex > static_cast<float>(kIrradianceTexels - 1) + 1e-3f);
}

TEST_CASE("命名常量：与参考实现的对照（8/6、16/14、64 = 32 固定 + 32 旋转）") {
	// 期望值出处 = docs/ddgi_plan.md §1 差异表与 §2（"起步 64，其中 32 根固定方向"）+ 参考实现
	// RTXGI-DDGI v1.3 的 8/16 tile 与 32 固定射线。**不是**被测码。
	CHECK(kIrradianceTexels == 8);
	CHECK(kIrradianceInterior == 6);
	CHECK(kDistanceTexels == 16);
	CHECK(kDistanceInterior == 14);
	// 64 → 256 是实测逼出来的（docs/ddgi_plan.md §8.12：64 射线时静止连拍有跨级，256 后清零）
	CHECK(kRaysPerProbe == 256);
	CHECK(kFixedRays == 32);
	// border 关系（编译期 static_assert 也钉了，这里是运行期的可归因版本）
	CHECK(kIrradianceTexels - kIrradianceInterior == 2);
	CHECK(kDistanceTexels - kDistanceInterior == 2);
	CHECK(kRaysPerProbe - kFixedRays == 224);  // 旋转那半的条数（本刀不用，形状先钉住）
}

// ─── M1-B 新增：接进渲染管线之后，CPU 侧多出来的那批函数 ────────────────────────────────
//
// 这一段的判据方向与上面 M1-A 那批**不同**，值得先说清楚：M1-A 的函数「错了画面会悄悄变样」，
// 而 M1-A 零消费者 ⟹ 单测是**唯一**防线。M1-B 有了渲染级判据（两臂成片对比 + 静止连拍），
// 但那些判据**只到"画面变了"这一层**：下面这几条若错，画面照样"能动、能看"，
// 而错法各不相同（border 取源错 = 相邻探针互相污染；线性号错 = trace 与 blend 对不上号，
// GI 变成随机探针的混合；旋转不确定 = 逐位锚当场失效，而画面完全正常）。
// ⟹ 它们仍然只能由毫秒级单测钉住，一条都不能省。

TEST_CASE("border 取源：interior 返回哨兵、四边与四角取**对边镜像**（M13–M15c 红点）") {
	// 期望值出处 = 「八面体正方形自粘 ⟹ 越过边界 = 反射到对边」这条**语义**的三类取源
	// （角：两轴各反射到对侧 interior 边缘；行/列：越界那轴取紧邻 interior，**沿边那轴翻**）。
	// 与参考实现 `ProbeBlendingCS.hlsl::UpdateBorderTexel` 的 corner / row / column 三支逐条对应。
	// tile 边长 8、interior 占下标 [1,6]、last = 7。
	constexpr int kN = 8;
	constexpr int kI = 6;
	constexpr int kLast = 7;
	// ① interior 全部返回 (-1,-1)（调用方据此走"本线程做累加"而不是"做复制"）。
	for (int y = 1; y <= kI; ++y)
		for (int x = 1; x <= kI; ++x)
			CHECK(ddgiBorderSourceTexel(glm::ivec2(x, y), kN, kI) == glm::ivec2(-1, -1));
	// ② 四条边：越界那轴取紧邻的 interior 行/列，**沿边那轴翻到对侧**（`last − 下标`）。
	CHECK(ddgiBorderSourceTexel(glm::ivec2(0, 3), kN, kI) == glm::ivec2(1, kLast - 3));  // 左列
	CHECK(ddgiBorderSourceTexel(glm::ivec2(kLast, 3), kN, kI) == glm::ivec2(kI, kLast - 3));  // 右列
	CHECK(ddgiBorderSourceTexel(glm::ivec2(3, 0), kN, kI) == glm::ivec2(kLast - 3, 1));  // 上行
	CHECK(ddgiBorderSourceTexel(glm::ivec2(3, kLast), kN, kI) == glm::ivec2(kLast - 3, kI));  // 下行
	// ③ 四角：两轴都翻到**对侧**的 interior 边缘（左上 ← (6,6)、右下 ← (1,1)）。
	//    ⚠ 这一支最容易被写反成"取最近的角"（(0,0) ← (1,1)）——两者只在角上差，
	//    而角是四枚 texel，错了的画面后果是赤道四个点上各一小块糊 = 无声。
	CHECK(ddgiBorderSourceTexel(glm::ivec2(0, 0), kN, kI) == glm::ivec2(kI, kI));
	CHECK(ddgiBorderSourceTexel(glm::ivec2(kLast, 0), kN, kI) == glm::ivec2(1, kI));
	CHECK(ddgiBorderSourceTexel(glm::ivec2(0, kLast), kN, kI) == glm::ivec2(kI, 1));
	CHECK(ddgiBorderSourceTexel(glm::ivec2(kLast, kLast), kN, kI) == glm::ivec2(1, 1));
	// ④ 🔴 **取源恒在 interior 区内**（两轴都 ∈ [1, interior]）。这条是"border 不会读到隔壁
	//    探针"的构造性保证：一旦某条分支把下标推到 0 或 numTexels−1，复制就会跨出本 tile。
	//    （镜像写法下它**不是显然的**：`last − x` 必须恰好把 [1, interior] 映到自身。）
	for (int y = 0; y < kN; ++y)
		for (int x = 0; x < kN; ++x) {
			const glm::ivec2 src = ddgiBorderSourceTexel(glm::ivec2(x, y), kN, kI);
			if (src.x < 0)
				continue;  // interior：哨兵
			CHECK(src.x >= 1);
			CHECK(src.x <= kI);
			CHECK(src.y >= 1);
			CHECK(src.y <= kI);
		}
	// ⑤ 距离图集那一档（16/14）同一条规则（两条 blend pass 共用本函数，只差这两个数）。
	CHECK(ddgiBorderSourceTexel(glm::ivec2(0, 8), 16, 14) == glm::ivec2(1, 15 - 8));
	CHECK(ddgiBorderSourceTexel(glm::ivec2(15, 15), 16, 14) == glm::ivec2(1, 1));
}

TEST_CASE("🔴 border 取源的阳性锚：单点非零 tile ⟹ 边界拿到**对边镜像值**而不是本边值") {
	// 上面那条钉的是坐标，本条钉的是**语义**：把取源套到一张有内容的合成 tile 上，
	// 让"镜像"与"复制本边"给出**不同读数**。
	//
	// 为什么必须有这条：`ddgiBorderSourceTexel` 的旧写法（复制最近的 interior 边缘）在坐标层面
	// 完全自洽——四条边都"看着对"、取源也恒在 interior 内，上面那条的 ①④⑤ 全绿。
	// 差别只在**沿边那根轴有没有翻**。而翻错的后果是赤道那一圈（= 正方形四条边）有缝，
	// 辐照度又是低频量 ⟹ 画面只是"边缘略糊"，任何图像判据都抓不到（本项目反复登记的
	// 「看起来对」形态）。所以判据必须做成"旧实现当场红"的形状。
	constexpr int kN = 8;
	constexpr int kI = 6;
	constexpr int kLast = 7;
	// 合成 tile：**只有** interior 的 (1,1) 这一枚非零。
	const auto tile = [](int x, int y) { return (x == 1 && y == 1) ? 1.0f : 0.0f; };
	// ① 镜像取源：左边界第 6 行的取源是 (1, last−6 = 1) = 那枚唯一的非零 texel。
	const glm::ivec2 src = ddgiBorderSourceTexel(glm::ivec2(0, kLast - 1), kN, kI);
	CHECK(src == glm::ivec2(1, 1));
	CHECK(tile(src.x, src.y) == 1.0f);
	// ② 🔴 反向半边（**旧实现读红的证据**）：同一条边界 texel 若按"复制本边"取源，
	//    拿到的是 (1, 6) —— 在只有 (1,1) 非零的 tile 上就是 0。
	//    旧语义不是对账伙伴，写在这里只为证明本条判据**有区分力**（不是恒真）。
	CHECK(tile(1, kLast - 1) == 0.0f);
	// ③ 🔴 镜像的**构造性后果**：沿边那根坐标必须被换掉，而且**换不到自己身上**。
	//    tile 边长为偶数（8 / 16）⟹ `last − y` 没有整数不动点（8 的话 last = 7，7−y = y 无解）
	//    ⟹ 任何一枚行/列 border 的取源，沿边坐标都**不等于**自己的坐标。
	//    这条为什么不能换成"数一数有几枚边界读到非零"：镜像与复制是**共轭**的两种规则，
	//    同一张合成 tile 下读到的枚数相同（实测都是 3 枚，只是位置不同）——计数分不出二者，
	//    只有"坐标换没换"分得出。（本条判据本身就是这么改出来的：原先写的是计数，
	//    拿旧实现做变异自检时它**不红**，遂换成本条。）
	for (int y = 1; y <= kI; ++y) {
		const glm::ivec2 l = ddgiBorderSourceTexel(glm::ivec2(0, y), kN, kI);
		CHECK(l.x == 1);           // 越界那轴：紧邻的 interior 列
		CHECK(l.y != y);           // 沿边那轴：翻过去了（复制本边会写成 == y ⟹ 这条红）
		const glm::ivec2 r = ddgiBorderSourceTexel(glm::ivec2(kLast, y), kN, kI);
		CHECK(r.x == kI);
		CHECK(r.y != y);
	}
	for (int x = 1; x <= kI; ++x) {
		const glm::ivec2 t = ddgiBorderSourceTexel(glm::ivec2(x, 0), kN, kI);
		CHECK(t.y == 1);
		CHECK(t.x != x);
		const glm::ivec2 b = ddgiBorderSourceTexel(glm::ivec2(x, kLast), kN, kI);
		CHECK(b.y == kI);
		CHECK(b.x != x);
	}
}

TEST_CASE("探针线性号 ↔ 网格坐标互逆，且与 tile 铺法同轴（非对称网格；M16/M17 红点）") {
	// 期望值出处 = 铺法的**定义**（U = z 列、V = x 行 + y·countsX 带偏移）⟹
	// 线性号 = 行号 + 列号 × 一带的行数。出厂 countsX == countsZ ⟹ 转置测不出来，
	// 与 M1-A 那条同一个理由，所以这里用 (2,3,5)。
	const glm::ivec3 counts{2, 3, 5};
	for (int z = 0; z < counts.z; ++z)
		for (int y = 0; y < counts.y; ++y)
			for (int x = 0; x < counts.x; ++x) {
				const glm::ivec3 coord{x, y, z};
				const int64_t index = ddgiProbeIndex(coord, counts);
				CHECK(ddgiProbeCoord(index, counts) == coord);
				// 🔴 线性号必须**等于**「tile 行号 + tile 列号 × 一带行数」——blend pass 是拿
				// groupID 直接算这个式子定位探针的，两处不同式 = trace 写的射线被 blend 记到
				// 另一枚探针上（画面只是"GI 不对"，无声）。
				const glm::ivec2 tile = ddgiProbeTileOrigin(coord, kIrradianceTexels, counts.x);
				const int64_t tileRow = tile.y / kIrradianceTexels;
				const int64_t tileCol = tile.x / kIrradianceTexels;
				CHECK(index == tileRow + tileCol * static_cast<int64_t>(counts.x) * counts.y);
			}
	// 线性号是 [0, probeCount) 的**双射**（漏一枚 = 那枚探针永不更新；重一枚 = 两枚抢同一格）。
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(glm::dvec3(-2.0, -1.0, -3.0),
		glm::dvec3(2.0, 2.0, 3.0), counts);
	std::set<int64_t> seen;
	for (int64_t i = 0; i < d.probeCount; ++i)
		CHECK(seen.insert(i).second);
	CHECK(static_cast<int64_t>(seen.size()) == d.probeCount);
}

TEST_CASE("射线数据容器尺寸：宽 = 每探针射线数、高 = 探针数（M18 红点）") {
	// 期望值出处 = docs/ddgi_plan.md §3 表的**元素数**（2048×64 条 float4），只是容器从
	// StructuredBuffer 换成了 2D storage image（理由 → ddgiRayDataTexels 的函数头）。
	// 🔴 两条判据合起来钉住"元素数不变"：面积 = probeCount × raysPerProbe。
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(glm::dvec3(-4.0, 0.5, -4.0),
		glm::dvec3(4.0, 4.5, 4.0), glm::ivec3(16, 8, 16));
	const glm::ivec2 t = ddgiRayDataTexels(d);
	CHECK(t.x == kRaysPerProbe);
	CHECK(t.y == 2048);
	CHECK(static_cast<int64_t>(t.x) * t.y == d.rayDataCount);
	CHECK(d.rayDataCount == 2048LL * kRaysPerProbe);
	// 非对称网格也跟着走（不是把 2048 抄死）
	const DdgiVolumeDesc s = makeDdgiVolumeDesc(glm::dvec3(-1.0), glm::dvec3(1.0),
		glm::ivec3(2, 3, 5));
	CHECK(ddgiRayDataTexels(s).y == 30);
	CHECK(static_cast<int64_t>(ddgiRayDataTexels(s).x) * ddgiRayDataTexels(s).y
		== s.rayDataCount);
}

TEST_CASE("距离截断上限 = 1.5·|spacing|₂；spacing 各向异性时取**向量长度**（M19 红点）") {
	// 期望值出处 = 参考实现 `probeMaxRayDistance = length(volume.probeSpacing) * 1.5f`
	// （任务书 §4 第 3 条写的「1.5·|spacing|」就是这个式子）。
	// 🔴 判据的关键是「各向异性时不是 1.5×最大分量、也不是 1.5×平均」：出厂网格
	//    aabb = (-4,0.5,-4)..(4,4.5,4)、res = 16×8×16 ⟹ spacing = (8/15, 4/7, 8/15)，
	//    |spacing|₂ = sqrt((8/15)² + (4/7)² + (8/15)²)，全部手算。
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(glm::dvec3(-4.0, 0.5, -4.0),
		glm::dvec3(4.0, 4.5, 4.0), glm::ivec3(16, 8, 16));
	const double expected = std::sqrt(
		(8.0 / 15.0) * (8.0 / 15.0) + (4.0 / 7.0) * (4.0 / 7.0) + (8.0 / 15.0) * (8.0 / 15.0));
	CHECK(ddgiMaxRayDistance(d) == doctest::Approx(expected * 1.5).epsilon(1e-12));
	// 立方各向同性的网格：|spacing|₂ = spacing·√3（这条能抓住"用了某个分量"的写法）
	const DdgiVolumeDesc c = makeDdgiVolumeDesc(glm::dvec3(-1.0), glm::dvec3(1.0),
		glm::ivec3(3, 3, 3));
	CHECK(ddgiMaxRayDistance(c) == doctest::Approx(std::sqrt(3.0) * 1.0 * 1.5).epsilon(1e-12));
	// 🔴 上限必须是**有限**值：它是 miss 哨兵 1e27 的唯一吸收器。inf/0 会让距离图集把
	//    整枚探针判成"贴脸被遮"，GI 变黑而 errors=0。
	CHECK(std::isfinite(ddgiMaxRayDistance(d)));
	CHECK(ddgiMaxRayDistance(d) > 0.0);
}

TEST_CASE("Spherical Fibonacci：单位长、极角覆盖全区间、同集合内互不重复（M20 红点）") {
	// 期望值出处 = 球面均匀点的**定义**（不是被测码）：|d| = 1、cosθ 从正到负覆盖、两两点距 > 0。
	for (const int n : {32, 64}) {
		double minSep = 1e30;
		for (int i = 0; i < n; ++i) {
			const glm::dvec3 d = ddgiSphericalFibonacci(i, n);
			CHECK(glm::length(d) == doctest::Approx(1.0).epsilon(1e-12));
			for (int j = 0; j < i; ++j)
				minSep = std::min(minSep, glm::distance(d, ddgiSphericalFibonacci(j, n)));
		}
		CHECK(minSep > 1e-3);  // 32/64 点的最近邻间距量级 ~0.3，退化到重合会直接跌破
		// 极角覆盖：首点在上半球、末点在下半球（`cosθ = 1 − (2i+1)/n` 的定义后果）。
		CHECK(ddgiSphericalFibonacci(0, n).z > 0.0);
		CHECK(ddgiSphericalFibonacci(n - 1, n).z < 0.0);
	}
}

TEST_CASE("探针旋转：同帧号逐位同、不同帧号不同、恒为单位四元数（M21/M22 红点）") {
	// 🔴 这条是**确定性契约**的机器形态（任务书红线「旋转由固定种子 + 帧号生成，不读时钟」）。
	// 它错了不会让画面变差，只会让 `just regress` 的逐位口径与静止连拍读数当场失效——
	// 而现场看起来"完全正常"。所以必须钉在单测里，不能只靠实机回归（回归红了要归因半天）。
	CHECK(ddgiRayRotation(0) == ddgiRayRotation(0));      // 纯函数：同输入逐位同
	CHECK(ddgiRayRotation(7) == ddgiRayRotation(7));
	CHECK(ddgiRayRotation(1) != ddgiRayRotation(2));      // 真的随帧变（恒等 = 旋转白做）
	for (const uint32_t f : {0u, 1u, 2u, 63u, 64u, 1000003u}) {
		const glm::vec4 q = ddgiRayRotation(f);
		CHECK(glm::length(q) == doctest::Approx(1.0).epsilon(1e-5f));  // 单位四元数
		// 四个分量都有限：NaN 进 shader 会让方向变 NaN，而 NaN 不进 VVL、画面只是黑。
		CHECK(std::isfinite(q.x));
		CHECK(std::isfinite(q.y));
		CHECK(std::isfinite(q.z));
		CHECK(std::isfinite(q.w));
	}
	// 帧号回绕（uint32 溢出）不产生未定义行为，只是重新用过的值——这里只要求仍是单位四元数。
	CHECK(glm::length(ddgiRayRotation(0xFFFFFFFFu)) == doctest::Approx(1.0).epsilon(1e-5f));
}

TEST_CASE("启用判据三条各自拒且点名；没选 DDGI 不是错误（M23–M25 红点）") {
	// ① 没选它 = enabled=false 且**无拒绝理由**（出厂默认走这条；给了理由就会让装配层
	//    把"没开"误报成"配错了"）。
	const DdgiEnableResult off = ddgiCheckEnabled(false, false, false);
	CHECK_FALSE(off.enabled);
	CHECK(std::string_view{off.refusal}.empty());
	// ② 选了它而 rtgi.enabled=false → 拒，且消息点名 `rtgi.enabled`。
	const DdgiEnableResult noRtgi = ddgiCheckEnabled(true, false, false);
	CHECK_FALSE(noRtgi.enabled);
	CHECK(std::string_view{noRtgi.refusal}.find("rtgi.enabled") != std::string_view::npos);
	// ③ rtgi.enabled=true 但烘焙没产出 TLAS → 拒，且消息点名烘焙/trace 槽。
	const DdgiEnableResult noTlas = ddgiCheckEnabled(true, true, false);
	CHECK_FALSE(noTlas.enabled);
	CHECK(std::string_view{noTlas.refusal}.find("trace") != std::string_view::npos);
	// 🔴 反向半边：三条全过时**必须**放行（把某条判据写成恒真 = 门开路径永不生效，
	//    而实机冒烟只会看到"DDGI 臂跟 sh9 臂一模一样"，很容易被读成"效果就这么点"）。
	const DdgiEnableResult go = ddgiCheckEnabled(true, true, true);
	CHECK(go.enabled);
	CHECK(std::string_view{go.refusal}.empty());
}

TEST_CASE("M1-B 调参常量：与参考实现默认值逐条对照（M26 红点）") {
	// 期望值出处 = 参考实现 `rtxgi-sdk/include/rtxgi/ddgi/DDGIVolume.h` 的默认值
	// （hysteresis 0.97 / irradianceThreshold 0.25 / brightnessThreshold 0.10 /
	//  distanceExponent 50 / normalBias 0.1 / viewBias 0.1）+ 任务书 §2 的口径。
	// 抄的是**数值**不是代码（AGENTS §项目哲学：参考仓库只当规格读）。
	CHECK(kHysteresis == doctest::Approx(0.97f).epsilon(1e-6));
	CHECK(kIrradianceThreshold == doctest::Approx(0.25f).epsilon(1e-6));
	CHECK(kHysteresisDrop == doctest::Approx(0.75f).epsilon(1e-6));
	CHECK(kBrightnessThreshold == doctest::Approx(0.10f).epsilon(1e-6));
	CHECK(kDeltaScale == doctest::Approx(0.25f).epsilon(1e-6));
	// 🔴 比较域指数 = 参考实现 `DDGIVolume::probeIrradianceEncodingGamma` 的默认值。
	// 它决定上面两枚阈值（0.25 / 0.10）**在哪个域里比**，抄错这个数 = 阈值含义整个变掉，
	// 而画面只是收敛快慢不同（阶梯收敛的现场读数 → docs/ddgi_plan.md §8.11）。
	CHECK(kIrradianceEncodingGamma == doctest::Approx(5.0f).epsilon(1e-6));
	CHECK(kDistanceExponent == doctest::Approx(50.0f).epsilon(1e-6));
	CHECK(kDistanceTruncationScale == doctest::Approx(1.5f).epsilon(1e-6));
	// 2026-11-17 世界单位归一到米：这两枚是**世界长度**（`biasedP = P + N·normalBias + ...`），
	// 旧世界 0.1 单位的物理值 = 10 m；按 ×100 保留旧物理行为（DDGI 出厂关，本批无判据臂，
	// 不借机改数 → `docs/world_units_plan.md` §6.3）。
	CHECK(kNormalBias == doctest::Approx(10.0f).epsilon(1e-6));
	CHECK(kSurfaceBias == doctest::Approx(10.0f).epsilon(1e-6));
	// 辐照度累加跳过固定射线（任务书 §2 第 2 条），距离累加不跳（第 3 条）——
	// 两条起点**不同名不同值**，被并成一个数就是其中一条静默失效。
	CHECK(kIrradianceBlendStartRay == kFixedRays);
	CHECK(kIrradianceBlendStartRay < kRaysPerProbe);
}

TEST_CASE("M1-C 定向光阴影远界 = 体积体对角线；三条独立判据各挡一种弱化（M27 红点）") {
	// 期望值出处 = **解析几何**（长方体体对角线 = |extent|₂），不是被测码：
	// 非对称盒 aabb = (-1,-2,-3)..(5,4,9)、res = 3×5×7 ⟹ extent = (6,6,12)、
	// spacing = (6/2, 6/4, 12/6) = (3, 1.5, 2)、对角线 = sqrt(36+36+144) = sqrt(216)。
	// 🔴 为什么用非对称盒（本文件反复用过的同一条理由）：立方盒下「对角线」与「分量·√3」
	//     数值相同，取错公式的变异看不出来。
	const DdgiVolumeDesc d = makeDdgiVolumeDesc(glm::dvec3(-1.0, -2.0, -3.0),
		glm::dvec3(5.0, 4.0, 9.0), glm::ivec3(3, 5, 7));
	CHECK(ddgiShadowRayTMaxDir(d) == doctest::Approx(std::sqrt(216.0)).epsilon(1e-12));

	// 判据 ②（**语义**半边）：它必须盖得住盒内**任意两点**的距离——沿最长轴从一面墙到另一面墙
	// 是最远的情况，取分量（=3）或取 spacing 的写法会在这里跌破。
	CHECK(ddgiShadowRayTMaxDir(d) >= 12.0);  // 最长边 = 12（手算）

	// 判据 ③：盒内随机两点的距离恒 ≤ 它（Lcg 种子写死 ⟹ 失败可重跑，同本文件其余采样格）。
	// 与判据 ② 不重复：② 只钉「最长轴装得下」，③ 钉「任意方向装得下」——把公式写成
	// 「两两分量取 max 再乘 √3」这种怪胎时 ② 仍绿（12·√3 > 12），③ 会给出反例。
	testing::Lcg rng(0x44474931u);  // "DDGI1"，种子写死
	const glm::dvec3 lo(-1.0, -2.0, -3.0);
	const glm::dvec3 hi(5.0, 4.0, 9.0);
	for (int i = 0; i < 256; ++i) {
		const glm::dvec3 a(rng.uniform(lo.x, hi.x), rng.uniform(lo.y, hi.y), rng.uniform(lo.z, hi.z));
		const glm::dvec3 b(rng.uniform(lo.x, hi.x), rng.uniform(lo.y, hi.y), rng.uniform(lo.z, hi.z));
		CHECK(glm::distance(a, b) <= ddgiShadowRayTMaxDir(d));
	}

	// 判据 ④（出厂网格的**跨域**不变式）：远界必须盖得住整个场景的直径。
	// 场景世界半径 1.1626 的出处 = `configs/runtime.lua` 的 rtgi.grid 那段（债-168 的尺度事实：
	// bounds.radius 116.26 × unitScale 0.01），与本模块无依赖关系 ⟹ 这是第二个判据而不是同义反复。
	// 它挡的形态很具体：网格 AABB 被改小到不再包住场景时，阴影射线会在场景内部就停 ⟹
	// 「该挡的光没挡」，表现为阴影比应有位置短一截，而 errors=0。
	const DdgiVolumeDesc factory = makeDdgiVolumeDesc(glm::dvec3(-1.1626, -0.1, -1.1626),
		glm::dvec3(1.1626, 1.1626, 1.1626), glm::ivec3(16, 8, 16));
	CHECK(ddgiShadowRayTMaxDir(factory) > 2.0 * 1.1626);
	// 有限且为正：0/inf 会让 shader 的 TMax 变成「立刻停」或「1e27 那类哨兵」两种错。
	CHECK(std::isfinite(ddgiShadowRayTMaxDir(d)));
	CHECK(ddgiShadowRayTMaxDir(d) > 0.0);
}

TEST_CASE("M1-C 命中着色三常数：能量上限必须严格小于 1、两枚偏置的相对量级（M28–M30 红点）") {
	// 期望值出处 = 参考实现 `RtgiShading` 的反照率夹 0.9 + 本文件头声明的**性质**。
	// 🔴 「== 0.9」那一格是抄数值，**下面那格才是防线**：能量上限的全部意义是让递归
	//    `L = albedo/π · E_prev` 成为压缩映射，1.0 在 Lambert 半球积分下恰好能量守恒
	//    ⟹ 数值误差只进不出、图集单调爬升。那种错在单帧截图上看不出来（画面只是"在变亮"），
	//    所以必须有一条与参考实现数值无关的**性质**断言。
	CHECK(kAlbedoEnergyCap == doctest::Approx(0.9f).epsilon(1e-6));
	CHECK(kAlbedoEnergyCap > 0.0f);
	CHECK(kAlbedoEnergyCap < 1.0f);  // M28：改成 1.0（取消上限）在这里红

	// 阴影射线的自交地板与烘焙 `kGridTMin` / 实时链 `kTraceTMin` 同一个 10cm 口径（三处同值
	// 是**约定**，权威位图在 rtgi_probe.comp.slang 文件头；这里钉住数值本身）。
	CHECK(kShadowRayTMin == doctest::Approx(0.1f).epsilon(1e-6));
	CHECK(kShadowRayTMin > 0.0f);  // 0 = 命中点自己就是地板，射线会打到自己出发的面

	// 相对量级（M29/M30）：抬升必须**严格大于**地板（等于地板 = 抬了等于没抬 ⟹ 自阴影条纹），
	// 又必须**小于**采样面的 normalBias（那枚治的是另一种病；反过来说明选错了数量级，
	// 后果是薄几何不再挡光 = 阴影漏，而画面只是"阴影短了一点"）。
	// 🔴 设计点是「地板的 10 倍」（1.0 = 10 × 0.1），但**没有**把这条写成断言：
	//    `kShadowNormalBias >= 10.0f * kShadowRayTMin` 在现值下**是假的**——float 的 0.001
	//    是 0.001000000047…，乘 10 得 0.01000000047 > 0.01f（本刀实测红在这里）。
	//    恰好落在设计点上的等式断言会被舍入判红，而"改断言让它绿"又是人人都做得到的事 ⟹
	//    这里只留两条**有数量级余量**的判据（两侧各 10 倍），它们才是变异抓得住的。
	CHECK(kShadowNormalBias > kShadowRayTMin);
	CHECK(kShadowNormalBias < kNormalBias);
	CHECK(kShadowNormalBias > 0.0f);
	CHECK(std::isfinite(kShadowNormalBias));
}

TEST_CASE("ddgiSanitizeIrradiance：非负、有限、合法值逐位不动、逐分量独立（M31–M34 红点）") {
	// 期望值出处 = **性质本身**（辐照度按定义非负且有限）+ IEEE 特殊值的定义，不抄被测码。
	// 🔴 阳性锚点是第 ③ 组：一个「什么都不做」的实现会让 `isfinite(sanitize(NaN))` 变红，
	//    而**不会**让 `sanitize(NaN) != NaN` 变红（NaN ≠ NaN 恒真，那条断言是空的）。
	using V = glm::vec3;
	constexpr float kInf = std::numeric_limits<float>::infinity();
	const float kNan = std::numeric_limits<float>::quiet_NaN();

	// ① 合法输入**逐位不动**（反向半边：钳位不是量化、不是精度截断，也不许把 65504 夹小）。
	for (const float v : {0.0f, 1.0f, 0.5f, 1e-30f, 65504.0f, 1.0f / 3.0f}) {
		const V r = ddgiSanitizeIrradiance(V(v));
		CHECK(r == V(v));  // M34（abs 翻正）在这一格仍然绿，靠 ② 抓
	}

	// ② 负值 → **恰好 0**。⚠ ±0 的口径要说清（本格就是为了让它是**有意识的决定**而不是巧合）：
	//    `glm::max(a,b)` 按 `a < b ? b : a` 展开，平局返回 `a` ⟹ 输入 `-0.0f` 会**原样返回
	//    -0.0f**（实测 signbit 为真）。这是可接受的：三个下游判据都不区分 ±0
	//    （`-0.0 == 0.0` 为真、`x >= 0` 为真、blend 的 `dot(old,old) == 0` 仍成立），
	//    而为了归一 +0 再补一次 `+ 0.0f` 是加一步没有消费者的算术。
	//    🔴 shader 侧的 `max` 平局返回哪一支**未实测也不依赖**——本格只钉 CPU 这一份。
	const V neg = ddgiSanitizeIrradiance(V(-1.0f, -0.0f, -65504.0f));
	CHECK(neg == V(0.0f));  // M31（去掉下界钳）在这里红
	CHECK(std::signbit(neg.x) == false);  // -1.0 → 走 max 的 b 分支 = +0
	CHECK(std::signbit(neg.z) == false);
	CHECK(std::signbit(neg.y) == true);   // -0.0 原样保留（上面那条口径，改它要一起改注释）

	// ③ 非有限 → 0，且**必须真的变有限**（这条才是阳性锚点）。
	const V bad = ddgiSanitizeIrradiance(V(kNan, kInf, -kInf));
	CHECK(bad == V(0.0f));  // M32（只判 Inf / 只判 !=0）在 x 这一格红
	for (int c = 0; c < 3; ++c)
		CHECK(std::isfinite(bad[c]));

	// ④ 逐分量独立：一维脏不许牵连另外两维（M33 = 只处理 x 分量在这里红）。
	const V mix = ddgiSanitizeIrradiance(V(kNan, 3.5f, -2.0f));
	CHECK(mix == V(0.0f, 3.5f, 0.0f));

	// ⑤ 恒成立的性质：对任意输入，输出非负且有限；且**幂等**（sanitize 是投影不是滤波——
	//    不幂等意味着同一帧被两处消费会得到两个不同的值）。
	const std::initializer_list<V> adversarial = {V(kNan), V(kInf), V(-kInf), V(-1.0f), V(-0.0f),
	                                              V(1e30f), V(kNan, kInf, -1.0f),
	                                              V(-2.0f, kNan, 7.0f)};
	for (const V& v : adversarial) {
		const V once = ddgiSanitizeIrradiance(v);
		for (int c = 0; c < 3; ++c) {
			CHECK(std::isfinite(once[c]));
			CHECK(once[c] >= 0.0f);
		}
		CHECK(ddgiSanitizeIrradiance(once) == once);
	}
}

}  // namespace RGL
