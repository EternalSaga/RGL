module;
#include <glm/glm.hpp>
export module coordinate_space;

/**
 * coordinate_space —— 坐标**原点身份**的 phantom tag（kdxbase，纯类型零设备）。
 *
 * ## 为什么按「原点身份」打 tag，而不是「绝对 / 相对」
 * 「绝对 / 相对」只有两档，表达不了「相对**哪一个**原点」；而传错原点恰恰发生在两个都叫
 * 「相对」的空间之间（`RenderOrigin` vs `RtgiTlasSnapshot::origin` 只差一个 snap 偏移，
 * 债-164 / 债-187 都栽在这条缝上）。所以 tag 记的是**原点是谁**：
 * `SpaceAbs`（绝对层）/ `SpaceRender`（减 `RenderOrigin::position`）/ `SpaceRt`（减
 * `RtgiGridTuning::rtOrigin`）/ `SpacePrev`（上一帧的渲染空间）/ `SpaceWet`（湿面锚空间）。
 * 同一个原点身份由同一个消费者声明，新消费者 = 新增 tag，不改别人的签名
 * （docs/相对坐标地基_plan.md §2.1「原点是参数不是全局单例」在类型上的对应）。
 *
 * ## 泛型 `Origin<Tag>`，不是每个空间手写一个 newtype
 * 每加一个空间就抄一份 struct = 同一套「构造 / 比较 / 取值」长 N 遍，而它们的语义完全一样，
 * 唯一区别是那枚 tag。泛型让「跨空间不可转换」这一条规则只写一次、对所有 tag 同时成立
 * （判据 = tests/test_coordinate_rebase.cppm 的 static_assert 组）。
 *
 * ## 只标跨模块接缝，不标每个局部量
 * tag 打在**消费者携带的原点**与跨模块函数边界上（ctx 字段、`toRelative` 族、`fill*Params`、
 * `reconcileTlasTransforms` 这类接缝）。函数内部的局部量照常是 `glm::dvec3`：给每个中间
 * 变量都套一层只会把真正的接缝淹掉，而 phantom tag 的全部价值就在「接缝处传错编不过」。
 *
 * ## 局部算术：拆 `.value` 照常算
 * `Origin<Tag>` **不带任何算术运算符**（也不带到 `glm::dvec3` 的隐式转换）：要加减乘除就写
 * `origin.value`，在普通向量上算。这是刻意的——每个算术都暗含一次空间假设，让它在接缝处
 * 显式拆开，比给 `Origin` 补一整套「看起来还能算」的运算符安全。
 * 唯一的例外是 `operator==`（同 tag、以及与 `glm::dvec3` 双向）：断言要能直接读。
 *
 * ## 为什么允许从原始 `glm::dvec3` 隐式构造（迁移期接缝）
 * 本刀是**纯类型迁移**：既有测试与调用点大量按 `glm::dvec3` 写字面量/算结果，再在函数签名
 * 处包成某个身份。允许隐式构造 ⟹ 这些调用点不用全改，而「传反 tag」仍然编不过（反方向没有
 * 任何转换路径）。⚠ 代价要如实记：`Origin<Tag>` 可以从任何 dvec3 静默成立，所以它拦的是
 * **Origin 与 Origin 之间**的混用，不是「裸 dvec3 混进接缝」——后者要等 lint / 全套
 * `Point<Tag>` / `Mat<Tag>` 那几刀。
 *
 * ## 本刀只做 `Origin<Tag>`
 * `Point<Tag>` / `Mat<Tag>` / newtype 全套 / lint 是后续刀。方向量（forward / up / 灯
 * direction）**永不打 tag**：平移不变，减原点就是改坏它（见 toRelative 点版注释）。
 */

namespace Knodax {

/** 绝对层原点身份（未减任何原点；`Transform::absolute` / 场景包围球所在的那层）。 */
export struct SpaceAbs {};

/** 渲染原点空间（减 `RenderOrigin::position`，projectionSystem 每帧 snap 出的那个）。 */
export struct SpaceRender {};

/** RT 原点空间（减 `RtgiGridTuning::rtOrigin` / `RtAssembly::rtOrigin()`，构建时刻未 snap 的相机）。 */
export struct SpaceRt {};

/** 上一帧的渲染原点空间（`TaaState::prevOrigin`；跨帧簿记专用）。 */
export struct SpacePrev {};

/** 湿面图案的锚空间（`WetAnchor::position`；图案自变量 = 世界 − 锚）。 */
export struct SpaceWet {};

// doc 检查的「可跳过 template 引入行」只认行首 `template`，而 `export template` 同一行写法
// 会漏判（先例 = pass_vocabulary.cppm / main.cppm 同款注释）⟹ 模板一律包进 export 块。
export {

/**
 * 带原点身份的平移量（phantom tag，零运行期开销：`Tag` 不占存储）。
 *
 * 同 tag 之间可拷贝/比较；**跨 tag 没有任何转换路径**（没有转换构造、没有转换赋值、
 * 也没有到 `glm::dvec3` 的转换）⟹ 把 `Origin<SpaceRt>` 传给要 `Origin<SpaceRender>` 的接缝
 * 是编译错误，而不是一次静默的错位。接缝处要拆 tag 就用 `.value` 并写清为什么。
 *
 * `operator==` 提供三种形态（同 tag、`Origin == dvec3`、`dvec3 == Origin`）只为断言可读；
 * 它**不**意味着可以拿 `Origin` 当向量参与算术。
 *
 * @tparam Tag 原点身份（SpaceAbs / SpaceRender / SpaceRt / SpacePrev / SpaceWet）
 */
template <typename Tag>
struct Origin {
	glm::dvec3 value{0.0};  ///< 绝对层平移（double）；拆 tag 的唯一出口

	/** 默认构造 = 零原点（门关画像，与改前 `glm::dvec3{}` 逐位相同）。 */
	Origin() = default;
	/**
	 * 从原始平移构造（**非 explicit**，迁移期接缝；理由见文件头）。
	 * @param v 绝对层平移
	 */
	Origin(const glm::dvec3& v) : value(v) {}
	/**
	 * 从原始平移赋值（同上，非 explicit 的一部分）。
	 * @param v 绝对层平移
	 * @return 自身
	 */
	Origin& operator=(const glm::dvec3& v) {
		value = v;
		return *this;
	}

	/** 同 tag 逐分量比较（glm 的 == 对浮点是逐分量精确比较）。 */
	bool operator==(const Origin& b) const { return value == b.value; }
	/** 与裸 dvec3 比较（断言可读用；不构成转换路径）。 */
	bool operator==(const glm::dvec3& b) const { return value == b; }
};

/**
 * 与裸 dvec3 比较的反向形态（`dvec3 == Origin`）：`Origin` 一侧不能隐式转成 dvec3，
 * 所以这一半必须是自由函数；只有断言用它。
 * @param a 裸平移
 * @param b 带身份的原点
 * @return 逐分量相等
 */
template <typename Tag>
bool operator==(const glm::dvec3& a, const Origin<Tag>& b) {
	return a == b.value;
}

}  // export

}  // namespace Knodax
