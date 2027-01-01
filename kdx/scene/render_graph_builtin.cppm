module;
module render_graph:builtin;
import kdxfmt;

import render_graph;
import scene_data;  // kActiveShadowCascades / kShadowMapSize（阴影切分级数与图集预算）
import scene_context;  // shadowPassName / shadowDrawSource（阴影 pass 名与段名的单一来源）
import kdxstd;
import kdxvk;
import vkerror;

namespace Knodax {

// 内建图描述 + 编译期自检（2026-09-11 Phase 8 批次 ①自 render_graph_impl 拆出：
// impl 文件超 500 行阈值，内置图描述属"数据"、compileRenderGraph 属"算法"，
// 分单元各管一头）。本单元 = deferred 图声明 + renderGraphSelfCheck；算法与 usage
// 推导留 render_graph_impl。

namespace {

/** 附件引用速构（outputs/inputs 共用；clear 仅写角色有意义）。 */
RgPassAttachment writeAtt(std::string name, RgUsage usage, RgLoadOp load, RgStoreOp store,
	RgClearValue clear = {}) {
	return RgPassAttachment{.attachment = std::move(name), .usage = usage, .loadOp = load,
		.storeOp = store, .clear = clear};
}

/** tonemap pass 速构（Phase 8 ①：拓扑尾段——采 scene_hdr + ao 写 swapchain）。ao 输入对
 * 无 ao pass 的图（自定义图可不装配）无害：本速构只被内建 deferred 图使用，它有 ao pass。 */
RgPassDesc tonemapPass() {
	return RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
		.outputs = {writeAtt("swapchain", RgUsage::colorWrite, RgLoadOp::clear, RgStoreOp::store)},
		.inputs = {writeAtt(std::string{kSceneHdrName}, RgUsage::sampleRead, RgLoadOp::load,
				RgStoreOp::store),
			writeAtt(std::string{kAoName}, RgUsage::sampleRead, RgLoadOp::load,
				RgStoreOp::store)}};
}

/** ao pass 速构（Phase 11 批 11.4：采 depth 写 ao RT，置 tonemap 前）。 */
RgPassDesc aoPass() {
	return RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight, .state = "ao",
		.outputs = {writeAtt(std::string{kAoName}, RgUsage::colorWrite, RgLoadOp::clear,
			RgStoreOp::store, RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f})},
		.inputs = {writeAtt("depth", RgUsage::sampleRead, RgLoadOp::load, RgStoreOp::store)}};
}

}  // namespace

/** forward 图本体（defaultRenderGraphDesc / defaultRenderGraph，5-pass HDR 链）已删
 *  （2026-10-18 图变体收敛刀②.2，`git:docs/archive/图变体收敛_plan.md` §5：生产侧选路在刀②.1 已改成
 *  「文件有 attachments/passes = 自定义图，否则 = 内建 deferred」，forward 图自此不可达；
 *  forward-only frag 与 skybox 绘制机制同刀删除，原图声明见本文件的 2026-10-18 之前版本）。 */

/** offscreen 图变体已删（2026-10-18 刀①，`git:docs/archive/图变体收敛_plan.md` §2：零使用者）。
 *  blit pass 机制与 `RgAttachmentKind::offscreen` 固有能力**都不在本刀射程**——前者仍被
 *  本文件 selfCheck 的合成图与自定义 Lua 图消费，后者 pervasive（scene_hdr / ao / gbuffer_*）。 */

