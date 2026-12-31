module;
export module camera;
import kdxentt;
import kdxglm;

import kdxstd;
import kdxlogger;
import input_types;  // InputActions / ActionValue（相机只认动作，不再认识任何 SDL 键码）
import coordinate_rebase;  // 批 4 第二刀：toRelative 的点版重载（view 的 eye/target 减渲染原点）
import coordinate_space;   // Origin<SpaceRender>（债-219 刀B：渲染原点身份）
import control_dispatch;  // 跟随相机的 ControlRequest/ControlOwner（控制收敛，不再是第二套相机权威）

namespace Knodax {

/** 相机交互模式（config 加载期设定，运行期不变）：Trackball = 绕 target 公转；Fps = 自由飞行。 */
export enum class CameraMode {
	Trackball,
	Fps,
};

/**
 * 相机跟随目标槽（registry context；上层每帧写，内核只认一个世界点）。
 *
 * 这是**姿态更新**而不是第二个相机权威：轨道/缩放/朝向公式完全复用，follow 只改
 * target/position 的平移来源（设计稿 §5）。valid=false = 本帧完全不动（逐位）。
 * smoothing=0 = 硬跟随（一帧到位）；>0 = 指数平滑，与帧率无关。
 */
export struct CameraFollowTarget {
	glm::dvec3 point{0.0};
	bool valid = false;
	float smoothing = 10.0f;  ///< 1/s
};

/**
 * 相机姿态：yaw/pitch 表示朝向（yaw=0, pitch=0 → forward=(0,0,-1)）。
 * trackball 模式下相机绕 target 公转（object 始终居屏中心）：拖拽旋转
 * position-target 偏移向量（与携带的 up 同步），view 矩阵经
 * lookAt(position, target, up) 保持朝向 target；yaw/pitch 拖拽中不更新，
 * 仅 config 加载期由初始 position→target 方向反推一次（见 camera_config）。
 * fps 模式下 target 不参与计算（自由飞行，forward/up 由 yaw/pitch 推导）。
 * @note 项目启用 GLM_FORCE_RADIANS，glm::radians() 是恒等函数，角度→弧度必须手动换算。
 */
export struct Camera {
	// ── 位置/注视点是**绝对层**（double，唯一真相源；相对坐标计划批 2 第一刀）──
	// 为什么是 double：位置这条数据将来要喂 origin rebasing（批 3 的「绝对 → 相对」换算），
	// 而 float32 存不下「绝对世界坐标 + 长时间 dt 逐帧累加」（债-146）。
	// 🔴 本刀**只换类型、不改任何数值路径**：所有交给 glm（lookAt / 拖拽 / 日志）的算术仍在
	// float32 做，在边界处显式 `glm::vec3(...)` 收窄（值本来就来自 float32，收窄是精确的）。
	// 落库形态（cameraView 产 float mat4）不变 ⟹ 交付截图逐位不变。
	// ⚠ 批 4 第二刀起 cameraView 的边界收窄变成「先减渲染原点再收窄」（门关 = 原点 0，
	// 仍是一次精确收窄，上面的逐位结论不变）。
	// 🔴 **上面那句「所有算术仍在 float32 做」已被债-151 的实测推翻，2026-10-26 改准**：
	// 「两个绝对层量各自先收窄、再相减」不是"精确收窄"，而是**用一个 0.0625 m 的格子去量一个
	// 几米长的差向量**（|p| = 1e6 处 float32 的 ULP = 0.0625 m）——视向角因此偏 0.20°，画面整体
	// 平移 ~5 px（门关门开同吃，因为收窄发生在配置读取期，那时渲染原点还不存在）。
	// ⟹ 现在的域约定是：**相减 / 归一化 / 落回 double 字段在 double 域**，收窄只发生在
	// 「差向量进 float 做旋转」和「角度落 float 字段」这两处**结果侧**（见各函数注释）。
	// 角度量（yaw / pitch）与方向量（up）本来就是 float，不变——它们不是绝对层位置。
	glm::dvec3 position{0.0, 0.0, 3.0};  ///< 世界位置（绝对层，double）
	glm::dvec3 target{0.0, 0.0, 0.0};    ///< 注视点（trackball 公转中心，绝对层，double）
	float yaw = 0.0f;
	float pitch = 0.0f;
	// trackball 携带的 up（basis 携带，同 legacy TrackballSystem）：随拖拽与 offset
	// 同步旋转，不反推 yaw/pitch → 极点无 atan2(0,0) 奇异、可翻过头顶。fps 模式不用它
	//（up 由 yaw/pitch 推导）。config 加载时按 world-up 对齐初始化。
	glm::vec3 up{0.0f, 1.0f, 0.0f};
	float fov = 45.0f * glm::pi<float>() / 180.0f;
	float nearPlane = 0.1f;
	float farPlane = 10.0f;
	CameraMode mode = CameraMode::Trackball;
	float fpsSpeed = 3.0f;
	float fpsSensitivity = 0.003f;
	float trackballSensitivity = 0.005f;
	float zoomSpeed = 0.03f;
	// 键位**不在这里**：相机消费 InputActions（configs/input.lua 映射），删掉第二套键位表。
	// ── 帧驱动 yaw（camera.lua `frame_yaw`，rad/帧；0 = 门关 = 逐位今天）──
	// 诊断激励门（消费方 = imgqa temporal-motion）：yaw = yawBase + frameYaw·帧号 的
	// **纯函数**（frameDrivenCameraYaw，先例 = scene_context 的 frameDrivenSpinAngle）——
	// 跨运行/跨进程可复现的相机运动，dt 累积随帧时长漂 = 对齐根本不存在
	// （tools/imgqa/temporal.cpp 头注释）。为什么必须是绕 up 轴定角 yaw：刚体相机运动
	// 的像素位移与深度无关（u′=(u+tanθ)/(1−u·tanθ)，只依赖屏位不依赖深度），
	// prevViewProj 重投影能精确对齐；平移 dolly 的位移 ∝1/深度，远处信号衰减。
	// ⚠ 那句「平移信号远处衰减」只是否掉了**远处**，不是否掉平移本身：评 GI 的**去遮挡**
	//   噪声（新露出的表面没有历史）只有平移做得到——原地纯旋转结构上不产生去遮挡
	//   （imgqa judgments 里 `clip_mode` 那一格记过同一课）⟹ 于是有了下面那枚 `frameDolly`。
	// ⚠ 仅 fps 模式生效（trackball 的 view 由 position/target 推导，yaw 是死字段）；
	//   门开时拖拽改朝向会被下一帧的纯函数值覆盖（诊断激励刻意压过交互，非 bug）。
	float frameYaw = 0.0f;       ///< rad/帧；≠0 = 门开
	float yawBase = 0.0f;        ///< 基准朝向（cameraSystem 自动重定基，见 applyFrameDrivenYaw）
	// 帧号计数器：**两枚帧驱动门共用这一枚**（`frame_yaw` 与 `frame_dolly` 同一条时间轴，
	// 见 applyFrameDrivenMotion）。名字留 `yaw_` 前缀是历史事实而不是当前职责——改名会牵动
	// RPC 的 `yaw_at_frame` 锚点（`frameDrivenYawPin` 的 off-by-one 由单测钉死），不改。
	uint32_t yawFrameIndex = 0;  ///< cameraSystem 每帧 +1（先加后用 ⟹ 首帧偏转 = frameYaw）
	// ── 帧驱动推拉（camera.lua `frame_dolly`，**米/帧**；0 = 门关 = 逐位今天）──
	// 与 `frame_yaw` 同一族诊断激励、同一枚帧号：沿**本帧视线方向**（dollyDirection）把
	// `position` 与 `target` **同步**平移 ⟹ 朝向逐位不变（平移不带旋转，故 trackball 也适用；
	// 那边 yaw 是死字段，所以推拉门的视线方向按模式取，见 dollyDirection）。
	// 约定与 yaw 那条**逐字一致**：帧号 0 起、**先加后用** ⟹ 首帧位移 = frameDolly（不是 0）；
	// 与 dt 无关 ⟹ 同一帧号在任何运行给出同一条机位序列（跨进程 A/A 的前提）。
	// ⚠ 为什么这里**没有** `yawBase` 那种「基准」字段、也不做「与期望值比对 ⟹ 重定基」：
	//   `yaw` 是**绝对字段**（纯函数写的就是最终角度），外部写入（RPC `POST /camera`）会被
	//   下一帧覆盖，所以必须识别写入并重定基准；推拉落库的是**增量**（每帧加 frameDolly），
	//   外部写入天然就是新基准——语义与 yaw 那条**相同**（写入值 + 每帧量·(帧 − 落帧帧号)），
	//   而再存一份「基准位移」是恒零的死状态（AGENTS 哲学 §1：像状态字段的双零不是状态字段）。
	double frameDolly = 0.0;     ///< 米/帧；≠0 = 门开（带符号：>0 = 沿视线推进，<0 = 拉远）
	/// 帧驱动**往返**推拉（`frame_dolly_amplitude`，米；0 = 门关）：沿视线做正弦往返
	/// `amplitude·sin(2π·帧号/period)`。与线性 `frameDolly` 互斥，供动态噪点等运动量具用。
	double frameDollyAmplitude = 0.0;
	/// 往返推拉周期（`frame_dolly_period`，帧；amplitude ≠ 0 时须 ≥ 2）。
	double frameDollyPeriod = 0.0;
	double dollyApplied = 0.0;   ///< 已打进 position/target 的**累计**位移（米）——记账用，见 applyFrameDrivenDolly
};

/**
 * 帧驱动 yaw（门 `frame_yaw` 的判据本体；提纯函数的先例 = frameDrivenSpinAngle）。
 *
 * yaw = yawBase + yawPerFrame·frameIndex——无累积、无帧时长：同一 frameIndex 在任何
 * 运行给出同一朝向（跨进程 A/B 对齐的唯一前提）。float32 精度账同 frameDrivenSpinAngle：
 * 10⁴ 帧 × 3.5e-3 rad/帧 ≈ 35 rad，ULP ≈4e-6 rad ≈ 0.003px，远低于可测信号。
 * @param yawBase 基准朝向（rad）
 * @param yawPerFrame 每帧角增量（rad，可负 = 反向）
 * @param frameIndex 帧号（0 起；0 帧 = 基准）
 * @return 本帧 yaw（rad）
 */
export float frameDrivenCameraYaw(float yawBase, float yawPerFrame, uint32_t frameIndex) {
	return yawBase + yawPerFrame * static_cast<float>(frameIndex);
}

/**
 * 帧驱动推拉的**累计**位移（门 `frame_dolly` 的判据本体；与 `frameDrivenCameraYaw` 同族闭式）。
 *
 * 位移 = dollyPerFrame·frameIndex（米）——无累积、无帧时长：同一 frameIndex 在任何运行给出
 * 同一条机位序列（跨进程 A/A 对齐的唯一前提）。消费方把本函数**两次求值相减**得到本帧增量
 * （见 applyFrameDrivenDolly），于是「机位是帧号的函数」而不是「机位是调用次数的函数」：
 * 帧号一次跳两帧时落库的位移也跟着跳两帧。
 * @param dollyPerFrame 每帧位移（米，可负 = 沿视线拉远）
 * @param frameIndex 帧号（0 起；0 帧 = 零位移 = 基准机位）
 * @return 该帧应当累计的位移（米）
 * @note 精度账比 yaw 那条更不用操心：域是 double，1.8e3 帧 × 2e-3 米/帧 = 3.6 m 的 ULP ≈ 4e-16。
 *       形状上**刻意没有** yaw 那条的 `base` 参数——推拉落库的是增量，基准恒零（理由 →
 *       `Camera::frameDolly` 那段注释）。
 */
export double frameDrivenCameraDolly(double dollyPerFrame, uint32_t frameIndex) {
	return dollyPerFrame * static_cast<double>(frameIndex);
}

/**
 * 帧驱动**往返**推拉的累计位移（门 `frame_dolly_amplitude` + `frame_dolly_period`）。
 *
 * 位移 = amplitude·sin(2π·frameIndex / periodFrames)——周期纯函数、帧 0 位移 0、
 * 同一帧号在任何运行给出同一条机位序列（往返运动下跨进程对齐的唯一前提）。
 * periodFrames ≤ 0 或 amplitude == 0 = 门关 → 0；配置层已拒绝非法组合。
 * @param amplitude 振幅（米，可负 = 相位反转）
 * @param periodFrames 周期（帧；须 > 0）
 * @param frameIndex 帧号（0 起）
 * @return 该帧应当累计的位移（米）
 */
export double frameDrivenCameraDollyOsc(double amplitude, double periodFrames,
	uint32_t frameIndex) {
	if (amplitude == 0.0 || !(periodFrames > 0.0))
		return 0.0;
	constexpr double kTwoPi = 6.283185307179586476925286766559;
	return amplitude * std::sin(kTwoPi * static_cast<double>(frameIndex) / periodFrames);
}

/**
 * `frameDrivenYawPin` 的返回值：一对要写进 `Camera` 的 (yawBase, yaw)。
 */
export struct YawPin {
	float yawBase;  ///< 写入 `Camera::yawBase`
	float yaw;      ///< 写入 `Camera::yaw`（= 本帧的纯函数期望值，见 `frameDrivenYawPin`）
};

/**
 * 把「第 pinnedFrame 帧**渲染出来**的 yaw」钉成 yawPinned（债-89：RPC 机位锚点）。
 *
 * 为什么需要它（客户端预补偿为什么必然失败）：`applyFrameDrivenYaw` 以「yaw ≠ 期望值」
 * 识别外部写入并重定基 ⟹ 写入后 yaw(帧) = 写入值 + 每帧角·(帧 − 落帧帧号)，而**落帧帧号
 * 由 HTTP 时序决定**。本机 headless ~6000fps、loopback 往返 ~1ms ⟹ 落帧抖动 ±36 帧量级
 * = 0.125px/帧 × 36 ≈ 4.5px，与要消除的噪声同量级——客户端无论怎么算补偿都补不掉自己
 * 请求的落帧不确定性。唯一正解 = 把补偿写成**帧号的函数**：给定目标帧直接解出 yawBase。
 *
 * 约定（与 `applyFrameDrivenYaw` 的「先加后用」逐字对齐，off-by-one 由单测钉死）：
 * 帧首钩子先 `++帧计数` 再跑 system 链，而 `applyFrameDrivenYaw` 先自增 `frameIndex`
 * 再取值 ⟹ 第 X 帧渲染用的 yaw = yawBase + yawPerFrame·(frameIndexNow + (X − 帧计数) + 1)。
 * 令它等于 yawPinned 即得 base；`yaw` 分量取本帧期望值，是为了让紧随其后的 cameraSystem
 * 认定「无外部写入」而**不重定基**——否则本针当场被抹掉。
 * @param yawPinned 第 pinnedFrame 帧要渲染出的 yaw（rad）
 * @param yawPerFrame 每帧角增量（rad，= `Camera::frameYaw`，门开时非零）
 * @param frameIndexNow `Camera::yawFrameIndex` 当前值（自增前）
 * @param engineFrameNow 引擎帧计数当前值（= RPC 回显的那个计数）
 * @param pinnedFrame 目标帧号（≥ engineFrameNow；更早的帧无从钉）
 * @return 要写入的 (yawBase, yaw)
 */
export YawPin frameDrivenYawPin(float yawPinned, float yawPerFrame, uint32_t frameIndexNow,
	uint32_t engineFrameNow, uint32_t pinnedFrame) {
	const uint32_t indexAtPinned = frameIndexNow + (pinnedFrame - engineFrameNow) + 1u;
	const float base = yawPinned - yawPerFrame * static_cast<float>(indexAtPinned);
	return { base, frameDrivenCameraYaw(base, yawPerFrame, frameIndexNow) };
}

/**
 * 相机前向（视线）方向：由 yaw/pitch 推导的世界空间单位向量。
 * @param camera 相机姿态（读 yaw/pitch）
 * @return (-sin yaw·cos pitch, sin pitch, -cos yaw·cos pitch)；yaw=0, pitch=0 时为 (0,0,-1)
 */
export glm::vec3 cameraForward(const Camera& camera) {
	return glm::vec3(-std::sin(camera.yaw) * std::cos(camera.pitch),
		std::sin(camera.pitch),
		-std::cos(camera.yaw) * std::cos(camera.pitch));
}

/**
 * 相机右向量：由 yaw 推导（无 pitch 分量）的世界空间单位向量。
 * @param camera 相机姿态（读 yaw）
 * @return (cos yaw, 0, -sin yaw)；yaw=0 时为 (1,0,0)
 */
export glm::vec3 cameraRight(const Camera& camera) {
	return glm::vec3(std::cos(camera.yaw), 0.0f, -std::sin(camera.yaw));
}

/**
 * 相机 up 向量：必须与 cameraForward 同约定——先绕世界 Y 转 yaw，再绕相机右轴转 pitch。
 * 由该约定推得 up = (sin yaw·sin pitch, cos pitch, +cos yaw·sin pitch)——z 分量
 * 符号写反时 up 与视线会在特定 (yaw, pitch) 处反平行（yaw=0, pitch=±45° 时
 * cross(f,up)=0），lookAt 基退化 → 画面中途 180° 翻滚（2026-09-03 天旋地转根因）。
 * @param camera 相机姿态（读 yaw/pitch）
 * @return up 向量（单位向量）
 */
export glm::vec3 cameraUp(const Camera& camera) {
	return glm::vec3(std::sin(camera.yaw) * std::sin(camera.pitch),
		std::cos(camera.pitch),
		std::cos(camera.yaw) * std::sin(camera.pitch));
}

/**
 * 由 position→target 反推朝向（fps 模式专用换算）：写入 target 并按
 * `fwd = target - position` 推出 yaw/pitch。
 *
 * 动机：fps 模式的 view 只由 yaw/pitch 推导（见 cameraView），`target` 单独写不产生
 * 任何画面变化——"改了 target 却没转视角"。凡是"给 target 就该看向它"的写入路径
 * （配置写机位、RPC `POST /camera`）都必须过这层换算。
 * 约定与 `camera_config` 的初始机位读取一致（camera_config_impl.cppm
 * readCameraPlacement 直接调用本函数），故两条路径反推结果**逐位**相同。
 *
 * 不改 `up`：trackball 的 up 由 lookAt 携带、fps 的 up 由 yaw/pitch 推导，
 * 两条路径都不需要反推 up。
 *
 * 🔴 **减法与归一化必须在 double 域**（债-151，2026-10-26 修）：`target` 与 `position` 都是
 * **绝对层**的点，先各自收窄成 float32 再相减 = 用 ULP 0.0625 m（|p| = 1e6 处）的格子去量一个
 * 几米长的差向量。实测代价：eye/target 间距 8 m 时视向偏 0.20°，1600×900 画面整体平移 ~5 px。
 * 收窄只发生在**结果侧**——角度落回 float 字段（yaw/pitch 是 float 角度量，与 cameraForward /
 * cameraUp 同约定），差向量本身不经 float。
 * @param camera 写入目标（position 须已定，target/yaw/pitch 被写）
 * @param target 期望看向的点（**绝对层**，与 position 同域；float 入参请在调用点显式放大）
 */
export void cameraAimAt(Camera& camera, const glm::dvec3& target) {
	camera.target = target;  // 绝对层 ↔ 绝对层，不经 float
	const glm::dvec3 fwd = target - camera.position;
	if (glm::length(fwd) <= 1e-6)
		return;  // target 与 position 重合 = 退化，朝向保持不变
	const glm::dvec3 unit = glm::normalize(fwd);
	// 唯一一次收窄在这里：double 角度量落进 float 字段（yaw/pitch 是 float 角度量）。
	camera.pitch = static_cast<float>(std::asin(std::clamp(unit.y, -1.0, 1.0)));
	camera.yaw = static_cast<float>(std::atan2(-unit.x, -unit.z));
}

/**
 * 相机 view 矩阵（列主序，world→view）。
 * Trackball：lookAt(position, target, 携带 up)，视线恒指向 target（极点无奇异）；
 * Fps：用 yaw/pitch 推导的 forward/up 做 lookAt，target 不参与（自由飞行）。
 *
 * ## 相对坐标批 4 第二刀：view 是「shader 侧世界坐标一律相对原点」的第一个出口
 * eye/target 是绝对层的**点**（dvec3），各**先在 double 域减原点、再收窄**进 float 的
 * `glm::lookAt`（减法只由 coordinate_rebase::toRelative 做，顺序承重的完整论证在那儿）。
 * 为什么这一处是主要收益：view 的平移列 = (−s·eye, −u·eye, +f·eye)，量级 ∝ |eye| ——
 * 正是债-85 ① 点名的抖动主导项。|camera| ≈ 1e6 而不减原点，eye 进 lookAt 之前就已经被
 * float32 舍过一道（该量级 ULP = 0.0625）；减完原点平移列量级只剩「离原点多远」。
 * 旋转部分只吃 target−eye 这类**差**（平移不变），不受原点影响——所以本刀不碰
 * cameraAimAt / applyTrackballDrag / applyMovement 里的相机内部几何（任务书「不许改」表）。
 * ⚠ 那句「不许改」只约束批 4 第二刀自己（它要守门关逐位不变），**不是这些函数的长期域约定**：
 * 它们内部的「先收窄再相减」随后由债-151 单独修掉（见 Camera 结构注释的域约定与 cameraAimAt）。
 *
 * 门关（origin = dvec3(0)，出厂默认）⟹ toRelative 恒等 ⟹ 与改前逐位相同（交付锚不变；
 * 单元级对应 = tests/test_view_light_rebase.cppm 的门关恒等锚）。
 * @param camera 相机姿态与模式
 * @param origin **本消费者（渲染管线）自己携带的渲染原点**（绝对层，带 `SpaceRender` 身份）。
 *        它是**参数不是全局单例**（docs/相对坐标地基_plan.md §2.1）：调用点 projectionSystem
 *        传本帧 RenderOrigin::position；物理 / 体积光将来各自传自己的原点，不改本签名。
 *        传 dvec3(0) = 不 rebase = 旧行为（隐式构造为零原点，迁移期形态）。
 * @return view 矩阵（float；它把「相对本原点的世界坐标」映到视空间）
 */
export glm::mat4 cameraView(const Camera& camera, const Origin<SpaceRender>& origin) {
	// trackball：视角恒指向 target，up 用携带状态（basis 携带，极点无奇异）；
	// fps：自由飞行，forward/up 由 yaw/pitch 推导，target 不参与
	// 🔴 落库形态 = float mat4（glm::lookAt 的 float 版）：position/target 是绝对层
	// （double），**先由 toRelative 在 double 域减原点、再收窄**（批 4 第二刀；门关 =
	// 原点 0 时这里就是一次收窄，与批 2 第一刀的 `glm::vec3{camera.position}` 逐位相同）。
	const glm::vec3 eye = toRelative(camera.position, origin);
	if (camera.mode == CameraMode::Trackball)
		return glm::lookAt(eye, toRelative(camera.target, origin), camera.up);
	return glm::lookAt(eye, eye + cameraForward(camera), cameraUp(camera));
}

/**
 * 透视投影矩阵——**渲染器与编辑器拾取共用的唯一构造**（`projectionSystem` 与编辑器侧
 * 都调它，不各自写一份 `glm::perspective`）。
 *
 * 为什么值得单独一枚函数：编辑器拾取的正确性只取决于「和渲染器用了同一个 fov / aspect /
 * Y 约定」。把 `glm::perspective(fov, aspect, near, far)` 留在两处，任何一边换约定（例如
 * 将来上 reversed-Z）都会让点击静默偏一半屏幕，而且截图看不出来。
 *
 * near/far 不影响**射线方向**（只挪射线上取点的深度），所以编辑器可以传相机原值，
 * 不需要复刻渲染器的自适应 near/far。
 * @param fovY 垂直视场角（弧度；`Camera::fov` 同单位）
 * @param aspect 宽高比 = 渲染宽 / 渲染高（**渲染网格**，不是窗口逻辑尺寸）
 * @param nearPlane 近平面（> 0）
 * @param farPlane 远平面（> nearPlane）
 * @return 透视投影矩阵（Vulkan 深度约定 z∈[0,1]，由 GLM_FORCE_DEPTH_ZERO_TO_ONE 保证）
 */
export [[nodiscard]] inline glm::mat4 composeProj(
	float fovY, float aspect, float nearPlane, float farPlane) {
	return glm::perspective(fovY, aspect, nearPlane, farPlane);
}

/** 一条拾取射线：世界绝对层起点 + 单位方向（编辑器本地求交，不进 GPU）。 */
export struct ScreenRay {
	glm::dvec3 origin{0.0, 0.0, 0.0};          ///< 起点 = 相机位置（绝对层 double，不收窄）
	glm::dvec3 direction{0.0, 0.0, -1.0};      ///< 单位方向（世界空间）
};

/**
 * 屏幕像素 → 世界射线（**渲染器与编辑器共用的唯一换算**）。
 *
 * 约定（与渲染器逐项对齐）：
 *   · 像素坐标 = **渲染像素**、原点在左上角、`(0.5, 0.5)` 是第一个像素中心（取像素中心，
 *     不取角点：GPU 光栅化按中心采样）；
 *   · Y 翻转：NDC +y = 屏幕上方（渲染器用负高度 viewport 实现，见 `gfx/shader.cppm`
 *     `setViewportWithCount`）；
 *   · `view`/`proj` 必须是**渲染器本帧实际用的那两份**（`ViewProjection::view` /
 *     `projUnjittered`——TAA 抖动会让点击偏 ±0.5 像素，拾取必须排除）。
 *
 * 精度：方向由 (proj·view)⁻¹ 在 double 域算，`view` 可以（也建议）是减过渲染原点的相对
 * 矩阵（与原点的平移无关）；`origin` 单独传**绝对层**相机位置，于是既拿到相对坐标的
 * float 精度、又保留绝对层拾取（大坐标地图不会把射线起点量化到几米）。
 *
 * @param eye 相机位置（绝对层，double）
 * @param view 方向参考用的 view（传渲染器本帧那份；origin 已减）
 * @param proj 未抖动投影（`projUnjittered`）
 * @param viewportPx 渲染目标尺寸（像素；任一为 0 = 退化）
 * @param pixelPx 鼠标像素坐标（像素中心约定见上）
 * @return 射线；视口退化 / 矩阵奇异 = nullopt（不返回一条方向为 NaN 的射线）
 */
export [[nodiscard]] std::optional<ScreenRay> screenRay(const glm::dvec3& eye,
	const glm::mat4& view, const glm::mat4& proj, glm::uvec2 viewportPx, glm::vec2 pixelPx) {
	const double width = static_cast<double>(viewportPx.x);
	const double height = static_cast<double>(viewportPx.y);
	if (!(width > 0.0) || !(height > 0.0))
		return std::nullopt;
	// 像素中心 → NDC：NDC +y 朝屏幕上方 ⟹ 像素 y 向下时取反。
	const glm::dvec2 ndc{2.0 * (static_cast<double>(pixelPx.x) + 0.5) / width - 1.0,
		1.0 - 2.0 * (static_cast<double>(pixelPx.y) + 0.5) / height};
	const glm::dmat4 invViewProj = glm::inverse(glm::dmat4{proj} * glm::dmat4{view});
	const glm::dvec4 farH = invViewProj * glm::dvec4{ndc.x, ndc.y, 1.0, 1.0};
	if (!(std::abs(farH.w) > 0.0))
		return std::nullopt;
	const glm::dvec3 farPoint = glm::dvec3{farH} / farH.w;
	glm::dvec3 direction = farPoint - eye;
	const double length = glm::length(direction);
	if (!(length > 0.0) || !std::isfinite(length))
		return std::nullopt;
	return ScreenRay{.origin = eye, .direction = direction / length};
}

/**
 * Rodrigues 旋转公式：绕已归一化 axis 转 angle（弧度）。
 * @param v 被旋转向量
 * @param angle 旋转角（弧度）
 * @param axis 旋转轴（@pre 已归一化）
 * @return 旋转后的向量
 * @note GLM 1.0.x 的向量版 glm::rotate 在已弃用的 gtx/rotate_vector.hpp，不引入。
 */
glm::vec3 rotateAroundAxis(glm::vec3 v, float angle, glm::vec3 axis) {
	return v * std::cos(angle) + glm::cross(axis, v) * std::sin(angle) +
		axis * glm::dot(axis, v) * (1.0f - std::cos(angle));
}

/** pitch 限制 ±89°，防止万向翻转（manual 换算：GLM_FORCE_RADIANS 下 radians() 无效） */
constexpr float kPitchLimit = 89.0f * glm::pi<float>() / 180.0f;
/**
 * 单帧鼠标增量限幅（x/y 各自独立 clamp）：Wayland 可能一次下发超大增量
 *（合并的 pointer 事件 / 指针 grab），不限幅时相机一帧内甩出几百度，
 * 目标物体直接飞出视野。
 */
constexpr float kMaxMouseDeltaPerFrame = 100.0f;
/** 单帧滚轮增量限幅（动机同 kMaxMouseDeltaPerFrame）。 */
constexpr float kMaxWheelPerFrame = 10.0f;

/** 本帧鼠标/滚轮增量的累积（来自 InputSnapshot 的冲量字段）。 */
struct FrameInput {
	glm::vec2 mouseDelta{0.0f};
	float wheel = 0.0f;
};

/** Fps 拖拽 look：原地转朝向（拖右→向右看、拖上→向上看）。 */
void applyFpsDrag(Camera& camera, float dx, float dy) {
	camera.yaw -= dx * camera.fpsSensitivity;
	camera.pitch -= dy * camera.fpsSensitivity;
}

/**
 * Trackball 拖拽公转：basis 携带（同 legacy TrackballSystem）——offset 与 up 随拖拽
 * 同步旋转，不反推 yaw/pitch（避开 atan2(0,0) 极点奇异）。up 与视线同旋转保内积，
 * 恒垂直视线 → 极点不抖、可翻过头顶（roll 连续累积，物理转球手感）。
 * 手感约定（同 three.js OrbitControls）：拖右→object 正面朝右（相机向左公转）；
 * 拖下→object 顶部朝向观察者（相机上移）。offset 长度 < 1e-4 时跳过。
 */
void applyTrackballDrag(Camera& camera, float dx, float dy) {
	// 🔴 差向量在 double 域算、落库也在 double 域加（债-151，2026-10-26；域约定见 Camera 结构注释）。
	// 两处各治一半，缺一不可：
	//  ① 相减：`glm::vec3(position) - glm::vec3(target)` 在 |p| = 1e6 处把 offset 量化到
	//     0.0625 m 的格子上，而 offset 本身只有几米 ⟹ 公转半径与 forward 都是错的。
	//     改成先减后收窄：差向量量级 ~1e0，收窄只有 1e-7 的相对误差。
	//  ② 落库：`glm::dvec3(glm::vec3(target) + offset)` 把**float 舍过的相机位置写回 double
	//     字段** ⟹ 每拖一次，position 被永久量化到 float32 网格（1e6 处 6 cm）且**逐次累积**
	//     ——比 ① 更隐蔽，因为它不在任何一帧"看起来"出错。
	// 旋转本身仍留在 float32：它吃的是差向量（相对量，量级 ~1e0），且 float 域行为是当年
	// trackballSensitivity 调参的依据，不顺手改。
	const glm::dvec3 offsetAbs = camera.position - camera.target;
	if (glm::length(offsetAbs) <= 1e-4)
		return;
	glm::vec3 offset{offsetAbs};
	const float s = camera.trackballSensitivity;
	// 竖直轴 = 屏幕右向量 forward × up（恒 ⊥ 二者，极点非零、无奇异）
	glm::vec3 forward = glm::vec3(glm::normalize(-offsetAbs));
	glm::vec3 right = glm::normalize(glm::cross(forward, camera.up));
	// 水平：绕世界 Y（offset 与 up 同步旋转）
	offset = rotateAroundAxis(offset, -dx * s, glm::vec3(0.0f, 1.0f, 0.0f));
	camera.up = rotateAroundAxis(camera.up, -dx * s, glm::vec3(0.0f, 1.0f, 0.0f));
	// 竖直：绕屏幕右轴（offset 与 up 同步旋转）
	offset = rotateAroundAxis(offset, -dy * s, right);
	camera.up = rotateAroundAxis(camera.up, -dy * s, right);
	// 落库回绝对层：double 域相加（见上面 ②），float 的只有旋转后的相对偏移。
	camera.position = camera.target + glm::dvec3(offset);
}

/** 拖拽旋转入口：增量限幅（触发时打 debug 日志）后按模式分发（dragging 判定在调用方）。 */
void applyDrag(Camera& camera, const FrameInput& frame, KDXLogger* logger) {
	const float dx = std::clamp(frame.mouseDelta.x, -kMaxMouseDeltaPerFrame,
		kMaxMouseDeltaPerFrame);
	const float dy = std::clamp(frame.mouseDelta.y, -kMaxMouseDeltaPerFrame,
		kMaxMouseDeltaPerFrame);
	if (dx == kMaxMouseDeltaPerFrame || dx == -kMaxMouseDeltaPerFrame ||
		dy == kMaxMouseDeltaPerFrame || dy == -kMaxMouseDeltaPerFrame) {
		if (logger)
			logger->debug("camera: clamped huge mouse delta ({}, {}) -> ({}, {})",
				frame.mouseDelta.x, frame.mouseDelta.y, dx, dy);
	}
	if (camera.mode == CameraMode::Fps)
		applyFpsDrag(camera, dx, dy);
	else
		applyTrackballDrag(camera, dx, dy);
}

/**
 * 移动：Fps 按 WASD level 状态 × fpsSpeed × dt 平移；Trackball 滚轮相对缩放
 * （半径 ×(1∓zoom×zoomSpeed)，wheel y 正 = 滚近）。
 */
void applyMovement(Camera& camera, float fwd, float strafe, float wheel, float dt) {
	if (camera.mode == CameraMode::Fps) {
		if (fwd != 0.0f || strafe != 0.0f) {
			// ⚠ **批 2 第一刀的过渡形态**（相对坐标计划 §3 批 2 / 风险表「分两刀」条）：
			// 增量**右值**仍按老办法在 float32 里算完（下面那个表达式一个字符没动），但
			// 🔴 **累加那一步已经是 double 了**——`dvec3 += vec3` 会把右值提升成 dvec3 再相加，
			// 这是 `Camera::position` 换类型的**直接后果，不是刻意选择**。
			// ⟹ 债-146 的两半里，「逐帧累加舍入」这一半**本刀已经顺带修掉**，
			//    第二刀剩下的只有「增量右值 double 化」（`cameraForward` / `fpsSpeed * dt`
			//    目前仍在 float 域）。
			// ⚠ 与下方 trackball 分支**不一致**：那边刻意先收窄成 float 把整个算术留在 float 域
			//    （相对缩放对半径做乘法，float 域行为是它当年调参的依据，不能顺手改）。
			// 交付图仍逐位不变，理由不是「数值路径没动」，而是**交付配置下相机根本不动**
			// （headless 无输入事件 ⟹ `fwd = strafe = 0` 早退；`frame_yaw = 0`）。
			camera.position += (cameraForward(camera) * fwd +
					cameraRight(camera) * strafe) * (camera.fpsSpeed * dt);
		}
		return;
	}
	if (wheel == 0.0f)
		return;
	// 相对缩放（同 three.js OrbitControls：半径 ×(1∓zoom)）——加法式（position +=
	// forward*zoom*step）在远机位失效（cottage 机位半径 ~3535 vs zoomSpeed 0.03 =
	// 每格 0.0009%，2026-08-28 用户反馈"滚轮缩放没用了"）；滚近（y 正）半径缩小
	// 🔴 半径（差向量）在 double 域相减、落库在 double 域相加（债-151，2026-10-26）：
	// 旧写法 `glm::dvec3(glm::vec3(target) + radius * k)` 把 float 舍过的位置写回 double 字段
	// ⟹ 每滚一格 position 被永久量化到 float32 网格（|p| = 1e6 处 6 cm，且逐次累积）。
	// 缩放系数仍作用在 float 的相对偏移上（同 applyTrackballDrag：float 域行为是当年
	// zoomSpeed 调参的依据，半径量级 ~1e0 时收窄只有 1e-7 相对误差）。
	const float clamped = std::clamp(wheel, -kMaxWheelPerFrame, kMaxWheelPerFrame);
	const glm::vec3 radius{camera.position - camera.target};
	camera.position = camera.target + glm::dvec3(radius * (1.0f - clamped * camera.zoomSpeed));
}

/**
 * 跟随姿态更新（纯函数；设计稿 §5）：`delta = (point − target)·(1 − exp(−smoothing·dt))`，
 * position 与 target **同步**平移 = 刚体平移，朝向（yaw/pitch/up）一个字节都不动。
 * `valid=false` / 目标未移动 / dt=0 → delta 恰零 → 一字节都不写（逐位不动）。
 * smoothing=0 = 硬跟随（一帧到位），负值与 NaN 按硬跟随处理（不产生 NaN）。
 */
export void applyCameraFollow(Camera& camera, const CameraFollowTarget& follow, float dt) {
	if (!follow.valid || !(dt > 0.0f))
		return;
	const glm::dvec3 gap = follow.point - camera.target;
	if (gap == glm::dvec3(0.0))
		return;
	const float smoothing = follow.smoothing > 0.0f && std::isfinite(follow.smoothing)
		? follow.smoothing : 0.0f;
	const double blend = smoothing == 0.0f ? 1.0
		: 1.0 - std::exp(-static_cast<double>(smoothing) * static_cast<double>(dt));
	const glm::dvec3 delta = gap * blend;
	camera.target += delta;
	camera.position += delta;
}

/**
 * 跟随相机 rig（固定高度跟随策略的参数；设计稿 docs/编辑器通用设计.md §3.5）。
 *
 * 这是**姿态更新策略**，不是第二个相机权威，也不是新的 `CameraMode`：模式仍是
 * fps / trackball 两档（`Camera::mode` 本模块不改），rig 只决定 position/target/朝向怎么写。
 * 与 `applyCameraFollow`（刚体平移）的分工：那条是"相机与目标同步平移、朝向不动"的通用
 * 跟随；这条是"相机相对目标保持固定高度/水平半径"的机位重算（楼梯换层时 y 随目标走）。
 *
 * 约定（判据 = tests/test_camera_follow.cppm 的 rig 组）：
 * - `height`：相机在跟随点**正上方**的固定垂直偏移（米）。每帧
 *   `position.y = point.y + height`（一次加法、不累积）⟹ 目标水平移动或上下楼时高度差不变。
 * - `distance`：水平半径（米，≥ 0）。`yaw = 0` 时相机在目标的 +z 侧、看向 −z
 *   （与 `Camera` 的 yaw=0 约定一致：position = point + (sin yaw·d, h, cos yaw·d)）。
 * - `yaw`：绕目标的基准方位角（弧度）。`rotate = false` 时相机 yaw 每帧**钉死**在它；
 *   `rotate = true` 时它是入档基准，**当前**方位角存在 `Camera::yaw` 里（进入跟随前由控制器
 *   写入 rig.yaw），look_x 的增量逐帧累加进去（见 applyCameraFollowRig）。
 * - `pitch`：额外仰角偏移（弧度），叠加在几何俯角 `−atan2(height, distance)` 上。
 *   0 = 视线精确落在跟随点上；非 0 = target 沿视线放在同一距离处（"forward 指向 target"
 *   仍是构造性不变量，只是它不再是跟随点本身）。
 * - `rotate`：是否消费 `look_x`。false = **完全不读** actions（不抢键，输入归别的 owner）；
 *   true = 只吃 look_x 转 yaw，look_y 不参与（固定高度 ⟹ 输入不许改高度/俯仰）。
 * - `rotateSensitivity`：look_x 每单位转多少弧度（与 fps/trackball 的 rad/px 同量纲）。
 */
export struct CameraFollowRig {
	double height = 2.0;              ///< 固定垂直偏移（米，相机在跟随点上方）
	double distance = 4.0;            ///< 水平半径（米，≥ 0）
	float yaw = 0.0f;                 ///< 绕目标的基准方位角（rad；yaw=0 在 +z 侧看 −z）
	float pitch = 0.0f;               ///< 额外仰角偏移（rad，0 = 精确看向跟随点）
	bool rotate = false;             ///< 是否消费 look_x（false = 不抢键）
	float rotateSensitivity = 0.004f; ///< look_x 每单位转多少弧度（rad / look_x 单位）
};

/** 跟随 rig 一次应用的结果（`applied=false` 时相机逐位未动）。 */
export enum class FollowRigStatus : uint8_t {
	Updated,       ///< 机位已按 rig 重算
	NoTarget,      ///< `CameraFollowTarget::valid = false`（无目标：保持当前机位）
	InvalidTarget, ///< 目标有效但点是 NaN/Inf（不拿坏点写相机）
	InvalidRig,    ///< rig 字段非有限 / distance < 0 / sensitivity < 0
	Dropped,       ///< 合法请求但本帧被策略丢弃（目前 = dt 非法）；原因必非空
};

/**
 * 一次 rig 应用的结果：状态 + 是否写了相机 + 可读原因。
 * 非 `Updated` 的 reason 必非空（Drop 绝不静默）；`Updated` 的 reason 是短说明。
 */
export struct FollowRigResult {
	FollowRigStatus status = FollowRigStatus::NoTarget;
	bool applied = false;
	std::string reason;
};

/**
 * 本 rig 是否声明消费 look 动作（= `rotate`）。控制器据此决定要不要向 dispatcher
 * claim look 通道：false 时**不声明**，输入归当前模式的其他 owner（不抢键）。
 * @param rig 跟随 rig
 * @return true = 消费 look_x
 */
export [[nodiscard]] bool followRigConsumesLook(const CameraFollowRig& rig) {
	return rig.rotate;
}

/**
 * 固定高度跟随的姿态更新（纯函数；设计稿 §2.6）。
 *
 * 几何（全部在 double 域，`point` 是绝对层）：
 * - `position = point + (sin(yaw)·distance, height, cos(yaw)·distance)`；
 * - `yaw`：`rotate = false` → 恰为 `rig.yaw`；`rotate = true` → 在 `Camera::yaw`（当前方位）
 *   上累加 `−look_x·rotateSensitivity` 并归一化（与 fps 拖拽同号：右看 = yaw 减）；
 * - `pitch = clamp(−atan2(height, distance) + rig.pitch, ±kPitchLimit)`；
 * - `target = point`（pitch 偏移为 0 时；否则沿视线取同一距离处的点）；
 * - `up = 世界 up`，`mode` 不动。
 *
 * `height` 是每帧一次加法（不累积、不吃 smoothing）⟹ 高度差是 rig 的常数，不是收敛值。
 * `CameraFollowTarget::smoothing` 在这里**刻意不参与**：平滑会让高度差在过渡期偏离；
 * 需要平滑的刚体跟随走 `applyCameraFollow`。
 *
 * 失败一律**不写相机**（逐位不动，绝不跳到原点）：
 * `valid=false` → `NoTarget`；点非有限 → `InvalidTarget`；rig 非法 → `InvalidRig`；
 * `dt` 为负/非有限 → `Dropped`（合法请求被丢弃，原因可读）。
 * @param camera 读写 position/target/yaw/pitch/up（mode 不动）
 * @param target 跟随目标（世界点 + valid；smoothing 不参与）
 * @param rig 跟随 rig 参数
 * @param actions 本帧动作（rotate=false 时完全不读；nullptr = 无输入）
 * @param dt 帧间隔（秒；只做合法性检查，姿态是目标的纯函数）
 * @return 状态 + 是否写入 + 原因
 */
export FollowRigResult applyCameraFollowRig(Camera& camera, const CameraFollowTarget& target,
	const CameraFollowRig& rig, const InputActions* actions, float dt) {
	if (!target.valid)
		return {FollowRigStatus::NoTarget, false,
			"no follow target (CameraFollowTarget.valid = false): camera left untouched"};
	if (!std::isfinite(target.point.x) || !std::isfinite(target.point.y)
		|| !std::isfinite(target.point.z))
		return {FollowRigStatus::InvalidTarget, false,
			"follow target point is not finite (NaN/Inf): camera left untouched"};
	if (!std::isfinite(rig.height) || !std::isfinite(rig.distance) || rig.distance < 0.0
		|| !std::isfinite(rig.yaw) || !std::isfinite(rig.pitch)
		|| !std::isfinite(rig.rotateSensitivity) || rig.rotateSensitivity < 0.0f)
		return {FollowRigStatus::InvalidRig, false,
			"follow rig invalid (non-finite field, distance < 0 or sensitivity < 0): "
			"camera left untouched"};
	if (!(dt >= 0.0f) || !std::isfinite(dt))
		return {FollowRigStatus::Dropped, false,
			"frame interval dt is negative or non-finite: follow pose update dropped"};

	// rotate=false：连 actions 都不读（不抢键）；rotate=true：只有 look_x 进 yaw。
	float lookX = 0.0f;
	if (followRigConsumesLook(rig) && actions != nullptr) {
		lookX = actions->get("look_x").value;
		if (!std::isfinite(lookX))
			lookX = 0.0f;  // 坏输入不产生 NaN 机位
	}
	// 方位角：false 支**逐位**钉在基准（不经过归一化）；true 支在当前位置上累加并归一化
	//（atan2(sin, cos) 值域 (−π, π]，避免长期旋转让 float 有效位耗尽）。
	camera.yaw = rig.rotate
		? std::atan2(std::sin(camera.yaw - lookX * rig.rotateSensitivity),
			std::cos(camera.yaw - lookX * rig.rotateSensitivity))
		: rig.yaw;
	// 几何俯角：height 正 = 向下看；pitch 字段是额外仰角偏移，钳到与交互路径同一上限。
	camera.pitch = std::clamp(-static_cast<float>(std::atan2(rig.height, rig.distance)) + rig.pitch,
		-kPitchLimit, kPitchLimit);
	camera.up = glm::vec3{0.0f, 1.0f, 0.0f};
	const double yaw = static_cast<double>(camera.yaw);
	camera.position = target.point + glm::dvec3(std::sin(yaw) * rig.distance, rig.height,
		std::cos(yaw) * rig.distance);
	// target：pitch 偏移为 0 时**就是**跟随点（绝对层直接赋值 ⟹ 高度差可精确断言）；
	// 非 0 时沿视线取同一距离处的点，保证「cameraForward 指向 target」仍然成立。
	camera.target = target.point;
	if (rig.pitch != 0.0f)
		camera.target = camera.position
			+ glm::dvec3(cameraForward(camera)) * glm::length(target.point - camera.position);
	return {FollowRigStatus::Updated, true, "updated: fixed-height follow pose written"};
}

/** 跟随相机在 dispatcher 里的 owner（试玩模式；id 与 controller_registry 的条目语义对应）。 */
export constexpr ControlOwner kFollowCameraOwner{ControlMode::Playtest, "field.follow_camera"};
/** 跟随相机的域内重要度：低于游戏设计相机（剧情/规则），高于调试观察。 */
export constexpr int kFollowCameraImportance = 10;
/** 跟随相机写的目标域通道（与游戏设计相机同通道 ⟹ 才会互相裁决）。 */
export constexpr std::string_view kFollowCameraChannel = "camera.view";

/**
 * 跟随相机的 dispatcher 请求（纯函数；设计稿 §2.6 的控制收敛入口）。
 *
 * 来源 = `GameDesign`（试玩玩法），目标 = `CameraView`，owner = 跟随控制器，
 * 连续性 = `Level`（每帧姿态更新）、`droppable = true`（连续量允许被高优先级遮挡）。
 * 重要度低于游戏设计相机 ⟹ 剧情/规则相机在场时跟随更新被 `Drop` 并记原因（不是静默）。
 * @param rotate true = 本帧随 orbit 采样（带合并键：同帧多次采样只留最新 revision）；
 *        false = 纯姿态更新（不带合并键）
 * @return 待 dispatcher 裁决的请求
 */
export ControlRequest followCameraRequest(bool rotate) {
	ControlRequest request;
	request.source = ControlSource::GameDesign;
	request.target = ControlTarget::CameraView;
	request.owner = kFollowCameraOwner;
	request.continuity = ControlContinuity::Level;
	request.droppable = true;
	request.importance = kFollowCameraImportance;
	request.channel = kFollowCameraChannel;
	if (rotate)
		request.coalesceKey = "camera.follow.orbit";
	return request;
}

/**
 * 相机动作消费（纯函数；可脱离 registry 单测）：轨道/缩放/fps 平移全走动作名。
 * `orbit` 按住才吃 look_x/look_y（冲量类：鼠标增量只在拖拽时消费，设计稿 §3）；
 * 数值语义与原按键路径逐字相同。
 * ⚠ F1 `debug_log_pose` 已随 §4.3 相机控制权解耦迁出内核（绑定暂留配置/默认表，但内核不再
 * 消费 = 迁移期允许暂时失效）。
 * ⚠ 本函数**不再由 `cameraSystem` 自动调用**：由当前相机所有者子系统 controller 注册的
 * `CameraControlHook` 决定本帧是否以及怎样调用它（见下方相机输入控制挂点注释）。
 */
export void applyCameraActions(Camera& camera, const InputActions& actions, float dt,
	KDXLogger* logger) {
	const FrameInput frame{glm::vec2{actions.get("look_x").value, actions.get("look_y").value},
		actions.get("zoom").value};
	if (actions.get("orbit").held)
		applyDrag(camera, frame, logger);
	camera.pitch = std::clamp(camera.pitch, -kPitchLimit, kPitchLimit);
	const float fwd = actions.get("camera_forward").value - actions.get("camera_back").value;
	const float strafe = actions.get("camera_right").value - actions.get("camera_left").value;
	applyMovement(camera, fwd, strafe, frame.wheel, dt);
}

/**
 * 帧驱动 yaw 推进（门 `frame_yaw`，默认 0 = 本函数首行早退 = yaw 逐位今天）。
 *
 * 重定基判据 = 「yaw ≠ 纯函数期望值」：任何外部写入（RPC `POST /camera`、初始帧
 * yawBase 尚为 0 的自举）都会在下一次 cameraSystem 被识别并以外部值重定基——
 * 写入方**无需知道本门存在**（RPC 处理器 / 热重载零改动）。重定基后跨进程仍只差
 * 一个**常数帧偏移**（RPC 落在第几帧由启动时序决定），temporal-motion 的逐帧
 * argmin 对齐正是为此而设。等式两侧同式计算 ⟹ 门开且无外部写入时逐位相等，
 * float 比较无容差是刻意的（有容差 = 微小真实写入被吞，对齐偏移里混进亚帧漂移）。
 * @param camera 读写 yaw/yawBase
 * @param indexBefore 自增**前**的共享帧号（= 本函数自己数过的那一帧；计数已提到
 *        `applyFrameDrivenMotion`，两枚门共用一枚计数器）。期望值用 `indexBefore` 判、
 *        落库用自增后的值——**这条不对称就是「先加后用」的本体**（`frameDrivenYawPin`
 *        与它的单测钉的正是同一件事，写反 = RPC 机位锚点静默挪走一帧）。
 */
void applyFrameDrivenYaw(Camera& camera, uint32_t indexBefore) {
	if (camera.frameYaw == 0.0f)
		return;  // 门关：不进任何算术（门红线）
	const float expected = frameDrivenCameraYaw(camera.yawBase, camera.frameYaw, indexBefore);
	if (camera.yaw != expected)
		camera.yawBase = camera.yaw - frameDrivenCameraYaw(0.0f, camera.frameYaw, indexBefore);
	camera.yaw = frameDrivenCameraYaw(camera.yawBase, camera.frameYaw, camera.yawFrameIndex);
}

/**
 * 推拉门用的「本帧视线方向」（单位向量，double）。
 *
 * 为什么按模式分两条：fps 的 view 由 yaw/pitch 推（`cameraView` 用的就是 `cameraForward`），
 * 所以推拉必须吃**同一个**方向，否则「沿视线」只是名义上的；trackball 的 view 由
 * position→target 推、yaw 是死字段——那里沿 `cameraForward` 平移 = 沿一条与画面无关的轴平移，
 * 激励看着在场、方向是错的。
 * 差向量在 **double 域**相减（债-151 的域约定：两个绝对层的点各自收窄再相减 = 用
 * 0.0625 m 的格子量一个几米长的差），收窄只发生在 fps 那条——它吃的 `cameraForward` 本身就是
 * float 方向量，且**与渲染器同式**（一致性优先于多一位精度）。
 * @param camera 读 mode/position/target/yaw/pitch
 * @return 单位视线方向；trackball 下 target 与 position 重合（退化）时返回**零向量** = 本帧不推
 *         （不猜方向：猜出来的机位序列仍会被当成「激励在场」）
 */
glm::dvec3 dollyDirection(const Camera& camera) {
	if (camera.mode == CameraMode::Fps)
		return glm::dvec3(cameraForward(camera));
	const glm::dvec3 offset = camera.target - camera.position;
	const double length = glm::length(offset);
	return length > 1e-9 ? offset / length : glm::dvec3(0.0);
}

/**
 * 帧驱动推拉推进（门 `frame_dolly`，默认 0 = 本函数首行早退 = 机位逐位今天）。
 *
 * 落库 = **两次纯函数求值相减**（`want(index) − dollyApplied`），不是「每帧加一个常数」：
 * 前者让机位是**帧号的函数**（帧号一次跳两帧 ⟹ 位移也跟着跳两帧），后者是调用次数的函数，
 * 而本量具的守卫（imgqa rtgi-motion 的 G1/G3）拿 `|Δposition| / Δ帧号` 反推进激励速率——
 * 只有前者那条等式成立，守卫才是「测」而不是「凑」。记账量 `dollyApplied` 的存在理由就是它。
 * @param camera 读写 frameDolly/dollyApplied/position/target（朝向字段只读）
 */
void applyFrameDrivenDolly(Camera& camera) {
	if (camera.frameDolly == 0.0 && camera.frameDollyAmplitude == 0.0)
		return;  // 门关：不进任何算术、不碰 position（门红线 = 交付截图逐位不变）
	const double want = camera.frameDollyAmplitude != 0.0
		? frameDrivenCameraDollyOsc(camera.frameDollyAmplitude, camera.frameDollyPeriod,
			  camera.yawFrameIndex)
		: frameDrivenCameraDolly(camera.frameDolly, camera.yawFrameIndex);
	const double delta = want - camera.dollyApplied;
	// 记账**先落**，再判要不要推：视线退化（trackball 下 target 与 position 重合）时本帧不推，
	// 但位移预算不追溯累计——否则修好机位的那一帧会一次跳出若干帧的量，把「激励速率」读成尖峰。
	camera.dollyApplied = want;
	if (delta == 0.0)
		return;
	const glm::dvec3 step = dollyDirection(camera) * delta;
	// position 与 target **同步**平移 = 刚体平移 ⟹ 朝向（yaw/pitch/up）一个字节都不动，
	// 所以本门不需要像 yaw 那样防「被别的写入覆盖」：它不写任何绝对字段。
	camera.position += step;
	camera.target += step;
}

/**
 * 帧驱动激励推进（两枚诊断门 `frame_yaw` / `frame_dolly` 的**唯一**帧号推进点）。
 *
 * 计数器为什么只能有一枚、且只能在这里自增：两枚门描述的是**同一段时间**上的相机运动，
 * 各数各的 ⟹ 「第 k 帧的机位」有两个版本，跨进程对齐（G3）与绝对帧锚采集失去共同基准。
 * 两门都关（出厂默认）时首行早退 ⟹ 连计数器都不碰 = 与今天逐位相同。
 * @param camera 读写 yawFrameIndex 及两门各自的状态字段
 */
void applyFrameDrivenMotion(Camera& camera) {
	if (camera.frameYaw == 0.0f && camera.frameDolly == 0.0 && camera.frameDollyAmplitude == 0.0)
		return;  // 三扇门都关：不进任何算术（门红线）
	const uint32_t indexBefore = camera.yawFrameIndex;
	camera.yawFrameIndex += 1u;  // 先加后用（约定见 applyFrameDrivenYaw 的 indexBefore）
	applyFrameDrivenYaw(camera, indexBefore);
	// 推拉**在 yaw 之后**：本帧的视线方向要用本帧的角度（先推后转会让首帧沿上一帧的视线走，
	// 而消费方拿「相邻帧位移 = 本帧视线 × frameDolly」反推速率，方向取上一帧 = 系统性偏差）。
	applyFrameDrivenDolly(camera);
}

/**
 * 跟随 rig 的输入动作门（registry ctx；模式宿主按当前模式写）：
 * 试玩且启用跟随 rig 时由**当前相机控制器 hook** 跳过 camera/orbit/look 动作消费
 *（避免与跟随控制器抢键，也避免 rotate=false 时 orbit 仍被消费）。cameraSystem 不再
 * 自己读这道门决定是否调 applyCameraActions；各子系统 controller step 自己检查它。
 * 编辑器模式下 active=false，视口相机照常。
 */
export struct FollowRigActionGate {
	bool active = false;       ///< true = 当前相机控制器 hook 跳过 applyCameraActions
	bool consumeLook = false;  ///< true = 跟随 rig 自己消费 look_x（rotate=true）
};

/**
 * 相机输入控制挂点（registry ctx；§4.3 相机控制权解耦的中性边界）。
 *
 * 谁会消费相机输入动作由**当前相机所有者子系统的控制器**决定（playground 或 CellMap
 * 编辑器各注册一枚），内核的 `cameraSystem` 只在挂点存在且有 step 时调用它。
 *
 * 约定：
 * - **无 hook = 当前无相机输入控制 owner**：不读 `InputActions`（不是回落到内核默认）。
 * - 通用相机数据/投影/fps/trackball 数学与 `applyCameraActions` 仍住本模块（一份，不复制）；
 *   控制器 hook 只负责决定“本帧是否以及怎样”调用它（例如检查 `FollowRigActionGate`）。
 * - 联合模式（同一配置声明多个相机 owner）当前按过渡判据由 cellmap 优先；完整所有权
 *   裁决留后续 ModeStack 批次。
 */
export struct CameraControlHook {
	std::function<void(Camera&, entt::registry&, float dt)> step;
};

namespace {

/** 相机输入控制与跟随两段（`cameraSystem` 两个重载共用一份，避免两份接线各自漂）。 */
void applyCameraOwners(entt::registry& rg, Camera& camera, float dt) {
	if (const auto* hook = rg.ctx().find<CameraControlHook>(); hook != nullptr && hook->step)
		hook->step(camera, rg, dt);
	if (const auto* follow = rg.ctx().find<CameraFollowTarget>())
		applyCameraFollow(camera, *follow, dt);
}

}  // namespace

/**
 * 相机 system（每帧一次，system 链首位：camera→origin→animation→bounds→projection→renderlist）：
 * 1) 相机输入控制：查 registry ctx 的 `CameraControlHook`，有 `step` 才调用（由子系统控制器
 *    决定是否消费 `InputActions`；无 hook = 无输入 owner，不读 `InputActions`）；
 * 2) 跟随姿态（CameraFollowTarget，valid=false / 目标不动 = 逐位不变）；
 * 3) 帧驱动激励（两枚诊断门 `frame_yaw` / `frame_dolly`，默认全关；见 applyFrameDrivenMotion，
 *    计数器只在这里推进一次，两门共用）。
 * @param rg registry（读 CameraControlHook / CameraFollowTarget；写 Camera）
 * @param dt 帧间隔（秒，调用方已限幅到 0.1s）
 */
export void cameraSystem(entt::registry& rg, float dt) {
	auto& camera = rg.ctx().get<Camera>();
	applyCameraOwners(rg, camera, dt);
	applyFrameDrivenMotion(camera);  // 门 `frame_yaw` / `frame_dolly`（默认 0 = 早退，机位逐位不变）
}

/**
 * 带「冻结帧驱动」开关的相机 system 重载（帧循环调用；阶段 1B 冻结状态采集用）。
 *
 * 语义与 2 参版逐位相同，**只多一条**：`freezeFrameDriven == true` 时**不推进**帧驱动
 * `frame_yaw` / `frame_dolly`。调用方（帧循环）在 `SimControl.paused && stepsThisFrame == 0`
 * （暂停且本帧没消费排队单步）时置真。
 * 为什么必须这样：GT 参考要在同一状态 `S(t)` 下连拍 N 帧子像素抖动样本，而抖动相位
 * 跟 `frameId` 走、状态跟 `stepIndex` 走；`/sim/control` 暂停时 `stepIndex` 不动，
 * 但旧行为里 `yawFrameIndex` 仍按渲染帧 +1 ⟹ 相机每张样本都转一格，「同状态」不成立。
 * 暂停文档本来就承诺「相机 WASD、动画、灯全停」，本重载让帧驱动诊断门也遵守同一暂停语义。
 * 不暂停（含 deterministic 1 步/帧）与 2 参版逐位相同；`frame_yaw = frame_dolly = 0`
 * 的交付默认路径连本分支都不进入任何算术。
 * @param rg registry（读 CameraControlHook / CameraFollowTarget；写 Camera）
 * @param dt 帧间隔（秒）
 * @param freezeFrameDriven true = 本帧不推进帧驱动相机（暂停 0 步帧；见函数头注释）
 */
export void cameraSystem(entt::registry& rg, float dt, bool freezeFrameDriven) {
	auto& camera = rg.ctx().get<Camera>();
	applyCameraOwners(rg, camera, dt);
	if (freezeFrameDriven)
		return;  // 暂停 0 步帧：冻结帧驱动相机（同状态多帧抖动采样；见函数头注释）
	applyFrameDrivenMotion(camera);
}


}  // namespace Knodax
