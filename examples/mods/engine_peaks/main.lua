function on_engine_curve(graph)
    local peak = graph.points[1]
    for _, point in ipairs(graph.points) do
        if point.y > peak.y then peak = point end
    end
    if not peak or peak.y <= 0 or peak.x < 0 or peak.x > 1 then return end
    local rpm = math.floor(graph.min_rpm + peak.x*(graph.max_rpm-graph.min_rpm) + .5)
    local x, y = graph.width*peak.x, graph.height*(1-peak.y)
    for j = y, graph.height, 7 do
        draw.line(x, j, x, math.min(j+4, graph.height), graph.color, 1.25)
    end
    draw.circle(x, y, 2.5, graph.color)
    local label = math.max(32, math.min(graph.width-32, x+(peak.x > .75 and -35 or 35)))
    local row = graph.height - (graph.kind == "power" and 10 or 29)
    -- Keep the curve's color readable on light and dark database themes.
    local red, green, blue = (graph.color >> 24) & 255, (graph.color >> 16) & 255, (graph.color >> 8) & 255
    local light = 299*red + 587*green + 114*blue > 128000
    draw.rect(label-31, row-8, 62, 16, light and "#07111df0" or "#fffffff0")
    draw.text(label, row, rpm .. " rpm", graph.color, 14)
end
