#pragma once

#include <array>
#include <imgui.h>

#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <utility>
#include <string>
#include <vector>

#include "engine/geometry/Sculpt.h"
#include "engine/script/ScriptGraph.h"
#include "engine/runtime/App.h"
#include "engine/runtime/Project.h"
#include "engine/runtime/SceneAudit.h"

namespace orange {

constexpr ImU32 kAccent = IM_COL32(255, 138, 30, 255);
constexpr const char* kAssetPayload = "ORANGE_ASSET";
constexpr const char* kEntityPayload = "ORANGE_ENTITY";

enum class AssetType { Folder, Scene, Prefab, Script, Material, Texture, Model, Blend, Shape, Animation, Terrain, Sound, Recording, Other };
AssetType assetType(const std::filesystem::path& path);
const char* assetIcon(AssetType type);
ImU32 assetColor(AssetType type);

// A shape while it is being modeled: all of it, and what is picked.
struct ShapeState {
    PolyMesh mesh;
    std::vector<std::string> materials;
    PolySelection picked;
    ShapeBones bones;
};

// A modeling tool with its numbers. The last one can still be changed after it was used.
struct ModelStep {
    enum Kind { None, Make, Prism, Extrude, Inset, Bevel, LoopCut, Subdivide, Bridge };
    int kind = None;
    float amount = 0;
    float second = 0;
    int count = 1;
    bool each = false;  // Every face on its own.
    PolyRecipe recipe;
    std::vector<Vec3> outline;
};

// One undo step: the state of every touched entity before and after. Null JSON means "did not exist".
struct Change {
    struct Item {
        std::uint64_t uuid = 0;
        Json before;
        Json after;
        int orderBefore = -1;
        int orderAfter = -1;
    };
    std::string label;
    std::vector<Item> items;
    Json environmentBefore;
    Json environmentAfter;
    // A stroke on a terrain: what changed inside a rectangle. Heights or weights are empty when they stayed.
    std::string terrain;
    TerrainRect rect;
    std::vector<float> heightsBefore;
    std::vector<float> heightsAfter;
    std::vector<std::uint32_t> weightsBefore;
    std::vector<std::uint32_t> weightsAfter;
    // A shape before and after. Without a before it was made here.
    std::string shape;
    std::shared_ptr<const ShapeState> shapeBefore;
    std::shared_ptr<const ShapeState> shapeAfter;
    std::vector<std::pair<int, Vec3>> sculptedFrom, sculptedTo;  // Or only points that moved.
    std::uint64_t step = 0;  // The modeling tool that did it, if its numbers can be changed.
};

// For drawing and picking on top of the picture: a plain finite projection, as the renderer's is reversed and infinite.
Mat4 gizmoProjection(float fov, float aspect);

struct Action {
    std::string menu;  // Path in the menu bar, e.g. "File". Empty: palette only.
    std::string name;
    const char* icon = "";
    ImGuiKeyChord shortcut = 0;
    std::function<void()> run;
    std::function<bool()> enabled;
    std::function<bool()> checked;
    bool separator = false;  // Draw a line above.
    bool repeat = false;
};

struct EditorCamera {
    Vec3 position{9, 6, 12};
    float yaw = 37.0f;
    float pitch = -20.0f;
    float focus = 14.0f;  // Distance to the orbit point.
    float speed = 8.0f;
    Quat rotation() const { return fromEuler(Vec3{pitch, yaw, 0}); }
};

class Editor {
public:
    Editor(App& app, std::string settingsDirectory);

    bool openProject(const std::filesystem::path& directory);
    // An empty template name gives the plain floor, sun and camera scene.
    bool createProject(const std::filesystem::path& directory, const std::string& name, const std::string& templateName = {});
    void openHub();
    std::string lastProject() const;
    bool openScene(const std::string& name);  // Project relative.
    bool saveScene(const std::string& name);
    void newScene();

