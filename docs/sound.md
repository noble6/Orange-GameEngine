# Sound

Files: `.ogg` and `.wav`, mono or stereo, at any sample rate, and `.sfx` recipes for simple effects without a file. They are read in the background. Ogg files over 12 seconds stay compressed in memory and are decoded while they play, so a piece of music costs its file size and starts at once.

## In a scene

Add an **AudioSource**. With Spatial it has a place and gets quieter up to its Range. Without, it is heard everywhere and in stereo. Group decides which volume it belongs to: Effects, Music, Voice, Ambience or Interface. Music and Ambience get quieter while anything in Voice plays.

## Rooms and walls

There are no echo zones to place and no presets to pick. While the game runs, a few rays per tick go out from the camera and measure how far away the walls are, and how much is open. From that follow the length of the echo, its loudness, and first reflections from the side where the wall is. Walk out of a hall and the echo ends at the door. A room of 5 meters rings for 0.4 seconds, a hall of 40 meters for 3.7.

More rays go to the sounds themselves. What is behind a wall is quieter and dull, and a sound at a corner is in between.

All of it uses the colliders. Characters and loose objects do not count as walls.

## Mixer

The **Sound** panel shows the level of every group and of the whole, with their volumes, how far music steps back for speech, and the strength of the echo. The values are kept in the project. While the game runs, changes are only tried out. If everything together gets too loud, it is held down as a whole instead of being cut off.

Up to 256 sounds can play. The 64 loudest are mixed, the others only keep their time. That takes 5% of one processor core at most.

## In scripts

```lua
Audio.play("sounds/step.ogg")
local engine = Audio.play("sounds/engine.ogg", { on = self.entity, loop = true, range = 60 })
Audio.change(engine, 0.8, 1.4, 0.2)          -- volume, pitch, over how many seconds
Audio.stop(engine, 0.5)                      -- fades out

Audio.play("sounds/hello.ogg", { group = "Voice", position = vec3(0, 1, 0) })
Audio.music("sounds/night.ogg", { fade = 3 })  -- crossfades. The same file again just goes on
Audio.music(nil)

Audio.play(entity)                           -- its AudioSource, from the start
Audio.stop(entity)
Audio.volume("Music", 0.5)                   -- or Audio.volume(0.5) for everything
```

Options of `play`: `volume`, `pitch`, `position`, `on`, `range`, `group`, `loop`, `fade`. Music goes on when another scene is loaded.

No function tells whether a sound can be heard or has ended. That depends on the computer, and [recordings](replay.md) have to play back the same everywhere.
