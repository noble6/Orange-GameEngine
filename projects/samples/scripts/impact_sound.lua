-- Plays a knock when something hits this object hard enough.
local Impact = { properties = { clip = "sounds/knock.sfx", threshold = 2.5 } }

function Impact:on_collision(other, point, impulse)
  local now = Time.now()
  if impulse < self.threshold or now - (self.last or -1) < 0.12 then return end
  self.last = now
  Audio.play(self.clip, { position = point, volume = math.min(0.8, impulse / 30), pitch = 0.85 + math.random() * 0.3 })
end

return Impact
