-- Ask early. The engine can finish the report even if the results screen covers the HUD.
function on_hud(f)
    if not f.online and f.mode ~= "replay" then hud.save_results() end
end