    void event(const union SDL_Event& event);
    RenderView frame(float dt);
    bool confirmClose();  // False while the "unsaved changes" dialog is up.
    int selfTest();

    void play();
    void stop();
    bool playing() const { return app_.world.playing(); }

    void select(Entity e, bool add = false);
    bool selected(Entity e) const;
    Entity primary() const { return selection_.empty() ? kNoEntity : selection_.back(); }
    void focusPanel(const std::string& name) { focusPanel_ = name; }
    void showPanel(const std::string& name) { panels_[name] = true; focusPanel(name); }
    bool runAction(const std::string& name);
    void perform(const Action& action);
    void frameSelection();

    EditorCamera camera;
    bool gridVisible = true;

private:
    // Editor.cpp
    void applyTheme();
    void buildActions();
    void drawChrome();
    void drawToolbar();
    void drawStatusBar(float height);
    void defaultLayout(ImGuiID dockspace);
    void handleShortcuts();
    void drawDialogs();
    bool saveModel(const std::string& file, std::string& trouble);
    void drawPalette();
    void guarded(std::function<void()> next);  // Runs next once unsaved changes are dealt with.
    void loadSettings();
    void saveSettings();
    void defaultPanels();
    // With the player of this editor, or with that in another folder, which may be for another system.
    bool exportGame(std::string& result, const std::filesystem::path& from = {});
    static std::vector<std::filesystem::path> otherSystems();  // Those that were unpacked into "systems" beside the editor.
    // Starts the saved scene as two games that play with each other. Returns their process ids.
    std::vector<int> playTogether(const std::vector<std::string>& forHost = {}, const std::vector<std::string>& forGuest = {});
    bool renameAsset(const std::string& from, const std::string& to, std::string& message);

    // Undo
    using Snapshot = std::vector<std::pair<std::uint64_t, std::pair<Json, int>>>;
    Snapshot capture(const std::vector<Entity>& entities);
    void record(const std::string& label, const Snapshot& before, const std::vector<Entity>& after);
    void push(Change change);
    void apply(const Change& change, bool forward);
    void undo();
    void redo();
    void beginEdit(const std::string& label);  // Coalesces a drag into a single step.
    void updateEdit();
    void beginEnvironmentEdit();
    int siblingIndex(Entity e);

    // Entity operations
    Entity createPath(const std::string& name, const Path& recipe);
    Entity createFence();
    void addPathPoint();
    Entity pathOf(Entity e);  // The path that this is, or is a point of.
    Entity createEntity(const std::string& name, const std::function<void(Entity)>& setup, bool underSelection = false);
    void deleteSelection();
    void duplicateSelection();
    void copySelection();
    void paste();
    void groupSelection();
    std::vector<Entity> selectionRoots();
    void instantiateAsset(const std::string& path, const Vec3* position, Entity parent = kNoEntity);

    // Prefabs.cpp
    void savePrefab(Entity e);
    void refreshPrefabs();
    void linkInstance(Entity e, const std::string& file);
    bool applyInstance(Entity e);
    void revertInstance(Entity e);
    void unlinkInstance(Entity e);
    const Json* prefabVersion(Entity e);
    void reparent(Entity e, Entity parent, int position);

    // Viewport.cpp
    void drawViewport(float dt);
    // editor/Timeline.cpp
    bool drawTimeline(const ImVec2& origin, const ImVec2& size);  // True when the mouse is over it.
    void seek(std::int64_t tick, bool again = false);
    void updateSeek();
    std::string saveRecording();
    bool openRecording(const std::string& path);
    void navigate(float dt, bool hovered);
    void drawGizmo(const ImVec2& origin, const ImVec2& size);
    void drawIcons(const ImVec2& origin, const ImVec2& size);
    void drawStats(const ImVec2& origin, const ImVec2& size);
    void buildLines();
    Entity pick(const Vec3& origin, const Vec3& direction, float* distance = nullptr, Vec3* normal = nullptr);
    Entity decalAt(const Vec3& point);
    void mouseRay(const ImVec2& origin, const ImVec2& size, Vec3& from, Vec3& direction);
    CameraView editorView() const;

