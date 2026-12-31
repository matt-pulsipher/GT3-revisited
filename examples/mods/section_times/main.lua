-- The game times every section, so the script only subtracts. A lap's times are kept as the
-- game gives them, from the line: {31.2, 58.9, 84.0}, the last one from the lap event.
local white, dim, ahead, behind = 0xf9fcffff, 0xb2c1ccff, 0x8fc4f5ff, 0xff7468ff
local medals = {{"gold", "GOLD", 0xffcc53ff}, {"silver", "SILVER", 0xd5dce3ff}, {"bronze", "BRONZE", 0xd8935aff}}
local lap, times, best = nil, {}, nil
local done, done_until, previous = nil, 0, -1

local function clock(t)
    local ms = math.floor(t * 1000 + .5)
    local s, f = ms // 1000 % 60, ms % 1000
    local text = s .. "." .. (f < 100 and "0" or "") .. (f < 10 and "0" or "") .. f
    if ms < 60000 then return text end
    return ms // 60000 .. "'" .. (s < 10 and "0" or "") .. text
end

local function row(x, y, name, color, value, right, tint)
    draw.rect(x, y, 128, 14, 0x091422b8)
    draw.text(x + 5, y + 7, name, color, 10, 40)
    draw.text(x + 42, y + 7, value, white, 10, 38, 1)
    if right then draw.text(x + 82, y + 7, right, tint, 10, 41, 1) end
end

local function whole(t, count)
    for i = 1, count do if not t[i] then return false end end
    return true
end

function on_hud(f)
    local s, me = f.session, nil
    for _, car in ipairs(f.standings) do
        if car.player then me = car end
    end
    if not s or not me or f.mode ~= "drive" then return end
    local x, y = hud.anchor("top_right", -146, settings.top)

    if s.targets then -- the time left for each medal
        local now = f.lap_time or 0
        for _, medal in ipairs(medals) do
            local target = s.targets[medal[1]]
            if target then
                row(x, y, medal[2], medal[3], clock(target), target > now and clock(target - now) or "--", target > now and white or dim)
                y = y + 14
            end
        end
        if s.cones then row(x, y, "CONES", dim, s.cones .. " / " .. s.cones_total) end
        return
    end

    local count = s.sections
    if not count then return end
    if f.elapsed < previous then lap, times, done = nil, {}, nil end -- a rewind
    previous = f.elapsed
    for _, e in ipairs(f.events) do
        if e.id == me.id and (e.type == "section" or e.type == "lap") and e.lap_time then
            if e.lap ~= lap then lap, times = e.lap, {} end
            times[e.section or count] = e.lap_time
            if e.type == "lap" then
                done, done_until = {times = times, best = best}, f.elapsed + 5
                if whole(times, count) and (not best or e.lap_time < best[count]) then best = times end
                times = {}
            end
        end
    end
    local shown, against = times, best
    if done and f.elapsed < done_until then shown, against = done.times, done.best end
    local first = 1 -- six rows at most, up to the section being driven
    while shown[first + 5] and first + 5 < count do first = first + 1 end
    for i = first, math.min(count, first + 5) do
        local t, from = shown[i], i == 1 and 0 or shown[i - 1]
        local gap = t and against and t - against[i]
        row(x, y, "S" .. i, dim, t and from and clock(t - from) or "--",
            gap and (gap < 0 and "-" or "+") .. clock(math.abs(gap)), gap and gap < 0 and ahead or behind)
        y = y + 14
    end
end
