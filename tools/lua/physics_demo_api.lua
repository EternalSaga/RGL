--!role meta stub
-- 由 tools/ffi/apigen.py 生成；**不要手改**。
-- 语义来自运行时契约清单（tools/ffi_contract_dump --dump-contract），
-- 参数名来自 C++ AST（../../tools/physics_script_api.hpp）。重新生成：
--   python3 tools/ffi/apigen.py stub
-- 闸里的 `apigen check` 重新生成后逐字节比对，漂移即红。

---@meta

---@class BodyId

---@class Err

---@class Vec3
---@field x number
---@field y number
---@field z number
local Vec3 = {}

---@param x number
---@param y number
---@param z number
---@param half_extent number
---@param mass number
---@param friction number
---@return BodyId|nil value, Err|nil err
function spawn_box(x, y, z, half_extent, mass, friction) end

---@param x number
---@param y number
---@param z number
---@param radius number
---@param mass number
---@param friction number
---@return BodyId|nil value, Err|nil err
function spawn_sphere(x, y, z, radius, mass, friction) end

---@param id BodyId
---@param ix number
---@param iy number
---@param iz number
---@return true|nil ok, Err|nil err
function apply_impulse(id, ix, iy, iz) end

---@param id BodyId
---@param ix number
---@param iy number
---@param iz number
---@param px number
---@param py number
---@param pz number
---@return true|nil ok, Err|nil err
function apply_impulse_at(id, ix, iy, iz, px, py, pz) end

---@param id BodyId
---@param vx number
---@param vy number
---@param vz number
---@return true|nil ok, Err|nil err
function set_velocity(id, vx, vy, vz) end

---@param id BodyId
---@param x number
---@param y number
---@param z number
---@return true|nil ok, Err|nil err
function teleport(id, x, y, z) end

---@param id BodyId
---@param active boolean
---@return true|nil ok, Err|nil err
function set_active(id, active) end

---@param id BodyId
---@return Vec3|nil value, Err|nil err
function body_position(id) end

---@return number
function body_count() end

---@return Vec3
function camera_position() end

---@return Vec3
function camera_forward() end

---@return true|nil ok, Err|nil err
function physics_throw() end

---@return true|nil ok, Err|nil err
function physics_push() end

---@return true|nil ok, Err|nil err
function physics_reset() end

---@param msg string
function log(msg) end

---@param code number
---@return Err
function err_at(code) end