/** deferredRenderGraphDesc 定义（接口注释见 render_graph.cppm）。Phase 8 ①：light 输出改 scene_hdr + tonemap 上屏。 */
const RgGraphDesc& deferredRenderGraphDesc() {
	// Phase 7 D1 起的 deferred 图（Phase 8 ① +tonemap、批 11.4 +ao、2026-10-18 透明混合管线刀1
	// +transparent；段数由 selfCheckStructure 断言，别在这里抄）。geometry（drawMesh/opaque 段）
	// 渲入 4 G-buffer RT（显式格式）+ depth；light（drawLight）全屏采样 4 RT 渲入 scene_hdr；
	// transparent（drawMesh/transparent 段）在 scene_hdr 上前向 alpha 叠加；ao 采 depth 写 ao RT；
	// tonemap（drawLight）采 scene_hdr ACES 上屏 swapchain。storeOp：G-buffer 全 store
	//（light 读），帧首 clear；scene_hdr/swapchain 全屏覆盖 clear。present 由 presentTransition 派生。
	static const RgGraphDesc desc = [] {
		RgGraphDesc d{
			.attachments =
				{
					RgAttachmentDesc{.name = std::string{kSwapchainName}, .kind = RgAttachmentKind::swapchain},
					RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
					RgAttachmentDesc{.name = std::string{kSceneHdrName},
						.kind = RgAttachmentKind::offscreen,
						.format = std::string{kSceneHdrFormat}},
					RgAttachmentDesc{.name = std::string{kAoName},
						.kind = RgAttachmentKind::offscreen, .format = std::string{kAoFormat}},
				},
		};
		RgPassDesc geometry{.name = std::string{kGeometryPassName}, .state = "opaque", .drawSource = "opaque"};
		RgPassDesc light{.name = "light", .kind = RgPassKind::drawLight, .state = "light"};
		// 4 G-buffer 附件（名字/格式 = kGBufferAttachments 单一真相源，geometry 写序 =
		// light 读序 = light.frag binding 4-7）。GB 清黑（0）——默认 0.1 灰会让空像素
		// albedo=0.1 → deferred 背景发灰（帧内回读截图暴露的真实输出 bug，旧重渲路径
		// 自清 0 掩盖了它）
		for (const auto& gb : kGBufferAttachments) {
			d.attachments.push_back(RgAttachmentDesc{
				.name = std::string{gb.name}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{gb.format}});
			geometry.outputs.push_back(writeAtt(std::string{gb.name}, RgUsage::colorWrite,
				RgLoadOp::clear, RgStoreOp::store,
				RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f}));
			light.inputs.push_back(writeAtt(std::string{gb.name}, RgUsage::sampleRead,
				RgLoadOp::load, RgStoreOp::store));
		}
		geometry.outputs.push_back(writeAtt("depth", RgUsage::depthWrite, RgLoadOp::clear,
			RgStoreOp::store));
		// Phase 8 ①：light 不再直写 swapchain——渲入 scene_hdr（tonemap 上屏）
		light.outputs.push_back(writeAtt(std::string{kSceneHdrName}, RgUsage::colorWrite,
			RgLoadOp::clear, RgStoreOp::store));
		// 透明混合管线刀1（2026-10-18，git:docs/透明混合管线_plan.md §1-1）：BLEND 图元的前向叠加段。
		// 三段语义：① 色 = scene_hdr **load + store**（在已打光的不透明成片上按远→近逐层 alpha
		// 混合；clear 会把整张成片抹掉）；② depth = **load + store 借来只测不写**（写不写由
		// StateKit 的 transparentState.depthWrite=false 决定，这里的 depthWrite 角色只是
		// "把深度附件挂上渲染通道"的声明位，同 picking/highlight 先例）；③ drawSource 吃
		// FrameDrawList 的 [transparentStart, end) 段（renderListSystem 已按距离² 降序稳定排好）。
		// 🔴 **排在 ao 之前**不是审美：ao 把 depth 转成 ShaderReadOnly，透明段排在它之后就得
		// SRO→DSAO→SRO 走两趟无谓转换；排在之前是 DSAO→DSAO→SRO 一条链。
		// 阴影输入不用手写：buildShadowBasePasses 的 kShadowLitStates 本就含 "transparent"
		//（刀②.2 保留那条的理由今天才兑现）。
		RgPassDesc transparent{.name = "transparent", .state = "transparent",
			.drawSource = "transparent"};
		transparent.outputs = {
			writeAtt(std::string{kSceneHdrName}, RgUsage::colorWrite, RgLoadOp::load,
				RgStoreOp::store),
			writeAtt("depth", RgUsage::depthWrite, RgLoadOp::load, RgStoreOp::store)};
		// 🔴 2026-11-01：ao 提前到 light **之前**（原来在 transparent 之后）。理由 = AO 的
		// 物理施加点在光照里（AO 只剩 RTAO，乘 GI 间接漫反射），那需要在 light.frag /
		// transparent.frag 里就能采到 AO。AO 本身采 depth + gbuffer_normal，
		// 与 light/透明段无依赖。代价 = depth 布局多
		// 两趟（SRO→DSAO→SRO），换来的是「直接光不被 AO 压」。
		// light 声明 ao 的 sampleRead 输入（不随通道分支——图形态启动期定死，少声明 = 采样
		// 时布局未转换的 VVL 错误）。
		light.inputs.push_back(writeAtt(std::string{kAoName}, RgUsage::sampleRead,
			RgLoadOp::load, RgStoreOp::store));
		// 🔴 2026-11-06（AO 双通道重构）：透明段也声明 ao 的 sampleRead —— `transparent.frag`
		// 从这一刀起采 binding 46（rtao 档乘在 GI 项上）。SPV 声明了而图不声明这条读边 =
		// 编译器不为它生成 → SHADER_READ_ONLY 的布局转换，采到未转布局的图就是 VVL 报错；
		// 而今天 ssao 档下透明段**也**会执行那次 `Load`（只是乘 1.0）⟹ 这条边两档都需要，
		// 不随通道分支（同上面 light 那条纪律）。
		// ⚠ 排在 inputs **末尾**：`sampledColorName` 取「首个 sampleRead 色附件」，ao 也是色
		//   附件——排首位会让下游装饰把 AO 误认成场景色（taa plan 同条纪律）。本 pass
		//   今天没有别的 sampleRead 输入，这条既是首也是末；写在这里是为了将来加色输入时不踩。
		transparent.inputs = {
			writeAtt(std::string{kAoName}, RgUsage::sampleRead, RgLoadOp::load,
				RgStoreOp::store)};
		d.passes = {std::move(geometry), aoPass(), std::move(light), std::move(transparent),
			tonemapPass()};
		return d;
	}();
	return desc;
}

