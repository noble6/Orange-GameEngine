# Scripts of nodes

Scripts without writing: steps joined by wires. A `.flow` file goes onto an entity like any other script, with a Script component. Create one in Assets, New, *Script of nodes*. Double click opens it in the *Script nodes* panel.

![A script of nodes while the game runs](images/flow.jpg)

## How it works

* **Events** are where it begins: when it starts, every tick, when a key goes down, when something enters.
* **Triangles** say what comes next. Each leads to one step. Several wires can lead to the same step.
* **Round dots** carry values, in the color of their type. They are worked out right before the step that needs them.
* What is not connected has a value in the node. Drag numbers, click yes or no, and change the rest at the side.

Right click or Space adds a node. Let go of a wire in the open, and the list shows what fits and connects it. Numbers fit vectors, things fit positions, and everything fits a text. Ctrl+C and Ctrl+V also work between scripts, and between people: copied nodes are text.

## Time

*Wait*, *Wait until* and *Over time* hold up what comes after them and nothing else. They also work in loops: *Repeat* with a *Wait* inside takes as long as all of them together. An event that waits can begin again before it is done, and each run keeps its own values. Only *Every tick* and *On screen* do not begin again until they are done.

## Variables

They belong to the object. With *In the inspector*, each object can have its own value. What comes out of a step can be used anywhere after it, also by another event.

## Together with Lua

A graph becomes Lua when it is loaded, and the button `</>` shows it. So it runs as fast as the same steps written by hand: 5000 objects that turn take 6.3 ms each tick either way on an i9-10900K. Both can call each other:

* A graph with the event *open* is called by Lua with `entity:script():open(value)`.
* *Tell* calls a function of any script.
* Variables are fields: `entity:script().speed`.
* *Formula* takes Lua: `(a + b) * math.sqrt(c)`.
* *Get setting* and *Set setting* reach everything that the inspector shows.

## While the game runs

Steps light up when they are done, and the values that came out are written next to them: of the selected object, if it has this script. This costs something only while the panel shows the script. Saving changes the running game.

Errors name the node. Click the message to go there. A graph that runs in circles without waiting is stopped, like any script.

## Limits

1000 nodes and 200 variables for each script, 90 values for one step. There are no graphs inside of graphs: use events of their own, and *Tell*.
