module;
/**
 * test_rtgi_params —— RTGI 探针网格参数区（scene data 尾区 @805632，10×vec4 = 160B）
 * + fillRtgiParams 填值契约 + writeRtgiRegion 写侧（纯 CPU、无设备）。
 * 阶段 3 起本区多第五个 vec4 = surfaceParams（x = 表面探针消费门，yzw = 渲染原点 − RT 原点）；
 * M1-B 起再多三条 = 两条布局占位（reservedGi0/reservedGi1）+ rtgiGridShift（第 80..127 字节）；
 * 标准 BRDF final 起再多第九条 = finalParams（x = 「final 已是出射辐亮度」门，第 128..143 字节）；
 * 债-211 起再多第十条 = prevRtgiGridShift（上一帧渲染原点 − RT 原点，第 144..159 字节）。
 *
 * ## 钉什么
 *
 * (a) **布局**：契约 `RtgiParamsBlock` 的十个字段偏移（本文件手抄镜像 0/16/…/144）+
 *     区宽 == sizeof（子范围描述符 range 必须等于契约宽）+ 区基址与前一区（簇区间表）的
 *     256 台阶关系。抓的是「字段序换 / 区宽改 / 区搬家没同步」。
 * (b) **填值**：`grid = (consume, resX, resY, resZ)`、`origin = aabbMin − 渲染原点`（double
 *     域做差后收窄）、`extent = aabbMax − aabbMin`、`aoParams.x = aoMode`（AO 通道编码）、
 *     `aoParams.y = directGt`（🔴 debug-only 门 rtgi.direct_gt）、
 *     `aoParams.z = realtimeConsume`（实时单帧消费门）、`aoParams.w = kRtgiSignalScale`；逐位。
 * (c) **相对坐标**：origin = 0（出厂 + 门关）⟹ origin 逐位 == aabbMin；远工作点
 *     （1e6）下 origin 是**小量**且逐位精确（不许先在 float 里做差）。
 * (d) **门关形态**：consume = false ⟹ grid.x 恰为 +0，其余分量仍写真实 res（shader 按
 *     grid.x 早退，res/origin 不参与物理含义，但保持可读）。
 * (e) **写侧**（M1-B 补，见下面那两条用例前的说明块）：`writeRtgiRegion` 把 (b) 填进
 *     `SceneFrameData` 的十条 vec4 搬到 staging 的哪 160 个字节 —— 逐格落点 + 区外不动。
 *     🔴 (a)–(d) 全绿而 (e) 缺失，正是 M1-B 现场那次「填值对了、字节没写出去」的完整成因；
 *     本区现在测的是**真实**写侧函数本体，不是复刻。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   ① RtgiParamsBlock 字段序/类型改（如 grid ↔ origin 互换）→ 编译期 static_assert 红。
 *   ② 区宽改成 48/56 或 kSceneDataRtgiOffset 漂 → 编译期 static_assert 红。
 *   ③ fillRtgiParams 改成「绝对坐标直接写」（不减 origin）→ (b)/(c) 红。
 *   ④ 减法先在 float 里做（`float(aabbMin) − float(origin)`）→ (c) 的远工作点阳性对照红。
 *   ⑤ consume / aoMode 写反或漏写 → (b)/(d) 红。
 *   ⑤b aoParams 的三枚独立位（x=aoMode / y=directGt / z=realtimeConsume）串位或漏写
 *      → 「aoParams 三枚独立位」用例红（三条臂各只置一枚 ⟹ 任意互换/合并必错其中一条；
 *      两条臂分不出「把 z 也写进 x」这种三合一，所以三条都要在）。
 *   ⑤d aoParams.w 漏写 / 写死 0 → 「aoParams 三枚独立位」的 w 断言红（三臂都要求它 == 常量，
 *      门关臂也不例外）。⚠ **已知覆盖缺口**：把 `fillRtgiParams` 里的 `kRtgiSignalScale` 换成
 *      字面量 0.5f 本测试**不红**（两者今天同值，断言分不出"消费来源"与"抄一份"）——抓到它的
 *      是变异自检（改 `kRtgiSignalScale` = 0.25 ⟹ 本测试当场红，而 shader 侧跟着常量走、画面
 *      仍"看着对"）。留这条缺口是刻意的：在测试里再抄一份 0.5f 当镜像 = 给同一个数开第三个
 *      真相源，比它要防的错更贵。
 *   ⑤c surfaceParams：门位漏写 / yzw 先在 float 里做差 / 门关写了脏值 → 「surfaceParams」
 *      用例红（consume 两臂 + 远工作点 double 域做差的逐位期望）。
 *   ⑦ surfaceParams 字段挪位/删掉（RtgiParamsBlock 第五个 vec4）→ 编译期 static_assert 红
 *      （手抄镜像 64 与 offsetof 对不上）+ 区宽 8×vec4 assert 红。
 *   ⑧ `writeRtgiRegion` 的源指针算错（少乘 16 / 从别的字段起算）→ 「逐 16B 落点」红
 *      （九条哨兵互不相同 ⟹ 任何整体错位都改变至少八格）。
 *   ⑨ 写侧越界（把长度写成 `kSceneDataBytes − offset` 之类）→ 「区外一字节都不许动」红
 *      （往前越界写进簇区间表，往后越界写 staging 之外）。
 *   ⑩ 🔴 **写侧漏掉某一条字段**（就是 M1-B 现场那颗雷：拼块列表停在旧的五条 / 整块拷贝的
 *      源宽算小）→ 「逐 16B 落点」第 5/6/7 格红 + 「只写 reservedGi0」的落点断言当场红。
 *     新增第十条 prevRtgiGridShift 后，源宽算小仍由 static_assert + 第 10 格红拦住。
 *      旧写法（逐字段聚合初始化）下这条**编译期不出声**：没列出的字段被静默零初始化。
 *      现在的整块 memcpy 把它抬成编译期 static_assert（`SceneFrameData` 九条不连续/宽度不等
 *      即红），本用例因此是**第二道**（它同时抓"宽度对但源指针错"这类 static_assert 抓不到的）。
 *   ⑪ 🔴 **债-187 一族**：把 `rtgiGridShift` 也按 `surfaceConsume` 门控（写成
 *      `surfaceConsume ? origin − rtOrigin : 0` 这种"与 surfaceParams 对称"的形态）→ 「rtgiGridShift
 *      不受 surfaceConsume 门控」用例的①臂红。把减法去掉（直接写 `origin`）→ ①②④臂红
 *      （③臂恰好同值，正是它存在的理由：它钉的是退化形态，不是正确形态）。先在 float 里做差
 *      → ④臂（1e6 远工作点）红。让 `rtgiGridShift` 与 `surfaceParams.yzw` 各减一次原点 → ②臂红。
 *      ⚠ **本文件测不到真根因**：债-187 坏在装配层（`buildSceneTlas` 没把 RT 原点灌进
 *      `RtgiGridTuning::rtOrigin`），而 `buildSceneTlas` 住 module `main`（可执行文件，测试链不到）
 *      ⟹ 那一层的判据是实机读数（`docs/contact_shadow_plan.md` §7.2b 的因果 A/B）+ 本条③臂的
 *      可观察性。**已知覆盖缺口**：门开而 rtOrigin 恒零这种形态，零设备层没有任何断言会红。
 *   ⑫ 🔴 **标准 BRDF final 的门位（2026-11-11）**：`finalParams` 吃成 `realtimeConsume`
 *      （两条门混用）→ 「finalParams」用例红（门开臂同时置两枚位，混用后门关臂的
 *      `rtgiFinalParams == 0` 先红）。把 `restirFinalBrdf` 写进 aoParams 任一分量 → 串位对照红。
 *      漏写第九条 → 编译期 static_assert 红（`SceneFrameData` 九条宽度）+「逐 16B 落点」第 9 格红。
 *      ⚠ **消费者侧没有机器判据**：shader 里 `readRtgiFinalBrdf()` 的分支只影响画面，零设备层
 *      唯一能钉的是「门位到不到尾区第 128 字节」；端到端判据 = `just shot` 出厂锚逐位（门关）
 *      + 两臂对照读数（门开）。
 *   ⑥ writeSceneStaging 里**其它区**用错基址 → 本测试不红（与 test_wet_params 同款已知覆盖
 *      缺口：那些区仍是内联 memcpy，单测复刻结构、不调用真实写侧）。⚠ 本条**原先写的是
 *      「writeSceneStaging 用错基址 → 不红」，覆盖的是整个 RTGI 区**；M1-B 把 RTGI 区的写侧
 *      抽成 `writeRtgiRegion` 并纳入本文件后，RTGI 区已不在这条缺口里（2026-11-06 改准）。
 *      端到端护栏仍是 = `just shot` 门关锚（出厂逐位）+ RTGI 档截图（GI 亮度差）。
 */
