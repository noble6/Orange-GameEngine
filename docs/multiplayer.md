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
```

## In scripts

| Call | Meaning |
| --- | --- |
| `Scene.camera()` | The camera of the player this script belongs to |
| `Scene.players()` | A list of all player entities. Enemies look here for the nearest |
| `Input.player()` | The number of the player this script belongs to, 1 is the host |
| `Game.host(scene, port)` | Starts a scene that others can join |
| `Game.join(address, port)` | Joins it |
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

## What happens on the line

The host collects the input of all players for a tick and sends it around. A tick runs when it is there. Every guest finds out by itself how far ahead its input has to be sent and adapts while playing, so a slow connection means that its own keys act later, and not that the others wait. The host waits when input is late all the same.

Measured with the third person template, 210 bodies, two players, in 15 seconds including the time to adapt:

| Round trip | The guest's keys act after | The host waited in total |
| --- | --- | --- |
| 0 ms | 2 ticks, 33 ms | 0.00 s |
| 50 ms | 5 ticks, 83 ms | 0.08 s |
| 100 ms | 9 ticks, 150 ms | 0.39 s |
| 200 ms | 15 ticks, 250 ms | 1.34 s |

Whoever joins gets the scene as it was at the start and all input since then, and runs through it as fast as it can while the others play on. Once a second all machines compare the fingerprints of their worlds, and a machine that went another way is dropped with a message instead of showing something else.

## Limits

* Everyone needs the same build of the engine and the same scripts, scenes, prefabs and models. The files are compared when joining.
* A computer that cannot keep up with 60 ticks per second slows everybody down. Somebody who is silent for 10 seconds is dropped.
* After an hour of play, a newcomer has an hour to run through. That can take minutes in a heavy scene.
* Nothing is predicted: your own character also reacts after the time in the table. This suits cooperative games, strategy and local networks better than fast shooters over long distances.
* Nothing is encrypted and there is no password. Every machine knows the whole world, so a changed program can see through walls. Play with people you trust, and only open the port while you play.
* If the host leaves, the game is over.
* The editor plays alone. Recording and replaying are for games with one player.
