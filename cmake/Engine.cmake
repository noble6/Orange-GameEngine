find_package(SDL2 REQUIRED)
find_package(Threads REQUIRED)
if(WIN32)
    # Our includes start with SDL2/, and our main is main.
    get_target_property(ORANGE_SDL_INCLUDES SDL2::SDL2 INTERFACE_INCLUDE_DIRECTORIES)
    set(ORANGE_SDL_PARENTS ${ORANGE_SDL_INCLUDES})
    list(TRANSFORM ORANGE_SDL_PARENTS APPEND "/..")
endif()
if(NOT ORANGE_VULKAN_LOADER)
    message(FATAL_ERROR "The Vulkan loader was not found. Install it, or configure with -DORANGE_BUILD_ENGINE=OFF")
endif()
find_program(ORANGE_GLSLC glslc)
if(NOT ORANGE_GLSLC)
    message(FATAL_ERROR "glslc was not found (Arch: shaderc, Debian/Ubuntu: glslc). It compiles the shaders.")
endif()

# ---- Third party code, built without our warning flags --------------------------------------------
file(GLOB ORANGE_LUA_SOURCES ${lua_SOURCE_DIR}/l*.c)
list(REMOVE_ITEM ORANGE_LUA_SOURCES ${lua_SOURCE_DIR}/lua.c ${lua_SOURCE_DIR}/luac.c ${lua_SOURCE_DIR}/ltests.c)
# A fixed seed for hashes of strings. By default it comes from the clock and from addresses, and then pairs() walks a
# table in another order in every run.
set_source_files_properties(${lua_SOURCE_DIR}/lstate.c PROPERTIES COMPILE_OPTIONS "-Dluai_makeseed(L)=1330795077u")
# As C++, so that script errors are exceptions and run destructors on the way out.
set_source_files_properties(${ORANGE_LUA_SOURCES} PROPERTIES LANGUAGE CXX)
# Endless loops in scripts are stopped after a number of steps, the same number on every machine. The hook that Lua has
# for this makes it stop after every single instruction to count. Here it only counts where a loop or a call passes, and
# switches that hook on when the budget is used up, see scriptBudgetOver in ScriptEngine.cpp.
file(READ ${lua_SOURCE_DIR}/lvm.c ORANGE_LVM)
string(REPLACE "#define updatetrap(ci)  (trap = ci->u.l.trap)" "extern void scriptBudgetOver (lua_State *L);
#define countstep(L)  ((void)(l_unlikely(--(L)->hookcount == 0) && (scriptBudgetOver(L), 0)))
#define updatetrap(ci)  (countstep(L), trap = ci->u.l.trap)" ORANGE_LVM_COUNTING "${ORANGE_LVM}")
string(REPLACE " startfunc:\n  trap = L->hookmask;" " startfunc:\n  countstep(L);\n  trap = L->hookmask;" ORANGE_LVM_PATCHED "${ORANGE_LVM_COUNTING}")
if(ORANGE_LVM_COUNTING STREQUAL ORANGE_LVM OR ORANGE_LVM_PATCHED STREQUAL ORANGE_LVM_COUNTING)
    message(FATAL_ERROR "lvm.c is not the one from Lua 5.4.7")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/lua/lvm.c CONTENT "${ORANGE_LVM_PATCHED}" @ONLY)
list(REMOVE_ITEM ORANGE_LUA_SOURCES ${lua_SOURCE_DIR}/lvm.c)
list(APPEND ORANGE_LUA_SOURCES ${CMAKE_BINARY_DIR}/lua/lvm.c)
set_source_files_properties(${CMAKE_BINARY_DIR}/lua/lvm.c PROPERTIES LANGUAGE CXX)
# With math functions that give the same result on every computer, see Calc.h.
foreach(source ${ORANGE_LUA_SOURCES})
    set_property(SOURCE ${source} APPEND PROPERTY COMPILE_OPTIONS -include ${PROJECT_SOURCE_DIR}/engine/script/LuaMath.h)
