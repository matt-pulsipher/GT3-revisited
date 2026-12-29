function on_hud(frame)
    if frame.redline <= 0 then return end
    -- Stay clear of the mirror and clock. On a wide GT4 display, flank the clock.
    local x, y = hud.anchor("top_center", 0, frame.onboard and 80 or 62)
    if game == "gt4r" then
        if frame.width >= 600 then x, y = frame.width/2 - 102, 77
        else x, y = frame.width/2 - 45, 103 end
    end
    local ratio = frame.rpm / frame.redline
    local shift = ratio >= settings.warning/100
    local scale = settings.scale
    draw.rect(x-47*scale, y-11*scale, 94*scale, 24*scale, "#06101ed8")
    if settings.lights then
        for i = 1, 12 do
            local color = i < 8 and "#76e2c0" or "#ffce67"
            if shift then color = "#ff5649" elseif ratio*12 < i-.5 then color = "#485260" end
            draw.rect(x+(-41+(i-1)*7)*scale, y-8*scale, 5*scale, 4*scale, color)
        end
    end
    local text = settings.units == "Percent" and math.floor(ratio*100+.5) .. "%" or math.floor(frame.rpm+.5) .. " RPM"
    draw.text(x, y+(settings.lights and 4*scale or 0), text, "#ffffff", 12*scale)
end
