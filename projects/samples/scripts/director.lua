-- Runs the match: five waves, score, messages, restart.
local Director = {
  properties = {
    waves = 5,
    first_wave = 8, -- Enemies in wave n: first_wave + per_wave * n
    per_wave = 8,
    pause = 2,
    max_alive = 26,
  },
}

local gates = {
  vec3(0, 0.1, -27), vec3(0, 0.1, 27), vec3(-27, 0.1, 0), vec3(27, 0.1, 0),
  vec3(-22.5, 1.5, -22), vec3(22.5, 1.5, -22), vec3(-22.5, 1.5, 22), vec3(22.5, 1.5, 22), -- On the platforms
}

function Director:start()
  self.wave = 0
  self.alive = 0
  self.queue = 0
  self.timer = self.pause
  self.spawn_timer = 0
  self.score = 0
  self.kills = 0
  self.combo = 0
  self.combo_timer = 0
  self.state = "break"
  self.message_time = 0
  self.time = 0
end

function Director:announce(text, detail)
  self.message, self.detail, self.message_time = text, detail, 2.6
end

function Director:begin_wave()
  self.wave = self.wave + 1
  self.queue = self.first_wave + self.per_wave * self.wave
  self.state = "fight"
  self:announce("WAVE " .. self.wave, self.queue .. " drones inbound")
  Audio.play("sounds/wave.sfx", { volume = 0.6 })
end

function Director:spawn()
  local player = Scene.find("Player").position
  local gate
  for _ = 1, 8 do
    gate = gates[math.random(#gates)]
    if gate:distance(player) > 13 then break end
  end
  local offset = vec3(math.random() * 4 - 2, 0, math.random() * 4 - 2)
  local enemy = Scene.instantiate("prefabs/drone.prefab", gate + offset)
  enemy.name = "Drone"
  self.queue = self.queue - 1
  self.alive = self.alive + 1
  self.fresh = self.fresh or {}
  table.insert(self.fresh, enemy)
end

function Director:enemy_died(enemy)
  self.alive = self.alive - 1
  self.kills = self.kills + 1
  self.combo = self.combo_timer > 0 and self.combo + 1 or 1
  self.combo_timer = 2.5
  self.score = self.score + 100 * math.min(self.combo, 10)
  if math.random() < 0.1 then
    Scene.instantiate("prefabs/health.prefab", enemy.position + vec3(0, 0.7, 0))
  end
end

function Director:player_died()
  self.state = "lost"
  print(string.format("Overrun in wave %d: score %d, %d kills, %.1f s", self.wave, self.score, self.kills, self.time))
  Audio.play("sounds/lose.sfx", { volume = 0.7 })
end

function Director:update(dt)
  self.time = self.time + ((self.state == "won" or self.state == "lost") and 0 or dt)
  self.combo_timer = math.max(0, self.combo_timer - dt)
  self.message_time = math.max(0, self.message_time - dt)

  -- Instances exist one tick after they are spawned; give them this wave's strength then.
  if self.fresh then
    local waiting
    for _, enemy in ipairs(self.fresh) do
      if enemy.valid then
        local s = enemy:script()
        if s and s.max_health then
          s.health = 80 + 20 * self.wave
          s.max_health = s.health
          s.speed = 1.5 + 0.25 * self.wave + math.random() * 0.4
        else
          waiting = waiting or {}
          table.insert(waiting, enemy)
        end
      end
    end
    self.fresh = waiting
  end

  if self.state == "break" then
    self.timer = self.timer - dt
    if self.timer <= 0 then self:begin_wave() end
  elseif self.state == "fight" then
    self.spawn_timer = self.spawn_timer - dt
    if self.queue > 0 and self.alive < self.max_alive and self.spawn_timer <= 0 then
      self.spawn_timer = math.max(0.12, 0.45 - 0.06 * self.wave)
      self:spawn()
    end
    if self.queue == 0 and self.alive == 0 then
      if self.wave >= self.waves then
        self.state = "won"
        Audio.play("sounds/win.sfx", { volume = 0.7 })
        print(string.format("Arena cleared: score %d, %d kills, %.1f s", self.score, self.kills, self.time))
      else
        self.state = "break"
        self.timer = self.pause
        self:announce("WAVE CLEARED", "Get ready")
        Scene.find("Player"):script():heal(25)
      end
    end
  elseif Input.pressed("r") then
    Scene.load("scenes/arena.scene")
  end
  self:draw()
end

function Director:draw()
  local w, h = UI.size()
  UI.rect(24, 20, 230, 74, { 0.03, 0.04, 0.06, 0.6 }, 8)
  UI.text(38, 26, "WAVE", 13, { 1, 0.55, 0.15, 1 })
  UI.text(38, 42, math.max(1, self.wave) .. " / " .. self.waves, 30)
  UI.text(150, 26, "DRONES", 13, { 1, 0.55, 0.15, 1 })
  UI.text(150, 42, self.alive + self.queue, 30)
  UI.text(w - 36, 24, string.format("%06d", self.score), 32, { 1, 1, 1, 1 }, "right")
  if self.combo > 1 and self.combo_timer > 0 then
    UI.text(w - 36, 60, "x" .. math.min(self.combo, 10) .. " combo", 20, { 1, 0.55, 0.15, math.min(1, self.combo_timer) }, "right")
  end
  if self.message_time > 0 then
    local a = math.min(1, self.message_time * 1.5)
    UI.text(w / 2, h * 0.2, self.message, 64, { 1, 0.55, 0.12, a }, "center")
    UI.text(w / 2, h * 0.2 + 70, self.detail, 24, { 1, 1, 1, a }, "center")
  end
  if self.state == "won" or self.state == "lost" then
    local won = self.state == "won"
    UI.rect(0, h * 0.32, w, 190, { 0.02, 0.03, 0.05, 0.75 })
    UI.text(w / 2, h * 0.32 + 18, won and "ARENA CLEARED" or "YOU WERE OVERRUN", 58, won and { 1, 0.6, 0.15, 1 } or { 1, 0.25, 0.18, 1 }, "center")
    UI.text(w / 2, h * 0.32 + 92, string.format("Score %d     Kills %d     Time %d:%02d", self.score, self.kills, self.time // 60, math.floor(self.time % 60)), 24, nil, "center")
    UI.text(w / 2, h * 0.32 + 136, "Press R to play again", 20, { 1, 1, 1, 0.7 }, "center")
  end
end

return Director
