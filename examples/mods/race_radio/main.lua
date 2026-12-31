-- Speaks through the game's mixer and writes the same message in the player's language.
local EN = {
    start = "Green light, go get them!",
    fuel = "Fuel for two laps. Think about stopping.",
    last_lap = "Last lap! Give it everything!",
    win = "We've won the race!",
    podium = "Podium! Third place!",
    second = "Second place!"
}
local ES = {
    start = "¡Semáforo verde, a por ellos!",
    fuel = "Gasolina para dos vueltas. Ve pensando en parar.",
    last_lap = "¡Última vuelta! ¡Dalo todo!",
    win = "¡Hemos ganado la carrera!",
    podium = "¡Podio! ¡Terceros!",
    second = "¡Segunda posición!"
}
local TEXT = language == "es" and ES or EN

local shown, shown_until = nil, 0
local fuel_at_line, used, warned
local previous = -1
local finished -- the player is over the line, the place not yet called

local function say(f, call, urgent)
    if urgent then sound.stop() end
    if sound.busy() then return false end
    if call ~= "second" and settings.volume > 0 then sound.play(call, settings.volume / 100) end
    shown, shown_until = TEXT[call], f.elapsed + 5
    return true
end

-- At the line: what the last lap used tells how far the tank goes.
local function lap(f, me)
    if f.total_laps > 1 and me.laps == f.total_laps - 1 then say(f, "last_lap") end
    if me.fuel then
        if fuel_at_line and fuel_at_line > me.fuel then used = fuel_at_line - me.fuel end
        fuel_at_line = me.fuel
        local left = f.total_laps - me.laps
        if used and not warned and me.fuel < used * 3 and (f.total_laps == 0 or me.fuel < used * left) then warned = say(f, "fuel") end
    end
end

function on_hud(f)
    if f.mode == "replay" then return end
    if f.elapsed < previous then shown, fuel_at_line, used, warned, finished = nil, nil, nil, nil, nil end
    previous = f.elapsed
    local me
    for _, e in ipairs(f.standings) do if e.player then me = e end end
    if not me or not f.started then return end
    for _, e in ipairs(f.events) do
        if e.type == "start" and f.elapsed < 5 then say(f, "start")
        elseif e.id == me.id and e.type == "lap" and not me.finished then lap(f, me)
        elseif e.id == me.id and e.type == "pit_out" then fuel_at_line, warned = nil, false
        elseif e.id == me.id and e.type == "finish" then finished = true
        end
    end
    -- A later arrival can still take the place: called only once it can't.
    if finished and f.position_final then
        finished = false
        if #f.standings > 1 and me.position <= 3 then
            say(f, me.position == 1 and "win" or me.position == 2 and "second" or "podium", true)
        end
    end
    if shown and f.elapsed < shown_until then
        local x, y = hud.anchor("top_right", -14, 98)
        draw.text(x - 219.4, y + .6, shown, 0x000000ff, 9, 220, 1)
        draw.text(x - 220, y, shown, 0xf0f0f0ff, 9, 220, 1)
    end
end
