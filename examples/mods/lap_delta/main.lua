-- Crossings at thousandths of the lap. Interpolate across small gaps between
-- frames. Ignore partial laps, jumps, reversals across the line and restarts.
local lap, previous, previous_time, samples, best, best_time
function on_hud(frame)
    if not frame.progress or not frame.lap_time or frame.lap < 1 then return end
    local p = math.min(1000, math.floor(frame.progress*1000+.5))
    local t = frame.lap_time
    -- A rolling start can already display lap 1 before the first crossing.
    local crossed = previous and previous >= 990 and p < 10
    if lap ~= frame.lap or crossed then
        if crossed and frame.lap == lap+1 and samples then
            local finish = previous_time
            if not best_time or finish < best_time then best, best_time = samples, finish end
        end
        lap, previous, previous_time = frame.lap, p, t
        samples = p < 10 and {[p] = t} or nil
    end
    if p-previous > 40 or p < previous-10 or t < previous_time then samples = nil end
    if samples and p > previous then
        for i = previous+1, p do
            samples[i] = previous_time + (t-previous_time)*(i-previous)/(p-previous)
        end
    end
    if not samples or p > previous then previous, previous_time = p, t end
    local x, y = hud.anchor("top_center", 0, frame.onboard and 106 or 88)
    if game == "gt4r" then
        if frame.width >= 600 then x, y = frame.width/2 + 96, 77
        else x, y = frame.width/2 + 49, 103 end
    end
    draw.rect(x-39, y-9, 78, 18, "#071220d9")
    if not best or not best[p] or not samples then
        draw.text(x, y, "DELTA   —", "#b7c8d4", 12)
        return
    end
    local d = t-best[p]
    local n = math.floor(math.abs(d)*100+.5)
    local value = (d < 0 and "-" or "+") .. (n//100) .. "." .. ((n//10)%10) .. (n%10)
    draw.text(x, y, value, d < 0 and "#70efbf" or "#ff8c75", 15)
end
