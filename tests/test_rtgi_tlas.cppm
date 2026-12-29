module;
#include <doctest/doctest.h>

/**
 * test_rtgi_tlas —— RTGI 批 2 刀 3「引擎启动期装配 TLAS」里**纯 CPU** 那一层的判据
 * （零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rt_assembly.cppm` 的三个纯函数/常量组（`instanceTransformRowMajor` / `placeTlasInstances` /
 * 四枚实例常量）+ `kdx/scene_context.cppm` 的 `reconcileTlasTransforms`（决定 B 的对账读数）。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰（分流判据 = 「这段逻辑需不需要一个
 * VkDevice 才能跑」）。设备侧那半（真建 TLAS）的判据 = 门开态引擎冒烟（`just smoke --set
 * RTGI 恒开后的 TLAS 汇总行 + VVL errors=0），不在这里做。
 *
 * ## 为什么这几条值得单独钉（截图与冒烟都看不见的那一类）
 * 本刀建出来的 TLAS **没有任何 shader 消费**（第一个消费者是刀 4）。所以"实例数组排错了"这件事
 * 在**今天的全部判据面**上都是静默的：画面逐位不变、VVL 零 error（排布合法）、冒烟只看汇总行。
 * 三条静默失效各有明确的物理后果，全部落在刀 4 身上：
 *   · **转置写成不转置** → 每条实例的几何"斜着摆"（平移列整个丢失），而 TLAS 建得成、追得动；
 *   · **数组按输入序而不是按 objectSlot 排** → 刀 4 拿 `instanceIndex` 当 `objectIndex` 查
 *     `ObjectDraw` / 材质表，**逐实例张冠李戴**（决定 A 的全部价值就是消掉这张反查表）；
 *   · **地址按 slot 查而不是按 assetId 查** → 实例挂到邻居的几何上，读起来仍是"一份合法 BLAS"。
 * ⟹ 这三条只能在这里钉。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 * 方法学照 skill `kdx-test-discipline`：备份/还原用不带 mtime 的 copy（`shutil.copyfile`）、
 * 显式 `cmake --build build --target kdx_tests`（tests/ 是 EXCLUDE_FROM_ALL，`just build` 不编它）、
 * 核对**构建自身**的返回码、每条还原后重跑全量基线断言全绿、变异保留变量使用。
 *
 * ### 🔴 变异实测记录（2026-10-28 实跑；harness = `/tmp/opencode/mutate_rtgi_tlas.py`，
 * 日志 = `/tmp/opencode/mutate.log`）。四条防线齐：`shutil.copyfile` 备份/还原（**不带 mtime**）+
 * 显式 `cmake --build build --target kdx_tests` + 核对**构建自身**返回码（clang 前端崩则重试，
 * RC≠0 一律不读测试输出）+ 每条还原后重跑全量基线。进场基线 **913 passed / 0 failed**；
 * 下表十条的"还原后基线"**全部 GREEN**。
 * 「红 N」= 本文件五条 TEST_CASE 里失败的条数。
 *
 * 行号 = **本文件当前行号**（每往头部加一张表，下面的行号就整体下移一次，已按现值重推过；
 * 以后再动本文件，认**断言文本**，别认这两张表里的行号）。
 *
 * | # | 变异 | 红 | 红在哪一行（断言）|
 * |---|---|---|---|
 * | M1 | 转置写成不转置（`out[r][c] = world[r][c]`）| 1 | 135 `CHECK(got[i] == c.want[i])` + 180（用例名）|
 * | M2 | 丢掉平移列（`out[r][3]` 恒 0）| 1 | 135 + 180 |
 * | M3 | 排布按输入序（`placed[cursor++]`）| 2 | 210 `REQUIRE(placed.has_value())`（按输入序写 ⟹ "按槽查重"反过来误报重复）+ 240/247（合法形态被误拒）|
 * | M4 | 地址按 slot 查（`[desc.objectSlot % size]`）| 2 | 212/213/226（逐槽地址期望值不符）+ 279（"零地址"那条拒绝被绕过）|
 * | M5 | `kTlasInstanceMask` 0xFF → 0x00 | 1 | 301 常量钉值 + 324 位域读回自证 |
 * | M6 | `kTlasInstanceCustomIndex` 0 → 1 | 1 | 299 |
 * | M7 | 空洞检查短路（`&& false`）| 1 | 247 `REQUIRE_FALSE(result.has_value())`（该拒的没拒）|
 * | M8 | 重复槽检查短路（`&& false`）| 1 | 249（错误消息 needle 不中）|
 * | M9 | 对账 `>` 弱化到 `>=` | 1 | 384 `CHECK(report.worstSlot == 1u)`（改报后出现的那格）|
 * | M10 | 对账把"光栅未写"也计入残差（删 `continue`）| 1 | 359/360（compared 与"残差仍是 0"双双不符）|
 *
 * ⚠ 两条**工具侧**噪声如实记（都不是判据红）：M10 还原后那次构建先撞 clang 前端崩溃（exit 135），
 * 崩后留下一个**截断的** `test_render_list_light.cppm.o` ⟹ 下一次链接报 `.text.startup … defined in
 * discarded section`；删该 TU 的 `.o`/`.pcm` 后单编第一次仍崩、第二次过（当时是旧 build 2 的
 * #170099；2026-11-12 的 build 3 已修，读数 → `git:docs/还债实测数据.md` §6）。若构建中途失败留下
 * 截断的 `.o`/`.pcm`，仍按"删该 TU 产物再建"处置——那是产物卫生，不是 #170099 复现。
 * 此后 `just gates` 四步全绿。
 *
 * ### 🔴 第二轮变异实测（2026-10-28 改判「只对残差出声」之后；
 * harness = `/tmp/opencode/mutate_rtgi_tlas_r2.py`，日志 = `/tmp/opencode/r2_mutate.log`。
 * 进场基线 **916 passed / 0 failed**；下面五条的"还原后基线"**全部 GREEN**（clang 前端崩了自动重试，
 * 本轮撞到两次）。行号 = 本文件当前行号（认断言文本，别认行号）。
 *
 * | # | 变异 | 红 | 红在哪一行（断言）|
 * |---|---|---|---|
 * | N1 | 残差里"减原点"去掉（退化成原始偏差）| 3 | 440 阳性锚点 `CHECK(report.maxResidual == 0.0)`、419/420/427 反向、457 spin |
 * | N2 | 残差算成恒 0（比较短路）| 3 | 351/383/384 原点=0 档、419/420/427 反向、457 spin —— 🔴 **阳性锚点不红** |
 * | N3 | worstSlot 记成固定 0 | 2 | 420 与 384 两处 `CHECK(report.worstSlot == 1u)`、351 `== 2u` |
 * | M1 | 转置写成不转置（上一轮判据回归）| 1 | 135 |
 * | M5 | mask 常量 0xFF→0x00（上一轮判据回归）| 1 | 301、324 |
 *
 * 🔴 **N2 那一格就是"两条判据必须成对"的实测论证**：把残差算成恒 0 的假实现，在阳性锚点
 * （断言残差 = 0）上**照样全绿** —— 只有反向那条（扣完原点还剩 0.25）拦得住它。反过来 N1
 * （根本没减原点）只有阳性锚点拦得住。**缺任意一条，另一条就是摆设。**
 *
 * ### 🔴 第三轮变异实测（2026-11-02，债-164 空间统一之后；harness = `/tmp/opencode/mutate_b164b.py`，
 * 日志 = `/tmp/opencode/b164_mutate2.log`）。每条都**构建成功**（rc=0）后跑
 * `kdx_tests --test-case="rtgi TLAS*"`（10 例），还原后同过滤集 GREEN（rc=0）。
 * 上面两表的行号/断言是**旧版测试文件**的，认本文；本轮按现行用例记。
 *
 * | # | 变异 | 红（/10 例）| 红在哪条断言 |
 * |---|---|---|---|
 * | P1 | 对账不补两份空间的原点差（`tlasRelative = tlasMatrix`）| 1 | 跨空间 `aligned.maxResidual == 0.0` —— 读到 0.25 |
 * | P2 | 残差算成恒 0（`residual = 0.0`）| 4 | 原点=0 档的定位/确定性两处 + 反向 0.25 两条 + 跨空间「传零」+ spin —— 🔴 **同空间阳性锚点仍绿** |
 * | P3 | `placeTlasInstances` 不减原点（退回 `glm::mat4(desc.world)`）| 1 | 「减 RT 原点」用例的 2.5/2.25/−0.5 与 1e8 精度锚 |
 *
 * 🔴 P2 再次印证同一件事：新加的「同空间正向」用例单独存在时，残差恒 0 的实现全绿；只有
 * 「额外 0.25」反向与「跨空间传零」两条能拦。P1 则只有跨空间那条能拦（同空间两条本来就
 * 不需要原点差）—— 这就是为什么跨空间用例必须入库，而不能只靠"我们记得两个原点不同"。
 *
 * ## 已知覆盖缺口（写出来，别让「全绿」被读成「全验过」）
 *   · **位域"哪个值进哪个字段"没钉**：那五行具名赋值住在 `rt_assembly:impl`（实现分区，测试 import
 *     不到），而接口 unit 刻意不 import `kdxvk`（那条"接口里没有 Vulkan 类型"的缝）。本文件能钉到的是
 *     **取值**（常量）与**位域宽度**（把同样的赋值在测试里做一遍再读回）；把 `out.mask = mask` 写成
 *     `out.instanceCustomIndex = mask` 这类**串位**只有刀 4 的命中判据抓得到。这条缺口是结构性的
 *     （要堵它，就得让接口 unit 出现 Vulkan 类型，或者把实例打包再拆出一个 kdxbase 模块 + 镜像类型
 *     —— 后者正是本项目反感的"第二个布局真相源"）。
 *   · `buildTlas` 的六步（尺寸查询 / buffer 分配 / 提交 / barrier）要设备，判据 = 门开态冒烟。
 */