    // Inspector.cpp
    void drawHierarchy();
    void drawHierarchyNode(Entity e);
    void drawInspector();
    void drawEnvironment();
    void drawMaterialEditor();
    bool assetPicker(const char* id, std::string& value, FieldKind kind);

    // TerrainPanel.cpp
    void drawTerrain();
    TerrainAsset* editedTerrain(Entity* entity);
    Entity createTerrain(int cells, float cell, const TerrainRecipe* recipe);
    Entity createScatter(const std::string& what);
    Entity createDecal();  // Trees, Pines, Bushes or Rocks.
    void beginStroke(TerrainAsset& t);
    void endStroke(TerrainAsset& t, const std::string& label);
    void applyTerrain(const Change& change, bool forward);
    void brushAt(TerrainAsset& t, Entity e, const Vec3& world, int mode, float seconds);
    bool sculpt(const Vec3& from, const Vec3& direction, bool hovered, float dt);
    void brushLines();
    void saveTerrains();
    void dropTerrainEdits();

    // Modeling.cpp: points, edges and faces of a shape.
    ShapeAsset* editedShape(Entity* entity = nullptr);
    bool modelActive();  // The viewport picks parts of a shape instead of entities.
    void setModeling(bool on);
    bool changeShape(const std::string& label, const std::function<bool(ShapeState&)>& change, int mirrored = -1);  // Mirrored: along this axis.
    bool runStep(const ModelStep& step, ShapeState& state);
    bool useStep(int kind);      // With the mouse if that is over the viewport, else with the numbers of the last time.
    bool applyStep(const ModelStep& step);
    void adjustStep();           // After changing the numbers in modelStep_.
    bool stepAdjustable() const;
    void endLive(bool keep);
    void showShape(const std::string& name, const ShapeState& state, bool detail);
    ShapeState shapeState(const ShapeAsset& s) const;
    void pushShape(const std::string& label, const std::string& name, std::shared_ptr<const ShapeState> before, std::uint64_t step = 0);
    std::string newShapeName(const std::string& stem);
    Entity createShape(const std::string& name, ModelStep step);
    bool turnIntoShape(Entity e);
    bool polygonsOf(Entity e, ShapeState& out);  // Also of a plain mesh.
    bool combineSelection(Combine how);
    void centerShape();
    void bakeScale();
    void setFaceMaterial(const std::string& material);
    std::string faceMaterial();
    void frameModel();
    bool modelShortcut(const std::string& action);
    bool modelEscape();
    bool modelView(const ImVec2& origin, const ImVec2& size, bool hovered);  // True while it owns the mouse.
    void modelGizmo(const ImVec2& origin, const ImVec2& size);
    void modelOverlay(const ImVec2& origin, const ImVec2& size);
    bool modelPick(const ImVec2& origin, const ImVec2& size, const ImVec2& mouse, PolySelection& out);
    PolySelection modelBox(const ImVec2& origin, const ImVec2& size, const ImVec2& from, const ImVec2& to);
    bool modelSees(const Vec3& local);  // Nothing of the shape is in front of it.
    void modelCache();
    void settleModel();  // Ends whatever the mouse is doing.
    void saveShapes();
    void dropShapeEdits();
    void separateFaces();
    void makeShapeOwn();
    void modelActions();
    void drawModel();    // ModelPanel.cpp

    // Sculpting.cpp
    bool sculptView(const ImVec2& origin, const ImVec2& size, bool hovered);
    bool sculptReady(ShapeAsset& s);
    void endSculptStroke();
    void leaveSculpture();
    void movePoints(const std::string& shape, const std::vector<std::pair<int, Vec3>>& to);
    void sculptOverlay(const ImVec2& origin, const ImVec2& size);
    void drawSculptPanel(const ShapeAsset& s);

