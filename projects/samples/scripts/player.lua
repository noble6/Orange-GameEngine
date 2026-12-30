-- Third person shooter controller.
-- WASD move, mouse aim, left button fire, right button zoom, Space jump, Shift sprint.
local Player = {
  properties = {
    speed = 6,
    sprint = 9.5,
    jump = 6.2,
    sensitivity = 0.11,
    damage = 40,
    fire_rate = 9,
    range = 70,
    max_health = 100,
    autopilot = false, -- Plays by itself. Used for the attract mode and automated tests.
  },
}

function Player:start()
  self.body = self.entity:find_child("Body")
  self.arm = self.entity:find_child("Arm")
  self.muzzle = self.entity:find_child("Muzzle")
  self.flash = self.entity:find_child("Flash")
  self.camera = Scene.find("Main Camera")
  self.health = self.max_health
  self.yaw = self.entity.rotation.y
  self.pitch = -8
  self.zoom = 0
  self.cooldown = 0
  self.recoil = 0
  self.hit_marker = 0
  self.hurt = 0
  self.since_hurt = 10
  self.step = 0
  self.bob = 0
  self.shots = 0
  self.hits = 0
  self.air = 0
  self.entity.rotation = vec3(0, 0, 0)
  Input.lock_mouse(true)
end

function Player:take_damage(amount, from)
  if self.health <= 0 then return end
  self.health = math.max(0, self.health - amount)
  self.hurt = 1
  self.since_hurt = 0
  Audio.play("sounds/hurt.sfx", { volume = 0.6 })
  if self.health <= 0 then
    local director = Scene.find("Director")
    if director then director:script():player_died() end
  end
end

function Player:heal(amount)
  self.health = math.min(self.max_health, self.health + amount)
end

-- Plays like a careful human: keep moving, stay away from the crowd and the walls, shoot the closest.
-- Returns sideways and forward input plus the trigger.
function Player:think()
  local position = self.entity.position
  local best, best_distance
  local away = vec3(0, 0, 0)
  for _, e in ipairs(Scene.with("CharacterController")) do
    local s = e.active and e:script()
    if s and s.is_enemy and s.health > 0 then
      local from = position - e.position
      from.y = 0
      local d = math.max(0.5, from:length())
      if not best or d < best_distance then best, best_distance = e, d end
      if d < 14 then away = away + from * (1 / (d * d)) end
    end
  end
  -- Circle the middle of the arena, pushed off the walls and the monument.
  local radius = math.max(0.1, vec3(position.x, 0, position.z):length())
  local out = vec3(position.x / radius, 0, position.z / radius)
  local wish = away * 3 + vec3(-out.z, 0, out.x) * 0.7 + out * math.clamp((14 - radius) * 0.35, -2.5, 2.5)
  -- Slide around whatever is in front.
  local direction = wish:normalized()
  local hit = Physics.raycast(position + vec3(0, 0.5, 0), direction, 2, self.entity)
  if hit then
    local n = vec3(hit.normal.x, 0, hit.normal.z)
    direction = (direction - n * direction:dot(n) * 1.4 + vec3(-n.z, 0, n.x) * 0.3):normalized()
  end
  local r = math.rad(self.yaw)
  local side = direction.x * math.cos(r) - direction.z * math.sin(r)
  local forward = -direction.x * math.sin(r) - direction.z * math.cos(r)
  if not best then
    self.pitch = math.lerp(self.pitch, -8, 0.05)
    self.yaw = self.yaw + 0.25
    return side * 0.4, forward * 0.4, false
  end
  local to = best.position + vec3(0, 1.0, 0) - self.camera.position
  local yaw = math.deg(math.atan(-to.x, -to.z))
  local pitch = math.deg(math.atan(to.y, math.sqrt(to.x * to.x + to.z * to.z)))
  self.yaw = math.angle_lerp(self.yaw, yaw, 0.16)
  self.pitch = math.lerp(self.pitch, pitch, 0.16)
  local off = math.abs((yaw - self.yaw + 180) % 360 - 180)
  return side, forward, off < 5 and best_distance < 45
