# Playing together

Up to 8 people in one world, without network code in the scripts. The simulation gives the same result on every machine, so the machines only tell each other what was pressed. Physics, animation, enemies and doors need nothing: ten thousand moving boxes cost as much traffic as none.

## Making a scene ready

1. Give the entity that a person controls a **Player** component. The first player takes this entity, everyone else gets a copy of it and of the main camera beside it. **Spacing** says how far apart they start.
2. In its script, use `Scene.camera()` instead of finding the camera by name.

That is all. In the script of a player and of everything below it, `Input` means the keys of that person. The third person and top down templates are ready for it.

Try it with Game, Play together (Ctrl+Shift+T). It starts the saved scene as two windows.

```bash
orange_player MyGame --host                      # port 27650, or --host=PORT
orange_player MyGame --join=192.168.1.20         # or ADDRESS:PORT
orange_player MyGame --join=127.0.0.1 --lag=100  # to feel a slow connection
orange_player MyGame --host --password=melon     # only for those who know it. They join with the same
```

## In scripts

| Call | Meaning |
| --- | --- |
| `Scene.camera()` | The camera of the player this script belongs to |
| `Physics.aim(origin, direction, distance, ignore, most)` | Like `Physics.raycast`, for shots at other players. See below |
| `Scene.players()` | A list of all player entities. Enemies look here for the nearest |
| `Input.player()` | The number of the player this script belongs to, 1 is the host |
| `Game.host(scene, port, name, password, online)` | Starts a scene that others can join. Only the scene is needed. `"code"` as the last one also lets people in over the internet, and with `"list"` everybody can find the game, see below |
| `Game.code()` | The code for joining over the internet, or nil while there is none. To be shown, not for decisions in the game |
| `Game.find(port, online)` | The games in the local network that can be joined, as a list of `{name, address, port, players, locked, online}`, locked ones need a password. With `true` as the second one also those in the list of the relay. Call it all the time while the list is shown |
| `Game.join(address, port, password)` | Joins it. A code such as `K7QF-92MX` can stand in place of the address |
| `Game.leave()` | Leaves, and starts the first scene of the project again |
| `Game.trouble()` | Why joining failed or the game ended, or nil. For the menu, not for decisions in the game |

A menu for it, in a scene of its own that is the start scene of the project:

```lua
local Lobby = {}

function Lobby:start()
  self.address = Save.get("address", "")
end

function Lobby:gui()
  Input.lock_mouse(false)
  local w, h = UI.size()
  local x = w / 2 - 160
  if UI.button(x, 260, 320, 48, "Host") then Game.host("scenes/main.scene") end
  local enter
  self.address, enter = UI.field(x, 330, 320, 48, "Address of the host", self.address)
  if UI.button(x, 390, 320, 48, "Join") or enter then
    Save.set("address", self.address)
    Game.join(self.address)
  end
  for i, game in ipairs(Game.find()) do
    local label = (game.name ~= "" and game.name or game.address) .. "  (" .. game.players .. ")"
    if UI.button(x, 440 + i * 56, 320, 48, label) then Game.join(game.address, game.port) end
  end
  if Game.trouble() then UI.text(w / 2, 460, Game.trouble(), 18, {1, 0.5, 0.4, 1}, "center") end
end

return Lobby
```

* Text, pictures and sounds without a place that a player's script shows are only for that person. Those of other scripts are for everyone.
* Scripts that belong to no player, such as the rules of the game, read the keys of the first player. The same goes for `UI.button` and the other controls of a menu.
* `Game.leave` and `Game.quit` in a player's script only concern that person.
* The saved progress of the host counts. Guests keep their own file as it was.
* `Scene.load` takes everyone along.
* Zones stay around every player.

`Game.find` asks the local network once a second, and hosts of the same game with the same files answer with the name given in `Game.host`. Nothing is sent to the internet unless you ask for it.

## Over the internet

There are two ways. The host can open the port in the router and tell the others the address. Or everybody calls a *relay*, a small program on a server that passes on what they say to each other. Then nobody has to change anything at home.

There is no public relay. Whoever publishes a game runs one: `orange_relay` comes with the engine, is one file without any needs, and any small server on the internet will do.

```bash
./orange_relay                      # on the server, port 27651
```

Write its address into the project, either as **Relay** in File, Export Game or as `"relay": "play.example.org"` in `project.json`. Then

```lua
Game.host("scenes/main.scene", nil, "Anna's island", nil, "code")
```

gets a code such as `K7QF-92MX` from `Game.code()`, which the others type in where an address would go. With `"list"` instead of `"code"` the game also shows up in `Game.find(nil, true)` of everybody who has the same game.

```bash
orange_player MyGame --host --online            # prints the code
orange_player MyGame --join=K7QF-92MX
```