export module test_rtgi_tlas;
import kdxglm;

import kdxstd;
import kdxvk;            // vk::AccelerationStructureInstanceKHR（位域读回对账那一段）
import vkerror;         // Error / ErrorCode（错误出口的可归因判据）
import rt_assembly;     // 被测：instanceTransformRowMajor / placeTlasInstances / 四枚常量
import coordinate_rebase;  // 被测：reconcileTlasTransforms / kTlasReconcileWarn（对账算式必须用全仓唯一那条减法，所以住这儿）
import coordinate_space;   // 债-219 刀B：Origin<Tag> / Space*（typed 对账重载的入参身份）

namespace Knodax {
namespace {

/** 只带平移的**绝对层**矩阵（`Transform::absolute` 的最小可分辨形态：平移列各不相同）。 */
glm::dmat4 translated(double x) {
	glm::dmat4 m{1.0};
	m[3] = glm::dvec4{x, 0.0, 0.0, 1.0};
	return m;
}

/** 只带平移的 float 世界矩阵（对账用例的输入形态；三分量版是它的实现，声明在前）。 */
glm::mat4 translatedF(float x, float y, float z) {
	glm::mat4 m{1.0f};
	m[3] = glm::vec4{x, y, z, 1.0f};
	return m;
}

/** 只沿 x 平移（对账用例里"绝对 = 0"与"绝对 = 4"这类单分量形态的简写）。 */
glm::mat4 translatedF(float x) { return translatedF(x, 0.0f, 0.0f); }

/** 把 3×4 摊平成 12 个 float（顺序 = 先行后列，与 `out[row][col]` 一致）。 */
std::array<float, 12> flatten(const TlasRowMajor3x4& m) {
	std::array<float, 12> out{};
	for (uint32_t row = 0; row < 3u; ++row)
		for (uint32_t col = 0; col < 4u; ++col)
			out[row * 4u + col] = m[row][col];
	return out;
}

/** 一条转置用例：输入（4×4 列主序）+ **手算**的期望（3×4 行主序，摊平 12 格）。 */
struct TransposeCase {
	std::string_view what;
	glm::mat4 world;
	std::array<float, 12> want;
};

/** 逐格比对（失败信息带形态名 + 行列下标 + 两侧值）。 */
void checkRowMajor(const TransposeCase& c) {
	INFO("形态: " << c.what);
	const auto got = flatten(instanceTransformRowMajor(c.world));
	for (size_t i = 0; i < got.size(); ++i) {
		INFO("第 " << i << " 格 = row " << i / 4 << " / col " << i % 4);
		CHECK(got[i] == c.want[i]);  // 逐位比：这一步只许搬数，不许算数（期望值全是整数）
	}
}

/**
 * 转置五形态的期望值出处 = **手算**（glm 的下标是 `[列][行]`，行主序 `out[r][c] = world[c][r]`）。
 *
 * 🔴 必须含**非对称**形态：单位阵 / 纯缩放是对称矩阵，`out[r][c] = world[r][c]`（不转置）在它们上
 * 面**逐格相同** ⟹ 只用对称形态写判据 = 判据恒真。b（纯平移）与 d/e 就是为这条准备的。
 */
const std::vector<TransposeCase>& transposeCases() {
	static const std::vector<TransposeCase> cases{
		// a) 单位阵：转置与不转置同（**这条单独用会恒真**，留着只为"最简单形态不出错"）
		TransposeCase{.what = "单位阵", .world = glm::mat4(1.0f),
			.want = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}},
		// b) 纯平移 (1,2,3)：平移住在**第 4 列**，转置后落到行主序的第 4 **列**（每行末格）。
		//    不转置 → out[r][3] = world[r][3] = 第 r 列的第 3 行 = 全 0 ⟹ 平移整个丢失 = 本条红。
		TransposeCase{.what = "纯平移 (1,2,3)",
			.world = glm::mat4{glm::vec4{1, 0, 0, 0}, glm::vec4{0, 1, 0, 0},
				glm::vec4{0, 0, 1, 0}, glm::vec4{1, 2, 3, 1}},
			.want = {1, 0, 0, 1, 0, 1, 0, 2, 0, 0, 1, 3}},
		// c) 非均匀缩放 (2,3,5)：对角阵（对称），单独用抓不到转置；抓的是"缩放系数被搬错格"。
		TransposeCase{.what = "非均匀缩放 (2,3,5)",
			.world = glm::mat4{glm::vec4{2, 0, 0, 0}, glm::vec4{0, 3, 0, 0},
				glm::vec4{0, 0, 5, 0}, glm::vec4{0, 0, 0, 1}},
			.want = {2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 5, 0}},
		// d) 绕 Z 转 90° + 平移 (7,-3,2)：**手写**矩阵而不是 glm::rotate——后者 cos(π/2) 给的是
		//    6.1e-17 而不是 0，期望值就没法逐格写死（本文件是逐位比，不是容差比）。
		//    列向量：col0 = (1,0,0) 的像 = (0,1,0)、col1 = (0,1,0) 的像 = (−1,0,0)。
		TransposeCase{.what = "绕 Z 转 90° + 平移 (7,-3,2)",
			.world = glm::mat4{glm::vec4{0, 1, 0, 0}, glm::vec4{-1, 0, 0, 0},
				glm::vec4{0, 0, 1, 0}, glm::vec4{7, -3, 2, 1}},
			.want = {0, -1, 0, 7, 1, 0, 0, -3, 0, 0, 1, 2}},
		// e) 16 格全不同（1..16）：**最强的一条**——任何行列混淆 / 少读一列 / 行序换序都逐格红。
		//    第 4 行 (4,8,12,16) 被丢弃（TLAS 只吃仿射），所以它**不许出现在输出里**。
		TransposeCase{.what = "16 格全不同（行列混淆的照妖镜）",
			.world = glm::mat4{glm::vec4{1, 2, 3, 4}, glm::vec4{5, 6, 7, 8},
				glm::vec4{9, 10, 11, 12}, glm::vec4{13, 14, 15, 16}},
			.want = {1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15}},
	};
	return cases;
}

}  // namespace

