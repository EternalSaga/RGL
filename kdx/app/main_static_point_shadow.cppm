module;

// 入口模块 main 的分区实现单元（module main:static_point_shadow;）——**静态点光八面体阴影
// 图集启动期烘焙的装配层接线**（docs/raster_di_plan.md 阶段 2 批 2B）。
//
// ## 为什么独立成一条缝（不是往 main_di / main_rtgi_boot 里塞）
// 本分区只回答「场景 registry + 资产表 + RT 装配表 → `StaticPointShadowBakeInput` 那一份
// 快照」（收集灯记录、对静态 mesh/transform 做 FNV-1a 64 指纹、取 TLAS 槽与 rtOrigin），
// GPU 烘焙/缓存/装槽本体在 kdxgfx 的 `static_point_shadow_bake`。失效形态 = 指纹漏字段
// （缓存错命中）/ 灯收集序与 Light::index 脱节（meta 下标错位）/ TLAS 槽取空；与
// main_di 的「节点体登记」、main_rtgi_boot 的「启动期时序驱动」不同轴。
// 拆的直接触发 = main_di 闭包 59/60（+1 即超新单元预算 60）、main_rtgi_boot 只需调用
// `:contract_rtgi` 里声明的入口（不新增 import）。
module main:static_point_shadow;
import kdxstd;
import kdxentt;
import kdxglm;
import kdxfmt;
import scene_context;  // Light / MeshRef / Transform
import vk_device;
import vk_resources;
import rt_assembly;
import rtgi_bake;
import asset_table;  // MeshAsset::geometryHash / triangleCount / vertexCount
import static_point_shadow_bake;
import vkerror;

namespace Knodax {

namespace {

/** FNV-1a 64 单字节步。 */
uint64_t fnvByte(uint64_t h, uint8_t b) {
	return (h ^ static_cast<uint64_t>(b)) * 0x100000001b3ull;
}

/** FNV-1a 小端 u32。 */
uint64_t fnvU32(uint64_t h, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		h = fnvByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
	return h;
}

/** FNV-1a 小端 u64（double 位模式同此）。 */
uint64_t fnvU64(uint64_t h, uint64_t v) {
	for (uint32_t i = 0; i < 8u; ++i)
		h = fnvByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
	return h;
}

/** 逐实例静态几何 + 变换指纹（排序后折叠，不依赖 view 迭代序）。 */
uint64_t staticGeometryHash(entt::registry& rg, const AssetTable& assets) {
	struct Row {
		uint32_t slot = 0;
		uint64_t geom = 0;
		uint32_t triangles = 0;
		uint32_t vertices = 0;
		glm::dmat4 absolute{1.0};
	};
	std::vector<Row> rows;
	rg.view<MeshRef, Transform>().each([&](const MeshRef& m, const Transform& t) {
		Row r;
		r.slot = m.objectSlot;
		if (m.asset < assets.meshSize()) {
			const MeshAsset& mesh = assets.get(m.asset);
			r.geom = mesh.geometryHash;
			r.triangles = mesh.triangleCount;
			r.vertices = mesh.vertexCount;
		}
		r.absolute = t.absolute;
		rows.push_back(r);
	});
	std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
		return a.slot < b.slot;
	});
	uint64_t h = 0xcbf29ce484222325ull;
	h = fnvU64(h, static_cast<uint64_t>(rows.size()));
	for (const Row& r : rows) {
		h = fnvU32(h, r.slot);
		h = fnvU64(h, r.geom);
		h = fnvU32(h, r.triangles);
		h = fnvU32(h, r.vertices);
		for (int c = 0; c < 4; ++c)
			for (int k = 0; k < 4; ++k)
				h = fnvU64(h, std::bit_cast<uint64_t>(r.absolute[c][k]));
	}
	return h;
}

/** 场景全部灯记录（按 Light::index 升序稳定排列）。 */
std::vector<Light> collectSceneLights(entt::registry& rg) {
	std::vector<Light> lights;
	rg.view<Light>().each([&](const Light& l) { lights.push_back(l); });
	std::sort(lights.begin(), lights.end(), [](const Light& a, const Light& b) {
		return a.index < b.index;
	});
	return lights;
}

}  // namespace

/**
 * 静态点光阴影图集启动期烘焙接线（声明契约见 main:contract_rtgi）。
 * @param vkDevice    设备层（烘焙提交 + 资源装配）
 * @param vkResources 资源层（binding 82/83/84 三槽）
 * @param rg          场景 registry（只读 Light / MeshRef / Transform）
 * @param rtAssembly  已 buildTlas 的装配表（rtOrigin / TLAS 空间）
 * @param rtgiBake    网格烘焙（TLAS 堆槽的唯一来源 = traceSlots()->tlas）
 * @param assets      资产表（MeshAsset::geometryHash / triangleCount / vertexCount）
 * @throws std::runtime_error TLAS 槽缺失或烘焙/装槽失败（启动期 fail-fast）
 */
void runStaticPointShadowStartupBake(DeviceContext& vkDevice, Resources& vkResources,
	entt::registry& rg, const RtAssembly& rtAssembly, const RtgiBake& rtgiBake,
	const AssetTable& assets) {
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"static_point_shadow: di.raster 落图但拿不到 TLAS 堆槽——射线追的是启动期烘焙"
			"持有的那枚 TLAS（RtgiBake::traceSlots()->tlas，与 rtgi_trace / RTAO / 点光阴影"
			"同一枚，不另建）；检查 buildSceneTlas / RtgiBake::run 的启动日志");
	const std::vector<Light> lights = collectSceneLights(rg);
	const StaticPointShadowBakeInput input{
		.tlasSlot = slots->tlas,
		.origin = rtAssembly.rtOrigin(),
		.lights = lights,
		.staticGeomHash = staticGeometryHash(rg, assets),
	};
	if (auto ran = runStaticPointShadowBake(vkDevice, vkResources, input); !ran)
		throw std::runtime_error(fmt::format("static_point_shadow: 烘焙/装槽失败：{}",
			ran.error().describe()));
}

}  // namespace Knodax
