-- Floats, spins, and hands itself to whoever walks into it.
local Orb = { properties = { height = 0.15 } }

function Orb:start()
  self.home = self.entity.position
  self.phase = self.home.x * 0.7 + self.home.z
end

function Orb:update(dt)
  self.entity.position = self.home + vec3(0, math.sin(Time.now() * 2.5 + self.phase) * self.height, 0)
end

function Orb:on_trigger_enter(other)
  local script = other:script()
  if script and script.collect then script:collect(self.entity) end
end

return Orb