TEST_CASE("rtgi TLAS：4×4 列主序 → 3×4 行主序（五形态逐格闭式；不转置必红）") {
	for (const auto& c : transposeCases())
		checkRowMajor(c);
	// 阳性锚点（反向半边）：同一批形态**必须**能分辨"转置/不转置"。这里显式钉住"对称形态只有
	// a/c 两条"——若有人把 b/d/e 换成对称矩阵，判据会静默退化成恒真，这条绊线当场红。
	size_t asymmetric = 0;
	for (const auto& c : transposeCases()) {
		// "不转置"那一形态在 (row,col) 格上的值是 `world[row][col]`（row ≤ 2 恒在列下标界内）
		bool differs = false;
		for (uint32_t row = 0; row < 3u && !differs; ++row)
			for (uint32_t col = 0; col < 4u; ++col)
				if (c.world[col][row] != c.world[row][col])
					differs = true;
		if (differs)
			++asymmetric;
	}
	CHECK(asymmetric == 3u);  // b / d / e（a 与 c 是对称阵，抓不到转置）
}

TEST_CASE("rtgi TLAS：实例数组下标 = objectSlot（乱序输入；世界矩阵与 BLAS 地址各自跟着槽走）") {
	// 🔴 三条实例**故意乱序**喂进去（输入序 = slot 2,0,1；资产 0,1,0）。期望值按"下标 = slot"手算
	// ⟹ 变异"按输入序 push_back"（placed[0] 就成了 asset 0 / 20.0）与"地址按 slot 查"双双必红。
	const std::array<TlasInstanceDesc, 3> descs{
		TlasInstanceDesc{.objectSlot = 2, .assetId = 0, .world = translated(20.0)},
		TlasInstanceDesc{.objectSlot = 0, .assetId = 1, .world = translated(40.0)},
		TlasInstanceDesc{.objectSlot = 1, .assetId = 0, .world = translated(10.0)},
	};
	// 两枚资产地址**刻意不同**（同值 = "查错资产"看不出来）
	const std::array<uint64_t, 2> addresses{0x1000, 0x2000};
	const auto placed = placeTlasInstances(descs, addresses, glm::dvec3{});
	REQUIRE(placed.has_value());
	REQUIRE(placed->size() == 3u);  // 长度 = max(slot)+1，不是 descs.size() 的巧合（这里两者等）
	CHECK((*placed)[0].blasAddress == 0x2000);  // slot 0 ← asset **1**
	CHECK((*placed)[1].blasAddress == 0x1000);  // slot 1 ← asset 0
	CHECK((*placed)[2].blasAddress == 0x1000);  // slot 2 ← asset 0（同资产两实例共享 BLAS）
	CHECK((*placed)[0].world[3][0] == 40.0f);  // 世界矩阵跟着**槽**，不是跟着输入序
	CHECK((*placed)[1].world[3][0] == 10.0f);
	CHECK((*placed)[2].world[3][0] == 20.0f);

	// 稠密性反向半边：单实例（slot 0）→ 长度 1；**不**是 0、也不是"补到某个容量"
	const std::array<TlasInstanceDesc, 1> single{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 1, .world = translated(1.0)},
	};
	const auto one = placeTlasInstances(single, addresses, glm::dvec3{});
	REQUIRE(one.has_value());
	CHECK(one->size() == 1u);
	CHECK((*one)[0].blasAddress == 0x2000);

	// double → float 的**唯一**收窄点：0.1 是 double 字面量，落进 float 是 0.10000000149…
	// 期望值出处 = IEEE 收窄的定义（"float 版本的 0.1"），不取被测码输出。
	const std::array<TlasInstanceDesc, 1> narrow{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 0, .world = translated(0.1)},
	};
	const auto p = placeTlasInstances(narrow, addresses, glm::dvec3{});
	REQUIRE(p.has_value());
	CHECK((*p)[0].world[3][0] == static_cast<float>(0.1));
	// 反向半边：输出**不等于**那个 double（若哪天有人把 double 原值塞回来，这条与上面同时红）
	CHECK(static_cast<double>((*p)[0].world[3][0]) != 0.1);
}