    // Rigging.cpp: the bones of a shape, the skin they hold, and poses.
    enum { kPlaceBones = 4, kPaintSkin, kPose };  // For modelTool_.
    void setRigTool(int tool);
    bool addBones(ShapeBones bones);  // To a shape that has none.
    void removeBones();
    bool changeBones(const std::string& label, const std::function<bool(ShapeState&)>& change);
    bool rigView(const ImVec2& origin, const ImVec2& size, bool hovered);
    void rigGizmo(const ShapeAsset& s, const Mat4& world, const std::vector<Mat4>& nodes, const ImVec2& origin, const ImVec2& size);
    void rigOverlay(const ImVec2& origin, const ImVec2& size);
    bool rigShortcut(const std::string& action);
    void rigActions();
    void dragBone(const Mat4& by);  // From where it was when the drag began, in the space of the shape.
    void endRigDrag();
    void paintSkin(ShapeAsset& s, const ImVec2& origin, const ImVec2& size, const Mat4& world, bool hovered);
    void drawRigPanel(ShapeAsset& s);
    void holdPose();  // Shows the pose, or the shape at rest while its parts are edited.
    void keyPose(const std::string& label, const std::vector<int>& bones);
    void drawClips(float dt);
    struct Rigging {
        std::string shape;
        int bone = -1;
        int end = 0;  // 1: its start, 2: its end.
        int hover = -1, hoverEnd = 0;
        bool both = true;  // The other side does the same.
        bool dragging = false, moved = false, gizmo = false;
        ImVec2 from{};
        Vec3 held{};  // What the mouse took, in the space of the shape.
        std::shared_ptr<const ShapeState> base;
        std::shared_ptr<const ShapeState> before;  // To undo to, if that is not the base.
        ShapeBones::Pose pose, basePose, copied;
        int clip = -1;
        float time = 0;
        bool playing = false;
        int chain = 2;
        float keyFrom = -1, keyTo = -1;  // A key that is dragged in the panel.
        int keyBone = -1;                // -1: of all bones.
        // Painting.
        int brush = 0;  // More, less, even.
        float radius = 0.1f, strength = 0.5f;
        bool stroke = false;
        int face = -1;
        Vec3 at{}, normal{};
        std::uint64_t version = 0;
        std::vector<std::vector<int>> beside;
        std::vector<Vec3> normals;
    } rig_;

    // NodePanel.cpp
    struct Wire {
        int node = 0, pin = 0;
        bool output = false;
    };
    void drawNodes();

    // FlowPanel.cpp
    void openFlow(const std::string& path);
    void saveFlow();
    bool flowDirty() const { return !flow_.path.empty() && flow_.last != flow_.saved; }
    void flowEdited();
    bool editFlow(const std::function<bool(ScriptGraph&)>& change);
    void flowStep(std::vector<Json>& from, std::vector<Json>& to);
    int addFlowNode(const std::string& kind, Vec2 at, const std::string& variable = {});
    std::string copyFlow() const;
    bool pasteFlow(const std::string& text, Vec2 by);
    bool flowShortcut(const std::string& action);
    void drawFlow();
    void drawPictureLayout();
    bool saveLayout(const std::string& shape, const std::string& file, int side);
    // The Picture layout panel.
    struct PictureView {
        enum { None, Box, Move, Turn, Scale, Point };
        std::string shape;
        Vec2 center{0.5f, 0.5f};
        float zoom = 0;  // Pixels for the whole picture. 0: not seen yet.
        bool points = false;
        bool strain = false;
        bool snap = false;
        int drag = None;
        int handle = 0;  // Clockwise from the top left.
        bool moved = false;
        Vec2 from{}, low{}, high{};
        std::shared_ptr<const ShapeState> base;
        ImVec2 origin{}, room{};
    } picture_;
    void drawFlowCanvas(const ImVec2& size, int wrong, std::function<bool(ScriptGraph&)>& change);
    void drawFlowDetails(std::function<bool(ScriptGraph&)>& change);
    bool flowValue(Json& value, FlowPin::Type type, FlowPin::Hint hint, const std::string& beside);

