module;
#include <doctest/doctest.h>

/**
 * test_camera_frame_dolly —— 相机帧驱动**推拉**的纯函数层 + system 推进层（门 `frame_dolly`）
 *
 * 被测 = ①闭式「位移 = 每帧量 × 帧号」（`frameDrivenCameraDolly`）；②`cameraSystem` 把这条闭式
 * 落成 `position`/`target` 的**同步平移**（朝向不动）；③它与 `frame_yaw` **共用一枚帧号**；
 * ④外部写入机位 = 天然新基准（RPC `POST /camera` 的语义）。
 *
 * 立命点：消费方是 `imgqa rtgi-motion` 的推拉档——它拿「相邻帧位移 ÷ 帧号差」反推激励是否在场、
 * 并在两臂的同一绝对帧号上逐像素对比。所以「位移是**帧号**的函数、不是调用次数的函数、更不是
 * dt 的函数」不是风格问题：dt 驱动 ⟹ 两个进程跑的不是同一条机位序列 ⟹ 整张 A/B 表作废
 * （同 frame_yaw 那族的地基，先例 = test_camera_frame_yaw / test_scene_spin）。
 *
 * ## 期望值出处（独立于被测实现）
 *  - 闭式与逐分量期望 = 手算 `p0 + n·d·forward`；步长取 **2^-9**（二进制精确）⟹ double 域里
 *    累加/相减/乘法全无不精确舍入 ⟹ 断言写成**恰等**，不靠容差。
 *  - 「推的方向」的期望 = 导出符号 `cameraForward` / 「target−position 归一化」这一**契约**本身
 *    （门要的正是「沿渲染器实际用的那条视线」）。这里**不是**抄实现体求值：抄进来会退化成
 *    「用被测码验被测码」，而 cameraForward 自身另有文档钉住的闭式（yaw=0,pitch=0 ⟹ (0,0,−1)）。
 *  - 出厂交付机位（yaw=pitch=0、position (0,0,3)、target (0,0,0)）下 forward **恰为** (0,0,−1)
 *    （x 分量 = −sin(0)·cos(0) = −0.0，加到有限数上不改变它 ⟹ 连 x 都能断言恰等）。
 *
 * ## 变异红线（哪条变异让我红；主 agent 的质检变异形态可与本处不同）
 *  M1 闭式 `*` 改 `+`、或 `frameIndex` 改 `frameIndex−1` → 组 1 的零点/首帧/闭式三条独立红。
 *  M2 落库改成「每帧加常数 `frameDolly`」（丢掉两次纯函数求值相减的记账）→ 组 2-B 红
 *     （帧号一次跳两帧时位移只走一帧 = 机位不再是帧号的函数，G1 的 Δ/Δ帧号反推当场失真）。
 *  M3 `applyFrameDrivenDolly` 里只写 `position` 不写 `target` → 组 2-A 的「aim 向量逐位不变」红
 *     （= 朝向被改了，推拉退化成绕眼公转）。
 *  M4 `applyFrameDrivenMotion` 的两处 `applyFrameDrivenYaw` / `applyFrameDrivenDolly` 各自
 *     `yawFrameIndex += 1u` → 组 4-A 红（计数器 4 ≠ 2）；只留 yaw 那一处、dolly 不推进
 *     → 组 2-A 红（首帧不推 = 位移比帧号慢一帧，`frameDrivenYawPin` 的「先加后用」漂成一帧）。
 *  M5 `applyFrameDrivenMotion` 里把 dolly 挪到 yaw **之前** → 组 4-B 红（首帧沿**上一帧**的
 *     视线推，位移的 x 分量应为 −d·sin(0.2) 而实际为 0）。
 *  M6 改成「锚定式落库」（`position = 起始机位 + dir·s(index)`）→ 组 5 红（RPC 写入被下一帧
 *     覆盖 = 外部写机位静默失效，正是 yaw 那条要靠重定基判据才躲开的坑）。
 *  M7 出厂默认被翻成非 0（`Camera::frameDolly = 0.0` → `0.001`）→ `camera_config：frame_dolly`
 *     的「缺字段回落 0」断言红 + 组 2/3/4/5 全红（默认值就是逐位不变锚的载体）。
 *     ⚠ 反过来说清楚一条**等价变异**（省后来人一轮）：把 `applyFrameDrivenDolly` 首行的
 *     `if (frameDolly == 0.0) return;` 改成恒不成立，**测试测不出**——门关时 `delta = want −
 *     dollyApplied = 0`，第二道早退照样挡住，无可观测差。那道早退是「门红线：不进任何算术」的
 *     意图声明（性能/审计面），不是判据；真正拦住「门默认开」的是 M7 与交付截图逐位锚。
 *  M8 首行早退删掉（两门都关也自增计数器）→ 组 3-B 红（yawFrameIndex 被无关帧推进）。
 *  M9 `dollyDirection` 的 trackball 分支改成也用 `cameraForward` → 组 6-A 红（trackball 下 yaw
 *     是死字段，沿它推 = 激励方向与画面无关）；退化守卫 `> 1e-9` 改成 `>= 0.0`（恒不触发）
 *     → 组 6-B 红（target 与 position 重合时猜出一个方向硬推）。
 *
 * ## 变异实跑记录（2026-11-13；工装 = 改坏 → 显式 `cmake --build --target kdx_tests` 并核对 RC
 * → 跑本文件 → **不带 -p 的 cp** 还原 → 重跑基线必须全绿）
 *  实跑红过：M1（`*`→`+`）、M2（丢记账，等价写法 `delta = frameDolly`）、M3、M4、M5、M6、M7
 *  （默认值翻 0.001）、M8、M9。**实跑出来的等价变异**：把 `applyFrameDrivenDolly` 的门关早退
 *  改成恒不成立 = 全绿（理由见上面 M7 那一格的反向说明）——登记为「已知测不出」，不当判据缺口。
 */