/**
 * buildShadowBasePasses 定义（契约见 render_graph.cppm 接口注释，含"当前段内零 draw、
 * 画面逐位不变"的诚实声明）。🔴 它是 base 图 finalize，不是特性编辑：没有 plan，也不进
 * compileFeatures。与已退场的链装饰器的关键差别：**不需要**按角色反查——阴影 pass 自为一体
 * （自带专属深度附件），既不读既有拓扑也不借既有附件，故任何图形态（deferred / 自定义图）
 * 都直接适用，前插即可；也正因它没有任何「图形态不支持」的失败分支，返回类型是 void
 * （债-129 S1c：原 `bool` 恒真、唯一生产调用点把返回值丢掉，留着会让 selfCheck 误以为
 * 自己在断一条真判据）。
 */
void buildShadowBasePasses(RgGraphDesc& desc, uint32_t mapSize) {
	const uint32_t cols = shadowAtlasColumns(kActiveShadowCascades);
	const uint32_t tile = shadowTileSize(cols);
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kShadowMapName},
		.kind = RgAttachmentKind::depthOffscreen,
		.format = std::string{kShadowMapFormat},
		// 图集整幅 = 列数×mapSize（列数跟**生效级数**走，见 shadowAtlasColumns）。独立分辨率，与窗口解耦。
		// 为何不固定 2×2：图集整幅决定每块的实际分辨率，固定 2×2 意味着只用 1 级时
		// 白占 3/4 画布、阴影分辨率从 2048² 降到 1024²。切到更多级时整幅变 → 新图/新槽在启动期重建
		// （ensureShadowMapSlot 已在烘管线条目之前用同一公式算出同一尺寸 → 命中缓存，不重建）。
		.extent = {mapSize, mapSize},
	});
	// 图首插入 N 个 pass（一级一个），各渲染图集里自己那一块子矩形。插图首（不是图末）：
	// ① 阴影深度不依赖相机深度，放最前 barrier 链最短；② 天然先于所有要读它的 pass。
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
		// 每级都 loadOp = clear：**动态渲染的 clear 只作用于本 pass 的 renderArea**
		// （= 自己的分块子矩形，见 RgPassDesc::viewport 注），分块互不重叠 → 清不到别级。
		// 若误按"clear 会洗掉整幅"只清级 0（2026-09-29 4 级首测即此坑），块 1..N 永不初始化
		// → 采到未定义深度（实测 ≈0 → 全判影，画面整幅加深 60% 像素）。清值 1.0 = 无遮挡。
		desc.passes.insert(desc.passes.begin() + static_cast<long>(c), RgPassDesc{
			.name = std::string{shadowPassName()} + (c == 0 ? "" : std::to_string(c)),
			.kind = RgPassKind::drawMesh,
			.state = "shadow",
			.drawSource = shadowDrawSource(c),
			.viewport = shadowTile(c, tile, cols),
			.outputs = {RgPassAttachment{.attachment = std::string{kShadowMapName},
				.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
		});
	}
	// 消费方声明：把阴影图作为 sampleRead 输入接到**光照 pass**。不接的话编译器不会为它生成
	// DSAO → ShaderReadOnly 的布局转换，采样端就会报 VVL。按 state 而不是按 pass 名：原 forward
	// 图的光照在 opaque/transparent 段（该图已随刀②.2 删除，词表条目保留），deferred 图的光照在
	// light pass（state="light"）——三个 state 名在任何图里都是语义角色（自定义图可在 opaque 段光照）。
	static constexpr std::array<std::string_view, 3> kShadowLitStates{"opaque", "transparent", "light"};
	for (auto& pass : desc.passes)
		if (std::ranges::any_of(kShadowLitStates, [&](std::string_view s) { return pass.state == s; }))
			pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kShadowMapName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
}

