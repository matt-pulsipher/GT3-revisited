-- A map drawn from the course's own line, with the sector lines, the pit lane's entry and the distance to it.

local size = 120
local known, points, marks

-- The point of the line at a distance along the lap.
local function place(c, distance)
    local at = (distance - c.line_start) / c.line_step
    local i, n = math.floor(at), #c.line
    local a, b
    if c.loop then a, b = c.line[i % n + 1], c.line[(i+1) % n + 1]
    else
        i = math.max(0, math.min(n-2, i))
        a, b = c.line[i+1], c.line[i+2]
    end
    local t = math.max(0, math.min(1, at-i))
    return a.x + (b.x-a.x)*t, a.z + (b.z-a.z)*t
end

-- How far ahead a place on the lap is. Past the finish line the count goes on into the next lap.
local function ahead(c, here, there, length)
    if c.loop then return (there-here) % length end
    return there-here
end

local function build(c)
    local x0, x1, z0, z1 = math.huge, -math.huge, math.huge, -math.huge
    for _, p in ipairs(c.line) do
        x0, x1 = math.min(x0, p.x), math.max(x1, p.x)
        z0, z1 = math.min(z0, p.z), math.max(z1, p.z)
    end
    local scale = size / math.max(x1-x0, z1-z0, 1)
    local mx, mz = (x0+x1)/2, (z0+z1)/2
    local function map(x, z) return {(x-mx)*scale, (z-mz)*scale} end
    points, marks = {}, {}
    local step = math.ceil(#c.line/160) -- a script may draw 256 things
    for i = 1, #c.line, step do points[#points+1] = map(c.line[i].x, c.line[i].z) end
    local last = c.line[c.loop and 1 or #c.line]
    points[#points+1] = map(last.x, last.z)
    local function mark(distance, color)
        if not distance then return end
        local p = map(place(c, distance))
        p.color = color
        marks[#marks+1] = p
    end
    for _, d in ipairs(c.sectors or {}) do mark(d, 0xffce67ff) end
    if c.loop then mark(0, 0xffffffff) end
    mark(c.finish, 0xffffffff)
    if c.pit then mark(c.pit.entry, 0x51e4eeff) end
    c.map = map -- (the table is the script's own)
end

function on_hud(f)
    local c = f.course_data
    if not c or not c.line or not f.progress then return end
    if c ~= known then
        known = c
        build(c)
    end
    hud.hide("map")
    local x, y = hud.anchor("left", 20+size/2, 10)
    for i = 2, #points do
        local a, b = points[i-1], points[i]
        draw.line(x+a[1], y+a[2], x+b[1], y+b[2], 0xd8e2eaff, 2)
    end
    for _, m in ipairs(marks) do draw.circle(x+m[1], y+m[2], 2.5, m.color) end
    local here = f.progress * f.track_length
    local p = c.map(place(c, here))
    draw.circle(x+p[1], y+p[2], 4, 0xff3a28ff)

    local own
    for _, e in ipairs(f.standings) do if e.player then own = e end end
    if not c.pit or not own or own.in_pits or own.finished then return end
    local left = ahead(c, here, c.pit.entry, f.track_length)
    if left > 0 and left <= settings.pit_call then
        draw.text(x, y+size/2+16, "PIT ENTRY  " .. math.ceil(left/10)*10 .. " m", 0x51e4eeff, 12)
    end
end
