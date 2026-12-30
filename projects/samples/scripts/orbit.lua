-- Moves around a point. Used for the wandering lights.
local Orbit = { properties = { center = vec3(0, 0, 0), radius = 5, speed = 20, phase = 0, wobble = 0.5 } }

function Orbit:update(dt)
  self.angle = (self.angle or self.phase) + self.speed * dt
  local a = math.rad(self.angle)
  self.entity.position = self.center + vec3(math.cos(a) * self.radius, math.sin(a * 3) * self.wobble, math.sin(a) * self.radius)
end

return Orbit