#include <doctest/doctest.h>
#include <algorithm>  // std::all_of（写侧「区外一字节都不许动」的扫描）
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>
#include <glm/glm.hpp>

export module test_rtgi_params;

import rlstd;
import render_list;      // fillRtgiParams（可测接缝）
import frame_draw_list;  // FrameDrawList / SceneFrameData.rtgi*
import scene_context;    // RtgiGridTuning
import scene_data;       // kSceneDataRtgiOffset / kSceneDataRtgiBytes
import render_graph;     // kRtgiSignalScale（aoParams.w 的**唯一来源**，断言吃它而不是抄 0.5f）
import scene_forward_types_generated;  // RtgiParamsBlock（契约生成物）
import rtgi_bake;  // RtgiGridParams / gridProbePosition（格点定义真相源）

namespace RGL {
namespace {

// scene.slang `RtgiParamsBlock` 的 struct 字段偏移（手抄镜像：改 shader 字段序必须同步改这里）
constexpr uint32_t kSlangGridFieldOffset = 0u;
constexpr uint32_t kSlangOriginFieldOffset = 16u;
constexpr uint32_t kSlangExtentFieldOffset = 32u;
constexpr uint32_t kSlangAoParamsFieldOffset = 48u;
constexpr uint32_t kSlangSurfaceParamsFieldOffset = 64u;
// 两条布局占位 + 共享平移（M1-B 追加的三条）：手抄镜像与生成物对账（同上面五条一条判据）。
constexpr uint32_t kSlangReservedGi0FieldOffset = 80u;
constexpr uint32_t kSlangReservedGi1FieldOffset = 96u;
constexpr uint32_t kSlangRtgiGridShiftFieldOffset = 112u;
// 第九条（标准 BRDF final）：final 侧「reservoir 里已是出射辐亮度」的门位。手抄镜像同样与
// 生成物对账——它和上面八条是**一条判据**（声明序换了就红），不是「顺手多写一行」。
constexpr uint32_t kSlangFinalParamsFieldOffset = 128u;
// 第十条（债-211）：上一帧渲染原点 − RT 原点（历史表面点空间换算）。手抄镜像与生成物对账。
constexpr uint32_t kSlangPrevRtgiGridShiftFieldOffset = 144u;

static_assert(kSlangGridFieldOffset == offsetof(RtgiParamsBlock, grid),
	"scene.slang RtgiParamsBlock.grid offset drifted from hand-copied mirror");
static_assert(kSlangOriginFieldOffset == offsetof(RtgiParamsBlock, origin),
	"scene.slang RtgiParamsBlock.origin offset drifted from hand-copied mirror");
static_assert(kSlangExtentFieldOffset == offsetof(RtgiParamsBlock, extent),
	"scene.slang RtgiParamsBlock.extent offset drifted from hand-copied mirror");
static_assert(kSlangAoParamsFieldOffset == offsetof(RtgiParamsBlock, aoParams),
	"scene.slang RtgiParamsBlock.aoParams offset drifted from hand-copied mirror");
static_assert(kSlangSurfaceParamsFieldOffset == offsetof(RtgiParamsBlock, surfaceParams),
	"scene.slang RtgiParamsBlock.surfaceParams offset drifted from hand-copied mirror");
static_assert(kSlangReservedGi0FieldOffset == offsetof(RtgiParamsBlock, reservedGi0),
	"scene.slang RtgiParamsBlock.reservedGi0 offset drifted from hand-copied mirror");
static_assert(kSlangReservedGi1FieldOffset == offsetof(RtgiParamsBlock, reservedGi1),
	"scene.slang RtgiParamsBlock.reservedGi1 offset drifted from hand-copied mirror");
static_assert(kSlangRtgiGridShiftFieldOffset == offsetof(RtgiParamsBlock, rtgiGridShift),
	"scene.slang RtgiParamsBlock.rtgiGridShift offset drifted from hand-copied mirror");
static_assert(kSlangFinalParamsFieldOffset == offsetof(RtgiParamsBlock, finalParams),
	"scene.slang RtgiParamsBlock.finalParams offset drifted from hand-copied mirror");
static_assert(kSlangPrevRtgiGridShiftFieldOffset == offsetof(RtgiParamsBlock, prevRtgiGridShift),
	"scene.slang RtgiParamsBlock.prevRtgiGridShift offset drifted from hand-copied mirror");
static_assert(sizeof(RtgiParamsBlock) == kSceneDataRtgiBytes,
	"RtgiParamsBlock width drifted from kSceneDataRtgiBytes (sub-range descriptor range)");
static_assert(kSceneDataRtgiBytes == 10u * sizeof(glm::vec4),
	"RTGI region must be exactly 10×vec4（阶段 3 起含 surfaceParams、M1-B 起含三个后续 vec4、"
	"标准 BRDF final 起含 finalParams、债-211 起含 prevRtgiGridShift）");
// 尾区相邻不变式：RTGI 区 = 簇区间表尾按 256 取整后的下一格；B1a 起其后还有
// ObjectSkin 表与关节调色板区，故 RTGI 区不再是 buffer 尾（buffer 尾 = 调色板区尾）。
static_assert(kSceneDataRtgiOffset % kSceneRegionAlign == 0,
	"RTGI region base must be 256B aligned (VUID-12350/12351)");
static_assert(alignUp(kSceneDataClusterRangeOffset + kSceneDataClusterRangeBytes,
				 kSceneRegionAlign) == kSceneDataRtgiOffset,
	"RTGI region must follow the cluster-range region at the next 256 step");
static_assert(alignUp(kSceneDataRtgiOffset + kSceneDataRtgiBytes, kSceneRegionAlign)
		== kSceneDataObjectSkinOffset,
	"ObjectSkin region must follow the RTGI region at the next 256 step");
static_assert(kSceneDataWaterOffset
		== alignUp(kSceneDataJointPaletteOffset + kSceneDataJointPaletteBytes, kSceneRegionAlign),
	"water params region must follow the joint-palette region at the next 256 step");
static_assert(kSceneDataObjectMaterialExtOffset
		== alignUp(kSceneDataWaterOffset + kSceneDataWaterBytes, kSceneRegionAlign),
	"material-ext table must follow the water params region at the next 256 step");
static_assert(kSceneDataTransmissionOffset
		== alignUp(kSceneDataObjectMaterialExtOffset + kSceneDataObjectMaterialExtBytes,
			kSceneRegionAlign),
	"transmission params region must follow the material-ext table at the next 256 step");
static_assert(kSceneDataPointShadowPolicyOffset
		== alignUp(kSceneDataTransmissionOffset + kSceneDataTransmissionBytes,
			kSceneRegionAlign),
	"point shadow policy region must follow the transmission params region at the next 256 step");
static_assert(kSceneDataBytes
		== kSceneDataPointShadowFaceOffset + kSceneDataPointShadowFaceBytes,
	"scene data buffer tail must be the point shadow face region (I2 Phase 3a)");

/// 非退化 tuning（各分量互不相等、都不是 0/1 的巧合值 ⟹ 串位必改变可观察字节）。
RtgiGridTuning probeTuning(bool consume) {
	RtgiGridTuning t;
	t.aabbMin = glm::dvec3{-3.5, 3.5, -4.5};
	t.aabbMax = glm::dvec3{2.5, 5.5, 1.5};
	t.res = glm::uvec3{8u, 4u, 8u};
	t.consume = consume;
	return t;
}

}  // namespace

TEST_CASE("RTGI 参数区：Contract 布局 / 区宽 / 尾区相邻关系（变异①②）") {
	// 运行期复核（static_assert 已钉；这里保持可读的读数，失败信息带值）
	CHECK(offsetof(RtgiParamsBlock, grid) == 0u);
	CHECK(offsetof(RtgiParamsBlock, origin) == 16u);
	CHECK(offsetof(RtgiParamsBlock, extent) == 32u);
	CHECK(offsetof(RtgiParamsBlock, aoParams) == 48u);
	CHECK(offsetof(RtgiParamsBlock, surfaceParams) == 64u);
	// M1-B 追加的三条：区宽从 80B 长到 128B，尾区随之从 790096 长到 790144。
	// 🔴 这三条读数就是任务书问的「扩了哪个字节」的答案：**第 80..127 字节**（三个新 vec4
	//  各 16B，接在 surfaceParams 之后）。既有五条的偏移一个都没动 ⟹ 出厂路径读的字节
	//  逐位不变（像素逐位不变的充分条件）。
	CHECK(offsetof(RtgiParamsBlock, reservedGi0) == 80u);
	CHECK(offsetof(RtgiParamsBlock, reservedGi1) == 96u);
	CHECK(offsetof(RtgiParamsBlock, rtgiGridShift) == 112u);
	// 第九条（标准 BRDF final）：区宽从 128B 长到 144B，尾区随之从 790144 长到 790160。
	// 🔴 既有八条的偏移一个都没动 ⟹ 出厂（rtgi.restir=false）路径读的字节逐位不变——这是
	// 「出厂锚仍逐位」的**结构**理由（像素理由 = 门位 finalParams.x = 0，见下面那条用例）。
	CHECK(offsetof(RtgiParamsBlock, finalParams) == 128u);
	// 第十条（债-211）：上一帧渲染原点 − RT 原点；区宽 144B → 160B。
	CHECK(offsetof(RtgiParamsBlock, prevRtgiGridShift) == 144u);
	CHECK(sizeof(RtgiParamsBlock) == 160u);
	CHECK(kSceneDataRtgiOffset == 805632u);
	// B1a 起 RTGI 区之后追加两张表：ObjectSkin @806656（65552B）+ 调色板 @872448（131136B）。
	CHECK(kSceneDataObjectSkinOffset == 805888u);
	CHECK(kSceneDataJointPaletteOffset == 871680u);
	// P2a：水面区（P1-E2 起 256B，基址不变）之后追加材质扩展表（4097×64B）⟹ buffer 尾随之后移。
	CHECK(kSceneDataWaterOffset == 1003008u);
	CHECK(kSceneDataObjectMaterialExtOffset == 1003264u);
	CHECK(kSceneDataPointShadowPolicyOffset == 1265920u);
	CHECK(kSceneDataPointShadowFaceOffset == 1266176u);
	CHECK(kSceneDataBytes == 1270528u);
}

TEST_CASE("fillRtgiParams：绝对 AABB − 渲染原点 → 相对 origin（double 域做差）") {
	FrameDrawList list;
	const auto t = probeTuning(true);
	fillRtgiParams(list, t, glm::dvec3{1.25, 0.75, -0.5}, glm::dvec3{1.25, 0.75, -0.5}, 1.0f, false);
	const auto& sd = list.sceneData;
	CHECK(sd.rtgiGrid.x == 1.0f);
	CHECK(sd.rtgiGrid.y == 8.0f);
	CHECK(sd.rtgiGrid.z == 4.0f);
	CHECK(sd.rtgiGrid.w == 8.0f);
	// min − origin = (−4.75, 2.75, −4.0)
	CHECK(sd.rtgiOrigin.x == -4.75f);
	CHECK(sd.rtgiOrigin.y == 2.75f);
	CHECK(sd.rtgiOrigin.z == -4.0f);
	CHECK(sd.rtgiOrigin.w == 0.0f);
	// max − min = (6, 2, 6)
	CHECK(sd.rtgiExtent.x == 6.0f);
	CHECK(sd.rtgiExtent.y == 2.0f);
	CHECK(sd.rtgiExtent.z == 6.0f);
	CHECK(sd.rtgiExtent.w == 0.0f);
	// x = AO 通道编码（本臂传 1.0f = ssao）；它不参与 origin/extent 的算术，
	// 断它只为钉「本函数确实写了这一位，且写的是入参」。
	CHECK(sd.rtgiAoParams.x == 1.0f);
}

TEST_CASE("fillRtgiParams：origin = 0（出厂 + 门关）⟹ origin 逐位 == aabbMin") {
	FrameDrawList list;
	const auto t = probeTuning(true);
	fillRtgiParams(list, t, glm::dvec3{0.0}, glm::dvec3{0.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiOrigin.x == static_cast<float>(t.aabbMin.x));
	CHECK(list.sceneData.rtgiOrigin.y == static_cast<float>(t.aabbMin.y));
	CHECK(list.sceneData.rtgiOrigin.z == static_cast<float>(t.aabbMin.z));
}

TEST_CASE("fillRtgiParams：远工作点（1e6）下 origin 是小量且逐位精确（变异④）") {
	FrameDrawList list;
	auto t = probeTuning(true);
	// 1e6 附近、double 精确可表示的整数量（float 也有 1e6 的 ULP=0.0625，先在 float 里
	// 做差会丢低位数 ⟹ 下面的「恰为大数」对照要能分辨两种实现）。
	t.aabbMin = glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0};
	t.aabbMax = glm::dvec3{1'000'006.0, 1'000'002.0, 1'000'006.0};
	fillRtgiParams(list, t, glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0}, glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiOrigin.x == 0.0f);
	CHECK(list.sceneData.rtgiOrigin.y == 0.0f);
	CHECK(list.sceneData.rtgiOrigin.z == 0.0f);
	// 阳性对照：不先减 origin 的实现会写出 1e6（float 输不出 0）
	CHECK(list.sceneData.rtgiOrigin.x != 1'000'000.0f);
	CHECK(list.sceneData.rtgiExtent.x == 6.0f);
	CHECK(list.sceneData.rtgiExtent.y == 2.0f);
	CHECK(list.sceneData.rtgiExtent.z == 6.0f);
}