endforeach()
file(GLOB ORANGE_MESHOPT_SOURCES ${meshoptimizer_SOURCE_DIR}/src/*.cpp)

add_library(orange_thirdparty STATIC
    ${ORANGE_LUA_SOURCES}
    ${ORANGE_MESHOPT_SOURCES}
    ${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp ${bc7enc_rdo_SOURCE_DIR}/bc7decomp.cpp ${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
    ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp
    ${monocypher_SOURCE_DIR}/src/monocypher.c
    ${PROJECT_SOURCE_DIR}/cmake/single_headers.cpp)
target_include_directories(orange_thirdparty SYSTEM PUBLIC
    ${lua_SOURCE_DIR} ${meshoptimizer_SOURCE_DIR}/src ${imgui_SOURCE_DIR} ${imguizmo_SOURCE_DIR}/src
    ${monocypher_SOURCE_DIR}/src ${cgltf_SOURCE_DIR} ${stb_SOURCE_DIR} ${bc7enc_rdo_SOURCE_DIR})
set_source_files_properties(${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp ${bc7enc_rdo_SOURCE_DIR}/bc7decomp.cpp ${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp PROPERTIES COMPILE_OPTIONS "-w;-fno-strict-aliasing;-include;cstdint")
target_link_libraries(orange_thirdparty PUBLIC orange_vulkan SDL2::SDL2 nlohmann_json::nlohmann_json Threads::Threads)
target_compile_options(orange_thirdparty PRIVATE -w)
# Lua's half of Calc.h comes with the engine, which is linked after this. So it needs it here.
target_sources(orange_thirdparty PRIVATE engine/core/Calc.cpp)
target_include_directories(orange_thirdparty PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(orange_thirdparty PUBLIC SDL_MAIN_HANDLED)
if(WIN32)
    target_include_directories(orange_thirdparty SYSTEM PUBLIC ${ORANGE_SDL_PARENTS})
endif()

# Only the half of Draco that reads, which is what compressed glTF files need.
file(GLOB_RECURSE ORANGE_DRACO_SOURCES ${draco_SOURCE_DIR}/src/draco/attributes/*.cc ${draco_SOURCE_DIR}/src/draco/compression/*.cc
    ${draco_SOURCE_DIR}/src/draco/core/*.cc ${draco_SOURCE_DIR}/src/draco/mesh/*.cc ${draco_SOURCE_DIR}/src/draco/metadata/*.cc
    ${draco_SOURCE_DIR}/src/draco/point_cloud/*.cc)
list(FILTER ORANGE_DRACO_SOURCES EXCLUDE REGEX "(_test|_test_.*|encode|encoder|encoding|encoder_.*|expert_encode|.*_encoder.*|.*_encoding.*|test_.*)\\.cc$")
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/draco/draco/draco_features.h CONTENT "#pragma once
#define DRACO_MESH_COMPRESSION_SUPPORTED
#define DRACO_NORMAL_ENCODING_SUPPORTED
#define DRACO_STANDARD_EDGEBREAKER_SUPPORTED
#define DRACO_PREDICTIVE_EDGEBREAKER_SUPPORTED
")
add_library(orange_draco STATIC ${ORANGE_DRACO_SOURCES})
target_include_directories(orange_draco SYSTEM PUBLIC ${draco_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/draco)
target_compile_options(orange_draco PRIVATE -w)

# ---- Engine ----------------------------------------------------------------------------------------
add_library(orange_engine STATIC
    engine/core/JsonPacker.cpp
    engine/core/Log.cpp
    engine/core/Files.cpp
    engine/core/Jobs.cpp
    engine/core/Programs.cpp
    engine/scene/Scene.cpp
    engine/scene/Prefab.cpp
    engine/assets/AssetLibrary.cpp
    engine/assets/Foliage.cpp
    engine/assets/GltfCompression.cpp
    engine/assets/GltfWriter.cpp
    engine/assets/ImportCache.cpp
    engine/assets/MaterialGraph.cpp
    engine/assets/TextureCodec.cpp
    engine/assets/Primitives.cpp
    engine/anim/Animation.cpp
    engine/anim/Ragdoll.cpp
    engine/anim/Limbs.cpp
    engine/anim/Sequence.cpp
    engine/anim/ShapeBones.cpp
    engine/anim/AnimGraph.cpp
    engine/nav/NavMap.cpp
    engine/nav/NavSystem.cpp
    engine/terrain/Terrain.cpp
    engine/geometry/PolyMesh.cpp
    engine/geometry/PolyUnwrap.cpp
    engine/geometry/Sculpt.cpp
    engine/geometry/PolyCombine.cpp
    engine/geometry/PolyShapes.cpp
    engine/geometry/ShapeParts.cpp
    engine/scene/PathCurve.cpp
    engine/terrain/PathSystem.cpp
    engine/terrain/ScatterSystem.cpp
    engine/water/Water.cpp
    engine/terrain/TerrainSystem.cpp
    engine/physics/HeightField.cpp
    engine/physics/CollisionMesh.cpp
    engine/physics/Joints.cpp
    engine/physics/MeshContacts.cpp
    engine/physics/PhysicsWorld.cpp
    engine/physics/BodyTree.cpp
    engine/audio/AudioEngine.cpp
    engine/audio/Acoustics.cpp
    engine/audio/Reverb.cpp
    engine/audio/Vorbis.cpp
    engine/fx/ParticleSystem.cpp
    engine/script/ScriptEngine.cpp engine/script/FlowKinds.cpp engine/script/ScriptGraph.cpp engine/script/ScriptMemory.cpp
    engine/graphics/RenderGraph.cpp
    engine/render/VulkanContext.cpp
    engine/render/GraphLinker.cpp
    engine/render/SceneRenderer.cpp
    engine/render/TextureStreaming.cpp
    engine/runtime/Input.cpp
    engine/runtime/Tape.cpp
    engine/runtime/World.cpp engine/runtime/WorldState.cpp
    engine/runtime/Zones.cpp
    engine/net/Finder.cpp
    engine/net/Meeting.cpp
    engine/net/Relay.cpp
    engine/net/Secret.cpp
    engine/net/Session.cpp
    engine/net/Sockets.cpp
    engine/runtime/Project.cpp
    engine/runtime/SaveData.cpp
    engine/runtime/SceneAudit.cpp
    engine/runtime/App.cpp)
target_include_directories(orange_engine PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(orange_engine PUBLIC orange_thirdparty PRIVATE orange_draco)
if(WIN32)
    target_link_libraries(orange_engine PUBLIC ws2_32 iphlpapi bcrypt)
endif()
target_compile_definitions(orange_engine PUBLIC
    ORANGE_DEFAULT_PROJECT="${PROJECT_SOURCE_DIR}/projects/samples"
    ORANGE_TEMPLATES="${PROJECT_SOURCE_DIR}/projects/templates"
    ORANGE_SHADER_SOURCE="${PROJECT_SOURCE_DIR}/shaders"
    ORANGE_GLSLC="${ORANGE_GLSLC}")
target_compile_options(orange_engine PRIVATE -Wall -Wextra -Wshadow -Wnon-virtual-dtor -Wno-missing-field-initializers)
if(TPS_ENGINE_WARNINGS_AS_ERRORS)
    target_compile_options(orange_engine PRIVATE -Werror)
endif()

# What Windows has to know about a program: that it speaks UTF-8, and wants no black window when somebody clicks on it.
function(orange_program target)
    if(WIN32)
        target_sources(${target} PRIVATE ${PROJECT_SOURCE_DIR}/resources/windows/orange.rc)
        target_link_options(${target} PRIVATE -static)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:${target}>)
    endif()
endfunction()

# ---- Shaders ---------------------------------------------------------------------------------------
set(ORANGE_SHADER_DIR ${PROJECT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${ORANGE_SHADER_DIR})
# output name | source | defines. shaders/variants.txt is shared with hot reload in the editor.
file(STRINGS ${PROJECT_SOURCE_DIR}/shaders/variants.txt ORANGE_SHADER_VARIANTS REGEX "^[a-z]")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/shaders/variants.txt)
set(ORANGE_SPIRV)
file(GLOB ORANGE_SHADER_INCLUDES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/shaders/*.glsl)
foreach(line ${ORANGE_SHADER_VARIANTS})
    separate_arguments(parts UNIX_COMMAND "${line}")
    list(GET parts 0 output)
    list(GET parts 1 source)
    list(REMOVE_AT parts 0 1)
    add_custom_command(OUTPUT ${ORANGE_SHADER_DIR}/${output}.spv
        COMMAND ${ORANGE_GLSLC} --target-env=vulkan1.3 -O ${parts} ${PROJECT_SOURCE_DIR}/shaders/${source} -o ${ORANGE_SHADER_DIR}/${output}.spv
        DEPENDS shaders/${source} ${ORANGE_SHADER_INCLUDES}
        COMMENT "Shader ${output}")
    list(APPEND ORANGE_SPIRV ${ORANGE_SHADER_DIR}/${output}.spv)
endforeach()
file(GLOB ORANGE_FONTS ${PROJECT_SOURCE_DIR}/resources/fonts/*)
add_custom_target(orange_resources ALL DEPENDS ${ORANGE_SPIRV}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${PROJECT_BINARY_DIR}/resources/fonts
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ORANGE_FONTS} ${PROJECT_BINARY_DIR}/resources/fonts
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/resources/icon ${PROJECT_BINARY_DIR}/resources/icon
    COMMAND ${CMAKE_COMMAND} -DSOURCE=${PROJECT_SOURCE_DIR} -DVERSION=${PROJECT_VERSION} -DOUTPUT=${PROJECT_BINARY_DIR}/resources/version.txt -P ${PROJECT_SOURCE_DIR}/cmake/version.cmake)

# ---- Programs --------------------------------------------------------------------------------------
add_executable(orange_player player/main.cpp)
target_link_libraries(orange_player PRIVATE orange_engine)
orange_program(orange_player)
add_dependencies(orange_player orange_resources)

if(EXISTS ${PROJECT_SOURCE_DIR}/editor/main.cpp)
    file(GLOB ORANGE_EDITOR_SOURCES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/editor/*.cpp)
    add_executable(orange_editor ${ORANGE_EDITOR_SOURCES})
    target_link_libraries(orange_editor PRIVATE orange_engine)
    orange_program(orange_editor)
    target_compile_options(orange_editor PRIVATE -Wall -Wextra -Wshadow -Wno-missing-field-initializers)
    add_dependencies(orange_editor orange_resources orange_player)
endif()

if(ORANGE_BUILD_TESTS AND EXISTS ${PROJECT_SOURCE_DIR}/tests/tests.cpp)
    enable_testing()
    include(cmake/Tests.cmake)
endif()

# ---- Package ---------------------------------------------------------------------------------------
# One folder that runs from anywhere: cmake --install build --prefix <folder>, or cpack for an archive.
install(TARGETS orange_player RUNTIME DESTINATION .)
if(TARGET orange_editor)
    install(TARGETS orange_editor RUNTIME DESTINATION .)
endif()
if(WIN32)
    install(FILES $<TARGET_FILE:SDL2::SDL2> DESTINATION .)
    set(CPACK_GENERATOR ZIP)
else()
    set(CPACK_GENERATOR TGZ)
endif()
install(FILES ${ORANGE_SPIRV} DESTINATION shaders)
install(DIRECTORY resources/fonts resources/icon DESTINATION resources)
install(FILES ${PROJECT_BINARY_DIR}/resources/version.txt DESTINATION resources)
install(DIRECTORY projects/templates/ DESTINATION templates)
install(DIRECTORY projects/samples/ DESTINATION samples PATTERN build EXCLUDE PATTERN .trash EXCLUDE)
install(FILES LICENSE README.md DESTINATION .)
set(CPACK_PACKAGE_NAME orange-engine)
set(CPACK_PACKAGE_FILE_NAME orange-engine-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR})
set(CPACK_STRIP_FILES ON)
include(CPack)
