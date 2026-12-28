-- Right and forward are in the player's frame, in metres. Estimate the gap by
-- projecting each vehicle's footprint on the line joining their centres.
local function extent(car, x, y, angle)
    local c, s = math.cos(angle), math.sin(angle)
    return (math.abs(x*c - y*s)*car.width + math.abs(x*s + y*c)*car.length) / 2
end

local visibility, last = 0, nil
function on_hud(frame)
    local dt = last and math.max(0, math.min(.1, frame.time-last)) or 0
    last = frame.time
    local range = settings.range
    local nearest = range
    for _, car in ipairs(frame.opponents) do nearest = math.min(nearest, car.distance) end
    local target = math.min(1, (range-nearest) / 3)
    if settings.onboard and not frame.onboard then target = 0 end
    visibility = visibility + (target-visibility) * math.min(1, dt*12)
    if visibility < .02 then return end
    local function tint(rgb, a) return (rgb << 8) | math.floor(a*visibility) end

    local radius = 36 * settings.size / 100
    local margin = radius + 35
    local x, y = hud.anchor("bottom_left", margin + (frame.width-2*margin)*settings.horizontal/100, -117)
    local scale = (radius-4) / range
    local function tick(a, length, width, color)
        local dx, dy = math.sin(a), -math.cos(a)
        draw.line(x+dx*(radius-length), y+dy*(radius-length), x+dx*radius, y+dy*radius, color, width)
    end
    draw.circle(x, y, radius+2, tint(0x060d16, 188))
    draw.circle(x, y, radius*.51, tint(0x29394c, 125))
    for j = 0, 47 do tick(j*math.pi/24, j%6 == 0 and 4 or 1.5, 1, tint(0xffffff, 115)) end

    local icon = game == "gt4r" and "gt4.tire_diagram_car" or "vehicle"
    local function marker(car, dx, dy, angle, color)
        local px, py = x+dx*scale, y-dy*scale
        local w, h = math.max(3, car.width*scale), math.max(6, car.length*scale)
        if game == "gt4r" then
            -- The disc's tire diagram can be nearly black. Add a thin outline.
            draw.sprite("vehicle", px, py, w+1.4, h+1.4, angle, color)
        end
        draw.sprite(icon, px, py, w, h, angle, color)
    end
    for _, car in ipairs(frame.opponents) do
        local d = car.distance
        if d < range then
            local dx, dy = car.right, car.forward
            local a = math.atan(dx, dy)
            local nx, ny = math.sin(a), math.cos(a)
            local gap = d - extent(frame.player,nx,ny,0) - extent(car,nx,ny,car.relative_heading)
            local rgb = gap < 2 and 0xff4c40 or 0x76dfff
            local color = tint(rgb, 255)
            marker(car, dx, dy, car.relative_heading, color)
            -- Keep enough room in the command budget even for large grids.
            local strength = math.max(0, math.min(1, 1-gap/range))
            tick(a, 3.5, 3 + 9*strength, tint(rgb, 90+165*strength))
        end
    end
    marker(frame.player, 0, 0, 0, tint(0xffffff,255))
end