    // NodePanel.cpp
    void drawNodeCanvas(const MaterialGraph& graph, const ImVec2& size, std::function<bool(MaterialGraph&)>& change);
    void drawNodeDetails(const MaterialAsset& m, std::function<bool(MaterialGraph&)>& change);
    const std::vector<ImU32>& nodeView(const MaterialGraph& graph, int node);
    bool editNodes(const std::function<bool(MaterialGraph&)>& change);
    int addNode(const std::string& kind, Vec2 at);
    void makeNodes();
    void deleteNodes();
    void duplicateNodes();
    bool nodesShortcut(const std::string& action);
    Json materialState(int id) const;
    void watchMaterial();
    void materialEdited();
    void materialStep(std::vector<Json>& from, std::vector<Json>& to);
    void saveMaterial();

    // AnimationPanel.cpp
    void drawAnimation();
    bool openGraph(const std::string& name);
    std::string createGraph(const std::string& name, const std::string& rig);
    void graphEdited();
    void graphStep(std::vector<Json>& from, std::vector<Json>& to);
    bool saveGraph();
    void graphDelete();
    bool graphShortcut(const std::string& action);
    bool scriptProperties(Script& script);

    // Sequencer.cpp
    // One value that the preview of a sequence changed.
    struct Posed {
        std::uint64_t uuid = 0;
        std::string component;
        std::string field;
        Json original;
        Json applied;
        int track = -1;
    };
    // Shows the scene without the preview while it lives.
    struct Unposed {
        explicit Unposed(Editor& e) : editor(e), was(!e.posed_.empty()) {
            if (was) editor.poseOff();
        }
        ~Unposed() {
            if (was) editor.poseOn();
        }
        Unposed(const Unposed&) = delete;
        Unposed& operator=(const Unposed&) = delete;
        Editor& editor;
        bool was;
    };
    void drawSequencer(float dt);
    Entity sequenceEntity();
    void poseOn();
    void poseOff();
    void updatePose();
    void absorbPose();
    Json savedEntity(Entity e);
    static void setKey(Json& track, float time, const Json& value);
    void addKey(const Json& track, const Json& value);
    void keySelection();
    void trackMenu(Entity owner);
    bool keyFields(Entity owner, Json& track, Json& key);
    std::uint64_t sequence_ = 0;  // The one in the panel.
    bool sequencePreview_ = false;
    bool sequencePlaying_ = false;
    bool sequenceThrough_ = true;
    float sequenceTime_ = 0;
    float sequenceZoom_ = 1;
    float sequenceScroll_ = 0;
    int sequenceTrack_ = -1;
    int sequenceKey_ = -1;
    std::vector<Posed> posed_;
    float posedTime_ = 0;
    Json posedTracks_;

    // Assets.cpp
    void drawAssets();
    void drawFolderTree(const std::filesystem::path& folder);
    void openAsset(const std::filesystem::path& path);
    void drawScriptEditor();
    void openScript(const std::string& path);
    void importFile(const std::filesystem::path& file);
    std::string uniqueName(const std::filesystem::path& folder, const std::string& stem, const std::string& extension);

    // Diagnostics.cpp
    void drawConsole();
    void drawProfiler();
    void drawSound();
    std::array<float, SoundGroup::Count + 1> meters_{};
    void drawRenderGraph();
    void drawRenderSettings();
    void drawInput();
    void saveInput(const Input& input);
    std::string listening_;  // The action that takes the next control.
    Input inputSetup_;       // The actions while a game runs, which may change its own.
    void recordHistory();
    void pollShaders();

    // Hub.cpp
    void drawHub();
    static std::filesystem::path templatesDirectory();
    static std::string samplesDirectory();