TEST_CASE("fillRtgiParams：consume=false 落 grid.x == +0，res 仍为真实值（门关形态，变异⑤）") {
	FrameDrawList list;
	fillRtgiParams(list, probeTuning(false), glm::dvec3{1.0, 2.0, 3.0}, glm::dvec3{1.0, 2.0, 3.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiGrid.x == 0.0f);
	CHECK(std::signbit(list.sceneData.rtgiGrid.x) == false);  // 恰为 +0（不是 -0）
	CHECK(list.sceneData.rtgiGrid.y == 8.0f);
	CHECK(list.sceneData.rtgiGrid.z == 4.0f);
	CHECK(list.sceneData.rtgiGrid.w == 8.0f);
	CHECK(list.sceneData.rtgiAoParams.x == 1.0f);
	CHECK(list.sceneData.rtgiAoParams.y == 0.0f);
	CHECK(list.sceneData.rtgiAoParams.z == 0.0f);
	// w **不是** 0：它是常量缩放，与门无关（门关也写，尾区字节因此仍可预测）。
	CHECK(list.sceneData.rtgiAoParams.w == kRtgiSignalScale);
}

TEST_CASE("fillRtgiParams：aoParams 三枚独立位 x/y/z + w 恒为缩放常量（变异⑤b/⑤d）") {
	// 三条臂各只置一枚非零 ⟹ 「都写 x」「x↔y」「y↔z」「把 z 也写进 x」四种串位必错其中一条；
	// 两条臂分不出三合一，所以三条都在。语义：
	//   x = **AO 通道编码**（1 = SSAO / 2 = RTAO，唯一产地 `aoModeSceneValue`；决定 shader 侧
	//       的施加点：1 乘 IBL 漫反射、2 乘 GI 间接漫反射）
	//   y = 🔴 debug-only rtgi.direct_gt（GI 改采 binding 47）
	//   z = 实时消费门（GI 改采 binding 52 的 rtgi_signal 并乘 π）
	//   w = kRtgiSignalScale（半→全 uv 换算，消费者不在 shader 里写死）
	// 🔴 x 用**两值**（1/2）而不是 0/1：臂 b 写 2 而 y 写 1 ⟹ 「x↔y 互换」在这条臂上读出
	// {1,2,0,w} ≠ {2,1,0,w} 当场红；若 x 也只有 0/1，两值互换在「两个都真」之外**分不出来**。
	FrameDrawList a;
	fillRtgiParams(a, probeTuning(true), glm::dvec3{0.0}, glm::dvec3{0.0}, /*aoMode=*/1.0f, /*directGt=*/false);
	CHECK(a.sceneData.rtgiAoParams == glm::vec4{1.0f, 0.0f, 0.0f, kRtgiSignalScale});
	FrameDrawList b;
	fillRtgiParams(b, probeTuning(true), glm::dvec3{0.0}, glm::dvec3{0.0}, /*aoMode=*/2.0f, /*directGt=*/true);
	CHECK(b.sceneData.rtgiAoParams == glm::vec4{2.0f, 1.0f, 0.0f, kRtgiSignalScale});
	// 实时臂：只有 z = 1（x/y 必须仍是 0 —— 门开消费**不**顺带选 AO 通道或打开 direct-GT）。
	FrameDrawList c;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = true;
		fillRtgiParams(c, t, glm::dvec3{0.0}, glm::dvec3{0.0}, 0.0f, false);
	}
	CHECK(c.sceneData.rtgiAoParams == glm::vec4{0.0f, 0.0f, 1.0f, kRtgiSignalScale});
	// 反向对照：realtimeConsume = false 时 z 恰为 +0（不是 -0 / 不是脏值）——门关逐位不变的
	// 机器形态就是这一枚位。
	FrameDrawList off;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = false;
		fillRtgiParams(off, t, glm::dvec3{0.0}, glm::dvec3{0.0}, 1.0f, false);
	}
	CHECK(off.sceneData.rtgiAoParams.z == 0.0f);
	CHECK(std::signbit(off.sceneData.rtgiAoParams.z) == false);
	// 缩放常量本身（改了它 = 信号档变了，消费者与装饰器同时跟着走）。
	// 🔴 2026-11-16 起这里**不再钉档位数值**（原先是 `CHECK(kRtgiSignalScale == 0.5f)`）：
	//   本文件的其余断言全部吃 `kRtgiSignalScale` 本体（上面那几条 `aoParams == {…, kRtgiSignalScale}`），
	//   所以"消费者跟着常量走"这件事已经被钉住了；再钉一次数值只会让**合法的换档**（信号分辨率
	//   实验 / §5 的四分之一降级）必须先来删这条。档位数值的对账在
	//   `tests/test_restir_gi.cppm` 的「RTGI 信号档单一来源」——那里比的是 CPU 与 shader 两侧
	//   是不是**同一个数**，而那是真正会静默出错的地方。
	CHECK(isExactIntegerSignalTier(kRtgiSignalScale, kRtgiSignalDownscale));
}

