-- Hover drone: chases the player, steers around obstacles, strikes at close range.
local Enemy = {
  properties = { speed = 2.0, health = 100, damage = 8, reach = 1.7, attack_interval = 0.65 },
  is_enemy = true,
}

function Enemy:start()
  self.target = Scene.find("Player")
  self.body = self.entity:find_child("Body")
  self.max_health = self.health
  self.phase = math.random() * 6.28
  self.timer = 0
  self.side = math.random() < 0.5 and -1 or 1
  self.blocked = 0
  self.flinch = 0
  self.yaw = 0
  self.look = math.random(0, 9)
end

function Enemy:update(dt)
  if not self.target or not self.target.valid then return end
  local e = self.entity
  local position = e.position
  local to = self.target.position - position
  to.y = 0
  local distance = to:length()
  local direction = to:normalized()

  -- Look ahead a few times per second. When something is in the way, slide past it.
  self.look = self.look + 1
  if self.look >= 10 then
    self.look = 0
    local hit = Physics.raycast(position + vec3(0, 0.8, 0), direction, 2.2, e)
    if hit and hit.entity ~= self.target then
      if self.blocked <= 0 then self.side = math.random() < 0.5 and -1 or 1 end
      self.blocked = 0.7
    end
  end
  self.blocked = math.max(0, self.blocked - dt)
  self.flinch = math.max(0, self.flinch - dt * 5)
  if self.blocked > 0 then
    direction = (direction * 0.25 + vec3(-direction.z, 0, direction.x) * self.side):normalized()
  end

  local speed = distance > self.reach * 0.8 and self.speed or 0
  speed = speed * (1 - 0.8 * self.flinch)
  local v = e.velocity
  e:move(vec3(math.lerp(v.x, direction.x * speed, 0.12), 0, math.lerp(v.z, direction.z * speed, 0.12)))

  local t = Time.now() * 3 + self.phase
  self.yaw = math.angle_lerp(self.yaw, math.deg(math.atan(-to.x, -to.z)), 0.12)
  self.body.position = vec3(0, 1.0 + math.sin(t) * 0.08, 0)
  self.body.rotation = vec3(-8 * speed / self.speed + self.flinch * 22, self.yaw, math.sin(t * 0.7) * 4)

  self.timer = self.timer - dt
  if distance < self.reach and self.timer <= 0 then
    self.timer = self.attack_interval
    local player = self.target:script()
    if player and player.health > 0 then
      player:take_damage(self.damage)
      Audio.play("sounds/zap.sfx", { position = position, volume = 0.5 })
    end
  end
end

function Enemy:take_damage(amount, point, direction)
  if self.health <= 0 then return end
  self.health = self.health - amount
  self.flinch = 1
  Scene.instantiate("prefabs/hit.prefab", point)
  if self.health > 0 then
    Audio.play("sounds/hit.sfx", { position = point, volume = 0.5, pitch = 0.9 + math.random() * 0.2 })
    return
  end
  Scene.instantiate("prefabs/explosion.prefab", self.entity.position + vec3(0, 1, 0))
  Audio.play("sounds/explode.sfx", { position = self.entity.position, volume = 0.7, pitch = 0.85 + math.random() * 0.3 })
  for _, other in ipairs(Physics.overlap_sphere(self.entity.position, 3)) do
    if other:get("RigidBody") then
      local push = (other.position - self.entity.position):normalized() + vec3(0, 0.5, 0)
      other:impulse(push * 25)
    end
  end
  local director = Scene.find("Director")
  if director then director:script():enemy_died(self.entity) end
  self.entity:destroy()
end

return Enemy
