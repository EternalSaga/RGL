--!role experimental script play
-- play_demo.lua —— 村庄试玩的**控制器**（游戏逻辑全部在这里；C++ 侧只有查询与写状态的原语）。
--
-- ## 谁在什么时候跑
--
-- C++ 的 `play_script` 宿主在启动期（CellMap 会话建好之后）装载本文件，取 `return` 表里的
-- 两个函数句柄：
--   * `on_start()`：启动期跑一次（把主角从池子的停靠点 y=-50 放到出生格、定初始 clip）；
--   * `on_frame(frame, dt, step_index, frame_seconds, frame_driven)`：每帧在 `cameraSystem`
--     之后、`animationSystem` 之前调用（postCamera）。实参是类型化值，**不写全局表**。
--
-- 分工的裁决（2026-12-06，用户明确要求）：**玩法用 Lua，不用 C++**。
--   * 本文件负责：读输入 → 选方向 → 维护「当前格 / 目标格 / progress / 朝向 / 宝箱开合」
--     → 问 `can_step` → 写 pose 与 clip → E 开箱；
--   * C++ 负责：`CellMap` 的通行判据（Walkable / Blocked / 摆放 footprint / 层间 link）、
--     格心与表面的世界坐标、写 `Transform` 三份量、写 `AnimationState`（含 `startStep`）、
--     输入电平与按下边沿。这些是引擎事实，脚本拿不到就只能靠猜（= 第二份真相）。
--
-- ## 玩法边界（本次刻意不做）
--
-- 只做**正交网格步进**：一格一格走、到格边界才换目标、不做斜走（两个方向同按 = 原地不动，
-- 不猜主轴优先级）、不做寻路、不做跳跃、不做战斗。朝向是离散的（每开始一步定一次 yaw），
-- 不做平滑插值——试玩要验的是「逐实例动画 + 格子通行 + 交互射程」这套机制通不通，不是手感。
--
-- ## 方言与严格全局
--
-- lua_cpp 是 **0-based** 方言；embedding 与 CLI 同一档**严格全局**（ADR-0011）：写未声明的
-- 全局 = 解析错误，所以入口一律 `local`，用 `return` 交给宿主。宿主 `Extern` 注册的名字
-- （下面的 FFI 面）在解析前就已免声明，直接叫即可。可用标准库 = base / table / string /
-- math / utf8（**没有** io / os / debug / package），本文件只用 `math.atan` 与 `math.sqrt`。
--
-- FFI 面（注册点 = kdx/game/mesh_editor/play/play_script_impl.cppm，契约清单 =
-- `just lua-stub-check` 对账的 `tools/lua/play_demo_api.lua`）：
--   input_held(name) -> bool            电平（探针的"前进"覆盖在这条里）
--   input_pressed(name) -> bool         **按下边沿**（探针的 E 脉冲覆盖在这条里）
--   cell_walkable(x,z) -> bool          界内 ∧ Walkable ∧ 非 Blocked ∧ 无摆放
--   cell_level(x,z) -> number           表面层号（越界 = -1）
--   cell_placement(x,z) -> number       所属摆放 id（空格/越界 = 65535）
--   cell_center(x,z) -> Vec3 | nil,Err  格心世界坐标，y = 该格**表面**
--   can_step(fx,fz,tx,tz) -> bool       唯一"能不能迈这一步"的问题（跨层要显式 link）
--   unit_meters() / level_height() -> number
--   hero_position() / chest_position() -> Vec3 | nil,Err
--   hero_height() -> number             主角视觉全高（半高是本文件的约定，所以在这里除）
--   chest_placement_id() -> number      宝箱摆放 id（日志点名用）
--   set_hero_pose(x,y,z,yaw) -> true | nil,Err
--   set_hero_animation(clip, loop) / set_chest_animation(clip, loop) -> true | nil,Err
--   emit_event(name) / emit_event_at(name,x,y,z)  中性语义事件（无音频队列时 no-op）
--   portal_near(x,z,level) -> number   同层射程内最近 portal id（0 = 无）
--   request_portal(id) -> true | nil,Err   把 portal 目标场景/出生点写进玩法激活车道
--   nearest_scripted_placement(x,z,range) -> number   射程内最近带脚本摆放 id
--   entity_event(event,placement_id) -> true | nil,Err   分发到实体脚本（on_interact）
--   log(s)
--
-- ## 宝箱的三个 clip（资产事实，别和玩法混起来）
--
-- `village_chest.glb` 有 `base`（单帧闭合、duration 0）/ `open` / `close`（各 1.0 s）。
-- 🔴 初始态**必须**是 `base`：`close` 的内容是"从开到关"，拿它当初始会在出生帧看到箱子
-- 自己合上。开 → `open`，关 → `close`，两条都是 `loop=false`（C++ 侧夹到末帧、停住不动）。

