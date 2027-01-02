module;
/**
 * procedural_geometry —— 程序化几何生成器（盒 / UV 球），**纯 CPU、零设备、确定性**。
 *
 * ## 为什么存在，以及它为什么是 RTGI 的第一块砖
 *
 * `docs/rtgi_plan.md` §9 量出真实资产（bistro）在光追侧有四条前置没解，其中两条与"几何本身
 * 能不能被光线正确解释"直接相关：**索引形态**（L0 是每簇 8bit 局部索引，BLAS 要全局索引）与
 * **UV 手性**（82% 三角形是镜像的）。这两条在扫描资产上只能慢慢修，而 GI 的判据等不了
 * ⟹ §8.2 定的路线是**先用程序化场景把判据立起来**。本模块就是那份场景的几何来源。
 *
 * 🔴 **本模块的存在理由不是"再造一个网格生成器"**，而是它保证三件光追依赖、而现有资产不保证的
 * 性质，且每件都有闭式判据（`tests/test_procedural_geometry.cppm`）：
 *
 *   ① **绕序朝外**（法向 = 几何叉积方向 = 离开包围中心的方向）。反例当年就在本仓：内建 cube
 *      的索引绕序是**朝内**的（实测 `dot(cross(B−A, C−A), 重心) ≡ −0.5`，叉积指向中心；该模块
 *      已删除，朝内夹具留在 `tests/test_procedural_geometry.cppm` 里），光栅侧因为 opaque 段
 *      `cullMode = eNone` 才无害。光追侧**没有这个豁免**：开
 *      `VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES` 后，那个 cube 从外面看全是背面 ⟹ 直接消失；
 *      不开剔除则几何法向朝内 ⟹ GI 用错半球着色。两种都坏，而且坏得"画面看着还行"。
 *   ② **全局 UINT32 索引**（索引直接落到本网格顶点数组下标），BLAS 可以直接吃，不需要 remap。
 *   ③ **UV 手性一致且已知**（逐三角形 UV Jacobian 同号），命中着色不必处理两种约定。
 *
 * ## 输出形态：分离的属性数组，不是 GPU 布局
 *
 * 刻意**不**产出 `ModelVertex`（48B 交错）或 `Vertex`（24B）——那是上传期的事。理由：
 * 上面三条判据全部只依赖"位置 + 索引"这类语义，混进交错布局后判据要跟着算字节偏移，
 * 而字节偏移本身是另一件会错的东西（本项目 §2 哲学点名的形态）。布局拼装留给消费方一步之遥。
 *
 * ## 确定性
 *
 * 同参数两次调用**逐字节相同**（判据钉住）。这条不是洁癖：§8 的确定性三条要求"chunk 内容 =
 * (场景, 参数, 序号) 的纯函数"，而烘焙的逐位回归基线一旦建立在非确定的几何上就永远修不好。
 * 实现上意味着：不用任何随机数、不依赖容器遍历序、三角化顺序由参数唯一决定。
 */
export module procedural_geometry;

import kdxstd;

namespace Knodax {

/**
 * 一个程序化生成的三角网格（分离属性数组 / 全局索引）。
 *
 * 四个数组的**长度关系是契约**（`V` = `vertexCount()`）：`positions.size() == normals.size() == 3V`
 * （法向与位置**逐顶点一一对应、都是三分量**，所以两者长度相等——不相等），`uvs.size() == 2V`
 * （UV 才是两分量），`indices.size() == 3 × triangleCount()`，且每个索引 `< V`。
 * 自洽由构造期保证，判据在测试里逐条钉（不靠注释）。
 */
export struct ProceduralMesh {
	/** 顶点位置，xyz 连续（每顶点 3 个 float）。 */
	std::vector<float> positions;
	/** 顶点法向，xyz 连续，与 `positions` 同序、同顶点数。 */
	std::vector<float> normals;
	/** 顶点 UV，uv 连续（每顶点 2 个 float），与 `positions` 同序。 */
	std::vector<float> uvs;
	/** 🔴 **全局**索引：直接索引到上面的顶点数组（BLAS 可直吃，不需要 remap 表）。 */
	std::vector<uint32_t> indices;

