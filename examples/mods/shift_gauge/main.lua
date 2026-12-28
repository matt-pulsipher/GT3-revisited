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
    draw.rect(x-47, y-11, 94, 24, "#06101ed8")
    for i = 1, 12 do
        local color = i < 8 and "#76e2c0" or "#ffce67"
        if shift then color = "#ff5649" elseif ratio*12 < i-.5 then color = "#485260" end
        draw.rect(x-41+(i-1)*7, y-8, 5, 4, color)
    end
    draw.text(x, y+4, math.floor(frame.rpm+.5) .. " RPM", "#ffffff", 12)
end