TEST_CASE("fillRtgiParams：surfaceParams 门关写零 / 门开 yzw = 渲染原点 − RT 原点（double 域，变异⑤c）") {
	// 门关臂：surfaceConsume = false ⟹ **整枚 vec4 恰为 0**（哪怕 rtOrigin 是非零脏值——
	// 「门关不写脏值」钉的是「门关路径的 scene data 字节可预测」；只钉 x 会放过 yzw 漏写 0）。
	FrameDrawList off;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = false;
		t.rtOrigin = glm::dvec3{7.5, -3.25, 11.0};
		fillRtgiParams(off, t, glm::dvec3{1.0, 2.0, 3.0}, glm::dvec3{1.0, 2.0, 3.0}, 1.0f, false);
	}
	CHECK(off.sceneData.rtgiSurfaceParams == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	// 门开臂：x = 1，yzw = origin − rtOrigin 逐位（小工作点，期望值闭式手算）。
	FrameDrawList on;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = true;
		t.rtOrigin = glm::dvec3{0.5, -0.25, 2.0};
		fillRtgiParams(on, t, glm::dvec3{1.25, 0.75, -0.5}, glm::dvec3{1.25, 0.75, -0.5}, 1.0f, false);
	}
	CHECK(on.sceneData.rtgiSurfaceParams.x == 1.0f);
	CHECK(on.sceneData.rtgiSurfaceParams.y == 0.75f);   // 1.25 − 0.5
	CHECK(on.sceneData.rtgiSurfaceParams.z == 1.0f);    // 0.75 − (−0.25)
	CHECK(on.sceneData.rtgiSurfaceParams.w == -2.5f);   // −0.5 − 2.0
	// 远工作点阳性对照（变异④同族）：1e6 附近的差是小量，先在 float 里做差会被吃光。
	FrameDrawList far;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = true;
		t.rtOrigin = glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0};
		fillRtgiParams(far, t, glm::dvec3{1'000'000.5, 1'000'000.25, 999'999.5}, glm::dvec3{1'000'000.5, 1'000'000.25, 999'999.5}, 1.0f, false);
	}
	CHECK(far.sceneData.rtgiSurfaceParams.y == 0.5f);
	CHECK(far.sceneData.rtgiSurfaceParams.z == 0.25f);
	CHECK(far.sceneData.rtgiSurfaceParams.w == -0.5f);
	// 串位对照：surfaceParams 与 aoParams/grid 互不侵犯（consume 两枚位各写各的）。
	// aoParams 的 w = 常量（与门无关），z 在 realtimeConsume = false 时恰为 0；
	// x = 本臂传入的 AO 通道编码（1 = ssao），它**不随** surfaceConsume / 远原点变。
	CHECK(far.sceneData.rtgiGrid.x == 1.0f);
	CHECK(far.sceneData.rtgiAoParams == glm::vec4{1.0f, 0.0f, 0.0f, kRtgiSignalScale});
}