-- ─── 试玩参数（几何与手感；play.lua 那套 C++ 配置表已删，事实只在这里）───────
local SPAWN = { x = 16, z = 24 } -- 出生格（村庄地图南侧空地）
local SPEED = 0.33                -- 米/秒
local RANGE = 1.5                -- 交互射程（世界米，2D）
local MAX_CELLS_PER_FRAME = 4    -- 一帧最多跨几格（dt 异常大时宁可少走，不许无界循环）

local IDLE = "idle"
local WALK = "walk"
local CHEST_BASE = "base"
local CHEST_OPEN = "open"
local CHEST_CLOSE = "close"
local NO_PLACEMENT = 65535 -- = kNoPlacement（哨兵，只在诊断日志里出现）

-- ─── 运行态（只活在 Lua 侧；C++ 不镜像，镜像了就是第二个真相源）───────────────
local cellX, cellZ = SPAWN.x, SPAWN.z -- 当前所在格（移动中 = 起点格）
local targetX, targetZ = SPAWN.x, SPAWN.z
local progress = 0.0                  -- 起点→目标比例，[0,1)
local facing = math.atan(0, -1)       -- 朝北（模型 +Z 朝前 ⟹ yaw = atan(dx, dz)）
local moving = false
local chestOpen = false
local heroClip = IDLE                 -- 本文件已通知宿主的 clip（换 clip 才调 FFI）
local blockedReported = false         -- "前面走不通"只报一次，否则每秒刷 60 行日志

--- 四个方向位 → 本帧想走的一格位移。**斜走不支持**（两轴都按 = 不动）。
local function pickDirection()
	local fx = (input_held("camera_right") and 1 or 0) - (input_held("camera_left") and 1 or 0)
	local fz = (input_held("camera_back") and 1 or 0) - (input_held("camera_forward") and 1 or 0)
	if fx ~= 0 and fz ~= 0 then
		return 0, 0
	end
	return fx, fz
end

--- 主角中心的世界坐标（定义在下方，先声明让 beginStep 可以发带坐标的事件）。
local heroCenter

--- 起步：定目标格 + 朝向（模型 +Z 朝前）。progress 由调用方管（余量要结转）。
--- 每开始走一格发一次 `play.footstep` 语义事件（音频映射在 audio.lua，脚本不认识音频）。
local function beginStep(dx, dz)
	targetX, targetZ = cellX + dx, cellZ + dz
	moving = true
	facing = math.atan(dx, dz)
	local x, y, z = heroCenter()
	emit_event_at("play.footstep", x, y, z)
end

--- 抵达目标格：cell 追上 target（余量留给下一步的结转）。
local function arrive()
	cellX, cellZ = targetX, targetZ
	moving = false
	progress = progress - 1.0
	if progress < 0.0 then
		progress = 0.0
	end
	log("play: 抵达格 " .. cellX .. "," .. cellZ)
end

--- 撞墙记账：同一次"想走却走不通"只报一次（走通或松手后才重新允许报）。
local function reportBlocked(dx, dz)
	if blockedReported then
		return
	end
	blockedReported = true
	log("play: 格 " .. (cellX + dx) .. "," .. (cellZ + dz)
		.. " 走不通（Walkable/Blocked/摆放 footprint/link）→ 停在格 " .. cellX .. "," .. cellZ)
end

--- 停在格心的形态：target 追平 cell、进度归零（不给下一次插值留半格余量）。
local function settle()
	targetX, targetZ = cellX, cellZ
	progress = 0.0
end

--- 主角中心的世界坐标 = 两格格心按 progress 插值，y 再加半高（模型 AABB 中心 = 原点）。
heroCenter = function()
	local from = cell_center(cellX, cellZ)
	local to = cell_center(targetX, targetZ)
	local half = hero_height() * 0.5
	return from.x + (to.x - from.x) * progress,
		from.y + (to.y - from.y) * progress + half,
		from.z + (to.z - from.z) * progress
end

--- 写主角位姿（每帧都写：即使站着不动，也要保证 drain 把池子 park 回 y=-50 后能立刻复位）。
local function writePose()
	local x, y, z = heroCenter()
	local ok, err = set_hero_pose(x, y, z, facing)
	if not ok then
		log("play: set_hero_pose 失败（code=" .. tostring(err) .. "）")
	end
end

--- 换 clip 才发 FFI（宿主会把 startStep 重置成本帧步号；每帧重置会让循环动画卡在首帧）。
local function setHeroClip(name)
	if name == heroClip then
		return
	end
	heroClip = name
	local ok, err = set_hero_animation(name, true)
	if ok then
		log("play: hero clip → " .. name .. "（loop=true）")
	else
		log("play: set_hero_animation 失败（code=" .. tostring(err) .. "）")
	end
