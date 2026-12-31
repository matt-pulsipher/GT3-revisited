-- Shift lights at the engine speed where the next gear starts to pull harder.

local points, known = {}, nil

local function torque_at(curve, rpm)
    if rpm <= curve[1].rpm then return curve[1].torque end
    for i = 2, #curve do
        local a, b = curve[i-1], curve[i]
        if rpm <= b.rpm then
            return a.torque + (b.torque-a.torque) * (rpm-a.rpm) / (b.rpm-a.rpm)
        end
    end
    return curve[#curve].torque
end

-- From the power peak up: the first speed at which this gear pushes no harder than the next one would.
local function shift_point(car, gear)
    local this, next_gear = car.ratios[gear], car.ratios[gear+1]
    local curve, best, start = car.torque, 0, 1
    for i = 1, #curve do
        local power = curve[i].torque * curve[i].rpm
        if power > best then best, start = power, i end
    end
    for i = start, #curve do
        local rpm = curve[i].rpm
        if curve[i].torque * this <= torque_at(curve, rpm*next_gear/this) * next_gear then return rpm end
    end
    return car.rev_limit
end

function on_hud(f)
    local car = f.car
    if f.mode ~= "drive" or f.complete or not car or car.gearbox ~= "stepped" or #car.torque < 2 then return end
    if car ~= known then
        known, points = car, {}
        for gear = 1, #car.ratios-1 do points[gear] = shift_point(car, gear) end
    end
    local target = points[f.gear]
    if not target then return end -- top gear, neutral or reverse
    -- Short of the limiter, which cuts the engine.
    target = math.min(target, car.rev_limit-150) - settings.lead

    local x, y = hud.anchor("bottom_center", 0, -112)
    local share = (f.rpm/target - .7) / .3
    local now = share >= 1
    draw.rect(x-50, y-5, 100, 10, 0x06101ed0)
    for i = 1, 12 do
        local color = 0x485260ff
        if now then color = f.time*26 % 2 < 1 and 0xffffffff or 0xff3a28ff
        elseif share*12 >= i then color = i < 9 and 0xb8d0e8ff or 0xffce67ff end
        draw.rect(x-47 + (i-1)*8, y-3, 6, 6, color)
    end
    if settings.readout then draw.text(x, y-12, math.floor(target+.5) .. " RPM", 0xffffffff, 10) end
end
