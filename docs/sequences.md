# Sequences

A sequence moves things over time: cutscenes, doors, elevators, light shows. Create, Sequence adds one and opens the Sequencer panel.

## Tracks

Select an object and press **Track**. Any field of any component can have a track, a light's intensity as well as the focus of a camera. Other tracks:

| Track | |
| --- | --- |
| Camera shot | Which camera shows the picture from here on. With a blend, the view moves over from the shot before. "Camera of the game" gives the picture back |
| Clip | Plays a clip of a character. A graph is put aside until the sequence ends |
| Subtitle | A line of text at the bottom of the screen |
| Sound | Plays a file |
| Script call | Calls `on_sequence(name)` of the script on the sequence |

## Keys

Scrub in the ruler. While **Preview** is on, the scene shows the sequence at the playhead, and moving something that has a track sets a key there. So: scrub, pose, scrub, pose. The scene itself stays as it was: saving, undo and the game never see the preview.

Double click in a row adds a key with the value that is there already. Drag keys to move them, hold Ctrl for fine steps. Ctrl and the wheel zoom, Shift and the wheel scroll. **Key** sets keys for all tracks of the selected object.

The way to the next key is smooth, linear, or hold. Smooth passes through keys without stopping, and does not swing past a key where a value turns back.

## In scripts

```lua
Sequence.play(entity)           -- or play(entity, seconds) to begin later
Sequence.stop(entity)
Sequence.skip(entity)           -- jumps to the end, script calls on the way still happen
Sequence.time(entity)           -- seconds, or nil when it is not playing

function Door:on_sequence(name) ... end
function Door:on_sequence_end() ... end
```

Tracks find their objects below the sequence first. So put a door and its sequence into one prefab, and every copy opens its own door.

Sequences run in the fixed steps of the simulation, so they are as reproducible as the rest of the game.