	/** 顶点数（= `positions.size() / 3`）。 */
	[[nodiscard]] size_t vertexCount() const { return positions.size() / 3u; }
	/** 三角形数（= `indices.size() / 3`）。 */
	[[nodiscard]] size_t triangleCount() const { return indices.size() / 3u; }
};

/**
 * 生成一个轴对齐盒（**朝外**绕序，逐面独立顶点 ⟹ 硬边法向）。
 *
 * 顶点数 24（6 面 × 4）、三角形数 12。与当年内建 cube 的区别是刻意的：那份是历史资产、
 * 绕序朝内且改它会动光栅结果与截图基线（属独立决策）；那份已删除，本函数的**新写的、绕序朝外**
 * 数据由 `makeBox` 自己负责，别拿朝内夹具替换它。
 *
 * @param hx,hy,hz 三个半轴长（盒的完整尺寸 = 2× 各半轴）；须 > 0
 * @return 盒网格；退化输入（任一半轴 ≤ 0）返回**空网格**（不抛——判据要能区分"空"与"错"，
 *         而抛异常会让调用方没法在启动期给出可归因的消息）
 */
export [[nodiscard]] ProceduralMesh makeBox(float hx, float hy, float hz);

/**
 * 生成一个 UV 球（**朝外**绕序，法向 = 单位化位置，极点共享顶点）。
 *
 * 拓扑（判据按此闭式核对，改拓扑必须同步改判据）：`stacks` 条纬度带 × `slices` 条经度段。
 * 极点各 1 个顶点（不重复），中间 `stacks - 1` 圈纬度环每圈 **`slices + 1`** 个顶点
 * ⟹ 顶点数 = `2 + (stacks - 1) * (slices + 1)`；极点带是三角形（`slices` 个）、中间带是四边形
 * 拆两个三角形 ⟹ 三角形数 = `2 * slices + (stacks - 2) * slices * 2`。
 *
 * 🔴 **那个 `+1` 是接缝的复制列，它同时背着两条互相拉扯的要求**（两条都有判据，缺一不可）：
 *   - **UV 必须单调不回绕**：若只用 `slices` 个顶点、末列靠 `j % slices` 回绕，最后一列四边形
 *     在 UV 里会从 u = 1/slices **跳回** u = 1 而不是继续走到 0 ⟹ 该列 UV 有向面积**翻号**。
 *     实测（10×16 的球）288 个三角形里 18 个手性相反。判据 = ③。
 *   - **位置必须逐位相同**：复制出来的末列顶点若按 φ = 2π **重算**位置，float 的
 *     `sin(2π) ≈ −8.7e-8 ≠ 0` ⟹ 接缝两侧顶点差 1e-7，光栅看不出来，而光追里射线打在缝上
 *     两侧都不命中 ⟹ **一条裂缝，GI 沿接缝漏光**。判据 = ④d（逐位比较，不是近似）。
 *   ⟹ 实现只能"位置取模、UV 不取模"，两者**故意不同源**。改这一行时别把它们统一掉。
 *
 * ⚠ 极点用**单一顶点** + UV 收敛到 u = 0.5。实测极点三角形**并不** UV 退化（10×16 的球退化数
 *   为 0 / 288：顶点在 u = 0.5 收敛，但相邻两枚经度顶点的 v 不同，Jacobian 非零）⟹ 手性判据
 *   不需要排除极点带。判据里那段"退化则跳过"的分支保留，但它的存在**不是**前提：退化数会作为
 *   MESSAGE 打出来，真退化时数字会说话，而不是让手性判据静默放行。
 *
 * @param radius 半径，须 > 0
 * @param stacks 纬度带数，须 ≥ 2（= 1 时上下极点重合，退化）
 * @param slices 经度段数，须 ≥ 3（< 3 构不成封闭球）
 * @return 球网格；非法输入返回**空网格**（理由同 makeBox）
 */
export [[nodiscard]] ProceduralMesh makeUVSphere(float radius, uint32_t stacks, uint32_t slices);

}  // namespace Knodax
