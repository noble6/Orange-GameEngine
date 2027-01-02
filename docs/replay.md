# Going back in time

The simulation is deterministic: the same scene and the same input give the same game. The engine uses this. Every play session in the editor is recorded as its input, so you can return to any moment of it.

![The timeline below a paused game](images/timeline.jpg)

## In the editor

1. Play, and pause (Ctrl+Shift+P) when something went wrong. A timeline appears in the viewport.
2. Drag it to the moment before it happened. F9 goes one tick back, F10 one tick on.
3. Look at whatever you want: select things, read their values, eject the camera (F8) and fly around.
4. Change the script and save it. The session runs again up to the same moment, with the same input and the new script. Tune a jump on one jump, instead of playing up to it each time.
5. Press the gamepad button to take over: you play on from that moment.

The checkbox at the right end turns step 4 off. A yellow line on the timeline marks where things were first seen to go another way than in the recording. After a change that is expected.

While the game runs, the editor keeps whole moments of it: every body, script variable, waiting task and spark. Going somewhere starts at the last one before it. In a session of five minutes of Beacon Island that takes 45 ms on average and 108 ms at most on an i9-10900K, and keeping a moment takes 0.2 ms. There are never more than 40 of them or 400 MB, so they lie further apart the longer the session is. Only after a change to a script does the session run again from its start.

## Recordings

The disk button saves the session to `recordings/`. Double click it in Assets to open it. A recording holds the scene as it was when you pressed Play, the saved progress, the random seed and the input. It does not hold scripts, models or other scenes, which are read from the project.

The player records and replays too:

```bash
orange_player mygame --record=bug.tape
orange_player mygame --replay=bug.tape
orange_player mygame --replay=bug.tape --headless
orange_player mygame --replay=bug.tape --benchmark --offscreen
```

* `--record` writes to the file every second, so it survives a crash of the game. Ask a tester for this file instead of a description.
* `--replay` ends with code 4 when things went another way than in the recording. Together with `--headless` this makes any session a regression test that runs in seconds.
* With `--benchmark` it measures the frame times of a real session, the same one each time.

Once a second the recording also stores a fingerprint of where everything is. That is how a difference is noticed. It covers positions and rotations of entities, not the variables of scripts.

## What breaks a replay

* Changing values in the Inspector while the game runs. They are not part of the recording.
* `pairs` over a table whose keys are entities or other tables, when the order matters. Such keys are sorted by address, which differs between runs. Names and numbers as keys are fine, and `ipairs` always is.
* Another version of the engine, if it moves things in another way. The system does not matter: the engine brings its own `sin`, `pow` and the like, also for Lua, which give the same result to the last bit on Linux and Windows.
