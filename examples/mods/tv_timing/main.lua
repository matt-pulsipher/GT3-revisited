-- All three games use the same entry IDs in this frame's order, events and radar data.
local white, dim, cyan, gold = 0xf9fcffff, 0xb2c1ccff, 0x51e4eeff, 0xffcc53ff
local function gap(car)
    if car.in_pits then return "PIT" end
    if car.finished then return "FIN" end
    if car.position == 1 then return "LEAD" end
    local t = car.gap
    if settings.interval then t = car.interval end
    if not t then return "--" end
    local n = math.floor(100 * t + 0.5)
    local fraction = n % 100
    return "+" .. (n // 100) .. "." .. (fraction < 10 and "0" or "") .. fraction
end

function on_hud(f)
    local order = f.standings
    if not f.opponents_available or #order < 2 then return end
    hud.hide("order")
    hud.hide("lap")
    if not settings.map then hud.hide("map") end
    local x,y = hud.anchor("top_left", 14, 17)
    local rows, focus = math.min(settings.rows, #order), 1
    for i, car in ipairs(order) do
        if car.id == f.focus then focus = i end
    end
    local first = math.max(1, math.min(#order - rows + 1, focus - rows // 2))
    local lap = order[1].lap
    local title = "LAP  " .. lap
    if f.total_laps > 0 then title = title .. " / " .. f.total_laps end
    if (f.time_limit or 0) > 0 then
        local left = math.max(0, math.ceil(f.time_limit - f.elapsed))
        title = "TIME  " .. (left // 60) .. ":" .. (left % 60 < 10 and "0" or "") .. (left % 60)
    end
    if not f.started then title = "GRID" end
    draw.rect(x,y,154,17,0x0a1423f8)
    draw.image("flag",x+5,y+4,14,9)
    draw.text(x+24,y+8.5,title,white,10,83)
    draw.text(x+110,y+8.5,settings.interval and "INT" or "GAP",cyan,9,38,1)
    draw.rect(x,y+16,154,1,cyan)
    for row = 0, rows-1 do
        local i, top = first+row, y+17+row*14
        local car = order[i]
        local selected = i == focus
        draw.rect(x,top,154,13.6, selected and 0x194359f6 or 0x091422db)
        draw.rect(x,top,18,13.6, selected and cyan or 0x1c2d40fa)
        draw.text(x+9,top+7,car.position, selected and 0x0a1423ff or white,10)
        draw.text(x+23,top+7,car.driver or car.name or car.label or "Entry",white,10,87)
        local close = i > 1 and car.interval and car.interval < 1 and not car.finished
        draw.text(x+111,top+7,gap(car),close and gold or dim,9.5,37,1)
        if close then draw.rect(x+152,top,2,14,gold) end
    end
end