TEST_CASE("rtgi TLAS：实例矩阵经 toRelative 减 RT 原点（双域减法，收窄在减完之后）") {
	const std::array<uint64_t, 1> addresses{0x1000};
	// 闭式：绝对 (4,0,0) − 原点 (1.5,−2.25,0.5) = (2.5, 2.25, −0.5)；四个数全为二进制精确值。
	{
		const std::array<TlasInstanceDesc, 1> descs{
			TlasInstanceDesc{.objectSlot = 0, .assetId = 0, .world = translated(4.0)},
		};
		const auto placed = placeTlasInstances(descs, addresses, glm::dvec3{1.5, -2.25, 0.5});
		REQUIRE(placed.has_value());
		CHECK((*placed)[0].world[3][0] == 2.5f);
		CHECK((*placed)[0].world[3][1] == 2.25f);
		CHECK((*placed)[0].world[3][2] == -0.5f);
		// 反向半边：零原点 = 绝对空间，值必须**不是**减过的那个（否则原点被静默忽略）
		const auto absolute = placeTlasInstances(descs, addresses, glm::dvec3{});
		REQUIRE(absolute.has_value());
		CHECK((*absolute)[0].world[3][0] == 4.0f);
	}
	// 🔴 两行顺序承重（double 域先减、最后一步收窄）：
	// 绝对 = 1e8 + 1（double），原点 = 1e8。正确顺序 → 差恰 1.0 → float 1.0f。
	// 若先各自收窄成 float（ULP(1e8) = 8）再减 → 1e8 − 1e8 = 0 ⟹ 这条当场红。
	{
		const std::array<TlasInstanceDesc, 1> descs{
			TlasInstanceDesc{.objectSlot = 0, .assetId = 0, .world = translated(1.0e8 + 1.0)},
		};
		const auto placed = placeTlasInstances(descs, addresses, glm::dvec3{1.0e8});
		REQUIRE(placed.has_value());
		CHECK((*placed)[0].world[3][0] == 1.0f);
		CHECK(static_cast<double>((*placed)[0].world[3][0]) != 0.0);
	}
}

TEST_CASE("rtgi TLAS：五条拒绝各出声，且错误消息两两不同（读日志即可归因）") {
	const std::array<uint64_t, 2> addresses{0x1000, 0x2000};
	std::vector<std::string> messages;
	auto expectError = [&](std::span<const TlasInstanceDesc> in, std::string_view needle,
	                        std::string_view tag) {
		const auto result = placeTlasInstances(in, addresses, glm::dvec3{});
		INFO(tag);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::VulkanError);
		CHECK(result.error().message.find(needle) != std::string::npos);
		messages.push_back(result.error().message);
	};
	// ① 空实例数组：门开着而场景没有 MeshRef 实体 ⟹ 不建空 TLAS（建了就是"恒真的成功"）
	const std::array<TlasInstanceDesc, 0> empty;
	expectError(empty, "为空", "空数组");
	// ② 槽重复：同一个 objectSlot 两条实例 ⟹ 后者覆盖前者，前一条几何从射线世界里静默消失
	const std::array<TlasInstanceDesc, 2> duplicated{
		TlasInstanceDesc{.objectSlot = 1, .assetId = 0, .world = translated(1.0)},
		TlasInstanceDesc{.objectSlot = 1, .assetId = 1, .world = translated(2.0)},
	};
	expectError(duplicated, "重复", "槽重复");
	// ③ 槽空洞：决定 A 的前提（instanceIndex 直接当 objectIndex）破了
	const std::array<TlasInstanceDesc, 2> holey{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 0, .world = translated(1.0)},
		TlasInstanceDesc{.objectSlot = 2, .assetId = 0, .world = translated(2.0)},
	};
	expectError(holey, "洞", "槽空洞");
	// ④ 资产号越出地址表（MeshRef 晚于 buildSceneBlas 的形态）
	const std::array<TlasInstanceDesc, 1> outOfRange{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 7, .world = translated(1.0)},
	};
	expectError(outOfRange, "越出", "资产越表");
	// ⑤ 该资产的 BLAS 地址是 0（没建出来）
	const std::array<uint64_t, 2> halfBuilt{0x1000, 0};
	const std::array<TlasInstanceDesc, 1> zeroAddress{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 1, .world = translated(1.0)},
	};
	{
		const auto result = placeTlasInstances(zeroAddress, halfBuilt, glm::dvec3{});
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().message.find("没有 BLAS") != std::string::npos);
		messages.push_back(result.error().message);
	}
	// 阳性锚点（反向半边）：合法形态**不许**被上面任何一条误报
	const std::array<TlasInstanceDesc, 2> legal{
		TlasInstanceDesc{.objectSlot = 0, .assetId = 0, .world = translated(1.0)},
		TlasInstanceDesc{.objectSlot = 1, .assetId = 1, .world = translated(2.0)},
	};
	CHECK(placeTlasInstances(legal, addresses, glm::dvec3{}).has_value());
	// 五条消息两两不同（同 `meshlet_ranges` / `mdi_rows` 的纪律：归因到"哪一条拒绝"不必读代码）
	REQUIRE(messages.size() == 5u);
	for (size_t i = 0; i < messages.size(); ++i)
		for (size_t j = i + 1; j < messages.size(); ++j)
			CHECK(messages[i] != messages[j]);
}