TEST_CASE("fillRtgiParams：rtgiGridShift = 渲染原点 − RT 原点，且**不受 surfaceConsume 门控**（债-187，变异⑪）") {
	// 为什么单独一条（不是把 surfaceParams 那条复制一遍）：这两枚 vec4 装的是**同一个差**，
	// 但门不同——`surfaceParams.yzw` 由 `surfaceConsume` 门控（门关写 0 是它有单测钉的既有契约），
	// `rtgiGridShift` **不门控**（消费者 = 接触阴影 rt 档 / RTAO / 点光阴影 / RTGI trace，与那道门正交）。
	// 🔴 债-187 的实际失效不在本函数，而在**装配层**：`RtgiGridTuning::rtOrigin` 以前只在
	// `runRtgiSurfaceConsume`（门 `rtgi.surface_probes_consume`，出厂关）里写 ⟹ 出厂态它是零值
	// 哨兵 ⟹ 本函数算出的"差"静默退化成渲染原点本身 ⟹ 射线原点偏一整枚 rtOrigin（实机 2.4–4.5 m）。
	// 本条因此钉两件事：① 这个差不许被别人的门吃掉（把 `rtgiGridShift` 也写成
	// `surfaceConsume ? … : 0` 这个"看起来对称"的变异当场红）；② 零值 rtOrigin 的形态是**可观察**
	// 的（第三臂），这样"装配层忘了灌 rtOrigin"在图像判据之外至少留下一条可跑的读数。
	constexpr glm::dvec3 kOrigin{1.25, 0.75, -0.5};
	constexpr glm::dvec3 kRtOrigin{0.5, -0.25, 2.0};
	// ① 门关臂（surfaceConsume = false）：surfaceParams 整枚为 0，而 rtgiGridShift **照写差**。
	FrameDrawList gateOff;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = false;
		t.rtOrigin = kRtOrigin;
		fillRtgiParams(gateOff, t, kOrigin, kOrigin, 1.0f, false);
	}
	CHECK(gateOff.sceneData.rtgiSurfaceParams == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	CHECK(gateOff.sceneData.rtgiGridShift == glm::vec4{0.75f, 1.0f, -2.5f, 0.0f});  // 期望闭式手算
	// ② 门开臂（surfaceConsume = true）：两枚字段必须**逐位相等**（同一个差的两个投影；
	// 任何一边自己减一次原点 / 少减一次，这一条就红——它钉的是"没有第二个真相源"）。
	FrameDrawList gateOn;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = true;
		t.rtOrigin = kRtOrigin;
		fillRtgiParams(gateOn, t, kOrigin, kOrigin, 1.0f, false);
	}
	CHECK(gateOn.sceneData.rtgiGridShift.x == gateOn.sceneData.rtgiSurfaceParams.y);
	CHECK(gateOn.sceneData.rtgiGridShift.y == gateOn.sceneData.rtgiSurfaceParams.z);
	CHECK(gateOn.sceneData.rtgiGridShift.z == gateOn.sceneData.rtgiSurfaceParams.w);
	CHECK(gateOn.sceneData.rtgiGridShift.w == 0.0f);  // 保留位恒 0（不是 -0，也不是脏值）
	// ③ 债-187 形态的读数：rtOrigin = 0 而渲染原点非零 ⟹ rtgiGridShift **等于渲染原点本身**
	// （不是 0、也不是差）。装配层因此必须保证「门开时 rtOrigin 非零」，本条只钉住退化形态可观察。
	FrameDrawList sentinel;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = false;
		t.rtOrigin = glm::dvec3{0.0, 0.0, 0.0};
		fillRtgiParams(sentinel, t, kOrigin, kOrigin, 1.0f, false);
	}
	CHECK(sentinel.sceneData.rtgiGridShift == glm::vec4{1.25f, 0.75f, -0.5f, 0.0f});
	CHECK(sentinel.sceneData.rtgiGridShift != glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	// ④ 远工作点（变异④同族）：差是小量、先在 float 里做差会被吃光。
	// 🔴 工作点必须选在 **float32 表示不了这个偏移**的地方，否则这条臂是摆设：
	// 1e6 处 ulp = 2^-3 ≈ 0.125，1e6+0.5 精确可表示 ⟹ 「先在 float 里减」与「double 里减」
	// 同值 ⟹ 实测该变异**绿**（本条第一版就栽在这里，是变异自检抓出来的）。
	// 1e7 处 ulp = 1.0 ⟹ 1e7+0.5 / +0.25 / −0.5 全部舍入到 1e7 ⟹ float-first 给出 (0,0,0)。
	FrameDrawList far;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = false;
		t.rtOrigin = glm::dvec3{10'000'000.0, 10'000'000.0, 10'000'000.0};
		fillRtgiParams(far, t,
			glm::dvec3{10'000'000.5, 10'000'000.25, 9'999'999.5},
			glm::dvec3{10'000'000.5, 10'000'000.25, 9'999'999.5}, 1.0f, false);
	}
	CHECK(far.sceneData.rtgiGridShift == glm::vec4{0.5f, 0.25f, -0.5f, 0.0f});
	// ⑤ 串位对照：rtgiGridShift 与两条布局占位互不侵犯（各写各的）。
	auto t5 = probeTuning(true);
	t5.rtOrigin = kRtOrigin;
	FrameDrawList mix;
	fillRtgiParams(mix, t5, kOrigin, kOrigin, 1.0f, false);
	CHECK(mix.sceneData.reservedGi0 == glm::vec4{0.0f});
	CHECK(mix.sceneData.reservedGi1 == glm::vec4{0.0f});
	CHECK(mix.sceneData.rtgiGridShift == glm::vec4{0.75f, 1.0f, -2.5f, 0.0f});
}