end

function Player:shoot()
  self.cooldown = 1 / self.fire_rate
  self.recoil = 1
  self.shots = self.shots + 1
  local spread = 0.004 + 0.008 * (1 - self.zoom)
  local c = self.camera
  local aim = c.forward + c.right * ((math.random() - 0.5) * spread) + c.up * ((math.random() - 0.5) * spread)
  aim = aim:normalized()
  -- Aim from the eye, but start past the player so cover beside the camera does not eat the shot.
  local eye = c.position + aim * 3.2
  local target = eye + aim * self.range
  local hit = Physics.raycast(eye, aim, self.range, self.entity)
  if hit then target = hit.point end
  -- Then trace again from the gun, which may be behind something the camera can see over.
  local from = self.muzzle.world_position
  local line = target - from
  local direction = line:normalized()
  local second = Physics.raycast(from, direction, line:length() + 0.3, self.entity)
  if second then
    hit = second
    target = hit.point
  end
  local length = (target - from):length()
  if length > 1.5 then
    local tracer = Scene.instantiate("prefabs/tracer.prefab", from + direction * (length * 0.5))
    tracer:look_at(target)
    tracer.scale = vec3(1, 1, length)
  end
  Audio.play("sounds/shoot.sfx", { volume = 0.35, pitch = 0.95 + math.random() * 0.1 })
  self.flash:restart_particles()
  if not hit then return end
  local s = hit.entity:script()
  if s and s.take_damage then
    self.hits = self.hits + 1
    self.hit_marker = 1
    s:take_damage(self.damage, hit.point, direction)
  else
    local spark = Scene.instantiate("prefabs/sparks.prefab", hit.point + hit.normal * 0.05)
    spark:look_at(hit.point + hit.normal)
    if hit.entity:get("RigidBody") then hit.entity:impulse(direction * 6, hit.point) end
  end
end

function Player:update(dt)
  local e = self.entity
  self.cooldown = math.max(0, self.cooldown - dt)
  self.hit_marker = math.max(0, self.hit_marker - dt * 6)
  self.hurt = math.max(0, self.hurt - dt * 2.5)
  self.since_hurt = self.since_hurt + dt
  self.recoil = math.lerp(self.recoil, 0, 0.25)
  if self.health > 0 and self.since_hurt > 5 then self:heal(6 * dt) end

  local side, forward, trigger = 0, 0, false
  local sprinting, zooming = false, false
  if self.health > 0 then
    if self.autopilot then
      side, forward, trigger = self:think()
    else
      local mx, my = Input.mouse()
      local k = self.sensitivity * (1 - 0.45 * self.zoom)
      self.yaw = self.yaw - mx * k - Input.axis("look_x") * 3
      self.pitch = math.clamp(self.pitch - my * k - Input.axis("look_y") * 2, -70, 65)
      side, forward = Input.axis("horizontal"), Input.axis("vertical")
      trigger = Input.button(1) or Input.axis("trigger") > 0.5
      zooming = Input.button(3)
      sprinting = Input.key("shift") and forward > 0 and not zooming
    end
  end
  self.zoom = math.lerp(self.zoom, zooming and 1 or 0, 0.2)

  local r = math.rad(self.yaw)
  local wish = vec3(math.cos(r) * side - math.sin(r) * forward, 0, -math.sin(r) * side - math.cos(r) * forward)
  if wish:length() > 1 then wish = wish:normalized() end
  local speed = sprinting and self.sprint or (zooming and self.speed * 0.55 or self.speed)
  local v = e.velocity
  local grip = e.grounded and 0.2 or 0.05
  if e.grounded and self.health > 0 and Input.pressed("space") then
    v.y = self.jump
    e.velocity = v
    Audio.play("sounds/jump.sfx", { volume = 0.3 })
  end
  e:move(vec3(math.lerp(v.x, wish.x * speed, grip), 0, math.lerp(v.z, wish.z * speed, grip)))

  local moving = vec3(e.velocity.x, 0, e.velocity.z):length()
  if e.grounded then
    if self.air > 0.35 then Audio.play("sounds/step.sfx", { volume = 0.6, pitch = 0.7 }) end
    self.air = 0
    self.bob = self.bob + moving * dt * 1.7
    self.step = self.step + moving * dt
    if self.step > 2.4 then
      self.step = 0
      Audio.play("sounds/step.sfx", { volume = 0.22, pitch = 0.9 + math.random() * 0.2 })
    end
  else
    self.air = self.air + dt
  end

  -- The body leans into movement and always faces where we aim.
  local walk = math.min(1, moving / self.speed)
  self.body.rotation = vec3(-forward * 5 * walk, self.yaw, -side * 5 * walk)
  self.body.position = vec3(0, math.abs(math.sin(self.bob)) * 0.06 * walk, 0)
  self.arm.rotation = vec3(self.pitch + self.recoil * 5, 0, 0)
  if self.health <= 0 then self.body.rotation = vec3(82, self.yaw, 0) end

  if trigger and self.cooldown <= 0 then self:shoot() end
  self:place_camera()
  self:draw_hud()