    // Optimizer.cpp
    struct Experiment {
        const char* name;
        const char* detail;
        int loss;  // 0: does not change the picture. Higher is more visible.
        std::function<void(RenderSettings&)> apply;
        std::function<bool(const RenderSettings&)> relevant;
        double saving = 0;
        double noise = 0;
    };
    void drawOptimizer();
    void buildExperiments();
    void startMeasuring();
    void updateMeasuring();
    void fitBudget();
    void runAudit();
    void fixFinding(const Finding& finding);

    bool beginPanel(const char* name, ImGuiWindowFlags flags = 0);

    App& app_;
    World& world_;
    Project project_;
    std::string scenePath_;
    std::string settingsDirectory_;
    std::vector<std::string> recent_;

    std::vector<Entity> selection_;
    std::vector<Action> actions_;
    std::map<std::string, bool> panels_;
    std::string focusPanel_;
    bool layoutReset_ = false;
    bool layoutReady_ = false;  // The panels are arranged, so the layout is worth saving.
    int layoutFrames_ = 0;

    std::vector<Change> undo_;
    std::vector<Change> redo_;
    std::size_t savedAt_ = 0;
    bool editing_ = false;
    std::string editLabel_;
    Snapshot editBefore_;
    Snapshot idleSnapshot_;
    std::vector<Entity> idleSelection_;
    Json idleEnvironment_;
    bool environmentEditing_ = false;
    Json playSnapshot_;
    std::set<std::string> exportFor_;  // Other systems that were chosen.
    std::vector<int> games_;  // Processes that Play together has started.
    struct Blend {
        int process = 0;
        std::filesystem::file_time_type reading{};  // How old the file was that is or was converted.
        std::vector<std::function<void()>> waiting;
    };
    std::map<std::string, Blend> blends_;
    void findBlends();
    void pollBlends();
    std::string blendModel(const std::string& name, std::function<void()> then);
    void openBlender(const std::string& name);
    Tape tape_;  // The play session, to go back in it.
    std::int64_t seekTarget_ = -1;
    std::vector<std::uint64_t> seekSelection_;
    bool rerunOnChange_ = true;
    std::vector<std::uint64_t> playSelection_;
    Json clipboard_;
    Json componentClipboard_;
    std::string componentClipboardName_;

    std::function<void()> afterGuard_;
    bool closeConfirmed_ = false;
    enum class Dialog { None, OpenScene, SaveAs, OpenProject, Unsaved, Recover, Export, SaveModel, Rename, Trash, About } dialog_ = Dialog::None;
    bool dialogOpening_ = false;
    std::string dialogText_;
    std::string dialogMessage_;
    bool paletteOpen_ = false;
    bool paletteFocus_ = false;
    std::string paletteText_;
    int paletteIndex_ = 0;

    // Viewport
    int gizmo_ = 0;  // 0 select, 1 move, 2 rotate, 3 scale
    bool localSpace_ = true;
    bool snap_ = false;
    float snapMove_ = 0.5f;
    float snapAngle_ = 15.0f;
    float snapScale_ = 0.1f;
    bool showStats_ = true;
    bool showIcons_ = true;
    bool showColliders_ = false;
    bool showNavigation_ = false;
    NavMap navPreview_;
    LineList navLines_;
    std::uint64_t navSeen_ = 0;    // What navLines_ shows.
    std::uint64_t navChange_ = 0;
    std::uint64_t navBuilt_ = 0;
    float navWait_ = 0;
    std::uint64_t edits_ = 0;  // Counts every change of the scene.

