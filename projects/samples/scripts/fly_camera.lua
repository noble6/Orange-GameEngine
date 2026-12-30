-- Free camera: WASD, Q and E for height, hold Shift for speed. Left button throws a ball if a prefab is set.
local Fly = { properties = { speed = 8, sensitivity = 0.12, projectile = "", force = 28, tour = false, tour_radius = 14, tour_height = 5, tour_target = vec3(0, 1.5, 0) } }

function Fly:start()
  self.pitch, self.yaw = self.entity.rotation.x, self.entity.rotation.y
  self.velocity = vec3(0, 0, 0)
  self.idle = self.tour and 100 or 0
  self.angle = 0
  self.balls = {}
  Input.lock_mouse(true)
end

function Fly:update(dt)
  local e = self.entity
  local mx, my = Input.mouse()
  local side, forward = Input.axis("horizontal"), Input.axis("vertical")
  local lift = (Input.key("e") and 1 or 0) - (Input.key("q") and 1 or 0)
  local touched = mx ~= 0 or my ~= 0 or side ~= 0 or forward ~= 0 or lift ~= 0 or Input.button(1)
  self.idle = touched and 0 or self.idle + dt

  if self.tour and self.idle > 6 then
    self.angle = self.angle + dt * 6
    local a = math.rad(self.angle)
    local goal = self.tour_target + vec3(math.sin(a) * self.tour_radius, self.tour_height, math.cos(a) * self.tour_radius)
    e.position = self.idle > 100 and goal or e.position:lerp(goal, 0.03)
    e:look_at(self.tour_target)
    self.pitch, self.yaw = e.rotation.x, e.rotation.y
  else
    self.yaw = self.yaw - mx * self.sensitivity - Input.axis("look_x") * 3
    self.pitch = math.clamp(self.pitch - my * self.sensitivity - Input.axis("look_y") * 2, -89, 89)
    e.rotation = vec3(self.pitch, self.yaw, 0)
    local wish = e.right * side + e.forward * forward + vec3(0, lift, 0)
    self.velocity = self.velocity:lerp(wish * (Input.key("shift") and self.speed * 3 or self.speed), 0.2)
    e.position = e.position + self.velocity * dt
  end

  if self.projectile ~= "" and Input.button_pressed(1) then
    local ball = Scene.instantiate(self.projectile, e.position + e.forward * 1.2)
    ball:get("RigidBody").initialVelocity = e.forward * self.force
    Audio.play("sounds/jump.sfx", { volume = 0.4 })
    table.insert(self.balls, ball)
    if #self.balls > 60 then
      local old = table.remove(self.balls, 1)
      if old.valid then old:destroy() end
    end
  end
  if self.projectile ~= "" then
    local w, h = UI.size()
    UI.rect(w / 2 - 2, h / 2 - 2, 4, 4, { 1, 1, 1, 0.9 }, 2)
    UI.text(24, h - 40, "Click to throw. WASD, Q and E to fly.", 17, { 1, 1, 1, 0.75 })
  end
end

return Fly