end

function Player:place_camera()
  local pivot = self.entity.position + vec3(0, 1.62, 0)
  self.camera.rotation = vec3(self.pitch + self.recoil * 0.5, self.yaw, 0)
  local c = self.camera
  local wanted = c.right * math.lerp(0.65, 0.5, self.zoom) + c.up * 0.18 - c.forward * math.lerp(3.3, 1.7, self.zoom)
  local distance = wanted:length()
  local direction = wanted:normalized()
  local hit = Physics.raycast(pivot, direction, distance + 0.25, self.entity)
  if hit then distance = math.max(0.4, hit.distance - 0.25) end
  self.boom = math.min(distance, math.lerp(self.boom or distance, distance, 0.12))
  c.position = pivot + direction * self.boom
  c:get("Camera").fov = math.lerp(68, 48, self.zoom)
end

function Player:draw_hud()
  local w, h = UI.size()
  local cx, cy = w / 2, h / 2
  local gap = 6 + self.recoil * 5
  local ink = { 1, 1, 1, 0.85 }
  UI.rect(cx - gap - 7, cy - 1, 7, 2, ink)
  UI.rect(cx + gap, cy - 1, 7, 2, ink)
  UI.rect(cx - 1, cy - gap - 7, 2, 7, ink)
  UI.rect(cx - 1, cy + gap, 2, 7, ink)
  if self.hit_marker > 0 then
    UI.text(cx, cy - 15, "x", 24, { 1, 0.45, 0.1, self.hit_marker }, "center")
  end
  local k = self.health / self.max_health
  UI.rect(32, h - 62, 264, 30, { 0.03, 0.04, 0.06, 0.65 }, 6)
  local color = k > 0.35 and { 1, 0.5, 0.08, 1 } or { 1, 0.16, 0.12, 1 }
  if k > 0 then UI.rect(36, h - 58, 256 * k, 22, color, 4) end
  UI.text(44, h - 57, math.ceil(self.health), 17, { 1, 1, 1, 1 })
  if self.hurt > 0 then
    local a = self.hurt * 0.35
    UI.rect(0, 0, w, 26, { 0.9, 0.05, 0.02, a })
    UI.rect(0, h - 26, w, 26, { 0.9, 0.05, 0.02, a })
    UI.rect(0, 26, 26, h - 52, { 0.9, 0.05, 0.02, a })
    UI.rect(w - 26, 26, 26, h - 52, { 0.9, 0.05, 0.02, a })
  end
end

return Player
