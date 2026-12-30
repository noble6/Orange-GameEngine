-- First person character. WASD move, mouse look, Shift run, Space jump.
-- Hold the left button to carry a loose object, right button throws it.
local Player = {
  properties = { walk = 4.2, run = 7, jump = 5, sensitivity = 0.11, reach = 3.2, throw = 11 },
}

function Player:start()
  self.camera = Scene.find("Main Camera")
  self.yaw, self.pitch = self.entity.rotation.y, 0
  self.bob = 0
  self.entity.rotation = vec3(0, 0, 0)
  Input.lock_mouse(true)
end

function Player:update(dt)
  local e = self.entity
  local mx, my = Input.mouse()
  self.yaw = self.yaw - mx * self.sensitivity - Input.axis("look_x") * 3
  self.pitch = math.clamp(self.pitch - my * self.sensitivity - Input.axis("look_y") * 2, -88, 88)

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
  local grip = e.grounded and 0.25 or 0.05
  e:move(vec3(math.lerp(v.x, wish.x * speed, grip), 0, math.lerp(v.z, wish.z * speed, grip)))
  if e.grounded then self.bob = self.bob + vec3(e.velocity.x, 0, e.velocity.z):length() * dt * 1.9 end
  if e.position.y < -20 then e.position = vec3(0, 1, 0) end

  self.camera.position = e.position + vec3(0, 1.62 + math.sin(self.bob * 2) * 0.025, 0)
  self.camera.rotation = vec3(self.pitch, self.yaw, 0)
  self:hands()
end

function Player:hands()
  local eye, aim = self.camera.position, self.camera.forward
  local target
  if self.held then
    if not self.held.valid or not Input.button(1) or (self.held.position - eye):length() > self.reach + 2 then
      self.held = nil
    elseif Input.button_pressed(3) then
      self.held.velocity = aim * self.throw
      self.held = nil
    else
      -- Pull it towards a point in front of the eyes. Physics still stops it at walls.
      self.held.velocity = (eye + aim * 2 - self.held.position) * 12
      self.held:spin(vec3(0, 0, 0))
    end
  else
    local hit = Physics.raycast(eye, aim, self.reach, self.entity)
    local body = hit and hit.entity:get("RigidBody")
    if body and body.type == "Dynamic" then
      target = hit.entity
      if Input.button_pressed(1) then self.held = target end
    end
  end
  local w, h = UI.size()
  local size = (target or self.held) and 5 or 2
  UI.rect(w / 2 - size, h / 2 - size, size * 2, size * 2, { 1, 1, 1, (target or self.held) and 0.9 or 0.6 }, size)
end

return Player