TEST_CASE("fillRtgiParams：prevRtgiGridShift = 上一帧原点 − RT 原点（债-211，方向 / 静止恒等 / 远工作点）") {
	// 变异红线：
	//  - 把 prevRtgiGridShift 写成当前 shift（逐字复制 rtgiGridShift）→ ①臂的精确值红；
	//  - 把 prevOrigin 与 origin 传反（减反方向）→ ②臂（swap）精确值红，且①臂的差向量反号；
	//  - 先在 float 里做差 → ③臂（1e7 远工作点）红（1e7 处 float ULP=1.0，0.5/0.25 被吃光）；
	//  - 静止机位两枚不等（比如写死 0）→ ④臂逐位相等红。
	constexpr glm::dvec3 kOrigin{1.25, 0.75, -0.5};
	constexpr glm::dvec3 kPrevOrigin{-0.5, 0.5, 1.5};
	constexpr glm::dvec3 kRtOrigin{0.5, -0.25, 2.0};
	// ① 跳点帧：prevShift = prevOrigin − rtOrigin = (−1.0, 0.75, −0.5)；
	//    curShift = origin − rtOrigin = (0.75, 1.0, −2.5)；差 = origin − prevOrigin = (1.75, 0.25, −2.0)。
	FrameDrawList jump;
	{
		auto t = probeTuning(false);  // 门关也要写（与当前 shift 同一条"无条件写"契约）
		t.rtOrigin = kRtOrigin;
		fillRtgiParams(jump, t, kOrigin, kPrevOrigin, 1.0f, false);
	}
	CHECK(jump.sceneData.rtgiPrevGridShift == glm::vec4{-1.0f, 0.75f, -0.5f, 0.0f});
	CHECK(jump.sceneData.rtgiGridShift == glm::vec4{0.75f, 1.0f, -2.5f, 0.0f});
	CHECK(jump.sceneData.rtgiPrevGridShift != jump.sceneData.rtgiGridShift);
	CHECK(jump.sceneData.rtgiGridShift.x - jump.sceneData.rtgiPrevGridShift.x == 1.75f);
	CHECK(jump.sceneData.rtgiGridShift.y - jump.sceneData.rtgiPrevGridShift.y == 0.25f);
	CHECK(jump.sceneData.rtgiGridShift.z - jump.sceneData.rtgiPrevGridShift.z == -2.0f);

	// ② 传反对照：origin / prevOrigin 互换 ⟹ 两枚字段恰好互换（方向不可含糊）。
	FrameDrawList swapped;
	{
		auto t = probeTuning(false);
		t.rtOrigin = kRtOrigin;
		fillRtgiParams(swapped, t, kPrevOrigin, kOrigin, 1.0f, false);
	}
	CHECK(swapped.sceneData.rtgiGridShift == jump.sceneData.rtgiPrevGridShift);
	CHECK(swapped.sceneData.rtgiPrevGridShift == jump.sceneData.rtgiGridShift);

	// ③ 远工作点：1e7 处 float ULP = 1.0 ⟹ 「先转 float 再减」会丢光小数；double 域仍给出精确小量。
	FrameDrawList far;
	{
		auto t = probeTuning(true);
		t.rtOrigin = glm::dvec3{10'000'000.0, 10'000'000.0, 10'000'000.0};
		fillRtgiParams(far, t,
			glm::dvec3{10'000'000.5, 9'999'999.75, 10'000'000.0},
			glm::dvec3{9'999'999.5, 10'000'000.25, 10'000'001.5}, 1.0f, false);
	}
	CHECK(far.sceneData.rtgiPrevGridShift == glm::vec4{-0.5f, 0.25f, 1.5f, 0.0f});
	CHECK(far.sceneData.rtgiGridShift == glm::vec4{0.5f, -0.25f, 0.0f, 0.0f});
	// 阳性对照：float 先收窄会把 9'999'999.5 / 10'000'000.25 / 10'000'001.5 量化掉（差值不是小量）。
	CHECK(static_cast<double>(static_cast<float>(9'999'999.5)) == 10'000'000.0);
	CHECK(static_cast<double>(static_cast<float>(10'000'000.25)) == 10'000'000.0);

	// ④ 静止 / 门关 / 无跳点：两枚 shift 逐位相等 ⟹ shader 的 prevSceneToScene 减 0 恒等。
	FrameDrawList still;
	{
		auto t = probeTuning(false);
		t.rtOrigin = kRtOrigin;
		fillRtgiParams(still, t, kOrigin, kOrigin, 1.0f, false);
	}
	CHECK(still.sceneData.rtgiPrevGridShift == still.sceneData.rtgiGridShift);
	CHECK(still.sceneData.rtgiPrevGridShift == glm::vec4{0.75f, 1.0f, -2.5f, 0.0f});
}

