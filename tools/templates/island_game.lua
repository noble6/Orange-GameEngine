-- Runs the game: title, opening, play, ending, and the menu. The player and the guards ask it what is going on.
local Game_ = {
  properties = { hearts = 3 },
}

local ORANGE, WHITE, SOFT = {1, 0.6, 0.2, 1}, {1, 1, 1, 1}, {1, 1, 1, 0.75}

function Game_:start()
  self.state = "title"
  self.time = 0
  self.lit = 0
  self.falls = 0
  self.note = nil
  self.shade = 1
  self.beacons = Scene.find("Beacons"):children()
  self.sensitivity = Save.get("sensitivity", 0.12)
  Audio.volume(Save.get("volume", 0.7))
  Audio.volume("Music", Save.get("music", 0.6))
  Audio.music("sounds/island.ogg", { fade = 3 })
  Input.lock_mouse(false)
  Sequence.play(Scene.find("Title"))
end

function Game_:playing() return self.state == "play" end

function Game_:say(text, seconds)
  self.note = { text = text, left = seconds or 4 }
end

function Game_:begin()
  self.state = "opening"
  Sequence.stop(Scene.find("Title"))
  Sequence.play(self.entity)
  Input.lock_mouse(true)
end

-- The opening and the ending are sequences on this entity and on Finale. Both call back here.
function Game_:on_sequence_end()
  if self.state ~= "opening" then return end
  self.state = "play"
  self:say("Light the five beacons. Follow the paths.", 6)
end

function Game_:beacon_lit(position)
  self.lit = self.lit + 1
  self.home = position
  if self.lit < #self.beacons then
    self:say(self.lit == 1 and "One burns. If you fall, you wake up here." or (self.lit .. " of " .. #self.beacons .. " beacons burn"))
  else
    self.state = "ending"
    self.best = Save.get("best")
    self.record = self.best == nil or self.time < self.best
    if self.record then Save.set("best", self.time) end
    Task.run(function()
      Task.wait(1.6)
      Sequence.play(Scene.find("Finale"))
      Task.wait_until(function() return Sequence.time(Scene.find("Finale")) == nil end)
      self.state = "done"
      Input.lock_mouse(false)
    end)
  end
end

local function clock(t) return string.format("%d:%04.1f", math.floor(t / 60), t % 60) end

function Game_:update(dt)
  self.shade = math.max(0, self.shade - dt * 0.8)
  if self.state == "play" then self.time = self.time + dt end
  if self.state == "opening" and Input.action_pressed("jump") then Sequence.skip(self.entity) end
  if self.note then
    self.note.left = self.note.left - dt
    if self.note.left <= 0 then self.note = nil end
  end
end

function Game_:gui()
  local w, h = UI.size()
  if self.shade > 0 then UI.rect(0, 0, w, h, {0, 0, 0, self.shade}, 0) end
  if self.state == "title" then return self:title(w, h) end
  if self.state == "opening" then return UI.text(w - 30, 24, "Jump to skip", 18, SOFT, "right") end
  if self.state == "done" then return self:over(w, h) end
  if self.state ~= "play" then return end

  if Input.action_pressed("menu") then
    Game.pause(not Game.pause())
    Input.lock_mouse(not Game.pause())
  end
  if Game.pause() then return self:pause(w, h) end
  UI.rect(24, 24, 190, 66, {0.03, 0.04, 0.06, 0.55}, 8)
  UI.text(40, 32, self.lit .. " / " .. #self.beacons .. " beacons", 22, ORANGE)
  UI.text(40, 60, clock(self.time), 18, SOFT)
  local hero = Scene.find("Player"):script()
  for i = 1, self.hearts do
    UI.rect(24 + (i - 1) * 30, 100, 24, 8, i <= hero.hearts and ORANGE or {0, 0, 0, 0.45}, 4)
  end
  if hero.hint then
    UI.text(w / 2, h - 150, hero.hint, 22, WHITE, "center")
  end
  if self.note then
    local a = math.min(1, self.note.left)
    UI.text(w / 2 + 1.5, h * 0.2 + 1.5, self.note.text, 28, {0, 0, 0, a * 0.7}, "center")
    UI.text(w / 2, h * 0.2, self.note.text, 28, {1, 1, 1, a}, "center")
  end
end

function Game_:title(w, h)
  UI.text(w / 2, h * 0.24, "Beacon Island", 68, WHITE, "center")
  UI.text(w / 2, h * 0.24 + 82, "Five fires went out. Light them before the night does its work.", 20, SOFT, "center")
  local best = Save.get("best")
  if best then UI.text(w / 2, h * 0.24 + 116, "Best time " .. clock(best), 20, ORANGE, "center") end
  if UI.button(w / 2 - 130, h * 0.6, 260, 50, "Play") then self:begin() end
  if UI.button(w / 2 - 130, h * 0.6 + 62, 260, 50, "Quit") then Game.quit() end
end

function Game_:pause(w, h)
  UI.rect(0, 0, w, h, {0.02, 0.02, 0.04, 0.6}, 0)
  UI.text(w / 2, h * 0.2, "Paused", 44, WHITE, "center")
  local x, y = w / 2 - 170, h * 0.36
  if UI.button(x, y, 340, 46, "Continue") then
    Game.pause(false)
    Input.lock_mouse(true)
  end
  local volume, louder = UI.slider(x, y + 58, 340, 46, "Volume", Audio.volume())
  if louder then
    Audio.volume(volume)
    Save.set("volume", volume)
  end
  local music, tuned = UI.slider(x, y + 116, 340, 46, "Music", Audio.volume("Music"))
  if tuned then
    Audio.volume("Music", music)
    Save.set("music", music)
  end
  local quick, moved = UI.slider(x, y + 174, 340, 46, "Mouse speed", self.sensitivity, 0.03, 0.3)
  if moved then
    self.sensitivity = quick
    Save.set("sensitivity", quick)
  end
  if UI.button(x, y + 232, 340, 46, "Start again") then
    Game.pause(false)
    Scene.load("scenes/main.scene")
  end
  if UI.button(x, y + 290, 340, 46, "Quit") then Game.quit() end
end

function Game_:over(w, h)
  UI.rect(0, 0, w, h, {0.02, 0.02, 0.04, 0.45}, 0)
  UI.text(w / 2, h * 0.24, "The island is safe", 56, WHITE, "center")
  UI.text(w / 2, h * 0.24 + 76, clock(self.time) .. (self.record and "  A new best time" or "  Best " .. clock(self.best)), 26, ORANGE, "center")
  UI.text(w / 2, h * 0.24 + 114, self.falls == 0 and "You were never knocked down" or "Knocked down " .. self.falls .. (self.falls == 1 and " time" or " times"), 20, SOFT, "center")
  if UI.button(w / 2 - 130, h * 0.62, 260, 50, "Play again") then Scene.load("scenes/main.scene") end
  if UI.button(w / 2 - 130, h * 0.62 + 62, 260, 50, "Quit") then Game.quit() end
end

return Game_
