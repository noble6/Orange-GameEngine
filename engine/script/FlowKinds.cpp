// Everything that a script made of nodes can do.
#include <unordered_map>

#include "engine/script/ScriptGraph.h"

namespace orange {
namespace {

using P = FlowPin;
using K = FlowKind;

const P kIn{"", P::Flow};
const P kThen{"", P::Flow};

P self(const char* name = "Thing") { return {name, P::Thing, "self"}; }
P number(const char* name, double value = 0) { return {name, P::Number, value}; }
P flag(const char* name, bool value = false) { return {name, P::Bool, value}; }
P text(const char* name, const char* value = "", P::Hint hint = P::Plain) { return {name, P::Text, value, hint}; }
P setting(const char* name, const char* value, P::Hint hint) { return {name, P::Text, value, hint, true}; }
P vector(const char* name, float x = 0, float y = 0, float z = 0) { return {name, P::Vector, Json::array({x, y, z})}; }
P math(const char* name, double value = 0) { return {name, P::Math, value}; }
P like(const char* name) { return {name, P::Like, 0}; }
P out(const char* name, P::Type type) { return {name, type}; }

// Lua that several nodes share. Only what is used gets into the script.
constexpr const char* kPart = R"(local function part(e, name)
  if e == nil then error("there is no thing to take the " .. name .. " of", 0) end
  return e:get(name) or error(e.name .. " has no " .. name, 0)
end)";
constexpr const char* kTell = R"(local function tell(e, name, value)
  local s = e and e:script()
  if s == nil then error("there is no script to tell " .. name, 0) end
  if s[name] == nil then error(e.name .. " has no event " .. name, 0) end
  s[name](s, value)
end)";
constexpr const char* kRay = R"(local function ray(from, along, far, without)
  local h = Physics.raycast(from, along, far, without)
  if h then return true, h.entity, h.point, h.normal, h.distance end
  return false, nil, from + along:normalized() * far, vec3(0, 1, 0), far
end)";
constexpr const char* kSplit = "local function split(v) return v.x, v.y, v.z end";
constexpr const char* kAim = "local function aim(from, to) return (to - from):normalized() end";
constexpr const char* kNearest = R"(local function nearest(list, to)
  local best, far = nil, math.huge
  for _, e in ipairs(list) do
    local d = (e.world_position - to):length()
    if d < far then best, far = e, d end
  end
  return best, far
end)";
constexpr const char* kWalk = R"(local function walk(e, side, ahead, speed, jump)
  local r = math.rad(e.rotation.y)
  local x = math.cos(r) * side - math.sin(r) * ahead
  local z = -math.sin(r) * side - math.cos(r) * ahead
  local l = math.max(1, math.sqrt(x * x + z * z))
  if jump > 0 and e.grounded then
    local v = e.velocity
    v.y = jump
    e.velocity = v
  end
  e:move(vec3(x / l * speed, 0, z / l * speed))
end)";
constexpr const char* kGround = R"(local function ground(x, z)
  local y, n = Terrain.ground(x, z)
  return y ~= nil, y or 0, n or vec3(0, 1, 0)
end)";

