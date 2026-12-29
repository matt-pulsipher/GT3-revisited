-- Fast cars running side by side barely rub if their speeds match.
function on_contact(c)
    local minimum = c.kind == "vehicle" and 1.5 or 5
    local slide = math.max(0, c.sliding_speed - minimum)
    local impact = math.max(0, c.impulse - 2500)
    if slide == 0 and impact == 0 then return end

    local scrape = math.min(3, math.ceil(slide / 15))
    local burst = math.min(14, math.ceil(impact / 1000))
    local count = math.floor((scrape + burst) * settings.intensity / 100 + 0.5)
    if count == 0 then return end

    -- Keep motion along the surface and kick the sparks away from it.
    local n, v = c.normal, c.velocity
    local kick = 1.5 + 0.25 * burst - (n.x * v.x + n.z * v.z)
    effects.emit("sparks", {
        velocity = {x = v.x + kick * n.x, y = 0.6 + burst * 0.06, z = v.z + kick * n.z},
        count = count
    })
end
