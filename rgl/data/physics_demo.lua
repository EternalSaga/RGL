-- physics_demo.lua —— 刚体物理的**脚本 system**（lua_cpp FFI 的第一个真实消费者）。
--
-- ## 谁在什么时候跑
--
-- C++ 的 `physics_script` 在启动期装载本文件并调 `on_start()`；之后每帧在
-- `PhysicsWorld::step` **之前**调 `on_frame()`。宿主先写五个全局：
--   action_throw / action_push / action_reset（本帧按键）、frame（0 起）、dt（1/60）。
--
-- ## 方言
--
-- lua_cpp 是 **0-based** 方言；本文件只用语言核心 + 下面这些 FFI 全局，不碰 io/os。
-- FFI 面（签名见 rgl/scene/physics_script_impl.cppm）：
--   spawn_box(x,y,z,half_extent,mass,friction) -> BodyId | nil, Err
--   spawn_sphere(x,y,z,radius,mass,friction)   -> BodyId | nil, Err
--   body_position(id) -> Vec3 | nil, Err     （Vec3 是聚合体，读 .x/.y/.z）
--   apply_impulse(id, ix,iy,iz) / apply_impulse_at(id, ix,iy,iz, px,py,pz)
--   set_velocity(id, vx,vy,vz) / teleport(id, x,y,z) / set_active(id, active)
--   camera_position() / camera_forward() -> Vec3
--   physics_throw() / physics_push() / physics_reset()  —— C++ 批量 kernel
--   body_count() -> number / log(s)
--
-- ## 设计边界
--
-- 脚本只做**编排**：塔摆几层、何时推/投/重置。逐刚体查找/位姿回写仍在 C++ kernel
-- （逐实体跨界比 C++ 批量慢两个数量级，见 lua_cpp FFI 手册 §1）。

local kTowerLayers = 6
local kHalfExtent = 0.25 -- 0.5m 立方
local towerTop = nil
local customBall = nil

local function or_log(id, what)
	if id == nil then
		log("physics_demo: " .. what .. " failed")
		return nil
	end
	return id
end

local function check_action(result, what)
	if not result then
		log("physics_demo: " .. what .. " failed")
	end
end

local function throw_custom()
	if not customBall then
		return
	end
	local p = camera_position()
	local f = camera_forward()
	-- 从相机前 1.5m 处发射；速度沿视线 12 m/s（与 C++ 球池同一档）。
	check_action(teleport(customBall, p.x + f.x * 1.5, p.y + f.y * 1.5, p.z + f.z * 1.5),
		"teleport custom ball")
	check_action(set_velocity(customBall, f.x * 12.0, f.y * 12.0, f.z * 12.0),
		"set custom ball velocity")
	check_action(set_active(customBall, true), "activate custom ball")
end

function on_start()
	log("on_start: spawning tower")
	for i = 0, kTowerLayers - 1 do
		-- 单位盒网格 1m；half_extent = 0.25 ⟹ 渲染 scale 0.5。底层中心 y = half_extent。
		local id = or_log(spawn_box(0.0, kHalfExtent + i * 2.0 * kHalfExtent, 0.0,
			kHalfExtent, 2.0, 0.8), "spawn_box layer " .. i)
		if id then towerTop = id end
	end
	-- 脚本自己 spawn 一枚球（隐藏待命；用来测 spawn_sphere/teleport/set_velocity/聚合体）。
	customBall = or_log(spawn_sphere(0.0, -50.0, 0.0, 0.5, 1.0, 0.5), "spawn custom ball")
	if customBall then
		check_action(set_active(customBall, false), "hide custom ball")
	end
	log("on_start: bodies = " .. body_count())
end

function on_frame()
	-- 复位优先：把塔和球都收回初始位姿，再接受本帧的投/推。
	if action_reset then
		check_action(physics_reset(), "reset")
		if customBall then
			check_action(teleport(customBall, 0.0, -50.0, 0.0), "hide custom ball")
			check_action(set_active(customBall, false), "deactivate custom ball")
		end
		log("reset")
	end
	if action_throw then
		check_action(physics_throw(), "throw")
		throw_custom()
	end
	if action_push then
		check_action(physics_push(), "push")
	end
	-- 无键盘输入也能看到动作：C++ 写的全局 frame（0 起）驱动三拍。
	if frame == 300 then
		check_action(physics_throw(), "scripted throw")
		throw_custom()
	end
	if frame == 360 then
		check_action(physics_push(), "scripted push")
	end
	if frame == 1200 then
		check_action(physics_reset(), "scripted reset")
		if customBall then
			check_action(teleport(customBall, 0.0, -50.0, 0.0), "hide custom ball")
			check_action(set_active(customBall, false), "deactivate custom ball")
		end
		log("scripted reset at frame 1200")
	end
	-- 第 240 帧给顶箱一个抬高作用点的冲量（力臂 = +0.2m ⟹ 既有平移也有扭矩）。
	if frame == 240 and towerTop then
		local p = body_position(towerTop)
		if p then
			check_action(apply_impulse_at(towerTop, 8.0, 0.0, 0.0, p.x, p.y + 0.2, p.z),
				"scripted impulse")
			log("scripted push at frame 240")
		end
	end
end
