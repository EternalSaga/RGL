module;
#include <glm/glm.hpp>  // ScreenRay 的 dvec3 形参需要名可见（camera 的 GMF include 不传递）
/**
 * mesh_doc_pick —— 编辑器侧的本地拾取（rlgame，纯 CPU，零设备、零 ECS）。
 *
 * ## 这条缝的判据
 * 拾取是**编辑器本地**的事：doc 就在编辑器内存里，点一下是纯函数求交，当场返回，不需要
 * 引擎开 pass、回读 id、再回传（那是 QA 的 GPU 点选，属另一条路）。本模块只答"这条射线
 * 先打到哪一格"，射线从哪来（相机/像素）由调用方用 `camera::screenRay` 换算。
 *
 * ## 几何口径 = apply 侧的口径
 * 格子足迹固定 **1×1**（`mesh_doc_apply` 的 `scale(1,h,1)`），中心 = `origin + (index+0.5)*spacing`，
 * y ∈ [0, height]；高度 0 = 空格，不参与求交（apply 把它挪到 y=-50，物理上也不在那里）。
 * `spacing` 只决定格子中心间距，**不放大足迹**——若这里有第二套口径，点到柱子和看到的
 * 柱子就会错位。
 *
 * ## 命中取最近
 * 射线参数 t 最小者胜（起点在盒内时 t=0）。不做任何"选中优先级"（层/材质/不可见标记都
 * 属于后续的编辑器规则，不是几何求交的事）。
 *
 * 判据 = tests/test_mesh_doc_pick.cppm（遮挡/穿空/擦边/背向/起点在盒内）。
 */
export module mesh_doc_pick;

import rlstd;
import mesh_doc;   // MeshDoc
import camera;    // ScreenRay（唯一换算产物；本模块不自己造相机）

namespace RGL {

/** 一次拾取命中：格子 id + 射线参数（越大越远；t=0 = 起点已在格内）。 */
export struct MeshDocHit {
	uint64_t cell = 0;  ///< row*width+col
	double t = 0.0;     ///< 沿单位方向的距离（米）
};

namespace {

/** 单格的轴对齐盒（足迹固定 1×1，y∈[0,h]）。 */
struct CellBox {
	double lo[3];  ///< x/y/z 下界
	double hi[3];  ///< x/y/z 上界
};

/** 第 id 格的盒；高度 0（空格）= nullopt（不参与求交）。 */
std::optional<CellBox> cellBox(const MeshDoc& doc, uint64_t id) {
	const double height = static_cast<double>(doc.heights[static_cast<size_t>(id)]);
	if (height <= 0.0)
		return std::nullopt;
	constexpr double kHalfFootprint = 0.5;  // 与 mesh_doc_apply 的 scale(1,h,1) 同源
	const double col = static_cast<double>(id % doc.width);
	const double row = static_cast<double>(id / doc.width);
	const double centerX = doc.originX + (col + 0.5) * doc.spacing;
	const double centerZ = doc.originZ + (row + 0.5) * doc.spacing;
	return CellBox{
		.lo = {centerX - kHalfFootprint, 0.0, centerZ - kHalfFootprint},
		.hi = {centerX + kHalfFootprint, height, centerZ + kHalfFootprint}};
}

/**
 * 射线 vs 轴对齐盒（slab 法）。
 *
 * 平行轴（|d| < 1e-12）不取除数，改为要求起点落在该轴区间内——与 0 除数得到 ±inf 的写法
 * 等价，但不产生 inf·0 = NaN。
 * @param ray 单位方向射线
 * @param box 轴对齐盒
 * @return 进入距离（起点在盒内 = 0）；无交（含射线背向）= nullopt
 */
std::optional<double> intersectBox(const ScreenRay& ray, const CellBox& box) {
	constexpr double kParallelEpsilon = 1e-12;
	const double origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
	const double dir[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
	double tEnter = 0.0;
	double tExit = 1e300;
	for (int axis = 0; axis < 3; ++axis) {
		if (std::abs(dir[axis]) < kParallelEpsilon) {
			if (origin[axis] < box.lo[axis] || origin[axis] > box.hi[axis])
				return std::nullopt;
			continue;
		}
		double t0 = (box.lo[axis] - origin[axis]) / dir[axis];
		double t1 = (box.hi[axis] - origin[axis]) / dir[axis];
		if (t0 > t1) {
			const double tmp = t0;
			t0 = t1;
			t1 = tmp;
		}
		if (t0 > tEnter)
			tEnter = t0;
		if (t1 < tExit)
			tExit = t1;
		if (tEnter > tExit)
			return std::nullopt;
	}
	return tEnter;
}

}  // namespace

/**
 * 射线 vs doc 全部格子，返回最近命中。
 * @param doc 合法 doc（heights 尺寸 = width*height）
 * @param ray 单位方向的世界射线（起点绝对层 double）
 * @return 最近命中的格子；一个都没打到 = nullopt
 */
export [[nodiscard]] std::optional<MeshDocHit> pickMeshDoc(
	const MeshDoc& doc, const ScreenRay& ray) {
	const uint64_t cells = static_cast<uint64_t>(doc.width) * doc.height;
	std::optional<MeshDocHit> best;
	for (uint64_t id = 0; id < cells; ++id) {
		const auto box = cellBox(doc, id);
		if (!box)
			continue;
		const auto t = intersectBox(ray, *box);
		if (!t)
			continue;
		if (!best || *t < best->t)
			best = MeshDocHit{.cell = id, .t = *t};
	}
	return best;
}

}  // namespace RGL