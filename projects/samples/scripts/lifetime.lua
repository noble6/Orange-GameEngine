-- Removes the entity after a while. Optionally shrinks it or fades its light first.
local Lifetime = { properties = { seconds = 1, shrink = false } }

function Lifetime:start()
  self.age = 0
  self.scale = self.entity.scale
  self.light = self.entity:get("Light")
  self.intensity = self.light and self.light.intensity
end

function Lifetime:update(dt)
  self.age = self.age + dt
  local left = 1 - self.age / self.seconds
  if left <= 0 then
    self.entity:destroy()
    return
  end
  if self.shrink then self.entity.scale = vec3(self.scale.x * left, self.scale.y * left, self.scale.z) end
  if self.light then self.light.intensity = self.intensity * left * left end
end

return Lifetime