* The first half of a code is where the relay finds the game. The second half is a part of the password, and the relay never hears of it. So not even the relay can read along or get in between. Games in the list have `OPEN` there, and without a password their players have to trust the relay.
* Input has to go to the relay and on from there. So it should stand near the players. `--lag` shows what a distance feels like.
* It limits how many connections one address may hold, how often it may ask and how much it may send. `--help` tells the numbers. It writes down nobody's address.

## What happens on the line

The host collects the input of all players for a tick and sends it around. A tick counts when it is there. Every guest finds out by itself how far ahead its input has to be sent and adapts while playing, so that the others do not have to wait for it. The host waits when input is late all the same.

A guest does not wait for the host either. It runs ahead with its own keys, and takes the others to go on with what they did last. When their input arrives and was something else, it goes back to that tick and runs the ones since then again. This is the whole world and not only the own character: physics, scripts with their variables and waiting tasks, and enemies. Scripts need nothing for it.

* Your own keys act in the next tick, however slow the connection is. Other players turn and stop later, by about the time that their input takes to you. Where things turn out to be somewhere else, they slide there within a few frames.
* Sounds and printed texts come once, also when their tick runs several times. A sound that the others cause comes as late as their input.
* It costs time: with both players of the third person template running about wildly over a connection like one of 120 ms, a guest went back in nearly every second tick and needed 1.7 ms for each tick on average and 3.9 ms at most, on an i9-10900K. A computer that would need more than half of its time looks less far ahead, and then its keys act a little later. It is never more than 24 ticks, 400 ms.
* Another scene is loaded when the host has confirmed it.

Try it on one computer with `--lag=100`, which pretends that the connection of a guest takes 100 ms there and back. `--no-prediction` turns all of this off. Then keys act late, as in this table. Measured with the third person template, 210 bodies, two players, in 15 seconds including the time to adapt:

| Round trip | The guest's keys act after | The host waited in total |
| --- | --- | --- |
| 0 ms | 2 ticks, 33 ms | 0.00 s |
| 50 ms | 5 ticks, 83 ms | 0.08 s |
| 100 ms | 9 ticks, 150 ms | 0.39 s |
| 200 ms | 15 ticks, 250 ms | 1.34 s |

Whoever joins gets the scene as it was at the start and all input since then, and runs through it as fast as it can while the others play on. Once a second all machines compare the fingerprints of their worlds, and a machine that went another way is dropped with a message instead of showing something else.

## Shots that hit what was seen

On the screen of somebody far away, the other players are where they will probably be. When their input arrives they may have turned around, and a shot that was right on them goes past. `Physics.aim` judges by what the shooter saw:

```lua
local hit = Physics.aim(eye, direction, 200, self.entity)
if hit and hit.entity.name == "Hero" then ... end
```

Along with its keys, each machine then sends where it sees the other players, and every machine tests the ray against them there. The answer has one field more than that of a raycast: `point` is on the body where it truly is, good for blood and sparks, and `seen` is where the shooter saw that spot. For scripts that belong to no player, and when somebody plays alone, it is the same as `Physics.raycast`.

* The last argument says how many meters somebody may have been from there, 4 if left out. Whoever is hit may already have been behind a corner for a moment. A smaller number is kinder to them, a larger one to the shooter.
* It is only about where players are, in steps of 16 mm, not about how they were turned or posed. Enemies and things are where they truly are.
* A changed program could claim to have seen something else. It gains those meters at most.
* It is sent only if a script says `Physics.aim`, and costs a few bytes per player and tick.

In the test for this, somebody runs to and fro at 9 m/s and turns around every 0.2 seconds, over a connection like one of 160 ms. Of 142 shots that were on the target on the screen of the shooter all 142 hit, and with `Physics.raycast` it was one.

## Who can listen, and who can join

Everything between the machines is encrypted, with keys that are made for each connection and thrown away after it. Nobody on the way can read or change what is sent, also not with a recording and a password that is found out later.

With a password, only those who know it get in. It is never sent, not even as a fingerprint of it, so somebody who listens learns nothing that helps with guessing. Each guess needs a connection to the host, and a wrong one makes the next wait for a second, so that even a short password holds.

Without a password anybody can join who reaches the port. And somebody who can change what passes through the network, and not only read it, could pretend to be the host.

The method is CPace with X25519, XChaCha20-Poly1305 and BLAKE2b from [Monocypher](https://monocypher.org). The library was audited. How the engine uses it was not.

## Limits

* Linux and Windows play together. Everyone needs the same version of the engine and the same scripts, scenes, prefabs and models. The files are compared when joining.
* A computer that cannot keep up with 60 ticks per second slows everybody down. Somebody who is silent for 10 seconds is dropped.
* After an hour of play, a newcomer has an hour to run through. That can take minutes in a heavy scene.
* Only shots with `Physics.aim` are judged by what the shooter saw. Blows, explosions and things that fly meet others where they truly are.
* Every machine knows the whole world, so a changed program can see through walls. Play with people you trust, use a password, and only open the port while you play.
* If the host leaves, the game is over. So it is when the relay stops, for everybody who came through it.
* The editor plays alone. Recording and replaying are for games with one player.
