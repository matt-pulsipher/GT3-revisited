local next_cut, previous = 0, -1

function on_hud(f)
    if not f.can_direct or not f.started or #f.standings < 2 then return end
    if f.elapsed < previous then next_cut = 0 end
    previous = f.elapsed
    if f.elapsed < next_cut then return end
    local target, best = f.standings[1], 3
    for i = 2, #f.standings do
        local car = f.standings[i]
        if not car.finished and not car.in_pits and car.interval and car.interval < best then
            target, best = car, car.interval
        end
    end
    -- Leave the shot choice to the course's native cameras.
    if hud.cut(target.id) then next_cut = f.elapsed + settings.hold end
end
