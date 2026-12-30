-- Walks around its post, runs after the hero when it sees them, and stays down for a while after a shove.
local Guard = {
  properties = { walk = 1.5, run = 4.6, sight = 15, wander = 9, down = 6 },
}

function Guard:start()
  self.body = self.entity:find_child("Body")
  self.game = Scene.find("Game"):script()
  self.hero = Scene.find("Player")
  self.post = self.entity.position
  self.wait = math.random() * 3
  self.lost = 0
end

function Guard:sees()
  local eye = self.entity.position + vec3(0, 1.6, 0)
  local to = self.hero.position + vec3(0, 1.2, 0) - eye
  local far = to:length()
  if far > self.sight or self.hero.submerged > 0.5 or Ragdoll.active(self.hero) then return false end
  local ahead = self.entity.forward
  if far > 3.5 and (to.x * ahead.x + to.z * ahead.z) / far < 0.25 then return false end
  local hit = Physics.raycast(eye, to:normalized(), far, self.entity)
  return hit == nil or hit.entity == self.hero
end

function Guard:update(dt)
  local e = self.entity
  if Ragdoll.active(e) then return end
  local agent = e:get("NavAgent")
  if self.game:playing() and self:sees() then
    if not self.chasing then Audio.play("sounds/alert.sfx", { position = e.position, range = 30 }) end
    self.chasing, self.lost = true, 2.5
  elseif self.chasing then
    self.lost = self.lost - dt
    if self.lost <= 0 or not self.game:playing() then
      self.chasing = false
      self.wait = 1
      e:halt()
    end
  end

  if self.chasing then
    agent.speed = self.run
    self.wait = self.wait - dt
    if self.wait <= 0 then
      self.wait = 0.25
      e:go_to(self.hero.position)
    end
    local to = self.hero.position - e.position
    if to:length() < 1.0 then
      self.hero:script():knock(vec3(to.x, 0, to.z):normalized())
      self.chasing = false
      self.wait = 3
      e:halt()
    end
  else
    agent.speed = self.walk
    if not e:walking() then
      self.wait = self.wait - dt
      if self.wait <= 0 then
        self.wait = 1 + math.random() * 3
        local next = Nav.random(self.post, self.wander)
        if next then e:go_to(next) end
      end
    end
  end
  local v = e.velocity
  local pace = vec3(v.x, 0, v.z):length()
  self.body:animate("speed", pace)
  self.body:animate("pace", math.min(1, pace / 1.55))
  self.body:animate("grounded", true)
  self.body:animate("swimming", false)
end

function Guard:shoved(direction)
  if Ragdoll.active(self.entity) then return end
  self.chasing = false
  self.entity:halt()
  Audio.play("sounds/thud.sfx", { position = self.entity.position })
  Ragdoll.start(self.entity, { velocity = direction * 5 + vec3(0, 2.5, 0) })
  Task.run(function()
    Task.wait(self.down)
    Ragdoll.stop(self.entity, 0.9)
    self.wait = 1.5
  end)
end

return Guard