namespace {

/** selfCheck 用的阴影图边长（**刻意不硬绑生产值**：本组断言验的是"独立尺寸从声明透传到
 *  编译产物"这条通路，填任何非零值都能验出；生产值 = scene_data::kShadowMapSize，由
 *  main_impl 传给 buildShadowBasePasses）。 */
constexpr uint32_t kSelfCheckShadowSize = 1024u;

/**
 * selfCheck 的正例判据：样本本该编译通过，失败就记一条（`what` = 样本名）。
 *
 * 与 `selfCheckExpectErr` 一起住文件级（原先在 `selfCheckTopology` 与
 * `selfCheckDepthOnlyTopology` 里各有一份逐字相同的 lambda）：`failures` 由调用方传进来，
 * 样本归属仍留在各 selfCheck，收集口径只有一处。
 */
void selfCheckExpectOk(std::vector<std::string>& failures, const char* what,
	const RgGraphDesc& desc) {
	if (auto r = compileRenderGraph(desc); !r)
		failures.push_back(fmt::format("{}: unexpected failure: {}", what, r.error().describe()));
}

/** selfCheck 的反例判据：样本本该被拒，编译通过就记一条（口径同 `selfCheckExpectOk`）。 */
void selfCheckExpectErr(std::vector<std::string>& failures, const char* what,
	const RgGraphDesc& desc) {
	if (auto r = compileRenderGraph(desc); r)
		failures.push_back(fmt::format("{}: expected failure, compiled OK", what));
}

/**
 * selfCheck（Phase 11 批 11.2 基建）：**depth-only pass 拓扑**样本（与 selfCheckTopology
 * 分开是因为它连同 5 个样本把后者顶过了 120 代码行红线）。五条各锁一处"编译能过、
 * GPU 上错得隐蔽"的编译器不变式：
 *  ① 正例：depthOffscreen 附件 + 只写深度的 pass（无 colorWrite）——批 11.2 之前这条被
 *     precheckDrawPass 直接拒（B1 硬阻塞），列样本是防后人把"放宽"改回去；
 *  ②③ 两表分立：颜色附件不得拿深度格式、深度附件不得拿颜色格式（合成一张词表就是让
 *     这两条之一失效 → 颜色 view 指向深度图 = invalid usage，只有 VVL 抓得到）；
 *  ④ 独立 extent 只对图属 RT 开放（主深度图尺寸随 swapchain，声明独立尺寸 = 执行器
 *     不会遵守的意图）；
 *  ⑤ 放宽 colorWrite 的对偶校验：一个写附件都没有 = 空 pass，仍要拒。
 */
void selfCheckDepthOnlyTopology(std::vector<std::string>& failures) {
	auto expectOk = [&](const char* what, const RgGraphDesc& desc) {
		selfCheckExpectOk(failures, what, desc);
	};
	auto expectErr = [&](const char* what, const RgGraphDesc& desc) {
		selfCheckExpectErr(failures, what, desc);
	};
	auto shadowOut = [] {
		return RgPassAttachment{.attachment = std::string{kShadowMapName},
			.usage = RgUsage::depthWrite};
	};

	expectOk("depth-only pass", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = std::string{kShadowMapName},
			.kind = RgAttachmentKind::depthOffscreen, .format = std::string{kShadowMapFormat},
			.extent = {kSelfCheckShadowSize, kSelfCheckShadowSize}}},
		.passes = {RgPassDesc{.name = "shadow", .state = "shadow", .drawSource = "shadow",
			.outputs = {shadowOut()}}},
	});
	expectErr("offscreen takes depth format", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::offscreen,
			.format = std::string{kShadowMapFormat}}},
		.passes = {RgPassDesc{.name = "g", .state = "opaque", .drawSource = "opaque",
			.outputs = {RgPassAttachment{.attachment = "rt", .usage = RgUsage::colorWrite}}}},
	});
	expectErr("depthOffscreen takes color format", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = std::string{kShadowMapName},
			.kind = RgAttachmentKind::depthOffscreen, .format = "rgba8_unorm"}},
		.passes = {RgPassDesc{.name = "shadow", .state = "shadow", .drawSource = "shadow",
			.outputs = {shadowOut()}}},
	});
	expectErr("depth attachment with custom extent", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth,
			.extent = {512u, 512u}}},
		.passes = {RgPassDesc{.name = "g", .state = "opaque", .drawSource = "opaque",
			.outputs = {RgPassAttachment{.attachment = "depth",
				.usage = RgUsage::depthWrite}}}},
	});
	expectErr("draw pass with no write output", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = std::string{kShadowMapName},
			.kind = RgAttachmentKind::depthOffscreen, .format = std::string{kShadowMapFormat}},
			RgAttachmentDesc{.name = "swapchain"}},
		.passes = {RgPassDesc{.name = "shadow", .state = "shadow", .drawSource = "shadow",
				.inputs = {RgPassAttachment{.attachment = std::string{kShadowMapName},
					.usage = RgUsage::sampleRead}}},
			RgPassDesc{.name = "g", .state = "opaque", .drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}}}},
	});
}