    // Unsaved work, kept in case of a crash. See Recovery.cpp.
    struct Keeper {
        std::mutex mutex;
        std::uint64_t turn = 0;
    };
    std::string recoveryBase() const;
    void keepWork(const Json* scene = nullptr);  // Every frame, or right now with the scene to keep.
    void forgetWork();
    void findWork();
    bool restoreWork();
    std::string keptTitle() const;
    std::shared_ptr<Keeper> keeper_ = std::make_shared<Keeper>();
    std::unique_ptr<Json> kept_;  // Found when the project was opened, until somebody decides about it.
    std::pair<std::uint64_t, std::size_t> keptState_{};
    bool hasKept_ = false;
    double keepEvery_ = 60;
    double nextKeep_ = 0;
    void drawNavigation();
    bool flying_ = false;
    Vec2 flyDelta_{};
    float flyWheel_ = 0;
    Vec3 flyVelocity_{};
    bool gameFocused_ = false;
    bool ejected_ = false;
    bool gizmoUsed_ = false;
    ImVec2 viewportSize_{1280, 720};
    ImVec2 viewportOrigin_{};
    LineList lines_;
    float hudTimer_ = 0;

    // Hierarchy and assets
    std::string hierarchyFilter_;
    Entity renaming_ = kNoEntity;
    bool renameFocus_ = false;
    std::string renameText_;
    Entity scrollTo_ = kNoEntity;
    Entity rangeAnchor_ = kNoEntity;
    std::vector<Entity> visibleRows_;
    std::vector<std::function<void()>> deferred_;  // Scene edits requested while iterating the tree.
    std::filesystem::path folder_;
    std::string assetFilter_;
    float assetSize_ = 78;
    std::string selectedAsset_;
    std::string materialName_;
    bool materialDirty_ = false;
    std::string materialWatched_;  // Whose steps these are.
    Json materialLast_;
    std::vector<Json> materialUndo_, materialRedo_;
    unsigned materialEditing_ = 0;  // The widget that is changing it.
    bool materialFocused_ = false;
    struct FlowEdit {
        std::string path;
        ScriptGraph graph;
        FlowCode code;
        Json saved, last;
        std::vector<Json> undo, redo;
        ImGuiID editing = 0;
        std::vector<int> picked;
        bool focused = false, fit = true, lua = false;
        bool drag = false, moved = false, box = false;
        ImVec2 origin{}, pan{}, boxStart{}, addAt{};
        float zoom = 1;
        Wire wire;  // Being pulled.
        Wire turn;  // A number being dragged.
        std::string search;
    };
    FlowEdit flow_;
    bool nodesFocused_ = false;
    std::vector<int> nodesPicked_;
    std::map<int, std::vector<ImU32>> nodeViews_;
    std::map<std::string, std::pair<std::shared_ptr<const MaterialProgram>, GraphSurface>> nodeAverages_;  // For the balls in Assets.
    int nodeViewsLoading_ = 0;
    bool nodesPictures_ = true;
    bool nodesFit_ = true;
    bool nodesDrag_ = false, nodesMoved_ = false, nodesBox_ = false;
    ImVec2 nodesOrigin_{}, nodesPan_{}, nodesBoxStart_{}, nodesAddAt_{};
    float nodesZoom_ = 1;
    Wire nodesWire_;  // Being pulled.
    Wire nodesTurn_;  // A number being dragged.
    std::string nodesSearch_;

    bool sculpting_ = true;
    TerrainBrush brush_;
    bool brushShown_ = false;
    Vec3 brushPoint_;
    std::vector<float> strokeHeights_;  // From before the stroke. Empty when there is none.
    std::vector<std::uint32_t> strokeWeights_;
    TerrainRect strokeRect_;
    float strokeTarget_ = 0;
    std::uint32_t strokeSeed_ = 1;
    std::set<std::string> dirtyTerrains_;
    TerrainRecipe recipe_;

