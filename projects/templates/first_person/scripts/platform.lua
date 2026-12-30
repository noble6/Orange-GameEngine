-- Moves back and forth between its start and start + travel.
local Platform = { properties = { travel = vec3(0, 3, 0), seconds = 5 } }

function Platform:start()
  self.home = self.entity.position
end

function Platform:update()
  local k = 0.5 - 0.5 * math.cos(Time.now() / self.seconds * math.pi * 2)
  self.entity.position = self.home + self.travel * k
end

return Platform
