-- A bowl of oil. Burns from the moment it is lit.
local Beacon = {
  properties = { brightness = 60 },
}

function Beacon:start()
  self.lit = false
  self.flame = self.entity:find_child("Flame")
  self.flame:get("Light").intensity = 0
end

function Beacon:light()
  self.lit = true
  self.flame:get("ParticleEmitter").emitting = true
  Audio.play("sounds/ignite.sfx", { position = self.entity.world_position, range = 40 })
  Task.run(function()
    Task.tween(0.7, function(t) self.level = t end, "out")
    self.steady = true
  end)
end

function Beacon:update()
  if not self.lit then return end
  local t = Time.now() * 9 + self.entity.world_position.x
  local flicker = 1 + 0.12 * math.sin(t) + 0.08 * math.sin(t * 2.3)
  self.flame:get("Light").intensity = self.brightness * (self.level or 0) * flicker
end

return Beacon