/** selfCheck 前半：合法/非法图拓扑样本跑 compileRenderGraph（expectOk/expectErr 成对收集）。 */
void selfCheckTopology(std::vector<std::string>& failures) {
	auto expectOk = [&](const char* what, const RgGraphDesc& desc) {
		selfCheckExpectOk(failures, what, desc);
	};
	auto expectErr = [&](const char* what, const RgGraphDesc& desc) {
		selfCheckExpectErr(failures, what, desc);
	};
	auto colorOut = [](std::string name) {
		return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::colorWrite};
	};
	auto scAtt = [] { return RgAttachmentDesc{.name = "swapchain"}; };

	// Phase 7 D1 + Phase 8 ①：deferred 图（geometry 4 G-buffer + light 采 GB 渲 scene_hdr
	// + transparent 前向叠加 + ao + tonemap 采 scene_hdr 上屏）应编译通过（原 forward 默认图的
	// expectOk("default") 样本随图本体删除，2026-10-18 刀②.2）。
	// ⚠ 样本名**不写 pass 数**：这行曾叫 "deferred 3-pass"，而图加 ao 时没人改它，
	// 透明段再加一格就是"3-pass = 五段"的谎——计数属于 selfCheckStructure 的断言，不属于样本名。
	expectOk("deferred 内建图", deferredRenderGraphDesc());

	// blit 图：offscreen RT 渲三段 + blit 上屏（批次 4 的转正拓扑）
	expectOk("offscreen blit", RgGraphDesc{
		.attachments = {scAtt(),
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
			RgAttachmentDesc{.name = "scene_rt", .kind = RgAttachmentKind::offscreen}},
		.passes = {
			RgPassDesc{.name = "scene", .state = "opaque", .drawSource = "opaque",
				.outputs = {colorOut("scene_rt")}},
			RgPassDesc{.name = "composite", .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::transferWrite, .storeOp = RgStoreOp::store}},
				.inputs = {RgPassAttachment{.attachment = "scene_rt",
					.usage = RgUsage::transferRead}}},
		},
	});

	// 非法样本：引用不存在 / 读先于写 / 同 pass feedback / DontCare 后还有使用 /
	// draw pass 缺段名 / blit 拓扑错误 / swapchain 永不写
	expectErr("unknown attachment", RgGraphDesc{
		.attachments = {scAtt()},
		.passes = {RgPassDesc{.name = "p", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("nope")}}},
	});
	expectErr("read before write", RgGraphDesc{
		.attachments = {scAtt(),
			RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::offscreen}},
		.passes = {RgPassDesc{.name = "p", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("swapchain")},
			.inputs = {RgPassAttachment{.attachment = "rt", .usage = RgUsage::sampleRead}}}},
	});
	expectErr("same-pass feedback", RgGraphDesc{
		.attachments = {scAtt()},
		.passes = {RgPassDesc{.name = "p", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("swapchain")},
			.inputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::sampleRead}}}},
	});
	expectErr("dontCare then use", RgGraphDesc{
		.attachments = {scAtt(),
			RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::offscreen}},
		.passes = {
			RgPassDesc{.name = "a", .state = "opaque", .drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "rt", .usage = RgUsage::colorWrite,
					.storeOp = RgStoreOp::dontCare}}},
			RgPassDesc{.name = "b", .state = "opaque", .drawSource = "opaque",
				.outputs = {colorOut("swapchain")},
				.inputs = {RgPassAttachment{.attachment = "rt", .usage = RgUsage::sampleRead}}},
		},
	});
	expectErr("draw pass without drawSource", RgGraphDesc{
		.attachments = {scAtt()},
		.passes = {RgPassDesc{.name = "p", .state = "opaque",
			.outputs = {colorOut("swapchain")}}},
	});
	expectErr("blit wrong topology", RgGraphDesc{
		.attachments = {scAtt()},
		.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::blit,
			.outputs = {colorOut("swapchain")}}},
	});
	expectErr("swapchain never written", RgGraphDesc{
		.attachments = {scAtt(),
			RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::offscreen}},
		.passes = {RgPassDesc{.name = "a", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("rt")}}},
	});
	// 显式格式（Phase 7 G-buffer 前提）：offscreen 词表具名格式编译通过 / 未知格式拒绝
	expectOk("offscreen explicit format", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = "gbuffer", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"}},
		.passes = {RgPassDesc{.name = "g", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("gbuffer")}}},
	});
	expectErr("offscreen unknown format", RgGraphDesc{
		.attachments = {RgAttachmentDesc{.name = "gbuffer", .kind = RgAttachmentKind::offscreen,
			.format = "totally_bogus_format"}},
		.passes = {RgPassDesc{.name = "g", .state = "opaque", .drawSource = "opaque",
			.outputs = {colorOut("gbuffer")}}},
	});
}

/** selfCheck：内建 deferred 图首 pass（geometry）帧首 barrier 与 color load 断言
 *  （kGBufferAttachments 全部 color tracked + depth discard 一条；首 color = Clear）。
 *  原 forward 默认图的首 pass 断言（scene_hdr tracked + depth discard）随图本体删除
 *  （2026-10-18 刀②.2），机制覆盖搬到这里——帧首「offscreen 追踪 / depth 丢弃」这条
 *  编译器不变式对 deferred 图同样承重。 */
void selfCheckDeferredFirstPass(const RgPassPlan& first, std::vector<std::string>& failures) {
	constexpr uint32_t kGbCount = static_cast<uint32_t>(kGBufferAttachments.size());
	if (first.barriers.size() != kGbCount + 1u
		|| std::ranges::any_of(std::span(first.barriers).first(kGbCount),
			[](const RgBarrierPlan& b) {
				return b.oldLayoutDiscard
					|| b.aspect != vk::ImageAspectFlagBits::eColor;
			})
		|| !first.barriers.back().oldLayoutDiscard
		|| first.barriers.back().aspect != vk::ImageAspectFlagBits::eDepth)
		failures.push_back(
			"deferred: first pass should carry gbuffer tracked + depth discard barriers");
	if (!first.colors.empty() && first.colors[0].loadOp != vk::AttachmentLoadOp::eClear)
		failures.push_back("deferred: first color load should be Clear");
}

/** selfCheck：内建 deferred 图 light 段——G-buffer 全部 sampleRead 必须被转到
 *  eShaderReadOnlyOptimal（light.frag 采样不报 VVL 的硬前提，同阴影消费侧 lit 断言）。
 *  原 forward 中段（skybox）identity barrier 断言随图本体删除（2026-10-18 刀②.2）。
 *  @param attachments 编译图附件表（按名解析 GB 槽号——barrier.attachment = 附件下标）
 *  @param light       light pass 计划
 */
void selfCheckDeferredLightPass(std::span<const RgCompiledAttachment> attachments,
	const RgPassPlan& light, std::vector<std::string>& failures) {
	if (light.kind != RgPassKind::drawLight || light.state != "light")
		failures.push_back("deferred: mid pass should be drawLight/light");
	for (const auto& gb : kGBufferAttachments) {
		const auto att = std::ranges::find_if(attachments,
			[&gb](const RgCompiledAttachment& a) { return a.name == gb.name; });
		if (att == attachments.end()) {
			failures.push_back(fmt::format("deferred: {} missing from compiled graph", gb.name));
			continue;
		}
		const size_t slot = static_cast<size_t>(att - attachments.begin());
		const bool read = std::ranges::any_of(light.barriers, [slot](const RgBarrierPlan& b) {
			return b.attachment == slot
				&& b.newLayout == vk::ImageLayout::eShaderReadOnlyOptimal;
		});
		if (!read)
			failures.push_back(fmt::format(
				"deferred: light pass lacks a ShaderReadOnly transition for {}", gb.name));
	}
}

