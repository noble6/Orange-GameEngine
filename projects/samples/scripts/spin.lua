-- Rotates and optionally bobs an object.
local Spin = { properties = { degrees = vec3(0, 40, 0), bob = 0, bob_speed = 1.5 } }

function Spin:start()
  self.rotation = self.entity.rotation
  self.position = self.entity.position
  self.time = 0
end

function Spin:update(dt)
  self.time = self.time + dt
  self.entity.rotation = self.rotation + self.degrees * self.time
  if self.bob ~= 0 then
    self.entity.position = self.position + vec3(0, math.sin(self.time * self.bob_speed) * self.bob, 0)
  end
end

return Spin
