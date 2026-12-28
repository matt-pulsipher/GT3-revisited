-- Sense of Speed, from Akbarlosers' design: up to 20% wider at speed, a 3 cm pull under a
-- full g, and a shake of a few millimetres that grows on rough road.
local widened = {chase = true, far_chase = true, high_chase = true, bumper = true, roof = true}
local driving = {in_car = true, chase = true, far_chase = true, high_chase = true, bumper = true, roof = true}
local speed_share, pull, rough, phase, last_time = 0, 0, 0, 0, nil

local function clamp(x, lo, hi) return math.max(lo, math.min(hi, x)) end

function on_camera(v)
    if last_time == nil or v.time < last_time or v.time > last_time + 0.5 then
        speed_share, pull, rough, phase = 0, 0, 0, 0
    end
    last_time = v.time
    if v.mode == "replay" or not driving[v.view] then return nil end
    local s = settings.intensity / 100
    local ease = 1 - math.exp(-10 * v.dt)
    -- 0 below 30 km/h, all of it from 180 km/h, eased at both ends.
    local t = clamp((math.abs(v.speed) * 3.6 - 30) / 150, 0, 1)
    speed_share = speed_share + (t * t * (3 - 2 * t) - speed_share) * ease
    pull = pull + (v.accel.forward - pull) * ease
    rough = rough + (clamp(math.abs(v.accel.up) / 9.81, 0, 1) - rough) * ease
    phase = (phase + 2 * math.pi * 11 * v.dt) % (2 * math.pi)
    local shake = s * speed_share * (0.001 + 0.004 * rough)
    return {
        widen = widened[v.view] and 1 + 0.2 * s * speed_share or 1,
        back = 0.03 * s * clamp(pull / 9.81, -1, 1),
        right = shake * math.sin(phase),
        up = shake * math.sin(phase + 1.2),
    }
end