/** selfCheck：deferred 图透明段（2026-10-18 透明混合管线刀1）——四条各钉一处"编译能过、
 *  画面上错得隐蔽"的形态：
 *  ① kind/state/drawSource 三元组：drawMesh + "transparent" + 段名 "transparent"，
 *     段名错了 = segmentSpan 兜底分支照样返回 transparent 段（**画了，但状态是别人的**）；
 *  ② **只挂一张色附件**：blend 图元的管线条目按"单色附件"烘焙（transparent.frag 只写
 *     SV_Target0），本 pass 若被挂上第二张，混合语义与 shader 输出接口就分叉了；
 *  ③ 色 load **必须是 Load**：Clear 会把 light pass 打好的不透明成片抹掉——透明体照样画、
 *     背景全黑，是"看起来像配置错了"的那种错；
 *  ④ 必须挂 depth：不挂 = 透明体盖在前景后面（无遮挡），而画面"有透明效果"，肉眼极易放过。
 *  位置（排在 ao 之前）由 selfCheckStructure 的下标断言钉。
 */
void selfCheckDeferredTransparentPass(const RgPassPlan& tp, std::vector<std::string>& failures) {
	if (tp.kind != RgPassKind::drawMesh || tp.state != "transparent" || tp.drawSource != "transparent")
		failures.push_back(
			"deferred: transparent segment should be drawMesh/transparent drawing the transparent span");
	if (tp.colors.size() != 1)
		failures.push_back(fmt::format(
			"deferred: transparent pass should attach exactly 1 color (blend entries are baked for a "
			"single target), got {}", tp.colors.size()));
	if (!tp.colors.empty() && tp.colors[0].loadOp != vk::AttachmentLoadOp::eLoad)
		failures.push_back("deferred: transparent pass must LOAD scene_hdr (clear would erase the lit opaque result)");
	if (!tp.depth)
		failures.push_back("deferred: transparent pass needs the depth attachment (depth-test-only, no write)");
}

/** selfCheck：deferred 图 ao 段（Phase 11 批 11.4）kind/state + **深度转换**断言。
 *
 * 深度那条是 SSAO 能工作的硬前提：ao pass 以 sampleRead 读 depth，编译器须把布局从
 * eDepthStencilAttachmentOptimal 转到 eShaderReadOnlyOptimal。漏这条转换 = ao 采到未
 * 转换的深度（RADV 上表现为整屏 AO 恒 0 或校验层报错），且像素结果不会崩、很难目检发现。 */
void selfCheckDeferredAoPass(const RgPassPlan& ao, std::vector<std::string>& failures) {
	if (ao.kind != RgPassKind::drawLight || ao.state != "ao")
		failures.push_back("deferred: ao pass should be drawLight/ao");
	if (ao.colors.size() != 1)
		failures.push_back("deferred: ao pass should have exactly one color target");
	const auto depth = std::ranges::find_if(ao.barriers, [](const auto& b) {
		return b.aspect == vk::ImageAspectFlagBits::eDepth;
	});
	if (depth == ao.barriers.end())
		failures.push_back("deferred: ao pass lacks a depth layout transition");
	else if (depth->newLayout != vk::ImageLayout::eShaderReadOnlyOptimal)
		failures.push_back("deferred: ao pass depth must transition to ShaderReadOnly");
}

/** selfCheck：deferred 图末段（tonemap）kind/state 断言。 */
void selfCheckDeferredLastPass(const RgPassPlan& last, std::vector<std::string>& failures) {
	if (last.kind != RgPassKind::drawLight || last.state != "tonemap")
		failures.push_back("deferred: last pass should be drawLight/tonemap");
}

/** selfCheck：格式词表断言——inherit→fallback、具名→映射值（表拼错 = Phase 7 静默错图，编译校验查不出，回读值守卫）；membership 判定与 resolve 一致。 */
void selfCheckFormats(std::vector<std::string>& failures) {
	if (resolveRgFormat("inherit", vk::Format::eB8G8R8A8Srgb) != vk::Format::eB8G8R8A8Srgb)
		failures.push_back("format: 'inherit' should resolve to fallback");
	if (resolveRgFormat("rgba16_sfloat", vk::Format::eB8G8R8A8Unorm) !=
		vk::Format::eR16G16B16A16Sfloat)
		failures.push_back("format: 'rgba16_sfloat' mapping broken");
	if (resolveRgFormat("r32g32b32_sfloat", vk::Format::eB8G8R8A8Unorm) !=
		vk::Format::eR32G32B32Sfloat)
		failures.push_back("format: 'r32g32b32_sfloat' mapping broken");
	// ReSTIR DI reservoir 的位打包图（Stage 4c-2）：必须是整数格式；映射拼错 = 历史位型被
	// 浮点 blit 规范化，而画面只是偶发错样本，没有任何东西会红。
	if (resolveRgFormat("rgba32_uint", vk::Format::eB8G8R8A8Unorm) !=
		vk::Format::eR32G32B32A32Uint)
		failures.push_back("format: 'rgba32_uint' mapping broken");
	if (!isKnownRgFormat("inherit") || !isKnownRgFormat("rg16_snorm") ||
		isKnownRgFormat("totally_bogus_format"))
		failures.push_back("format: isKnownRgFormat membership broken");
}

