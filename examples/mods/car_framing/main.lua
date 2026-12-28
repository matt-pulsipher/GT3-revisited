-- Car Framing, from Alexun78's design: a trackside shot's lens widens only as far as the car's
-- box needs, through a spring that turns at most 45 lens degrees a second, and holds while the
-- car is too close for any lens up to the widest.
--
-- Lens degrees count a picture whose half-width tangent is 1.4556 times the lens's own, as the
-- course camera scripts do; their widest lens, 100, shows 120 degrees across the 4:3 picture.
local scale, widest = 1.4556, 100
local x, v, want = 0, 0, 0 -- the widening over the shot's lens, its rate and its goal

local function lens_of(half) return math.deg(2 * math.atan(half / scale)) end
local function half_of(lens) return scale * math.tan(math.rad(lens) / 2) end

function on_camera(view)
    if view.view ~= "trackside" then
        x, v, want = 0, 0, 0
        return nil
    end
    -- The shot's own lens before the player's zoom, which divides it.
    local half = math.tan(math.rad(view.fov) / 2)
    local own = lens_of(half) * view.zoom
    local box = view.box
    local solved = math.max(own, widest)
    if box then
        local share = settings.share / 100
        local need = half * math.max((box.right - box.left) / (2 * share), -box.left, box.right, -box.bottom, box.top)
        solved = math.min(math.max(own, lens_of(need)), math.max(own, widest))
    end
    local hold = own < widest and solved >= widest
    if view.cut then
        -- A new shot, a seek or a restart: the lens starts where the car needs it.
        x, v = hold and 0 or solved - own, 0
        want = x
    elseif hold then
        want, v = x, 0
    else
        -- The goal moves at most 45 a second; the spring follows it in steps of 1/60 s or less
        -- over the race time since the last picture (none while paused). A second settles it, so
        -- a longer stretch (a skip ahead) counts as one second.
        local dt = math.min(view.dt, 1)
        local steps = math.ceil(dt * 60 - 1e-6)
        local h = steps > 0 and dt / steps or 0
        for _ = 1, steps do
            want = want + math.max(-45 * h, math.min(45 * h, solved - own - want))
            v = math.max(-45, math.min(45, v + (30 * (want - x) - 11 * v) * h))
            x = x + v * h
        end
    end
    local lens = math.min(math.max(own + x, own), math.max(own, widest)) / view.zoom
    if lens * view.zoom <= own then return nil end
    return {widen = half_of(lens) / half}
end
