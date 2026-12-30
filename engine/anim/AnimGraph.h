#pragma once

#include <string>
#include <vector>

#include "engine/scene/Reflect.h"

namespace orange {

// Decides which clips an Animator plays. A layer is always in one state; transitions with conditions on named
// parameters move it to another. A state plays one clip, or mixes several along a parameter with their steps
// kept in time. Layers above the first move only the bones below a given one, such as an arm that waves.
//
// Lives in an .anim file. Scripts set parameters with e:animate(name, value).
struct AnimGraph {
    struct Parameter {
        std::string name;
        float value = 0;
        bool trigger = false;  // Goes back to zero once a transition used it.
    };
    struct Motion {
        std::string clip;
        float at = 0;  // Where on the blend parameter this clip is played alone.
    };
    struct Event {
        std::string name;
        float phase = 0;  // 0 to 1 through the state.
    };
    struct State {
        std::string name;
        std::vector<Motion> motions;  // None: the layer has no effect. Sorted by at.
        std::string blend;            // Parameter to mix the motions by.
        float speed = 1;
        std::string speedParameter;   // Multiplies the speed.
        bool loop = true;
        std::vector<Event> events;
        float x = 0;  // In the editor.
        float y = 0;
        int blendIndex = -1;  // Resolved by link().
        int speedIndex = -1;
    };
    struct Condition {
        enum Op { On, Off, Above, Below };
        static constexpr const char* kOps[] = {"on", "off", ">", "<"};
        std::string parameter;
        int op = On;
        float value = 0;
        int index = -1;
    };
    struct Transition {
        std::string from;  // Empty: from any state.
        std::string to;
        std::vector<Condition> conditions;
        float fade = 0.2f;
        float after = -1;   // Not before this phase of the state, 1 waits for its end. Negative: any time.
        bool sync = false;  // Continue at the same phase, for example from walking to limping.
        int fromIndex = -1;
        int toIndex = -1;
    };
    struct Layer {
        std::string name = "Base";
        std::string bone;  // Empty: the whole body.
        float weight = 1;
        std::string start;
        std::vector<State> states;
        std::vector<Transition> transitions;
        int startIndex = 0;
        int find(const std::string& state) const;
    };
    std::string rig;  // Offers clips and bones in the editor. Any rig with the same names can play it.
    std::vector<Parameter> parameters;
    std::vector<Layer> layers;
    std::uint64_t version = 0;

    int findParameter(const std::string& parameter) const;
    void read(const Json& json);
    Json write() const;
    // Resolves names. Returns what does not fit together, one line each.
    std::vector<std::string> link();
};

}  // namespace orange