end

--- 交互：E 的**按下边沿** + 主角到宝箱中心的 2D 距离 < RANGE ⟹ 开/关 toggle。
--- 用平方距离比（少一次开方；射程为正，比较结果等价）。
local function tryInteract()
	if not input_pressed("interact") then
		return
	end
	local hero = hero_position()
	local chest = chest_position()
	if not hero or not chest then
		log("play: 按 E 但读不到位姿（hero/chest 实体不在）")
		return
	end
	local dx = hero.x - chest.x
	local dz = hero.z - chest.z
	local distanceSquared = dx * dx + dz * dz
	if distanceSquared >= RANGE * RANGE then
		log("play: 按 E 但离宝箱 " .. math.sqrt(distanceSquared) .. " m > 射程 " .. RANGE
			.. " m（不触发）")
		return
	end
	chestOpen = not chestOpen
	if chestOpen then
		-- 只在关→开时发一次；关箱不发（语义事件是"宝箱打开了"，不是 toggle）。
		emit_event_at("play.chest_opened", chest.x, chest.y, chest.z)
	end
	local clip = chestOpen and CHEST_OPEN or CHEST_CLOSE
	local ok, err = set_chest_animation(clip, false)
	if ok then
		log("play: interact chest id=" .. chest_placement_id() .. " → " .. clip
			.. "（loop=false，播完停末帧）")
	else
		log("play: set_chest_animation 失败（code=" .. tostring(err) .. "）")
	end
end

--- 移动一帧：① 起步 → ② 累 progress 换格（余量结转）→ ③ 停在格心的收口。
local function advance(wantsToMove, stepSeconds)
	local dx, dz = pickDirection()
	if not moving and wantsToMove then
		if can_step(cellX, cellZ, cellX + dx, cellZ + dz) then
			beginStep(dx, dz)
			progress = 0.0
			blockedReported = false
			log("play: 起步 " .. cellX .. "," .. cellZ .. " → " .. targetX .. "," .. targetZ)
		else
			reportBlocked(dx, dz)
		end
	elseif not wantsToMove then
		blockedReported = false
	end

	if moving then
		progress = progress + SPEED * stepSeconds / unit_meters()
		local guard = 0
		while progress >= 1.0 and guard < MAX_CELLS_PER_FRAME do
			guard = guard + 1
			arrive()
			local nextDx, nextDz = pickDirection()
			if nextDx == 0 and nextDz == 0 then
				break
			end
			if not can_step(cellX, cellZ, cellX + nextDx, cellZ + nextDz) then
				reportBlocked(nextDx, nextDz)
				break
			end
			beginStep(nextDx, nextDz)  -- 剩余 progress 不重置 = 结转，"按住"才是连续走
			blockedReported = false
		end
	end
	if not moving then
		settle()
	end
end

--- 启动期一次：把主角放到出生格心、定初始 clip（宝箱 = base，**不是** close）。
local function on_start()
	cellX, cellZ = SPAWN.x, SPAWN.z
	targetX, targetZ = SPAWN.x, SPAWN.z
	progress = 0.0
	moving = false
	chestOpen = false
	heroClip = IDLE
	blockedReported = false
	facing = math.atan(0, -1)
	writePose()
	set_hero_animation(IDLE, true)
	set_chest_animation(CHEST_BASE, false)
	local spawn = cell_center(SPAWN.x, SPAWN.z)
	log("play: on_start 出生格 " .. SPAWN.x .. "," .. SPAWN.z .. " 世界 x=" .. spawn.x
		.. " z=" .. spawn.z .. " 表面 y=" .. spawn.y .. " 半高 " .. hero_height() * 0.5
		.. "；hero clip=" .. IDLE .. "，chest clip=" .. CHEST_BASE .. "（关闭），射程 " .. RANGE
		.. " m，速度 " .. SPEED .. " m/s")
end

--- 每帧：读输入 → 推进 → 写位姿 → 换 clip → E 开箱。
--- `frame_driven` 为真时用 `frame_seconds`（截图档：位置是步号的纯函数、跨进程可复现），
--- 否则用 `dt`（交互档）。这条选择留在脚本侧——宿主只把两个数原样递过来。
local function on_frame(frame, dt, step_index, frame_seconds, frame_driven)
	local stepSeconds = dt
	if frame_driven then
		stepSeconds = frame_seconds
	end
	local dx, dz = pickDirection()
	advance(dx ~= 0 or dz ~= 0, stepSeconds)
	writePose()
	setHeroClip(moving and WALK or IDLE)
	tryInteract()
end

return { on_start = on_start, on_frame = on_frame }