TEST_CASE("fillRtgiParams：finalParams.x = 标准 BRDF final 门（图事实），门关整枚写零（变异⑫）") {
	// 为什么单独一条（不复用 realtimeConsume 那条）：这枚位与 AO 模式、与 realtimeConsume 都
	// **正交**——它由「图里跑的是哪条臂」决定（`restirTraceDecorated && restirRestir`），
	// 而 realtimeConsume 只说「GI 改采实时信号」。两条臂各只置一枚 ⟹ 把它们接在一起或
	// 让 finalParams 吃 realtimeConsume 的变异当场红。
	// 🔴 语义（消费者 = light.frag / transparent.frag 的 GI 分支）：
	//     x == 1 ⟹ rtgi_diffuse_full 已是 **出射辐亮度**（BRDF·L·cos 已乘过），直接相加；
	//     x == 0 ⟹ 旧路径（辐照度 × albedo/π，或 × π 的 E→radiance 换算）。
	// 两边都乘一遍 albedo = 能量多乘一次 π·albedo；一边都不乘 = 少乘。两种都不可观察地
	// 「看着像 GI」，只有这条位 + 出厂锚能钉住。
	FrameDrawList off;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = true;  // 反向半边：实时消费开着也不许顺带把 final 门打开
		fillRtgiParams(off, t, glm::dvec3{0.0}, glm::dvec3{0.0}, 1.0f, false);
	}
	CHECK(off.sceneData.rtgiFinalParams == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	CHECK(std::signbit(off.sceneData.rtgiFinalParams.x) == false);  // 恰为 +0（门关逐位可预测）
	// 门开臂：只有 x = 1，yzw 恒 0（保留位不许写脏值——它是第 128..143 字节，出厂锚的
	// 「区外不动」判据看不到它，只有这里能钉）。
	FrameDrawList on;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = true;
		t.restirFinalBrdf = true;
		fillRtgiParams(on, t, glm::dvec3{0.0}, glm::dvec3{0.0}, 2.0f, false);
	}
	CHECK(on.sceneData.rtgiFinalParams == glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
	// 串位对照：finalParams 与 aoParams 互不侵犯（本臂 realtimeConsume 也开着 ⟹ aoParams.z = 1，
	// 而 x = 传入的 AO 通道编码 2；两枚位各写各的，谁也不吃掉谁）。
	CHECK(on.sceneData.rtgiAoParams == glm::vec4{2.0f, 0.0f, 1.0f, kRtgiSignalScale});
	CHECK(on.sceneData.rtgiGrid.x == 1.0f);
}

TEST_CASE("RTGI 网格采样坐标：含两端点格点 → 3D 纹理纹素中心（shader uvw 公式的 CPU 镜像）") {
	// shader 侧（light.frag rtgiIrradiance）：
	//   t = saturate((P − origin) / extent)；uvw = (t·(res − 1) + 0.5) / res
	// 这里用**同一个式子**（独立手写，不调用 shader）验证：第 i 个格点的世界坐标恰映射到
	// 第 i 个纹素的中心（uvw·res − 0.5 == i）。格点定义（含两端点）来自 rtgi_bake 的纯函数。
	RtgiGridParams p;
	p.aabbMin = glm::dvec3{-3.5, 3.5, -4.5};
	p.aabbMax = glm::dvec3{2.5, 5.5, 1.5};
	p.resX = 8;
	p.resY = 4;
	p.resZ = 8;
	const glm::dvec3 lo = p.aabbMin;
	const glm::dvec3 ext = p.aabbMax - p.aabbMin;
	const auto uvwOf = [&](const glm::dvec3& pos) {
		const glm::dvec3 t = glm::clamp((pos - lo) / ext, glm::dvec3{0.0}, glm::dvec3{1.0});
		const glm::dvec3 res{static_cast<double>(p.resX), static_cast<double>(p.resY),
			static_cast<double>(p.resZ)};
		return (t * (res - glm::dvec3{1.0}) + glm::dvec3{0.5}) / res;
	};
	for (uint32_t iy = 0; iy < p.resY; ++iy) {
		for (uint32_t ix : {0u, 1u, 3u, 7u}) {
			const glm::dvec3 pos = gridProbePosition(p, ix, iy, 0u);
			const glm::dvec3 uvw = uvwOf(pos);
			// uvw·res − 0.5 = 纹素下标（浮点容差 1e-9；double 域）
			CHECK(std::abs(uvw.x * p.resX - 0.5 - static_cast<double>(ix)) < 1e-9);
			CHECK(std::abs(uvw.y * p.resY - 0.5 - static_cast<double>(iy)) < 1e-9);
			CHECK(std::abs(uvw.z * p.resZ - 0.5 - 0.0) < 1e-9);
			// 采样坐标必须落在 [0,1]（共享 sampler 的 REPEAT 到不了这里）
			CHECK(uvw.x >= 0.0);
			CHECK(uvw.x <= 1.0);
			CHECK(uvw.y >= 0.0);
			CHECK(uvw.y <= 1.0);
			CHECK(uvw.z >= 0.0);
			CHECK(uvw.z <= 1.0);
		}
	}
	// 阳性对照：盒外位置被 saturate 到边缘纹素中心（不是越界 wrap）
	const glm::dvec3 outside = uvwOf(p.aabbMin - glm::dvec3{10.0});
	CHECK(std::abs(outside.x * p.resX - 0.5) < 1e-9);
	// 反向：中点（第 0.5 格间距）落在两个纹素中心之间（三线性真的在插值，不是最近邻）
	const glm::dvec3 mid = uvwOf(gridProbePosition(p, 0u, 0u, 0u)
		+ (gridProbePosition(p, 1u, 0u, 0u) - gridProbePosition(p, 0u, 0u, 0u)) * 0.5);
	CHECK(std::abs(mid.x * p.resX - 0.5 - 0.5) < 1e-9);
}

// ─── 写侧（序列化）：SceneFrameData 的十条 vec4 → scene data 尾区那 160 字节 ──────────────
//
// 🔴 这一整段是**事后补的**，因为它本来能挡住 M1-B 现场那颗雷，而它当时不存在：
// `fillRtgiParams` 把三条字段写进了 `SceneFrameData`（本文件早就在测这一层，全绿），
// 而 vkrenderer 把 `SceneFrameData` 拼成 `RtgiParamsBlock` 的**聚合初始化列表**停在旧的五条
// ⟹ 没列出来的三条被**静默零初始化** ⟹ shader 读到全零，而 errors=0、VVL 0、反射 0 问题、
// 本文件上面全部用例绿。「填值对了、写字节漏了」这一段以前**没有任何判据**——(a) 钉的是布局，
// (b)(c)(d) 钉的是填值，中间那一跳（结构体 → staging 字节）没人看。
// 现在的写法是整块 memcpy（漏字段变成编译期 static_assert 红），本段钉的是它剩下的两半：
// **落点**（第 i 条必须落在第 i 格）与**边界**（不许越出这 144B）。

