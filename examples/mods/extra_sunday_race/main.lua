-- The new race copies the Sunday Cup's first one: its opponents, entry rules and prizes.
-- Results are saved under the id. Keep it when you change the race, or players lose their win.
function on_events_load()
    if events.has_course("tsukuba") then
        events.add_race("am_sunday", {id = "tsukuba", course = "tsukuba", laps = 3})
    end
end