std::vector<FlowKind> make() {
    return {
        // Events
        {"start", "When it starts", "Events", "Once, before the first tick", K::Event, "start", {}, {kThen}},
        {"update", "Every tick", "Events", "60 times a second. If something in it waits, it begins again when that is done", K::Event, "update", {}, {kThen, out("Seconds", P::Number)}},
        {"pressed", "When a key goes down", "Events", "", K::Event, "update", {setting("Key", "space", P::Key)}, {kThen}},
        {"action", "When an action starts", "Events", "Actions have names and can be bound to keys, mouse and gamepad: Window, Input", K::Event, "update", {setting("Action", "jump", P::Action)}, {kThen}},
        {"every", "Every so often", "Events", "", K::Event, "update", {{"Seconds", P::Number, 1.0, P::Plain, true}}, {kThen}},
        {"collision", "When it touches something", "Events", "Two solid bodies start touching", K::Event, "on_collision", {}, {kThen, out("Other", P::Thing)}},
        {"enter", "When something enters", "Events", "A body comes into the trigger collider of this object", K::Event, "on_trigger_enter", {}, {kThen, out("Other", P::Thing)}},
        {"exit", "When something leaves", "Events", "A body leaves the trigger collider of this object", K::Event, "on_trigger_exit", {}, {kThen, out("Other", P::Thing)}},
        {"animation", "At an animation event", "Events", "", K::Event, "on_animation", {}, {kThen, out("Name", P::Text)}},
        {"arrive", "When it arrives", "Events", "A Nav agent came to its goal, or as close as it can", K::Event, "on_arrive", {}, {kThen, out("All the way", P::Bool)}},
        {"sequence_end", "When its sequence ends", "Events", "", K::Event, "on_sequence_end", {}, {kThen}},
        {"gui", "On screen", "Events", "For texts and menus. Also runs while the game is paused", K::Event, "gui", {}, {kThen, out("Seconds", P::Number)}},
        {"event", "Event of its own", "Events", "Other graphs run it with Tell, other scripts with entity:script():name(value)", K::Event, "", {setting("Name", "open", P::Event)}, {kThen, out("Value", P::Any)}},

        // What comes next
        {"if", "If", "Flow", "", K::Control, "", {kIn, flag("Condition")}, {{"Yes"}, {"No"}}},
        {"sequence", "One after another", "Flow", "", K::Control, "", {kIn}, {{"1"}, {"2"}, {"3"}, {"4"}}},
        {"repeat", "Repeat", "Flow", "", K::Control, "", {kIn, number("Times", 3)}, {{"Each time"}, {"Then"}, out("Count", P::Number)}},
        {"each", "For each", "Flow", "Goes through a list", K::Control, "", {kIn, {"List", P::List}}, {{"Each one"}, {"Then"}, out("Thing", P::Any), out("Count", P::Number)}},
        {"while", "As long as", "Flow", "", K::Control, "", {kIn, flag("Condition")}, {{"Again"}, {"Then"}}},
        {"wait", "Wait", "Flow", "", K::Control, "", {kIn, number("Seconds", 1)}, {kThen}},
        {"wait_until", "Wait until", "Flow", "Looks at the condition in every tick", K::Control, "", {kIn, flag("Condition")}, {kThen}},
        {"over", "Over time", "Flow", "Runs Each tick with a number that goes from 0 to 1 within that time", K::Control, "", {kIn, number("Seconds", 1), setting("Curve", "smooth", P::Curve)}, {{"Each tick"}, {"Then"}, out("Progress", P::Number)}},
        {"once", "Only once", "Flow", "Lets it pass the first time", K::Control, "", {kIn}, {kThen}},
        {"cooldown", "Not too often", "Flow", "Lets it pass if that much time has gone by since it last did", K::Control, "", {kIn, number("Seconds", 1)}, {{"Passes"}, {"Too soon"}}},

        // Variables
        {"get", "Get", "Variables", "", K::Value, "self.%1", {setting("Variable", "", P::Variable)}, {out("Value", P::Like)}},
        {"set", "Set", "Variables", "", K::Action, "self.%1 = %2", {kIn, setting("Variable", "", P::Variable), like("Value")}, {kThen}},
        {"change", "Add to", "Variables", "Counts up, or down with a negative number", K::Action, "self.%1 = (self.%1 or 0) + %2", {kIn, setting("Variable", "", P::Variable), number("Amount", 1)}, {kThen}},
        {"saved", "Saved value", "Variables", "From the saved progress of the player", K::Value, "Save.get(%1, %2)", {text("Name", "best", P::Save), {"Otherwise", P::Any, 0}}, {out("Value", P::Any)}},
        {"save", "Save value", "Variables", "Is still there the next time that the game runs", K::Action, "Save.set(%1, %2)", {kIn, text("Name", "best", P::Save), {"Value", P::Any, 0}}, {kThen}},

        // Things
        {"self", "This object", "Things", "", K::Value, "self.entity", {}, {out("Thing", P::Thing)}},
        {"find", "Find by name", "Things", "", K::Value, "Scene.find(%1)", {text("Name")}, {out("Thing", P::Thing)}},
        {"child", "Child by name", "Things", "", K::Value, "%1:find_child(%2)", {self(), text("Name")}, {out("Thing", P::Thing)}},
        {"parent", "Parent", "Things", "", K::Value, "%1.parent", {self()}, {out("Thing", P::Thing)}},
        {"camera", "Camera", "Things", "", K::Value, "Scene.camera()", {}, {out("Thing", P::Thing)}},
        {"children", "Children", "Things", "", K::Value, "%1:children()", {self()}, {out("List", P::List)}},
        {"with", "All with a component", "Things", "", K::Value, "Scene.with(%1)", {setting("Component", "Light", P::Component)}, {out("List", P::List)}},
        {"nearest", "Nearest of", "Things", "", K::Value, "nearest(%1, %2)", {{"List", P::List}, {"To", P::Vector, "self"}}, {out("Thing", P::Thing), out("Distance", P::Number)}, kNearest},
        {"exists", "Is there", "Things", "False for what was not found or is gone", K::Value, "(%1 ~= nil and %1.valid)", {{"Thing", P::Thing}}, {out("Yes", P::Bool)}},
        {"name", "Name", "Things", "", K::Value, "%1.name", {self()}, {out("Name", P::Text)}},
        {"has", "Has component", "Things", "", K::Value, "(%1 ~= nil and %1:get(%2) ~= nil)", {self(), setting("Component", "RigidBody", P::Component)}, {out("Yes", P::Bool)}},
        {"field", "Get setting", "Things", "Any setting of a component, by the name that it has in scene files", K::Value, "part(%1, %2)[%3]", {self(), setting("Component", "Light", P::Component), setting("Setting", "intensity", P::Field)}, {out("Value", P::Any)}, kPart},
        {"set_field", "Set setting", "Things", "Any setting of a component, by the name that it has in scene files", K::Action, "part(%1, %2)[%3] = %4", {kIn, self(), setting("Component", "Light", P::Component), setting("Setting", "intensity", P::Field), {"Value", P::Any, 1}}, {kThen}, kPart},
        {"spawn", "Spawn", "Things", "Puts a prefab into the world", K::Action, "Scene.instantiate(%1, %2, %3)", {kIn, text("Prefab", "", P::Prefab), {"Position", P::Vector, "self"}, vector("Rotation")}, {kThen, out("Thing", P::Thing)}},
        {"destroy", "Destroy", "Things", "With everything below it", K::Action, "%1:destroy()", {kIn, self()}, {kThen}},
        {"active", "Switch on or off", "Things", "", K::Action, "%1.active = %2", {kIn, self(), flag("On", true)}, {kThen}},
        {"tell", "Tell", "Things", "Runs an event of its own in the script of that object", K::Action, "tell(%1, %2, %3)", {kIn, self(), setting("Event", "open", P::Event), {"Value", P::Any, nullptr}}, {kThen}, kTell},

        // Where things are
        {"position", "Position", "Motion", "In the world", K::Value, "%1.world_position", {self()}, {out("Position", P::Vector)}},
        {"rotation", "Rotation", "Motion", "In degrees, relative to the parent", K::Value, "%1.rotation", {self()}, {out("Rotation", P::Vector)}},
        {"directions", "Directions", "Motion", "", K::Value, "%1.forward, %1.right, %1.up", {self()}, {out("Forward", P::Vector), out("Right", P::Vector), out("Up", P::Vector)}},
        {"velocity", "Velocity", "Motion", "", K::Value, "%1.velocity", {self()}, {out("Velocity", P::Vector)}},
        {"grounded", "Stands on the ground", "Motion", "For a character controller", K::Value, "%1.grounded", {self()}, {out("Yes", P::Bool)}},
        {"place", "Set position", "Motion", "Relative to the parent", K::Action, "%1.position = %2", {kIn, self(), vector("Position")}, {kThen}},
        {"move", "Move by", "Motion", "", K::Action, "%1.position = %1.position + %2", {kIn, self(), vector("By", 0, 1, 0)}, {kThen}},
        {"turn_to", "Set rotation", "Motion", "In degrees", K::Action, "%1.rotation = %2", {kIn, self(), vector("Rotation")}, {kThen}},
        {"turn", "Turn by", "Motion", "In degrees", K::Action, "%1.rotation = %1.rotation + %2", {kIn, self(), vector("By", 0, 90, 0)}, {kThen}},
        {"scale", "Set size", "Motion", "", K::Action, "%1.scale = %2", {kIn, self(), vector("Size", 1, 1, 1)}, {kThen}},
        {"look", "Look at", "Motion", "", K::Action, "%1:look_at(%2)", {kIn, self(), vector("Point")}, {kThen}},
        {"set_velocity", "Set velocity", "Motion", "", K::Action, "%1.velocity = %2", {kIn, self(), vector("Velocity")}, {kThen}},
        {"push", "Push", "Motion", "An impulse for a rigid body", K::Action, "%1:impulse(%2)", {kIn, self(), vector("Impulse", 0, 5, 0)}, {kThen}},
        {"walk", "Walk", "Motion", "Moves a character controller, as its rotation looks. Once in every tick", K::Action, "walk(%1, %2, %3, %4, %5)", {kIn, self(), number("Sideways"), number("Ahead"), number("Speed", 4), number("Jump")}, {kThen}, kWalk},
        {"go", "Go to", "Motion", "Sends a Nav agent there", K::Action, "%1:go_to(%2)", {kIn, self(), vector("Point")}, {kThen}},
        {"halt", "Stop walking", "Motion", "", K::Action, "%1:halt()", {kIn, self()}, {kThen}},

        // Input
        {"held", "Key is held", "Input", "", K::Value, "Input.key(%1)", {setting("Key", "shift", P::Key)}, {out("Yes", P::Bool)}},
        {"action_held", "Action is held", "Input", "", K::Value, "Input.action(%1)", {setting("Action", "jump", P::Action)}, {out("Yes", P::Bool), out("Strength", P::Number)}},
        {"axis", "Axis", "Input", "From -1 to 1", K::Value, "Input.axis(%1)", {setting("Axis", "horizontal", P::Axis)}, {out("Value", P::Number)}},
        {"mouse", "Mouse movement", "Input", "", K::Value, "Input.mouse()", {}, {out("Right", P::Number), out("Down", P::Number)}},
        {"lock", "Lock mouse", "Input", "", K::Action, "Input.lock_mouse(%1)", {kIn, flag("On", true)}, {kThen}},

        // World
        {"ray", "Cast a ray", "World", "What is there in this direction", K::Value, "ray(%1, %2, %3, %4)", {{"From", P::Vector, "self"}, vector("Direction", 0, -1, 0), number("How far", 10), self("Without")}, {out("Hit", P::Bool), out("Thing", P::Thing), out("Point", P::Vector), out("Normal", P::Vector), out("Distance", P::Number)}, kRay},
        {"around", "Things around", "World", "All bodies within a sphere", K::Value, "Physics.overlap_sphere(%1, %2)", {{"Center", P::Vector, "self"}, number("Radius", 3)}, {out("List", P::List)}},
        {"time", "Time", "World", "Seconds since the game began", K::Value, "Time.now()", {}, {out("Seconds", P::Number)}},
        {"speed", "Set speed of time", "World", "", K::Action, "Time.scale(%1)", {kIn, number("Speed", 1)}, {kThen}},
        {"ground", "Ground", "World", "Of the terrain", K::Value, "ground(%1, %2)", {number("X"), number("Z")}, {out("There", P::Bool), out("Height", P::Number), out("Normal", P::Vector)}, kGround},
        {"load", "Load scene", "World", "", K::Action, "Scene.load(%1)", {kIn, text("Scene", "", P::Scene)}, {kThen}},
        {"pause", "Pause", "World", "", K::Action, "Game.pause(%1)", {kIn, flag("On", true)}, {kThen}},
        {"quit", "Quit", "World", "", K::Action, "Game.quit()", {kIn}, {kThen}},

        // To see and hear
        {"sound", "Play sound", "Show", "", K::Action, "Audio.play(%1, {position = %2, volume = %3, pitch = %4})", {kIn, text("Sound", "", P::Sound), {"Position", P::Vector, "self"}, number("Volume", 1), number("Pitch", 1)}, {kThen}},
        {"music", "Play music", "Show", "", K::Action, "Audio.music(%1, {volume = %2, fade = %3})", {kIn, text("Sound", "", P::Sound), number("Volume", 1), number("Fade", 2)}, {kThen}},
        {"clip", "Play animation", "Show", "", K::Action, "%1:play(%2, %3)", {kIn, self(), text("Clip"), number("Fade", 0.2)}, {kThen}},
        {"animate", "Set animation parameter", "Show", "Of an animation graph", K::Action, "%1:animate(%2, %3)", {kIn, self(), text("Name", "speed"), number("Value", 1)}, {kThen}},
        {"play_sequence", "Play sequence", "Show", "", K::Action, "Sequence.play(%1)", {kIn, self()}, {kThen}},
        {"particles", "Restart particles", "Show", "", K::Action, "%1:restart_particles()", {kIn, self()}, {kThen}},
        {"text", "Show text", "Show", "Below On screen, in every tick. Places are in pixels", K::Action, "UI.text(%1, %2, %3, %4)", {kIn, number("X", 40), number("Y", 40), text("Text", "Hello"), number("Size", 24)}, {kThen}},
        {"box", "Show box", "Show", "Below On screen", K::Action, "UI.rect(%1, %2, %3, %4, {%5.x, %5.y, %5.z, %6}, %7)", {kIn, number("X", 40), number("Y", 40), number("Width", 200), number("Height", 20), vector("Color", 1, 0.5f, 0.1f), number("Opacity", 1), number("Rounding", 4)}, {kThen}},
        {"button", "Button", "Show", "Below On screen. Works with mouse, keys and gamepad", K::Control, "", {kIn, number("X", 40), number("Y", 40), number("Width", 240), number("Height", 44), text("Text", "Go on")}, {{"Pressed"}, {"Then"}}},
        {"screen", "Size of the screen", "Show", "", K::Value, "UI.size()", {}, {out("Width", P::Number), out("Height", P::Number)}},
        {"print", "Print", "Show", "To the console", K::Action, "print(%1)", {kIn, text("Text", "Hello")}, {kThen}},
        {"line", "Draw line", "Show", "For this tick, to find out what is going on", K::Action, "Debug.line(%1, %2, {%3.x, %3.y, %3.z, 1})", {kIn, {"From", P::Vector, "self"}, vector("To"), vector("Color", 1, 0.5f, 0.1f)}, {kThen}},

        // Numbers and vectors
        {"number", "Number", "Math", "", K::Value, "%1", {{"Value", P::Number, 0.0, P::Plain, true}}, {out("Value", P::Number)}},
        {"add", "Add", "Math", "", K::Value, "%1 + %2", {math("A"), math("B")}, {out("Sum", P::Math)}},
        {"subtract", "Subtract", "Math", "", K::Value, "%1 - %2", {math("A"), math("B")}, {out("Difference", P::Math)}},
        {"multiply", "Multiply", "Math", "", K::Value, "%1 * %2", {math("A", 1), math("B", 1)}, {out("Product", P::Math)}},
        {"divide", "Divide", "Math", "", K::Value, "%1 / %2", {math("A", 1), number("By", 2)}, {out("Result", P::Math)}},
        {"remainder", "Remainder", "Math", "", K::Value, "math.fmod(%1, %2)", {number("A"), number("By", 2)}, {out("Rest", P::Number)}},
        {"minimum", "Smaller of", "Math", "", K::Value, "math.min(%1, %2)", {number("A"), number("B")}, {out("Value", P::Number)}},
        {"maximum", "Larger of", "Math", "", K::Value, "math.max(%1, %2)", {number("A"), number("B")}, {out("Value", P::Number)}},
        {"clamp", "Clamp", "Math", "Keeps it between the two", K::Value, "math.clamp(%1, %2, %3)", {number("Value"), number("Lowest"), number("Highest", 1)}, {out("Value", P::Number)}},
        {"blend", "Blend", "Math", "0 is A, 1 is B", K::Value, "%1 + (%2 - %1) * %3", {math("A"), math("B", 1), number("Amount", 0.5)}, {out("Value", P::Math)}},
        {"absolute", "Without sign", "Math", "", K::Value, "math.abs(%1)", {number("Value")}, {out("Value", P::Number)}},
        {"round", "Round", "Math", "", K::Value, "math.floor(%1 + 0.5)", {number("Value")}, {out("Value", P::Number)}},
        {"sine", "Sine", "Math", "Of an angle in degrees", K::Value, "math.sin(math.rad(%1)), math.cos(math.rad(%1))", {number("Angle")}, {out("Sine", P::Number), out("Cosine", P::Number)}},
        {"random", "Random number", "Math", "", K::Value, "%1 + (%2 - %1) * math.random()", {number("From"), number("To", 1)}, {out("Value", P::Number)}},
        {"dice", "Random whole number", "Math", "", K::Value, "math.random(math.floor(%1), math.max(math.floor(%1), math.floor(%2)))", {number("From", 1), number("To", 6)}, {out("Value", P::Number)}},
        {"formula", "Formula", "Math", "Lua with A, B and C, like (a + b) * math.sqrt(c)", K::Value, "", {setting("Formula", "a + b", P::Code), {"A", P::Any, 0}, {"B", P::Any, 0}, {"C", P::Any, 0}}, {out("Value", P::Any)}},
        {"vector", "Vector", "Math", "", K::Value, "vec3(%1, %2, %3)", {number("X"), number("Y"), number("Z")}, {out("Vector", P::Vector)}},
        {"split", "Parts of a vector", "Math", "", K::Value, "split(%1)", {vector("Vector")}, {out("X", P::Number), out("Y", P::Number), out("Z", P::Number)}, kSplit},
        {"length", "Length", "Math", "", K::Value, "%1:length()", {vector("Vector")}, {out("Length", P::Number)}},
        {"distance", "Distance", "Math", "", K::Value, "(%1 - %2):length()", {{"A", P::Vector, "self"}, vector("B")}, {out("Distance", P::Number)}},
        {"aim", "Direction to", "Math", "With a length of 1", K::Value, "aim(%1, %2)", {{"From", P::Vector, "self"}, vector("To")}, {out("Direction", P::Vector)}, kAim},

        // Yes and no
        {"compare", "Compare", "Logic", "", K::Value, "%1 > %2, %1 == %2, %1 < %2", {number("A"), number("B")}, {out("A is larger", P::Bool), out("Same", P::Bool), out("A is smaller", P::Bool)}},
        {"same", "Is the same", "Logic", "", K::Value, "%1 == %2", {like("A"), like("B")}, {out("Yes", P::Bool)}},
        {"and", "And", "Logic", "", K::Value, "%1 and %2", {flag("A"), flag("B")}, {out("Yes", P::Bool)}},
        {"or", "Or", "Logic", "", K::Value, "%1 or %2", {flag("A"), flag("B")}, {out("Yes", P::Bool)}},
        {"not", "Not", "Logic", "", K::Value, "not %1", {flag("A")}, {out("Yes", P::Bool)}},
        {"chance", "Chance", "Logic", "Yes that often, in percent", K::Value, "math.random() * 100 < %1", {number("Percent", 50)}, {out("Yes", P::Bool)}},
        {"choose", "Choose", "Logic", "", K::Value, "pick(%1, %2, %3)", {flag("Condition"), like("If yes"), like("If no")}, {out("Value", P::Like)}, "local function pick(c, a, b) if c then return a end return b end"},

        // Texts and lists
        {"join", "Join texts", "Texts and lists", "", K::Value, "%1 .. %2 .. %3", {text("A"), text("B"), text("C")}, {out("Text", P::Text)}},
        {"digits", "Number as text", "Texts and lists", "", K::Value, "string.format(\"%.\" .. math.clamp(math.floor(%2), 0, 9) .. \"f\", %1)", {number("Number"), number("Decimals")}, {out("Text", P::Text)}},
        {"count", "How many", "Texts and lists", "", K::Value, "#%1", {{"List", P::List}}, {out("Count", P::Number)}},
        {"item", "One of", "Texts and lists", "The first has number 1", K::Value, "%1[math.floor(%2)]", {{"List", P::List}, number("Number", 1)}, {out("Thing", P::Any)}},

        {"note", "Note", "Notes", "Does nothing", K::Remark, "", {setting("Text", "What this is for", P::Note)}, {}},
    };
}

}  // namespace

const std::vector<FlowKind>& flowKinds() {
    static const std::vector<FlowKind> kinds = make();
    return kinds;
}

const FlowKind* flowKind(const std::string& name) {
    static const std::unordered_map<std::string, const FlowKind*> index = [] {
        std::unordered_map<std::string, const FlowKind*> all;
        for (const FlowKind& k : flowKinds()) all.emplace(k.name, &k);
        return all;
    }();
    const auto it = index.find(name);
    return it == index.end() ? nullptr : it->second;
}

const char* flowTypeName(FlowPin::Type type) {
    switch (type) {
        case FlowPin::Flow: return "flow";
        case FlowPin::Number: return "number";
        case FlowPin::Bool: return "yes or no";
        case FlowPin::Text: return "text";
        case FlowPin::Vector: return "vector";
        case FlowPin::Thing: return "thing";
        case FlowPin::List: return "list";
        default: return "anything";
    }
}

}  // namespace orange