namespace {

/** 十条互不相同的哨兵（含负数与 0 分量，见下面用例里对 0 的那条特殊处理）。 */
struct RtgiSentinels {
	std::array<glm::vec4, 10> values;
};

RtgiSentinels makeSentinels() {
	return RtgiSentinels {{
		glm::vec4{1.5f, 2.5f, 3.5f, 4.5f},      // grid
		glm::vec4{-5.5f, -6.5f, -7.5f, -8.5f},  // origin
		glm::vec4{9.5f, 10.5f, 11.5f, 12.5f},   // extent
		glm::vec4{13.5f, 14.5f, 15.5f, 16.5f},  // aoParams
		glm::vec4{-17.5f, -18.5f, -19.5f, -20.5f},  // surfaceParams
		glm::vec4{21.5f, 22.5f, 23.5f, 24.5f},  // reservedGi0
		glm::vec4{8.0f, 6.0f, 16.0f, 14.0f},    // reservedGi1
		glm::vec4{-25.5f, -26.5f, -27.5f, 0.0f},  // rtgiGridShift（w 恒 0，与生产侧一致）
		glm::vec4{27.5f, 28.5f, -29.5f, 30.5f},  // finalParams（哨兵写满四格：本条测的是落点，
		                                          //   不是「生产侧 yzw 恒 0」——那是填值用例钉的）
		glm::vec4{31.5f, -32.5f, 33.5f, 0.0f},  // prevRtgiGridShift（w 恒 0，与生产侧一致）
	}};
}

/** 把 SceneFrameData 的十条按哨兵填好（顺序 = 契约声明序，与 makeSentinels 一一对应）。 */
void fillSentinels(SceneFrameData& sd, const RtgiSentinels& s) {
	sd.rtgiGrid = s.values[0];
	sd.rtgiOrigin = s.values[1];
	sd.rtgiExtent = s.values[2];
	sd.rtgiAoParams = s.values[3];
	sd.rtgiSurfaceParams = s.values[4];
	sd.reservedGi0 = s.values[5];
	sd.reservedGi1 = s.values[6];
	sd.rtgiGridShift = s.values[7];
	sd.rtgiFinalParams = s.values[8];
	sd.rtgiPrevGridShift = s.values[9];
}

/** 读回 staging 里第 i 格（16B）。期望值 = 上面手抄的**声明序**，不是被测码。 */
glm::vec4 readVec4At(const std::vector<std::byte>& staging, uint32_t byteOffset) {
	glm::vec4 out {};
	std::memcpy(&out, staging.data() + byteOffset, sizeof(out));
	return out;
}

}  // namespace

TEST_CASE("writeRtgiRegion：十条各填不同哨兵 ⟹ 逐 16B 落点 + 区外不动（⑧⑨ 红点）") {
	// 期望值出处 = scene.slang `RtgiParamsBlock` 的**声明序**（本文件上面那十条手抄偏移镜像
	// 已经把序钉死：grid/origin/extent/aoParams/surfaceParams/reservedGi0/reservedGi1/rtgiGridShift/finalParams/prevRtgiGridShift）。
	const RtgiSentinels s = makeSentinels();
	SceneFrameData sd;
	fillSentinels(sd, s);

	std::vector<std::byte> staging(kSceneDataBytes, std::byte {0});
	writeRtgiRegion(staging, sd);

	for (size_t i = 0; i < s.values.size(); ++i) {
		INFO("第 " << i << " 条 @+" << (i * 16u) << "B");
		CHECK(readVec4At(staging, kSceneDataRtgiOffset + static_cast<uint32_t>(i) * 16u)
			== s.values[i]);
	}
	// 🔴 区外一字节都不许动：往前越界写进**簇区间表**（meshlet 的每簇范围），往后越界写进
	//    B1a 新增的 ObjectSkin 表（不再是 staging 之外，但同样是"某个区读到隔壁"）。
	CHECK(std::all_of(staging.begin(), staging.begin() + kSceneDataRtgiOffset,
		[](const std::byte b) { return b == std::byte {0}; }));
	CHECK(std::all_of(staging.begin() + kSceneDataRtgiOffset + kSceneDataRtgiBytes,
		staging.end(), [](const std::byte b) { return b == std::byte {0}; }));
}

TEST_CASE("🔴 回归锚：只写 reservedGi0（其余全零）⟹ 第 80..95 字节必须非零（⑩ = M1-B 那颗雷）") {
	// 这一条把上面那条的通用判据**收窄成现场那次失效的形状**：那条字段落在尾区的第 80 字节。
	// 旧写法（逐字段拼聚合初始化）漏列这一条时，上面那条也会红，但红在"第 5 条对不上"这种
	// 一般形态；本条直接问"那 16B 到没到 GPU"，失败信息一眼指向漏写字段。
	SceneFrameData sd;
	sd.reservedGi0 = glm::vec4 {1.0f, 0.1f, 0.1f, 0.0f};
	std::vector<std::byte> staging(kSceneDataBytes, std::byte {0});
	writeRtgiRegion(staging, sd);

	const glm::vec4 gate = readVec4At(staging, kSceneDataRtgiOffset + kSlangReservedGi0FieldOffset);
	CHECK(gate.x == 1.0f);  // 落点错了 = 写侧漏字段，shader 读到的全零无法区分于合法态
	CHECK(gate.y == 0.1f);
	CHECK(gate.z == 0.1f);
	// 反向半边：其余九条此刻必须仍是 0（整块拷贝若把源指针算错到隔壁字段，这里先红）
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangGridFieldOffset) == glm::vec4 {0.0f});
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangSurfaceParamsFieldOffset)
		== glm::vec4 {0.0f});
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangReservedGi1FieldOffset)
		== glm::vec4 {0.0f});
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangRtgiGridShiftFieldOffset)
		== glm::vec4 {0.0f});
	// 第九条（标准 BRDF final 门）也在「其余」里：它落在 rtgiGridShift 之后紧邻的 16B，
	// 源指针算偏一格正好写进它——本条就是那格的哨兵。
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangFinalParamsFieldOffset)
		== glm::vec4 {0.0f});
	CHECK(readVec4At(staging, kSceneDataRtgiOffset + kSlangPrevRtgiGridShiftFieldOffset)
		== glm::vec4 {0.0f});
}

// ── P2b：透射参数区（binding 56）的尾区镜像 ─────────────────────────────────────────────
// 变异红线：transmissionViewportOf 写成 (w,h,w,h)（不取倒数）→ 两条倒数断言红；
// 0 尺寸不守卫 → inf 断言红；区基址派生漂了 → 上面布局 static_assert 先红。
TEST_CASE("transmissionViewportOf：viewport=(w,h,1/w,1/h)，0 尺寸不产生 inf") {
	const glm::vec4 v = transmissionViewportOf(1280, 720);
	CHECK(v.x == 1280.0f);
	CHECK(v.y == 720.0f);
	CHECK(v.z == doctest::Approx(1.0f / 1280.0f));
	CHECK(v.w == doctest::Approx(1.0f / 720.0f));
	// shader 侧做的就是 svPosition.xy × zw ⟹ 乘回去必须是 1（像素 → uv 的口径判据）。
	CHECK(v.x * v.z == doctest::Approx(1.0f));
	CHECK(v.y * v.w == doctest::Approx(1.0f));
	const glm::vec4 zero = transmissionViewportOf(0, 0);  // 窗口最小化：按 1 处理，不出 inf/NaN
	CHECK(zero.x == 1.0f);
	CHECK(zero.y == 1.0f);
	CHECK(zero.z == 1.0f);
	CHECK(zero.w == 1.0f);
	// 契约宽与生成物同源（字段偏移由 scene_forward_types_generated 的 offsetof assert 钉）。
	CHECK(sizeof(TransmissionParamsBlock) == kSceneDataTransmissionBytes);
}

}  // namespace RGL
