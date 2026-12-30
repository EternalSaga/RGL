--!role experimental script play
-- play_village_exterior.lua —— 村庄外景通用试玩控制器（走格/Portal/实体脚本交互；宝箱可选）。
--
-- 与 play_demo.lua 同一套移动与输入模型，但：出生格由本场景常量给出；宝箱可选
-- （chest_placement_id()==0 时不碰宝箱 FFI）；E 交互优先查 portal_near（同层射程内最近
-- portal → request_portal 写玩法激活车道），其次 nearest_scripted_placement → entity_event，
-- 最后才是兼容旧宝箱 toggle。玩法状态只活在 Lua 侧；C++ 只做查询/写状态/提交车道。

local SPAWN = { x = 6, z = 18 }
local SPEED = 1.2
local RANGE = 1.5
local MAX_CELLS_PER_FRAME = 4

local IDLE = "idle"
local WALK = "walk"
local CHEST_BASE = "base"
local CHEST_OPEN = "open"
local CHEST_CLOSE = "close"

local cellX, cellZ = SPAWN.x, SPAWN.z
local targetX, targetZ = SPAWN.x, SPAWN.z
local progress = 0.0
local facing = math.atan(0, -1)
local moving = false
local chestOpen = false
local heroClip = IDLE
local blockedReported = false

local function pickDirection()
	local fx = (input_held("camera_right") and 1 or 0) - (input_held("camera_left") and 1 or 0)
	local fz = (input_held("camera_back") and 1 or 0) - (input_held("camera_forward") and 1 or 0)
	if fx ~= 0 and fz ~= 0 then
		return 0, 0
	end
	return fx, fz
end

local heroCenter

local function beginStep(dx, dz)
	targetX, targetZ = cellX + dx, cellZ + dz
	moving = true
	facing = math.atan(dx, dz)
	local x, y, z = heroCenter()
	emit_event_at("play.footstep", x, y, z)
end

local function arrive()
	cellX, cellZ = targetX, targetZ
	moving = false
	progress = progress - 1.0
	if progress < 0.0 then
		progress = 0.0
	end
end

local function reportBlocked(dx, dz)
	if blockedReported then
		return
	end
	blockedReported = true
	log("play: 格 " .. (cellX + dx) .. "," .. (cellZ + dz) .. " 走不通 → 停在格 "
		.. cellX .. "," .. cellZ)
end

local function settle()
	targetX, targetZ = cellX, cellZ
	progress = 0.0
end

heroCenter = function()
	local from = cell_center(cellX, cellZ)
	local to = cell_center(targetX, targetZ)
	local half = hero_height() * 0.5
	return from.x + (to.x - from.x) * progress,
		from.y + (to.y - from.y) * progress + half,
		from.z + (to.z - from.z) * progress
end

local function writePose()
	local x, y, z = heroCenter()
	local ok, err = set_hero_pose(x, y, z, facing)
	if not ok then
		log("play: set_hero_pose 失败（code=" .. tostring(err) .. "）")
	end
end

local function setHeroClip(name)
	if name == heroClip then
		return
	end
	heroClip = name
	local ok, err = set_hero_animation(name, true)
	if not ok then
		log("play: set_hero_animation 失败（code=" .. tostring(err) .. "）")
	end
end

local function tryInteract()
	if not input_pressed("interact") then
		return false
	end
	local hero = hero_position()
	if not hero then
		log("play: 按 E 但读不到主角位姿")
		return false
	end
	-- ① Portal：同层、射程内最近；请求成功 = 本帧不再写位姿，等帧边界换场。
	local level = cell_level(cellX, cellZ)
	local portalId = portal_near(hero.x, hero.z, level)
	if portalId ~= 0 then
		local ok, err = request_portal(portalId)
		if ok then
			log("play: 按 E 触发 portal id=" .. portalId .. "（请求换场）")
			return true
		end
		log("play: request_portal(" .. portalId .. ") 失败（code=" .. tostring(err) .. "）")
	end
	-- ② 附近带脚本的 placement → 实体脚本 on_interact。
	local scripted = nearest_scripted_placement(hero.x, hero.z, RANGE)
	if scripted ~= 0 then
		local ok, err = entity_event("interact", scripted)
		if not ok then
			log("play: entity_event(interact, " .. scripted .. ") 失败（code="
				.. tostring(err) .. "）")
		end
		return false
	end
	-- ③ 兼容旧宝箱（没有挂实体脚本的村庄宝箱）。
	local chestId = chest_placement_id()
	if chestId <= 0 then
		return false
	end
	local chest = chest_position()
	if not chest then
		return false
	end
	local dx = hero.x - chest.x
	local dz = hero.z - chest.z
	if dx * dx + dz * dz >= RANGE * RANGE then
		return false
	end
	chestOpen = not chestOpen
	if chestOpen then
		emit_event_at("play.chest_opened", chest.x, chest.y, chest.z)
	end
	local clip = chestOpen and CHEST_OPEN or CHEST_CLOSE
	local ok, err = set_chest_animation(clip, false)
	if not ok then
		log("play: set_chest_animation 失败（code=" .. tostring(err) .. "）")
	end
	return false
end

local function advance(wantsToMove, stepSeconds)
	local dx, dz = pickDirection()
	if not moving and wantsToMove then
		if can_step(cellX, cellZ, cellX + dx, cellZ + dz) then
			beginStep(dx, dz)
			progress = 0.0
			blockedReported = false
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
			beginStep(nextDx, nextDz)
			blockedReported = false
		end
	end
	if not moving then
		settle()
	end
end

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
	if chest_placement_id() > 0 then
		set_chest_animation(CHEST_BASE, false)
	end
	local spawn = cell_center(SPAWN.x, SPAWN.z)
	log("play: on_start 出生格 " .. SPAWN.x .. "," .. SPAWN.z .. " 世界 x=" .. spawn.x
		.. " z=" .. spawn.z .. " 表面 y=" .. spawn.y)
end

local function on_frame(frame, dt, step_index, frame_seconds, frame_driven)
	local stepSeconds = dt
	if frame_driven then
		stepSeconds = frame_seconds
	end
	local dx, dz = pickDirection()
	advance(dx ~= 0 or dz ~= 0, stepSeconds)
	if tryInteract() then
		return
	end
	writePose()
	setHeroClip(moving and WALK or IDLE)
end

return { on_start = on_start, on_frame = on_frame }