/** selfCheck 后半：内建 deferred 图结构断言（barrier 形态/present 转换）+ 格式词表断言
 *  （各段拆 selfCheckDeferred* / selfCheckFormats，本函数只做编排、保 push 顺序）。
 *  原「默认图 = 5 pass」那组 forward 结构断言已随图本体删除（2026-10-18 刀②.2，
 *  git:docs/archive/图变体收敛_plan.md §5）；帧首 barrier / ao 深度转换 / tonemap 尾段 / present
 *  转换这些**活机制**的断言本体改喂内建 deferred 图（= 今天唯一内建图）。 */
void selfCheckStructure(std::vector<std::string>& failures) {
	// 结构断言（deferred 图 = 5 pass：geometry → light → **transparent** → ao → tonemap）：首 pass
	// （geometry）帧首转换—— G-buffer 全部（offscreen = 追踪布局非 discard）+ depth
	// （discard）；light 段对 5 张 G-buffer 各一条 → ShaderReadOnly 转换（light.frag
	// 采样的硬前提）；present 转换来自 tonemap 段的 swapchain colorWrite（CAO→PresentSrc）。
	// 透明段（index 2）断言见 selfCheckDeferredTransparentPass；ao 段（index 3）额外断言 depth
	// 走 sampleRead 转换（eDepthStencilAttachmentOptimal → eShaderReadOnlyOptimal）——这条是
	// SSAO 能工作的前提，漏了 = ao 读到未转换的深度。
	auto compiled = compileRenderGraph(deferredRenderGraphDesc());
	if (!compiled) {
		failures.push_back(fmt::format("deferred: self-check graph failed to compile: {}",
			compiled.error().describe()));
		return;
	}
	const auto& g = *compiled;
	if (g.passes.size() != 5)
		failures.push_back("deferred: expected 5 passes");
	if (g.passes.size() == 5) {
		selfCheckDeferredFirstPass(g.passes[0], failures);
		// 2026-11-01：ao 提前到 light 之前（SSAO 要在 light.frag 里只乘 IBL 漫反射）。
		selfCheckDeferredAoPass(g.passes[1], failures);
		selfCheckDeferredLightPass(g.attachments, g.passes[2], failures);
		selfCheckDeferredTransparentPass(g.passes[3], failures);
		selfCheckDeferredLastPass(g.passes[4], failures);
	}
	if (!g.presentTransition ||
		g.presentTransition->newLayout != vk::ImageLayout::ePresentSrcKHR)
		failures.push_back("deferred: missing present transition");
	// 格式词表断言：inherit→fallback、具名→映射值（表拼错 = Phase 7 静默错图，
	// 编译校验查不出，回读值守卫）；membership 判定与 resolve 一致
	selfCheckFormats(failures);
}


/**
 * selfCheck（Phase 11 批 11.2 阴影基建·base 侧）：buildShadowBasePasses 的产物形状断言。
 * 插图**首**而非图末是硬语义（阴影深度得先于任何读它的 pass）——插错位置不会让编译
 * 失败，只是让阴影永远读到上一帧/空内容，所以在这里钉死。
 * @param desc base finalize 后的图声明（已就地修改）
 * @return true = 形状正确，可继续编译校验
 */
bool selfCheckShadowBaseShape(const RgGraphDesc& desc, std::vector<std::string>& failures) {
	if (desc.passes.empty() || desc.passes.front().name != shadowPassName()) {
		failures.push_back("shadow: base-finalized graph should start with the shadow pass");
		return false;
	}
	const bool hasAtt = std::ranges::any_of(desc.attachments, [](const RgAttachmentDesc& a) {
		return a.name == kShadowMapName && a.kind == RgAttachmentKind::depthOffscreen;
	});
	if (!hasAtt)
		failures.push_back("shadow: buildShadowBasePasses should append a depthOffscreen shadow_map");
	// 级联分块（批 11.2 阴影切分）：图首应有 kActiveShadowCascades 个 shadow pass，每个各占图集里自己
	// 那一块子矩形。数量不对 = 某级永远不被渲染；子矩形不对 = 那级会裁到
	// 刦尽那一块的光空间（或与相邻级重叠）。
	size_t nShadow = 0;
	for (const auto& p : desc.passes)
		if (p.state == "shadow")
			++nShadow;
	if (nShadow != kActiveShadowCascades)
		failures.push_back(fmt::format("shadow: expected {} shadow passes, got {}",
			kActiveShadowCascades, nShadow));
	for (size_t c = 0; c < nShadow; ++c) {
		const std::array<uint32_t, 4> want = shadowTile(static_cast<uint32_t>(c),
				shadowTileSize(shadowAtlasColumns(kActiveShadowCascades)),
				shadowAtlasColumns(kActiveShadowCascades));
		if (desc.passes[c].viewport != want)
			failures.push_back(fmt::format("shadow: cascade {} tile viewport mismatch", c));
	}
	return hasAtt;
}

