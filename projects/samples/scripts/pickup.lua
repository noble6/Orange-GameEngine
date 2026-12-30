-- Spins, bobs and heals the player on touch.
local Pickup = { properties = { heal = 30, seconds = 20 } }

function Pickup:start()
  self.origin = self.entity.position
  self.age = 0
end

function Pickup:update(dt)
  self.age = self.age + dt
  self.entity.rotation = vec3(0, self.age * 120, 0)
  self.entity.position = self.origin + vec3(0, math.sin(self.age * 3) * 0.12, 0)
  if self.age > self.seconds then self.entity:destroy() end
end

function Pickup:on_trigger_enter(other)
  local s = other:script()
  if s and s.heal and s.take_damage then
    s:heal(self.heal)
    Audio.play("sounds/pickup.sfx", { volume = 0.6 })
    self.entity:destroy()
  end
end

return Pickup