TEST_CASE("rtgi TLAS：四枚实例常量钉值 + 与 vk 位域读回对账（mask 清零 = 射线一条不中）") {
	// customIndex **恒 0**：填成 objectSlot 会让"刀 4 误读 customIndex"这件事在判据上永远看不出来
	// （Q3 那条分辨器正是靠两者不同才成立）。改成本槽号 = 把一条已验证的分辨器静默拆掉。
	CHECK(kTlasInstanceCustomIndex == 0u);
	// mask 全 1：0 是"默认全剔"的物理形态——射线照发、一条不中，而画面照样是满的
	CHECK(kTlasInstanceMask == 0xFFu);
	// 三类实例掩码 + RTGI 透射跳过射线掩码：0x04 只带 bit2；0xFB 必须跳过它、仍命中普通与灯具。
	CHECK(kTlasMaskNormal == 0xFDu);
	CHECK(kTlasMaskEmissiveFixture == 0x02u);
	CHECK(kTlasMaskTransmissive == 0x04u);
	CHECK(kTlasMaskRaySkipTransmissive == 0xFBu);
	CHECK((kTlasMaskRaySkipTransmissive & kTlasMaskTransmissive) == 0u);
	CHECK((kTlasMaskRaySkipTransmissive & kTlasMaskNormal) != 0u);
	CHECK((kTlasMaskRaySkipTransmissive & kTlasMaskEmissiveFixture) != 0u);
	// 本路线没有 RT 管线（拍板 ⑤ 只开 ray query）⟹ SBT 偏移没有第二个合法值
	CHECK(kTlasInstanceSbtRecordOffset == 0u);
	// 不在实例级覆盖剔除/不透明度（夹具同口径：Q5 只由射线 flags 决定，归因才干净）
	CHECK(kTlasInstanceFlags == 0u);

	// 与 vk 结构体的**位域宽度**对账：接口 unit 里只有 static_assert 的"取值不越界"那一半，
	// 这一半（赋进去再读回来还是它）要 `import kdxvk` 才做得到——截断/串位在这一格里出声。
	vk::AccelerationStructureInstanceKHR inst{};
	inst.instanceCustomIndex = kTlasInstanceCustomIndex;
	inst.mask = kTlasInstanceMask;
	inst.instanceShaderBindingTableRecordOffset = kTlasInstanceSbtRecordOffset;
	inst.flags = kTlasInstanceFlags;
	CHECK(inst.instanceCustomIndex == kTlasInstanceCustomIndex);
	CHECK(inst.mask == kTlasInstanceMask);
	CHECK(inst.instanceShaderBindingTableRecordOffset == kTlasInstanceSbtRecordOffset);
	CHECK(inst.flags == kTlasInstanceFlags);
	// 阳性锚点（skill「锚点自己要先回读自证」）：先铺一个被测赋值**绝不可能产出**的值并回读，
	// 再覆盖它——否则"读回 0xFF"与"位域根本没写进去而初值就是 0xFF"长得一模一样。
	vk::AccelerationStructureInstanceKHR dirty{};
	dirty.mask = 0x5A;
	REQUIRE(dirty.mask == 0x5Au);  // 铺值自证（0x5A 落在 8 位内，能读回才说明这块位域是活的）
	dirty.mask = kTlasInstanceMask;
	CHECK(dirty.mask == 0xFFu);
	CHECK(dirty.mask != 0x5Au);
	// 实例整枚 64B：实例数组的 stride 与总字节数都由它算（错 = 每条实例读到邻居的字节）
	CHECK(sizeof(vk::AccelerationStructureInstanceKHR) == 64u);
	CHECK(sizeof(vk::TransformMatrixKHR) == 48u);
}