export module test_camera_frame_dolly;
import kdxentt;
import kdxglm;

import kdxstd;
import camera;
import test_support;  // testing::expectNear

namespace Knodax {

namespace {

/** 每帧位移取 **2^-9 米**（二进制精确 ⟹ double 域全程恰等，断言不靠容差）。 */
constexpr double kStep = 0.001953125;  // 2^-9

/** 一次驱动 cameraSystem 的最小 registry（只需 Camera；动作/跟随槽 ctx 可缺省）。 */
struct DollyRig {
	entt::registry rg;
	Camera& camera;

	DollyRig() : camera(rg.ctx().emplace<Camera>()) {}

	/** 跑一帧（dt 由调用方给：门与 dt 无关这条性质要靠「换 dt 序列结果不变」自证）。 */
	void frame(float dt) { cameraSystem(rg, dt); }
};

/** 交付形态的最小 fps 机位：position (0,0,3)、target (0,0,0)、yaw=pitch=0 ⟹ forward 恰 (0,0,−1)。 */
void setupFpsOnOrigin(Camera& camera, double frameDolly) {
	camera.mode = CameraMode::Fps;
	camera.position = glm::dvec3(0.0, 0.0, 3.0);
	camera.target = glm::dvec3(0.0, 0.0, 0.0);
	camera.yaw = 0.0f;
	camera.pitch = 0.0f;
	camera.up = glm::vec3(0.0f, 1.0f, 0.0f);
	camera.frameDolly = frameDolly;
}

}  // namespace

TEST_CASE("camera_frame_dolly：位移 = 每帧量 × 帧号（闭式手算；2 的幂 ⟹ 恰等）") {
	// 零点约定：帧 0 位移**恰为 0**（= 基准机位；跨进程对齐的零点，容不得 off-by-one）
	CHECK(frameDrivenCameraDolly(kStep, 0u) == 0.0);
	// 首帧（先加后用 ⟹ 第 1 帧）位移**恰为**每帧量：组 2-A 的机器形态，但先在纯函数层钉住
	CHECK(frameDrivenCameraDolly(kStep, 1u) == kStep);
	// 门关值（每帧量 = 0）：任何帧号都停在 0（门关 = 逐位不变的算术表达）
	CHECK(frameDrivenCameraDolly(0.0, 999u) == 0.0);
	// 一般帧号的闭式：期望值 = 数学式本身
	CHECK(frameDrivenCameraDolly(kStep, 2u) == 2.0 * kStep);
	CHECK(frameDrivenCameraDolly(kStep, 512u) == 1.0);  // 512·2^-9 = 1 精确
	// 负步长 = 沿视线拉远（同样闭式，不取绝对值）
	CHECK(frameDrivenCameraDolly(-kStep, 16u) == -16.0 * kStep);
	// 纯函数性：先大后小 vs 先小后大给出同一张表（堵「偷偷累积」——累积版两种遍历顺序
	// 的表必然不同，因为大帧号会把小帧号的返回值污染掉）。
	double forwardTable[17];
	double backwardTable[17];
	for (uint32_t i = 0; i <= 16u; ++i)
		forwardTable[i] = frameDrivenCameraDolly(kStep, i);
	for (int i = 16; i >= 0; --i)
		backwardTable[i] = frameDrivenCameraDolly(kStep, static_cast<uint32_t>(i));
	for (uint32_t i = 0; i <= 16u; ++i)
		CHECK(forwardTable[i] == backwardTable[i]);  // 逐位相同（同输入两次调用，无容差）
	// 精度账：10⁴ 帧 × 2e-3 米/帧 = 20 m，double 的 ULP ≈ 3.6e-15 ⟹ 连**相邻帧**的位移都
	// 不量化（871 px/rad 的机位上 1e-15 m 等于 0 px）。yaw 那条要专门算像素，这里不用。
	constexpr uint32_t n = 10000u;
	const double exact = kStep * static_cast<double>(n);
	CHECK(frameDrivenCameraDolly(kStep, n) == exact);
	CHECK(frameDrivenCameraDolly(kStep, n) - frameDrivenCameraDolly(kStep, n - 1u) == kStep);
}

TEST_CASE("camera_frame_dolly：cameraSystem 门开 = position/target 同步平移、朝向逐位不动") {
	// ── 2-A 三帧推进的逐分量闭式 ────────────────────────────────────────────────────
	DollyRig rig;
	setupFpsOnOrigin(rig.camera, kStep);
	const glm::dvec3 pos0 = rig.camera.position;
	const glm::dvec3 aim0 = rig.camera.target - rig.camera.position;  // 朝向的载体（不该被碰）
	const float yaw0 = rig.camera.yaw;
	const float pitch0 = rig.camera.pitch;
	const glm::vec3 up0 = rig.camera.up;
	for (uint32_t k = 0; k < 3u; ++k)
		rig.frame(0.016f);
	// 期望 = p0 + n·d·forward(0,0) = (0,0,3) − 3d·ẑ（手算；forward 恰 (−0,0,−1)，x 加 −0 不改值）
	CHECK(rig.camera.position == glm::dvec3(0.0, 0.0, 3.0 - 3.0 * kStep));
	CHECK(rig.camera.position.x == pos0.x);  // 反向半边：不该动的分量真的没动
	CHECK(rig.camera.position.y == pos0.y);
	CHECK(rig.camera.target == glm::dvec3(0.0, 0.0, -3.0 * kStep));  // target 同步平移（M3）
	CHECK(rig.camera.target - rig.camera.position == aim0);          // 朝向的载体逐位不变
	CHECK(rig.camera.yaw == yaw0);
	CHECK(rig.camera.pitch == pitch0);
	CHECK(rig.camera.up == up0);
	CHECK(rig.camera.yawFrameIndex == 3u);  // 门开 ⟹ 共享计数器每帧 +1（M4 的另一半）
	CHECK(rig.camera.dollyApplied == 3.0 * kStep);

	// ── 2-B 帧号一次跳两帧 ⟹ 位移也跳两帧（记账的存在理由；M2）─────────────────────
	// 「每帧加常数」的实现与「位移是帧号的函数」在这里分家：前者少推一帧。
	DollyRig jump;
	setupFpsOnOrigin(jump.camera, kStep);
	jump.frame(0.016f);  // 第 1 帧：dollyApplied = d，index = 1
	jump.camera.yawFrameIndex += 1u;  // 模拟帧号跳一格（计数器与渲染不同步 = 消费方读到的就是它）
	jump.frame(0.016f);
	// 期望 = 帧号 3 处的累计位移 3d（不是「两次调用 = 2d」）
	CHECK(jump.camera.position == glm::dvec3(0.0, 0.0, 3.0 - 3.0 * kStep));
	CHECK(jump.camera.dollyApplied == 3.0 * kStep);
}

TEST_CASE("camera_frame_dolly：与 dt 无关（换 dt 序列逐位相同）；门关 = 机位与计数器逐位不动") {
	// ── 3-A dt 无关：两条 dt 序列必须给出**逐位相同**的机位 ─────────────────────────
	// 阳性锚点：若实现掺进 `× dt`（速度的自然写法），这两组的 z 必然不同 ⟹ 本条红。
	// 用变化剧烈的 dt（0 / 1e-7 / 100）而不是只调小数点：掺 dt 的实现差得越明显越好归因。
	static constexpr float kDtA[6] = { 0.016f, 0.016f, 0.016f, 0.016f, 0.016f, 0.016f };
	static constexpr float kDtB[6] = { 0.0f, 1e-7f, 100.0f, 0.016f, 1.0f, 0.001f };
	DollyRig steady;
	DollyRig jitter;
	setupFpsOnOrigin(steady.camera, kStep);
	setupFpsOnOrigin(jitter.camera, kStep);
	for (uint32_t k = 0; k < 6u; ++k) {
		steady.frame(kDtA[k]);
		jitter.frame(kDtB[k]);
	}
	CHECK(jitter.camera.position == steady.camera.position);  // 逐位相同，无容差
	CHECK(jitter.camera.target == steady.camera.target);
	CHECK(jitter.camera.yawFrameIndex == steady.camera.yawFrameIndex);

	// ── 3-B 门关（出厂 frame_dolly = 0.0 且 frame_yaw = 0）：什么都别碰 ──────────────
	// 门红线的机器形态 = 交付截图逐位不变。阳性锚点：把门关早退删掉 ⟹ position 不动但
	// yawFrameIndex 被推进（红）；把 `== 0.0` 写成 `< 0.0` ⟹ position 被推（红，M7）。
	DollyRig off;
	setupFpsOnOrigin(off.camera, 0.0);
	off.camera.frameYaw = 0.0f;
	const glm::dvec3 posOff = off.camera.position;
	const glm::dvec3 tgtOff = off.camera.target;
	for (uint32_t k = 0; k < 5u; ++k)
		off.frame(0.016f);
	CHECK(off.camera.position == posOff);
	CHECK(off.camera.target == tgtOff);
	CHECK(off.camera.yawFrameIndex == 0u);  // 计数器也不推进（M8）
	CHECK(off.camera.dollyApplied == 0.0);
}

TEST_CASE("camera_frame_dolly：两门同开共用一枚计数器，且推拉吃**本帧**的 yaw") {
	// ── 4-A 共用计数器：两门都开时**每帧只 +1**（M4）─────────────────────────────────
	DollyRig rig;
	setupFpsOnOrigin(rig.camera, kStep);
	rig.camera.frameYaw = 0.2f;  // rad/帧（大角度：让「推的方向」两帧之间明显不同）
	for (uint32_t k = 0; k < 2u; ++k)
		rig.frame(0.016f);
	CHECK(rig.camera.yawFrameIndex == 2u);  // 各推一次会是 4（两枚时间轴 = 跨进程对齐失去基准）
	CHECK(rig.camera.yaw == frameDrivenCameraYaw(0.0f, 0.2f, 2u));
	CHECK(rig.camera.dollyApplied == 2.0 * kStep);

	// ── 4-B 首帧位移的方向 = **本帧** yaw 的视线（M5：dolly 挪到 yaw 之前就红）────────
	// 期望 = d · cameraForward(本帧姿态)。若实现先推后转，首帧方向 = 上一帧的 (0,0,−1)
	// ⟹ x 分量应为 −d·sin(0.2) 而实际为 0。
	DollyRig one;
	setupFpsOnOrigin(one.camera, kStep);
	one.camera.frameYaw = 0.2f;
	one.frame(0.016f);
	const glm::dvec3 wantStep = kStep * glm::dvec3(cameraForward(one.camera));
	const glm::dvec3 gotStep = one.camera.position - glm::dvec3(0.0, 0.0, 3.0);
	CHECK(gotStep == wantStep);
	CHECK(std::abs(gotStep.x) > 0.0);  // 反向半边：这里必须真的**有**侧向分量（不然上一条可被 0 骗过）
	// 手算复核：forward.x = −sin(yaw)·cos(pitch) = −sin(0.2)，pitch=0 ⟹ cos=1。用**相对**容差
	// 而不是恰等：`std::sin(0.2f)` 在本 TU 可能被常量折叠成与运行期 libm 不同的一位尾数，
	// 而这条断言要钉的是「方向 = 本帧 yaw 的视线、且真的有侧向分量」，不是 libm 的舍入。
	testing::expectNear(gotStep.x, -kStep * static_cast<double>(std::sin(0.2f)), 1e-6);
	// 累计（两帧）= 两个不同方向之和；target 同步 ⟹ aim 向量逐位不变（平移不改朝向）
	DollyRig two;
	setupFpsOnOrigin(two.camera, kStep);
	two.camera.frameYaw = 0.2f;
	const glm::dvec3 aim0 = two.camera.target - two.camera.position;
	glm::dvec3 wantSum{0.0, 0.0, 0.0};
	// 第 k 帧（1 起）的姿态 yaw = k·0.2 ⟹ 该帧位移 = d·forward(yaw_k)
	for (uint32_t k = 1u; k <= 2u; ++k) {
		two.frame(0.016f);
		CHECK(two.camera.yaw == frameDrivenCameraYaw(0.0f, 0.2f, k));
		wantSum += kStep * glm::dvec3(cameraForward(two.camera));
		// 这里**不能**写恰等：实现是 ((p0+s1)+s2)，本处是 (p0+(s1+s2))，浮点加法不结合 ⟹ 末位
		// 可差 1 ULP。恰等只用在「二元精确」的断言上（见文件头「期望值出处」）。
		testing::expectNear((two.camera.position - glm::dvec3(0.0, 0.0, 3.0)).x, wantSum.x, 1e-12);
		testing::expectNear((two.camera.position - glm::dvec3(0.0, 0.0, 3.0)).y, wantSum.y, 1e-12);
		testing::expectNear((two.camera.position - glm::dvec3(0.0, 0.0, 3.0)).z, wantSum.z, 1e-12);
		CHECK(two.camera.target - two.camera.position == aim0);
	}
}

TEST_CASE("camera_frame_dolly：RPC 写机位 = 天然新基准（写入不被下一帧吃掉）") {
	// 语义与 `frame_yaw` 那条**一致**：写入后第 k 帧机位 = 写入值 + 每帧量·(k − 落帧帧号)。
	// 差别只在机制：yaw 是绝对字段，必须「与期望值比对」才认得出外部写入；推拉落库的是增量，
	// 写入天然就是新基准。锚定式实现（position = 起始机位 + dir·s(帧号)）在这里红 = M6。
	DollyRig rig;
	setupFpsOnOrigin(rig.camera, kStep);
	for (uint32_t k = 0; k < 3u; ++k)
		rig.frame(0.016f);
	// 模拟 `/camera` 相机命令的写入顺序（position 先、target 后经 cameraAimAt 反推朝向）
	const glm::dvec3 written(5.0, 5.0, 5.0);
	rig.camera.position = written;
	cameraAimAt(rig.camera, glm::dvec3(5.0, 5.0, 0.0));  // 看向 −z：yaw/pitch 都变
	const glm::dvec3 writtenTarget = rig.camera.target;
	const float writtenYaw = rig.camera.yaw;
	const float writtenPitch = rig.camera.pitch;
	for (uint32_t k = 0; k < 2u; ++k)
		rig.frame(0.016f);
	// 起点 = **写入的机位**（不是原轨迹），增量 = 2 帧 × 每帧量，方向 = 新视线的累计
	const glm::dvec3 aim0 = writtenTarget - written;
	// 反向半边：真的在推（写入后原地不动 = M6 锚定式实现被下一帧覆盖的形态，也是「键没生效」的形态）
	CHECK(rig.camera.position.z != written.z);
	CHECK(std::abs(rig.camera.position.z - written.z) == 2.0 * kStep);
	CHECK(rig.camera.dollyApplied == 5.0 * kStep);  // 记账继续（3 帧旧 + 2 帧新）
	// 期望 = 写入机位 + Σ_{k=1,2} d·forward(写入后姿态)；朝向没被门碰过，所以逐帧同向
	const glm::dvec3 want = written + 2.0 * kStep * glm::dvec3(cameraForward(rig.camera));
	CHECK(rig.camera.position == want);
	CHECK(rig.camera.yaw == writtenYaw);    // 门不改朝向（推拉只平移）
	CHECK(rig.camera.pitch == writtenPitch);
	CHECK(rig.camera.target - rig.camera.position == aim0);  // aim 向量逐位不变
}

TEST_CASE("camera_frame_dolly：trackball 沿 normalize(target−position) 推；退化时不猜方向") {
	// ── 6-A trackball：yaw 是死字段 ⟹ 方向必须吃 position→target ────────────────────
	// （M9：改成 cameraForward 时，本用例的 yaw 与视线**不同向**，红在逐分量期望上。）
	DollyRig rig;
	rig.camera.mode = CameraMode::Trackball;  // 结构默认值就是 trackball
	rig.camera.position = glm::dvec3(0.0, 0.0, 3.0);
	rig.camera.target = glm::dvec3(0.0, 0.0, 0.0);
	rig.camera.yaw = 1.0f;  // **故意**与视线不一致：沿它推就露馅
	rig.camera.pitch = 0.5f;
	rig.camera.frameDolly = kStep;
	const glm::dvec3 aim0 = rig.camera.target - rig.camera.position;
	const glm::vec3 up0 = rig.camera.up;
	rig.frame(0.016f);
	// 期望 = p0 + d·normalize(target−position) = (0,0,3) − d·ẑ（这里归一化是精确的：3.0 与 1.0）
	CHECK(rig.camera.position == glm::dvec3(0.0, 0.0, 3.0 - kStep));
	CHECK(rig.camera.target == glm::dvec3(0.0, 0.0, -kStep));
	CHECK(rig.camera.target - rig.camera.position == aim0);  // 公转半径与朝向都不动
	CHECK(rig.camera.up == up0);
	CHECK(rig.camera.yaw == 1.0f);  // 死字段仍是死字段：门不借它改姿态

	// ── 6-B 退化（target 与 position 重合）：本帧不推，**不猜方向** ──────────────────
	// 反向用例：把守卫改成恒真（`>= 0.0`）后 normalize 出 NaN，机位序列变成 NaN —— 那会被
	// 消费方读成「相机没动」而不是「机位坏了」，所以必须停在原地。
	DollyRig deg;
	deg.camera.mode = CameraMode::Trackball;
	deg.camera.position = glm::dvec3(1.0, 2.0, 3.0);
	deg.camera.target = deg.camera.position;
	deg.camera.frameDolly = kStep;
	for (uint32_t k = 0; k < 3u; ++k)
		deg.frame(0.016f);
	CHECK(deg.camera.position == glm::dvec3(1.0, 2.0, 3.0));
	CHECK(deg.camera.target == glm::dvec3(1.0, 2.0, 3.0));
	// 记账继续（不退化成「攒一帧大跳」）：恢复非退化后**每帧只走一步**，没有回溯性补偿。
	deg.camera.target = glm::dvec3(1.0, 2.0, 0.0);
	deg.frame(0.016f);
	CHECK(deg.camera.dollyApplied == 4.0 * kStep);
	CHECK(deg.camera.position == glm::dvec3(1.0, 2.0, 3.0 - kStep));
	CHECK(deg.camera.position.y == 2.0);
}

TEST_CASE("camera_frame_dolly：往返推拉门（正弦闭式、零点/周期、与 dt 无关、朝向不变）") {
	// 闭式：amp·sin(2π·i/P)；帧 0 返回 0；周期 P 处同相位；amp=0/period≤0 为门关。
	constexpr double kAmp = 0.5;
	constexpr double kPeriod = 16.0;
	CHECK(frameDrivenCameraDollyOsc(kAmp, kPeriod, 0u) == 0.0);
	testing::expectNear(frameDrivenCameraDollyOsc(kAmp, kPeriod, 8u), 0.0, 1e-12, 1e-12);
	CHECK(frameDrivenCameraDollyOsc(kAmp, kPeriod, 4u) > 0.0);
	CHECK(frameDrivenCameraDollyOsc(kAmp, kPeriod, 12u) < 0.0);
	CHECK(frameDrivenCameraDollyOsc(0.0, kPeriod, 4u) == 0.0);
	CHECK(frameDrivenCameraDollyOsc(kAmp, 0.0, 4u) == 0.0);
	testing::expectNear(frameDrivenCameraDollyOsc(kAmp, kPeriod, 1u),
		kAmp * std::sin(2.0 * 3.14159265358979323846 / kPeriod), 1e-12);
	testing::expectNear(frameDrivenCameraDollyOsc(kAmp, kPeriod, 1u),
		frameDrivenCameraDollyOsc(kAmp, kPeriod, 17u), 1e-12);
	// system 推进：position/target 同步平移、朝向逐位不变、与 dt 无关、周期后回原位。
	DollyRig a;
	DollyRig b;
	for (auto* rig : { &a, &b }) {
		setupFpsOnOrigin(rig->camera, 0.0);
		rig->camera.frameDollyAmplitude = kAmp;
		rig->camera.frameDollyPeriod = kPeriod;
	}
	const glm::dvec3 pos0 = a.camera.position;
	const glm::dvec3 aim0 = a.camera.target - a.camera.position;
	a.frame(0.016f);
	b.frame(0.5f);
	CHECK(a.camera.position == b.camera.position);
	CHECK(a.camera.target == b.camera.target);
	CHECK(a.camera.target - a.camera.position == aim0);
	CHECK(a.camera.position != pos0);  // 阳性锚点：首帧真的动了
	CHECK(a.camera.frameDollyAmplitude == kAmp);
	for (uint32_t i = 1; i < 16u; ++i)
		a.frame(0.016f);
	testing::expectNear(a.camera.position.z, pos0.z, 1e-12);  // 一周期回到基准（z 分量）
	// 门关：amp=0 且线性 dolly=0 ⇒ 位置/计数器都不动。
	DollyRig off;
	setupFpsOnOrigin(off.camera, 0.0);
	const glm::dvec3 offPos = off.camera.position;
	for (uint32_t i = 0; i < 4u; ++i)
		off.frame(0.016f);
	CHECK(off.camera.position == offPos);
	CHECK(off.camera.yawFrameIndex == 0u);
}

TEST_CASE("camera_frame_dolly：freezeFrameDriven 重载（暂停 0 步帧冻结帧驱动相机；阶段 1B）") {
	// 阳性锚点：3 参重载 freeze=true 时 yaw/dolly 与计数器都不动；freeze=false 与 2 参版等价。
	// 反向：freeze 被忽略 ⟹ 冻结帧里 yawFrameIndex 仍 +1 / position 仍被推 ⟹ 本用例红。
	DollyRig rig;
	setupFpsOnOrigin(rig.camera, kStep);
	rig.camera.frameYaw = 0.125f;
	rig.camera.yawBase = 0.0f;
	rig.camera.yaw = 0.0f;
	cameraSystem(rig.rg, 0.016f, false);  // 首帧（先加后用）：index=1, yaw=0.125
	CHECK(rig.camera.yawFrameIndex == 1u);
	CHECK(rig.camera.yaw == 0.125f);
	const glm::dvec3 pos1 = rig.camera.position;
	const double applied1 = rig.camera.dollyApplied;
	for (int i = 0; i < 4; ++i)
		cameraSystem(rig.rg, 0.0f, true);  // 暂停 0 步帧 ×4：全部冻结
	CHECK(rig.camera.yawFrameIndex == 1u);
	CHECK(rig.camera.yaw == 0.125f);
	CHECK(rig.camera.position == pos1);
	CHECK(rig.camera.dollyApplied == applied1);
	cameraSystem(rig.rg, 0.016f, false);  // 下一活动帧恢复推进
	CHECK(rig.camera.yawFrameIndex == 2u);
	CHECK(rig.camera.yaw == 0.25f);
	CHECK(rig.camera.position != pos1);
	// 2 参重载保持旧语义（全推进）——既有单测/外部调用不被新重载改变。
	DollyRig legacy;
	setupFpsOnOrigin(legacy.camera, kStep);
	for (int i = 0; i < 3; ++i)
		legacy.frame(0.0f);
	CHECK(legacy.camera.yawFrameIndex == 3u);
	CHECK(legacy.camera.position.z == 3.0 - 3.0 * kStep);
}

}  // namespace Knodax
