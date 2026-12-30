-- The hero: walks, runs, swims, lights beacons, shoves guards, and gets knocked over.
local Player = {
  properties = { walk = 2.2, run = 5.8, swim = 2.6, jump = 5.6, distance = 3.8, reach = 2.2 },
}

function Player:start()
  self.body = self.entity:find_child("Body")
  self.camera = Scene.find("Main Camera")
  self.game = Scene.find("Game"):script()
  self.yaw, self.pitch = self.entity.rotation.y, -10
  self.facing = self.yaw
  self.boom = self.distance
  self.air = 0
  self.hearts = self.game.hearts
  self.safe = 0
  self.rest = 0
  self.home = self.entity.position
  self.entity.rotation = vec3(0, 0, 0)
end

function Player:update(dt)
  self.hint = nil
  self.safe = math.max(0, self.safe - dt)
  self.rest = math.max(0, self.rest - dt)
  local free = self.game:playing()
  if free then self:look() end
  if not Ragdoll.active(self.entity) then
    self:walk_(dt, free)
    if free then
      self:light_beacon()
      if Input.action_pressed("push") and self.rest == 0 then self:push() end
    end
  end
  self:place_camera()
end

function Player:look()
  local mx, my = Input.mouse()
  local k = self.game.sensitivity
  self.yaw = self.yaw - mx * k - Input.axis("look_x") * 3
  self.pitch = math.clamp(self.pitch - my * k - Input.axis("look_y") * 2, -70, 50)
  self.distance = math.clamp(self.distance - Input.wheel() * 0.4, 2, 7)
end

function Player:walk_(dt, free)
  local e = self.entity
  local side, forward = free and Input.axis("horizontal") or 0, free and Input.axis("vertical") or 0
  local r = math.rad(self.yaw)
  local wish = vec3(math.cos(r) * side - math.sin(r) * forward, 0, -math.sin(r) * side - math.cos(r) * forward)
  if wish:length() > 1 then wish = wish:normalized() end
  local swimming = e.submerged > 0.55
  if swimming and not self.swimming then
    Audio.play("sounds/splash.sfx", { volume = math.clamp(-e.velocity.y * 0.15, 0.15, 0.8) })
  end
  self.swimming = swimming
  local speed = swimming and self.swim or (Input.action("run") and self.run or self.walk)
  local v = e.velocity
  if free and Input.action_pressed("jump") and (e.grounded or swimming) then
    v.y = swimming and self.jump * 0.75 or self.jump
    e.velocity = v
    if not swimming then self.body:animate("jump") end
  end
  local grip = swimming and 0.06 or e.grounded and 0.18 or 0.04
  e:move(vec3(math.lerp(v.x, wish.x * speed, grip), 0, math.lerp(v.z, wish.z * speed, grip)))

  if wish:length() > 0.1 then self.facing = math.angle_lerp(self.facing, math.deg(math.atan(-wish.x, -wish.z)), swimming and 0.07 or 0.16) end
  self.body.rotation = vec3(0, self.facing, 0)
  self.air = e.grounded and 0 or self.air + dt
  local pace = vec3(e.velocity.x, 0, e.velocity.z):length()
  self.body:animate("speed", pace)
  self.body:animate("pace", math.min(1, pace / 1.55))
  self.body:animate("grounded", self.air < 0.12 or swimming)
  self.body:animate("swimming", swimming)
end

-- Footsteps: a sound, and a print on the beach.
function Player:on_animation(event)
  if event ~= "step" or self.swimming then return end
  Audio.play("sounds/step.sfx", { volume = 0.25, pitch = 0.9 + math.random() * 0.2 })
  self.left = not self.left
  local height, normal, layer = Terrain.ground(self.entity.position.x, self.entity.position.z)
  if layer == 4 and self.entity.position.y - height < 0.3 then
    local foot = self.body:bone(self.left and "Foot.L" or "Foot.R")
    Scene.decal("materials/print.mat", vec3(foot.x, height, foot.z), normal, { size = 0.26, depth = 0.4, angle = self.facing, life = 25, fade = 6 })
  end
end

function Player:light_beacon()
  for _, beacon in ipairs(self.game.beacons) do
    local b = beacon:script()
    if not b.lit and (beacon.world_position - self.entity.position):length() < self.reach then
      self.hint = Input.pad_used() and "X  Light the beacon" or "E  Light the beacon"
      if Input.action_pressed("use") then
        b:light()
        self.home = beacon.world_position + beacon.forward * 1.6
        self.hearts = self.game.hearts
        self.game:beacon_lit(self.home)
      end
      return
    end
  end
end

-- Whoever stands in front falls over.
function Player:push()
  self.rest = 0.8
  self.body:animate("push")
  local r = math.rad(self.facing)
  local ahead = vec3(-math.sin(r), 0, -math.cos(r))
  Task.run(function()
    Task.wait(0.12)
    Audio.play("sounds/swing.sfx", { volume = 0.4 })
    for _, other in ipairs(Physics.overlap_sphere(self.entity.position + vec3(0, 1, 0) + ahead * 0.9, 0.9)) do
      local s = other:script()
      if s and s.shoved then s:shoved(ahead) end
    end
  end)
end

-- A guard has run into the hero.
function Player:knock(direction)
  if self.safe > 0 or Ragdoll.active(self.entity) or not self.game:playing() then return end
  self.hearts = self.hearts - 1
  self.game.falls = self.game.falls + 1
  self.safe = 6
  Audio.play("sounds/thud.sfx")
  Ragdoll.start(self.entity, { velocity = direction * 5.5 + vec3(0, 3, 0) })
  Task.run(function()
    Task.wait(2.2)
    if self.hearts <= 0 then
      Ragdoll.stop(self.entity, 0)
      self.entity.position = self.home + vec3(0, 0.2, 0)
      self.hearts = self.game.hearts
      self.game.shade = 1
      self.game:say("You wake up by the last fire")
    else
      Ragdoll.stop(self.entity, 0.8)
    end
  end)
end

function Player:place_camera()
  local c = self.camera
  c.rotation = vec3(self.pitch, self.yaw, 0)
  local pivot = self.entity.position + vec3(0, self.swimming and 1.75 or 1.5, 0)
  local wanted = c.right * 0.35 - c.forward * self.distance
  local length = wanted:length()
  local direction = wanted:normalized()
  local hit = Physics.raycast(pivot, direction, length + 0.25, self.entity)
  if hit and not Ragdoll.owner(hit.entity) then length = math.max(0.5, hit.distance - 0.25) end
  self.boom = math.min(length, math.lerp(self.boom, length, 0.1))
  c.position = pivot + direction * self.boom
end

return Player