    bool modeling_ = false;
    PolySelection picked_;
    PolySelection modelHover_;
    ModelStep modelStep_;
    std::uint64_t stepId_ = 0;
    ModelStep stepDefaults_[ModelStep::Bridge + 1];
    bool modelLive_ = false;      // The mouse sets the amount of modelStep_.
    std::string liveShape_;
    std::shared_ptr<const ShapeState> liveBase_;
    ImVec2 liveFrom_{};
    bool modelDrag_ = false;      // The gizmo moves what is picked.
    Mat4 dragStart_{}, dragNow_{};
    std::shared_ptr<const ShapeState> fieldBase_;  // A number in the panel is being dragged.
    std::string fieldLabel_, fieldShape_;
    std::string coarse_;          // This shape still needs its detail levels.
    bool boxing_ = false;
    ImVec2 boxFrom_{};
    bool boxTwice_ = false;
    bool modelXray_ = false;
    float unwrapAngle_ = 60;
    Sculptor sculptor_;
    SculptBrush sculptBrush_;
    std::string sculptShape_;     // What the sculptor knows, and shows without detail levels.
    std::uint64_t sculptRevision_ = 0;
    bool sculptRefine_ = false;   // The brush makes faces finer.
    bool sculptStroke_ = false;
    std::set<int> sculptFaces_;   // To be made finer.
    int sculptFace_ = -1;         // Under the mouse.
    Vec3 sculptAt_{}, sculptNormal_{}, sculptFrom_{};  // In the space of the object.
    ImVec2 sculptMouse_{};
    int modelTool_ = 0;           // 1: cut along a line, 2: draw a footprint, 3: sculpt.
    std::vector<Vec3> modelLine_;
    PolyRecipe shapeRecipe_;
    float drawHeight_ = 3;
    std::set<std::string> dirtyShapes_;
    std::string modelHint_;
    double modelHintUntil_ = 0;
    struct {
        std::string name;
        std::uint64_t version = 0;
        std::vector<std::pair<PolyEdge, std::vector<int>>> edges;
        std::vector<std::vector<int>> triangles;
        std::vector<Vec3> normals;
    } modelParts_;
    float terrainSteep_ = 34;
    float terrainSnow_ = 0.72f;
    int newCells_ = 512;
    float newCell_ = 1;
    std::unordered_map<std::string, bool> panelVisible_;

    // The graph being edited is a copy. Every change goes to the assets at once, and to the file on save.
    std::string graphName_;
    AnimGraph graph_;
    std::uint64_t graphSeen_ = 0;
    Json graphLast_;
    Json graphSaved_;
    std::vector<Json> graphUndo_;
    std::vector<Json> graphRedo_;
    std::vector<std::string> graphProblems_;
    unsigned graphEditing_ = 0;
    int graphLayer_ = 0;
    int graphState_ = -1;
    int graphTransition_ = -1;
    int graphLink_ = -2;  // State a new transition starts at, -1 for any.
    bool graphDrag_ = false;
    bool graphFocused_ = false;
    Vec2 graphPan_{200, -40};
    std::string scriptPath_;
    std::string scriptText_;
    std::string scriptSaved_;
    std::map<std::string, std::pair<std::filesystem::file_time_type, Json>> scriptDefaults_;
    std::string componentFilter_;

    // Hub
    struct Template {
        std::string id;
        std::string name;
        std::string about;
    };
    bool hub_ = false;
    std::vector<Template> templates_;
    int hubTemplate_ = 0;
    std::string hubName_;
    std::string hubFolder_;
    std::string hubOpen_;
    std::string hubMessage_;

    // Optimizer
    std::vector<Experiment> experiments_;
    RenderSettings experimentBase_;
    bool experimentVsync_ = false;
    int experimentStep_ = -1;
    int experimentFrame_ = 0;
    std::vector<double> experimentSamples_;
    std::vector<double> experimentMedians_;
    double measuredBase_ = 0;
    std::string fitMessage_;
    SceneAudit audit_;
    bool audited_ = false;

    // Diagnostics
    std::string consoleInput_;
    std::vector<std::string> consoleHistory_;
    int consoleIndex_ = -1;
    bool logLevels_[3] = {true, true, true};
    std::deque<float> gpuHistory_;
    std::deque<float> frameHistory_;
    float pollTimer_ = 0;
    std::map<std::string, std::filesystem::file_time_type> shaderTimes_;
};

}  // namespace orange
