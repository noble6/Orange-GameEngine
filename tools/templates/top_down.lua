-- Top down character. WASD move. Collect every orb before the time runs out.
local Player = {
  properties = { speed = 5.4, seconds = 60, camera_height = 11 },
}

function Player:start()
  self.body = self.entity:find_child("Body")
  self.camera = Scene.camera()
  self.facing = 180
  self.left = self.seconds
  self.score = 0
  self.orbs = Scene.find("Orbs")
  self.total = #self.orbs:children()
end

function Player:collect(orb)
  self.score = self.score + 1
  orb:destroy()
end

function Player:update(dt)
  local e = self.entity
  local all = #self.orbs:children() == 0
  local done = all or self.left <= 0
  if not done then self.left = math.max(0, self.left - dt) end
  if done and Input.pressed("r") then Scene.load("scenes/main.scene") end

  local wish = done and vec3(0, 0, 0) or vec3(Input.axis("horizontal"), 0, -Input.axis("vertical"))
  if wish:length() > 1 then wish = wish:normalized() end
  local v = e.velocity
  e:move(vec3(math.lerp(v.x, wish.x * self.speed, 0.2), 0, math.lerp(v.z, wish.z * self.speed, 0.2)))
  if wish:length() > 0.1 then self.facing = math.angle_lerp(self.facing, math.deg(math.atan(-wish.x, -wish.z)), 0.2) end
  self.body.rotation = vec3(0, self.facing, 0)
  local speed = vec3(e.velocity.x, 0, e.velocity.z):length()
  self.body:get("Animator").speed = speed > 0.4 and speed / 5.6 or 1
  self.body:play(speed > 0.4 and "Run" or "Idle", 0.15)

  local goal = e.position + vec3(0, self.camera_height, self.camera_height * 0.62)
  self.camera.position = self.camera.position:lerp(goal, 0.08)
  self:draw(done, all)
end

function Player:draw(done, all)
  local w, h = UI.size()
  UI.rect(24, 24, 210, 74, { 0.03, 0.04, 0.06, 0.6 }, 8)
  UI.text(40, 34, self.score .. " / " .. self.total .. " orbs", 24, { 1, 0.6, 0.15, 1 })
  UI.text(40, 64, string.format("%.1f s", self.left), 20)
  if done then
    UI.text(w / 2, h * 0.4, all and "All collected" or "Out of time", 52, { 1, 1, 1, 1 }, "center")
    UI.text(w / 2, h * 0.4 + 62, "Press R to try again", 20, { 1, 1, 1, 0.8 }, "center")
  end
end

return Player
