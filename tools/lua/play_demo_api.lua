--!role meta stub
-- 由 tools/ffi/apigen.py 生成；**不要手改**。
-- 语义来自运行时契约清单（tools/play_ffi_contract_dump --dump-contract），
-- 参数名来自 C++ AST（../../tools/play_script_api.hpp）。重新生成：
--   python3 tools/ffi/apigen.py stub
-- 闸里的 `apigen check` 重新生成后逐字节比对，漂移即红。

---@meta

---@class Err

---@class Vec3
---@field x number
---@field y number
---@field z number
local Vec3 = {}

---@param name string
---@return boolean
function input_held(name) end

---@param name string
---@return boolean
function input_pressed(name) end

---@param x number
---@param z number
---@return boolean
function cell_walkable(x, z) end

---@param x number
---@param z number
---@return number
function cell_level(x, z) end

---@param x number
---@param z number
---@return number
function cell_placement(x, z) end

---@param x number
---@param z number
---@return Vec3|nil value, Err|nil err
function cell_center(x, z) end

---@return number
function unit_meters() end

---@return number
function level_height() end

---@param from_x number
---@param from_z number
---@param to_x number
---@param to_z number
---@return boolean
function can_step(from_x, from_z, to_x, to_z) end

---@return Vec3|nil value, Err|nil err
function hero_position() end

---@return number
function hero_height() end

---@return Vec3|nil value, Err|nil err
function chest_position() end

---@return number
function chest_placement_id() end

---@param x number
---@param z number
---@param level number
---@return number
function portal_near(x, z, level) end

---@param id number
---@return true|nil ok, Err|nil err
function request_portal(id) end

---@param x number
---@param z number
---@param range number
---@return number
function nearest_scripted_placement(x, z, range) end

---@param event string
---@param placement_id number
---@return true|nil ok, Err|nil err
function entity_event(event, placement_id) end

---@param x number
---@param y number
---@param z number
---@param yaw number
---@return true|nil ok, Err|nil err
function set_hero_pose(x, y, z, yaw) end

---@param clip string
---@param loop boolean
---@return true|nil ok, Err|nil err
function set_hero_animation(clip, loop) end

---@param clip string
---@param loop boolean
---@return true|nil ok, Err|nil err
function set_chest_animation(clip, loop) end

---@param name string
function emit_event(name) end

---@param name string
---@param x number
---@param y number
---@param z number
function emit_event_at(name, x, y, z) end

---@param id string
---@param caster_x number
---@param caster_y number
---@param caster_z number
---@param caster_yaw number
---@param target_x number
---@param target_y number
---@param target_z number
---@param target_yaw number
---@return number|nil value, Err|nil err
function play_vfx(id, caster_x, caster_y, caster_z, caster_yaw, target_x, target_y, target_z, target_yaw) end

---@param handle number
---@return number|nil value, Err|nil err
function vfx_duration(handle) end

---@param handle number
---@param name string
---@return number|nil value, Err|nil err
function vfx_marker(handle, name) end

---@param handle number
---@return true|nil ok, Err|nil err
function vfx_cancel(handle) end

---@param handle number
---@return true|nil ok, Err|nil err
function vfx_skip(handle) end

---@param paused boolean
---@return true|nil ok, Err|nil err
function vfx_set_paused(paused) end

---@param scale number
---@return true|nil ok, Err|nil err
function vfx_set_time_scale(scale) end

---@param msg string
function log(msg) end