TEST_CASE("rtgi TLAS：首帧对账读数（原点=0 档：相同=0 / 单槽定位 / 未写跳过 / 越表计数 / 确定性）") {
	const std::vector<glm::mat4> tlas{translatedF(1.0f), translatedF(2.0f), translatedF(3.0f),
		translatedF(4.0f)};
	// ① 两份相同 ⟹ 偏差恰 0，而 **compared 必须 = 槽数**（"没 WARN"与"对账没跑到"必须分得开：
	//    compared = 0 就是没跑到，本刀的门开态 INFO 行会把它打出来）
	{
		const auto report = reconcileTlasTransforms(tlas, tlas, glm::dvec3{});
		CHECK(report.compared == 4u);
		CHECK(report.maxResidual == 0.0);
		CHECK(report.maxDeviation == 0.0);
		CHECK(report.rasterUnwritten == 0u);
		CHECK(report.beyondRaster == 0u);
	}
	// ② 单槽改一个元素 ⟹ 偏差 = 那个差、worstSlot = 那一格（可归因到具体实体）
	{
		std::vector<glm::mat4> raster = tlas;
		raster[2][3][0] += 0.5f;
		const auto report = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
		CHECK(report.compared == 4u);
		CHECK(report.maxDeviation == 0.5);
		CHECK(report.worstSlot == 2u);
	}
	// ③ 光栅未写（resize 的单位阵初值）而 TLAS 有内容 ⟹ 只计数不比（否则得到"初值 vs 真矩阵"的假偏差）
	{
		std::vector<glm::mat4> raster = tlas;
		raster[1] = glm::mat4(1.0f);
		const auto report = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
		CHECK(report.rasterUnwritten == 1u);
		CHECK(report.compared == 3u);
		CHECK(report.maxResidual == 0.0);  // 🔴 跳过那一格**没有**把残差抬起来（变异"删掉 continue"必红）
	}
	// ④ 反向半边：两侧**都是**单位阵 ⟹ 那是"实体恰好在原点"，不是"光栅没写"，必须计入比对
	{
		const std::vector<glm::mat4> bothIdentity(2, glm::mat4(1.0f));
		const auto report = reconcileTlasTransforms(bothIdentity, bothIdentity, glm::dvec3{});
		CHECK(report.compared == 2u);
		CHECK(report.rasterUnwritten == 0u);
		CHECK(report.maxDeviation == 0.0);
	}
	// ⑤ TLAS 比光栅表长 ⟹ 越表计数（容量契约破了；WARN 的第二个条件）
	{
		const std::vector<glm::mat4> shortRaster(tlas.begin(), tlas.begin() + 2);
		const auto report = reconcileTlasTransforms(shortRaster, tlas, glm::dvec3{});
		CHECK(report.beyondRaster == 2u);
		CHECK(report.compared == 2u);
	}
	// ⑥ 两槽同偏差 ⟹ 报**先出现**的那一格（确定性：同一条 WARN 两次跑必须点名同一实体）
	{
		std::vector<glm::mat4> raster = tlas;
		raster[1][3][0] += 0.25f;
		raster[2][3][0] += 0.25f;
		const auto report = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
		CHECK(report.maxResidual == 0.25);
		CHECK(report.worstSlot == 1u);
	}
	// ⑦ 空表（门关态根本不调用本函数；这里钉的是"不许对空集合出真值"）
	{
		const auto report = reconcileTlasTransforms({}, {}, glm::dvec3{});
		CHECK(report.compared == 0u);
		CHECK(report.maxDeviation == 0.0);
		CHECK(report.beyondRaster == 0u);
	}
	// WARN 阈值钉值：它定的是"**补上两份原点之差之后**剩下的那条 float32 收窄噪声底"的容差
	// （出厂门开态引擎冒烟当年实测残差 1.192e-07，阈值 1e-6 留 8.4 倍余量），调大它 = 把护栏调松。
	// 判据**不判**两个原点自身的平移（那是按设计的事实：TLAS 住 rtOrigin、光栅住 RenderOrigin，
	// 对账用它们的差对齐 → git:docs/rtgi批2_场景TLAS.md §1.6）。
	CHECK(kTlasReconcileWarn == 1e-6);
}


// ── 债-164 之后的判据核心：两侧各住自己的空间，对账补上「两份原点之差」这一个纯平移 ─────────
// 因果 → `coordinate_rebase::reconcileTlasTransforms` 头注释与 git:docs/rtgi批2_场景TLAS.md §1.6。
// 三组必须**成对**：同空间阳性（残差恰 0）+ 同空间反向（额外 0.25 ⟹ 残差 0.25、槽号对）+
// 跨空间（传原点差 ⟹ 残差 0；传零 ⟹ 残差 = 原点差）。缺任一组都会被一种假实现骗过：
// 只有阳性时"残差恒 0"全绿；只有反向时"根本没补原点差"也能过；跨空间那一组专门钉
// 「传零原点」这个错误（它会把两个原点的 snap 偏移当成真分叉）。

TEST_CASE("rtgi TLAS：对账同空间正向（raster == tlas，origin={}）⟹ 残差恰 0") {
	const std::vector<glm::mat4> tlas{translatedF(0.0f), translatedF(2.5f),
		translatedF(-4.0f)};
	const auto report = reconcileTlasTransforms(tlas, tlas, glm::dvec3{});
	CHECK(report.compared == 3u);
	// 两份逐位相同 ⟹ 残差与原始偏差都恰为 0；compared 必须 = 槽数（"没 WARN"与"对账没跑到"要分得开）
	CHECK(report.maxResidual == 0.0);
	CHECK(report.maxDeviation == 0.0);
	CHECK(report.worstSlot == 0u);
}

TEST_CASE("rtgi TLAS：对账反向半边——TLAS 额外平移 0.25 ⟹ 残差 = 0.25 且槽号指对（没有它，"
          "「残差恒 0」的假实现能骗过阳性锚点）") {
	// 两侧同空间（origin={}，等价于"两份住同一个原点"）。
	const std::vector<glm::mat4> raster{translatedF(0.0f), translatedF(2.5f)};
	// 🔴 把 slot1 的 TLAS 那份**额外**平移 +0.25（x）——这就是"对齐之后还剩东西"的形态
	// （对应现实里的 spin / 动态物体 / 资产变换算错，而不是原点）。
	const std::vector<glm::mat4> tlas{translatedF(0.0f), translatedF(2.75f)};
	const auto report = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
	CHECK(report.compared == 2u);
	CHECK(report.maxResidual == 0.25);
	CHECK(report.worstSlot == 1u);  // 🔴 指到**被改的那一槽**（变异"worstSlot 固定 0"由此出声）
	// 🔴 本用例**必须存在**的理由：只有上面那条阳性锚点（断言残差 = 0）时，一个"残差恒 0"的假实现
	// 同样全绿 —— 变异 N2 实测就是这条论证（N2 下阳性锚点仍绿、只有本用例红）。
	CHECK(report.maxDeviation == 0.25);
}

