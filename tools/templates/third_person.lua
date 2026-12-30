-- Third person character. WASD move, mouse look, Shift run, Space jump, wheel zoom.
local Player = {
  properties = { walk = 2.2, run = 5.6, jump = 5.6, sensitivity = 0.12, distance = 3.6 },
}

function Player:start()
  self.body = self.entity:find_child("Body")
  self.camera = Scene.find("Main Camera")
  self.yaw, self.pitch = self.entity.rotation.y, -12
  self.facing = self.yaw
  self.boom = self.distance
  self.air = 0
  self.entity.rotation = vec3(0, 0, 0)
  Input.lock_mouse(true)
end

function Player:update(dt)
  local e = self.entity
  local mx, my = Input.mouse()
  self.yaw = self.yaw - mx * self.sensitivity - Input.axis("look_x") * 3
  self.pitch = math.clamp(self.pitch - my * self.sensitivity - Input.axis("look_y") * 2, -75, 60)
  self.distance = math.clamp(self.distance - Input.wheel() * 0.4, 1.5, 8)

  -- Move relative to where the camera looks.
  local side, forward = Input.axis("horizontal"), Input.axis("vertical")
  local r = math.rad(self.yaw)
  local wish = vec3(math.cos(r) * side - math.sin(r) * forward, 0, -math.sin(r) * side - math.cos(r) * forward)
  if wish:length() > 1 then wish = wish:normalized() end
  local speed = Input.key("shift") and self.run or self.walk
  local v = e.velocity
  if e.grounded and Input.pressed("space") then
    v.y = self.jump
    e.velocity = v
  end
  local grip = e.grounded and 0.18 or 0.04
  e:move(vec3(math.lerp(v.x, wish.x * speed, grip), 0, math.lerp(v.z, wish.z * speed, grip)))

  -- Turn the body into the movement and pick the clip that matches it.
  if wish:length() > 0.1 then self.facing = math.angle_lerp(self.facing, math.deg(math.atan(-wish.x, -wish.z)), 0.16) end
  self.body.rotation = vec3(0, self.facing, 0)
  self.air = e.grounded and 0 or self.air + dt
  self:animate(vec3(e.velocity.x, 0, e.velocity.z):length())

  if e.position.y < -20 then e.position = vec3(0, 1, 0) end
  self:place_camera()
end

function Player:animate(speed)
  local animator = self.body:get("Animator")
  local clip, rate, loop = "Idle", 1, true
  if self.air > 0.12 then
    if self.entity.velocity.y > 1 then clip, loop = "Jump", false else clip = "Fall" end
  elseif speed > 3.4 then
    clip, rate = "Run", speed / self.run
  elseif speed > 0.3 then
    clip, rate = "Walk", speed / 1.55
  end
  animator.speed = rate
  animator.loop = loop
  self.body:play(clip, 0.18)
end

function Player:place_camera()
  local c = self.camera
  c.rotation = vec3(self.pitch, self.yaw, 0)
  local pivot = self.entity.position + vec3(0, 1.5, 0)
  local wanted = (c.right * 0.35 - c.forward * self.distance)
  local direction = wanted:normalized()
  local length = wanted:length()
  local hit = Physics.raycast(pivot, direction, length + 0.25, self.entity)
  if hit then length = math.max(0.5, hit.distance - 0.25) end
  self.boom = math.min(length, math.lerp(self.boom, length, 0.1))
  c.position = pivot + direction * self.boom
end

return Player