/**
 * selfCheck（Phase 11 批 11.2 阴影基建·编译侧）：三条各管一处"编译能过、GPU 上错得隐蔽"
 * 的点：
 *  ① aspect 必须 eDepth —— 屏障拿 eColor 去转深度图，RADV 上是随机黑块且无校验层报错；
 *  ② 独立 extent 必须透传到编译产物 —— 丢了就是阴影图被悄悄建成窗口尺寸（分辨率随
 *     窗口变 + 每次 resize 白白重建）；
 *  ③ depthWrite 落进 plan.depth 且 colors 为空 —— 执行器照这两个字段建 beginRendering
 *     条目，落错位置 = 阴影图根本没被挂上渲染通道。
 * @param graph buildShadowBasePasses 后的编译产物
 * @param failures 失败项收集
 */
void selfCheckShadowCompiled(const CompiledRenderGraph& graph,
	std::vector<std::string>& failures) {
	const auto att = std::ranges::find_if(graph.attachments,
		[](const RgCompiledAttachment& a) { return a.name == kShadowMapName; });
	if (att == graph.attachments.end()) {
		failures.push_back("shadow: shadow_map attachment missing from compiled graph");
	} else {
		if (att->aspect != vk::ImageAspectFlagBits::eDepth)
			failures.push_back("shadow: shadow_map aspect should be eDepth (barriers would use eColor)");
		// 图集整幅 = 列数×mapSize（列数跟生效级数走）——断它是否与装饰端同源（不得写死成 2·mapSize）
		if (att->extent[0] != kSelfCheckShadowSize || att->extent[1] != kSelfCheckShadowSize)
			failures.push_back("shadow: shadow_map atlas extent (fixed mapSize) not propagated");
		if (!att->frameStartDiscard)
			failures.push_back("shadow: shadow_map should be in the frame-start-discard class");
	}
	const auto plan = std::ranges::find_if(graph.passes,
		[](const RgPassPlan& p) { return p.name == shadowPassName(); });
	if (plan == graph.passes.end()) {
		failures.push_back("shadow: shadow pass missing from compiled graph");
		return;
	}
	if (!plan->depth)
		failures.push_back("shadow: shadow pass has no depth plan (shadow map not attached)");
	if (!plan->colors.empty())
		failures.push_back("shadow: depth-only pass should have no color attachment plan");
	// 子矩形必须从 RgPassDesc 透传到编译产物（执行器的 viewport/scissor + renderArea 全按它走；
	// 丢了就是整张图被渲染 4 次，后 3 次把前面的结果清掉）
	if (plan->viewport != shadowTile(0, shadowTileSize(shadowAtlasColumns(kActiveShadowCascades)),
		shadowAtlasColumns(kActiveShadowCascades)))
		failures.push_back("shadow: cascade 0 tile viewport not propagated to plan");
	// 消费方声明（sampleRead 接到光照 pass）必须存在，否则编译器不会为阴影图生成
	// DSAO → ShaderReadOnly 布局转换，采样端报 VVL
	// RgCompiledAttachment 无 slot 字段（槽号 = 它在 attachments 里的下标），barrier 里的 attachment 就是这个下标
	const size_t attSlot = static_cast<size_t>(att - graph.attachments.begin());
	const bool lit = att != graph.attachments.end() && std::ranges::any_of(graph.passes,
		[&](const RgPassPlan& p) {
			return std::ranges::any_of(p.barriers, [&](const RgBarrierPlan& br) {
				return br.attachment == attSlot
					&& br.newLayout == vk::ImageLayout::eShaderReadOnlyOptimal; });
		});
	if (!lit)
		failures.push_back("shadow: no barrier transitions shadow_map to ShaderReadOnly "
			"(sampleRead input missing from lighting pass -> sampling would trip VVL)");
}

/** selfCheck 驱动：base finalize → 编译 → 两侧断言（拆两半是为守住单函数认知复杂度红线）。
 *  基图 = 内建 deferred 图（原 forward 默认图随刀②.2 删除，base 通路的样本换喂 deferred）。 */
void selfCheckShadowBase(std::vector<std::string>& failures) {
	auto desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, kSelfCheckShadowSize);  // 无失败分支（返回 void，见其接口注释）
	if (!selfCheckShadowBaseShape(desc, failures))
		return;
	auto compiled = compileRenderGraph(desc);
	if (!compiled) {
		failures.push_back(fmt::format("shadow: decorated deferred graph failed to compile: {}",
			compiled.error().describe()));
		return;
	}
	selfCheckShadowCompiled(*compiled, failures);
}

}  // namespace

/** renderGraphSelfCheck 定义（接口注释见 render_graph.cppm）：拓扑样本 + 结构/词表断言 +
 *  阴影基建断言三块（自 render_graph_impl 拆债），全部失败项收集后返回。 */
std::vector<std::string> renderGraphSelfCheck() {
	std::vector<std::string> failures;
	selfCheckTopology(failures);
	selfCheckDepthOnlyTopology(failures);
	selfCheckStructure(failures);
	selfCheckShadowBase(failures);
	return failures;
}

}  // namespace Knodax