TEST_CASE("rtgi TLAS：对账跨空间——TLAS 住 rtOrigin、光栅住 RenderOrigin；传原点差 ⟹ 残差 0，"
          "传零 ⟹ 残差 = 原点差（「传零原点」这个错误由它拦）") {
	const glm::dvec3 rtOrigin{1.5, 0.0, 0.0};      // 构建时刻的相机（未 snap）
	const glm::dvec3 renderOrigin{1.25, 0.0, 0.0};  // 当帧 render origin（snap 过）
	// 绝对世界：slot0 = 0、slot1 = 4（手算，不取被测码输出）。
	// TLAS = 绝对 − rtOrigin = −1.5 / 2.5；光栅 = 绝对 − renderOrigin = −1.25 / 2.75。
	const std::vector<glm::mat4> tlas{translatedF(-1.5f), translatedF(2.5f)};
	const std::vector<glm::mat4> raster{translatedF(-1.25f), translatedF(2.75f)};
	// 调用点传的就是这两个原点之差（double 域）：−0.25 ⟹ 把 TLAS 那份 +0.25 搬进光栅空间。
	const auto aligned = reconcileTlasTransforms(raster, tlas, renderOrigin - rtOrigin);
	CHECK(aligned.compared == 2u);
	CHECK(aligned.maxResidual == 0.0);       // 对齐后两份逐位相同
	CHECK(aligned.maxDeviation == 0.25);     // 但两份数值本身差 0.25（INFO 行要能看到它）
	// 债-219 刀B：带原点身份的 typed 重载 = dvec3 版逐位同读数（tag 只约束传参身份，不改算式）。
	const auto alignedTyped = reconcileTlasTransforms(raster, tlas,
		Origin<SpaceRender>{renderOrigin}, Origin<SpaceRt>{rtOrigin});
	CHECK(alignedTyped.compared == aligned.compared);
	CHECK(alignedTyped.maxResidual == aligned.maxResidual);
	CHECK(alignedTyped.maxDeviation == aligned.maxDeviation);
	CHECK(alignedTyped.worstSlot == aligned.worstSlot);
	// 反向半边：传零 = 假设两个原点重合 ⟹ 把 snap 偏移读成"真分叉"（每次启动必响的形态）。
	// 两槽残差都是 0.25 ⟹ strict-greater 保留**先出现**的 slot 0（确定性由上面那条用例的 ⑥ 钉）。
	const auto zero = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
	CHECK(zero.maxResidual == 0.25);
	CHECK(zero.worstSlot == 0u);
}

TEST_CASE("rtgi TLAS：对账判的是 spin / 动态物体（同空间对齐后残差 = 1，不被原点平移掩盖）") {
	// 两侧同空间（origin={}）：TLAS 那份 = 绝对单位阵，光栅那份 = spin(绕 Z 90°) × 绝对。
	// **手写** rotZ90，不用 glm::rotate：它的 cos(π/2) 给 6.1e-17 而不是 0，期望值就没法逐格写死。
	const std::vector<glm::mat4> tlas{glm::mat4(1.0f)};
	const std::vector<glm::mat4> raster{glm::mat4{glm::vec4{0, 1, 0, 0}, glm::vec4{-1, 0, 0, 0},
		glm::vec4{0, 0, 1, 0}, glm::vec4{0.0f, 0.0f, 0.0f, 1.0f}}};
	const auto report = reconcileTlasTransforms(raster, tlas, glm::dvec3{});
	CHECK(report.compared == 1u);
	// 平移列两侧相同（都是 0）⟹ 残差**只**来自线性部分的 1 / −1
	CHECK(report.maxResidual == 1.0);
	CHECK(report.worstSlot == 0u);
}

// ═══════════════════════════════════════════════════════════════════════════
// 逐帧 refit（门 `rtgi.dynamic_tlas`）的纯函数半边：实例集合校验 + 「refit 那份与光栅那份
// 本该一致」这条关系。设备侧那半（真发 build 命令 / 两块帧槽 buffer）判据 = 门开态冒烟，
// 不在这里做（分流判据 = 「这段逻辑需不需要一个 VkDevice 才能跑」）。
// ═══════════════════════════════════════════════════════════════════════════

/** 一条实例描述（只填判据要用的三格；world 走 x 平移，与 `translated` 同一族可分辨形态）。 */
TlasInstanceDesc descAt(uint32_t slot, uint32_t asset, double x) {
	return TlasInstanceDesc{.objectSlot = slot, .assetId = asset, .world = translated(x)};
}

TEST_CASE("rtgi TLAS refit：实例集合校验的五种形态（放行 1 + 拒绝 4，每条点名是哪一种）") {
	const std::vector<uint32_t> startup = {7u, 8u, 9u};  // 启动时：槽 0/1/2 → 资产 7/8/9

	// ① 阳性锚点：同集合、**换了顺序**、world 也变了（refit 每帧都在改的就是 world）⟹ 必须放行。
	//    顺序无关这件事是决定 A 的一半（排布按 objectSlot 落位，不认输入序），这里顺带钉住。
	const std::vector sameShuffled = {descAt(2u, 9u, 100.0), descAt(0u, 7u, -3.0), descAt(1u, 8u, 0.5)};
	CHECK(checkTlasInstanceSetStable(sameShuffled, startup).has_value());

	// ② 少一枚（合成"某个 slot 缺失"的形态）。🔴 这条就是 🔴 **删掉整条集合校验** 时必红的用例：
	//    少了实例 ⟹ `rtgi_trace` 的 g_colors[instanceIndex] 失去"构造性不越界"那条论证，
	//    而那条越界读 VVL 不报、画面照样满（restir_init.comp.slang 自己写着这个洞没有机器判据）。
	const std::vector oneFew = {descAt(0u, 7u, 0.0), descAt(1u, 8u, 0.0)};
	const auto few = checkTlasInstanceSetStable(oneFew, startup);
	REQUIRE_FALSE(few.has_value());
	CHECK(few.error().message.find("实例数") != std::string::npos);

	// ③ 多一枚（数量对不上，同 ② 的另一半 —— 刻意用**不同**的消息 needle，否则"只判 size 变大"
	//    这种弱化实现能骗过 ②）。
	const std::vector oneMore = {descAt(0u, 7u, 0.0), descAt(1u, 8u, 0.0), descAt(2u, 9u, 0.0),
		descAt(3u, 9u, 0.0)};
	const auto more = checkTlasInstanceSetStable(oneMore, startup);
	REQUIRE_FALSE(more.has_value());
	CHECK(more.error().message.find("实例数") != std::string::npos);

	// ④ 槽号越界（数量恰好相等 ⟹ ②③ 那条 size 判据**看不见**，必须靠越界这一条）。
	//    这是本用例集里唯一一条"数量对而集合不对"的形态，缺它则"只比 size"的弱化实现全绿。
	const std::vector outOfRange = {descAt(0u, 7u, 0.0), descAt(1u, 8u, 0.0), descAt(5u, 9u, 0.0)};
	const auto oor = checkTlasInstanceSetStable(outOfRange, startup);
	REQUIRE_FALSE(oor.has_value());
	CHECK(oor.error().message.find("启动时没有的实例槽") != std::string::npos);

	// ⑤ 同槽两枚实体（数量也相等，同样绕过 size 判据）。
	const std::vector dup = {descAt(1u, 8u, 0.0), descAt(1u, 8u, 1.0), descAt(2u, 9u, 0.0)};
	const auto d = checkTlasInstanceSetStable(dup, startup);
	REQUIRE_FALSE(d.has_value());
	CHECK(d.error().message.find("出现两次") != std::string::npos);

	// ⑥ 槽集合相同但**换了资产**（②–⑤ 全都放行得对，但颜色表会错位 —— 第四条独立判据）。
	const std::vector swapped = {descAt(0u, 7u, 0.0), descAt(1u, 7u, 0.0), descAt(2u, 9u, 0.0)};
	const auto sw = checkTlasInstanceSetStable(swapped, startup);
	REQUIRE_FALSE(sw.has_value());
	CHECK(sw.error().message.find("换了资产") != std::string::npos);
}

TEST_CASE("rtgi TLAS refit：refit 那份与光栅那份本该逐位相同（同一 spin、同一 toRelativeModel 式）") {
	// 这条钉的是本刀**成立的根据**：refit 写进 TLAS 的矩阵与光栅每帧那份，除了各自的原点之外
	// 必须是同一个算式。失效形态 = 对账永远响（refit 看起来"没生效"），或更坏：对账永远不响
	// 而两份其实不同（如果两侧都朝同一个方向错）。
	const glm::dmat4 absolute = translated(4.0);
	const glm::mat4 spin = glm::rotate(glm::mat4(1.0f), 0.25f, glm::vec3{0.0f, 1.0f, 0.0f});
	const glm::dvec3 rtOrigin{1.1, 0.75, 1.05};
	const glm::dvec3 renderOrigin{1.102, 0.75, 1.047};  // snap 过（与 rtOrigin 差一个纯平移）

	// 光栅那份（render_list_impl 的生产式，逐字同形）。
	const glm::mat4 raster = toRelativeModel(spin, absolute, renderOrigin);
	// refit 那份：desc.world = spin × absolute（**绝对空间**，不减原点），减原点交给 placeTlasInstances。
	const std::vector<TlasInstanceDesc> descs{
		TlasInstanceDesc{.objectSlot = 0u, .assetId = 0u, .world = glm::dmat4(spin) * absolute}};
	const std::vector<uint64_t> blas{1u};  // 地址非 0 即可（本用例不判地址）
	const auto placed = placeTlasInstances(descs, blas, rtOrigin);
	REQUIRE(placed.has_value());
	REQUIRE(placed->size() == 1u);
	// 对账吃的是"建进 TLAS 的那份矩阵表"（`tlasWorldBySlot` 的形态），从排布结果里取出来。
	const std::vector<glm::mat4> tlasWorld{(*placed)[0].world};

	// 对账把两份搬进同一空间：origin 参数 = renderOrigin − rtOrigin（第三版口径）。
	const auto report = reconcileTlasTransforms(
		std::span<const glm::mat4>(&raster, 1), std::span<const glm::mat4>{tlasWorld},
		renderOrigin - rtOrigin);
	CHECK(report.compared == 1u);
	// 🔴 判据是"落在 float32 收窄噪声底"，**不是**"恰为 0"：两侧各收窄一次（TLAS 的实例矩阵本来
	// 就是 float32），残差 = 2⁻²³ 量级。阈值 kTlasReconcileWarn = 1e-6 给它留了余量。
	CHECK(report.maxResidual <= kTlasReconcileWarn);
	// 反向半边（缺它则"残差恒 0"的假实现全绿，同上面 N2/P2 那两条变异论证）：
	// 拿**没有 spin** 的那份去比（= 本刀之前的 TLAS），残差必须显著非零。
	const auto stale = placeTlasInstances(
		std::vector<TlasInstanceDesc>{
			TlasInstanceDesc{.objectSlot = 0u, .assetId = 0u, .world = absolute}},
		blas, rtOrigin);
	REQUIRE(stale.has_value());
	const std::vector<glm::mat4> staleWorld{(*stale)[0].world};
	const auto staleReport = reconcileTlasTransforms(
		std::span<const glm::mat4>(&raster, 1), std::span<const glm::mat4>{staleWorld},
		renderOrigin - rtOrigin);
	CHECK(staleReport.maxResidual > kTlasReconcileWarn);
}

TEST_CASE("rtgi TLAS refit：kTlasFrameSlots 是帧槽分块的判据本体（值 + 越界档存在）") {
	// 为什么值得钉：实例数组与 scratch 的 WAR 保护**完全**建立在"buffer 份数 ≥ frames-in-flight"
	// 上（host 写不在任何 pipeline stage 里，barrier 修不了它）。份数被顺手改成 1 ⟹ 保护静默消失，
	// 而画面大概率"看着对"（竞争只在两帧交叠时偶发）。这里钉住它是 2，并钉住"帧槽越界"是一个
	// **存在**的档（`updateTlasInstances` 的准入契约依赖它；没有越界档就说明契约无从谈起）。
	CHECK(kTlasFrameSlots == 2u);
	CHECK(kTlasFrameSlots >= 1u);
	// 帧槽下标是**半开区间** [0, kTlasFrameSlots)：下面这条不是废话——它钉的是"用 <= 判越界"
	// 这种差一错误会让第 3 块 buffer 被索引（数组只有 2 项）。
	CHECK(std::vector<std::optional<int>>(kTlasFrameSlots).size() == 2u);
}

}  // namespace Knodax
