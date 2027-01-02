cmake_minimum_required(VERSION 3.18)

project(orange_engine VERSION 3.0.0 LANGUAGES C CXX)
if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT MSVC)
    # Never one rounding where the source says two: the result would depend on the processor the program is built for.
    add_compile_options(-ffp-contract=off)
endif()

option(ORANGE_BUILD_ENGINE "Build the engine, editor and player (needs SDL2, Vulkan and glslc)" ON)
option(ORANGE_BUILD_LEGACY "Build the original terminal prototype and 2D demo" ON)
option(ORANGE_BUILD_TOOLS "Build the texture compressor" ON)
option(ORANGE_BUILD_TESTS "Build the test suite" ON)

# Third party sources are pinned release archives, checked by hash. Only the files listed in
# cmake/ThirdParty.cmake are compiled; none of their own build scripts run.
include(cmake/ThirdParty.cmake)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TPS_ENGINE_ENABLE_IPO "Enable interprocedural optimization (LTO)" ON)
option(TPS_ENGINE_ENABLE_NATIVE_ARCH "Enable -march=native for local builds" OFF)
option(TPS_ENGINE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(TPS_ENGINE_REQUIRE_VULKAN_DEFAULT OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(TPS_ENGINE_REQUIRE_VULKAN_DEFAULT ON)
endif()
if(ORANGE_VULKAN_LOADER)
    set(Vulkan_FOUND TRUE)
endif()
option(TPS_ENGINE_REQUIRE_VULKAN "Require Vulkan SDK and fail configure if missing" ${TPS_ENGINE_REQUIRE_VULKAN_DEFAULT})

# The terminal prototype this project started as. Kept working as a renderer free reference.
set(TPS_ENGINE_SOURCES
    main.cpp
    engine/core/Engine.cpp
    engine/core/Calc.cpp
    engine/core/Profiler.cpp
    engine/graphics/Renderer.cpp
    engine/graphics/RenderGraph.cpp
    engine/graphics/AssetManager.cpp
    engine/graphics/TextureLoader.cpp
    engine/graphics/MeshLoader.cpp
    engine/graphics/ThirdPersonCamera.cpp
    engine/rhi/IRhiDevice.cpp
    engine/input/InputManager.cpp
    engine/physics/Physics.cpp
    game/Game.cpp
    game/player/Player.cpp
    game/enemies/Enemy.cpp
)

if(ORANGE_BUILD_LEGACY)
add_executable(third_person_shooter ${TPS_ENGINE_SOURCES})

target_include_directories(third_person_shooter PRIVATE 
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${stb_SOURCE_DIR}
)

target_link_libraries(third_person_shooter PRIVATE nlohmann_json::nlohmann_json)

set(TPS_DEMO_SOURCES
    demo/PlayableDemo.cpp
)

find_package(SDL2 QUIET)

if(Vulkan_FOUND)
    target_link_libraries(third_person_shooter PRIVATE orange_vulkan)
    target_compile_definitions(third_person_shooter PRIVATE TPS_HAS_VULKAN=1)
else()
    if(TPS_ENGINE_REQUIRE_VULKAN)
        message(FATAL_ERROR "Vulkan loader not found. Install it (Arch: vulkan-icd-loader, Debian/Ubuntu: libvulkan-dev) or configure with -DTPS_ENGINE_REQUIRE_VULKAN=OFF")
    endif()
    message(STATUS "Vulkan SDK not found: vulkan backend will use stub mode")
endif()

if(SDL2_FOUND)
    target_link_libraries(third_person_shooter PRIVATE SDL2::SDL2)
    target_compile_definitions(third_person_shooter PRIVATE TPS_HAS_SDL2=1)
else()
    message(STATUS "SDL2 not found: engine will run in headless/terminal mode only")
endif()

if(MSVC)
    target_compile_options(third_person_shooter PRIVATE /W4 /permissive-)
    if(TPS_ENGINE_WARNINGS_AS_ERRORS)
        target_compile_options(third_person_shooter PRIVATE /WX)
    endif()
else()
    target_compile_options(third_person_shooter PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
        -Wnon-virtual-dtor
    )

    if(TPS_ENGINE_WARNINGS_AS_ERRORS)
        target_compile_options(third_person_shooter PRIVATE -Werror)
    endif()

    target_compile_options(third_person_shooter PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>
    )

    if(TPS_ENGINE_ENABLE_NATIVE_ARCH)
        target_compile_options(third_person_shooter PRIVATE $<$<CONFIG:Release>:-march=native>)
    endif()
endif()

if(TPS_ENGINE_ENABLE_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error)
    if(ipo_supported)
        set_property(TARGET third_person_shooter PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "IPO/LTO not supported: ${ipo_error}")
    endif()
endif()

find_package(SDL2 QUIET)
if(SDL2_FOUND)
    add_executable(tps_playable_demo ${TPS_DEMO_SOURCES})
    target_link_libraries(tps_playable_demo PRIVATE SDL2::SDL2)
    target_include_directories(tps_playable_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

    if(MSVC)
        target_compile_options(tps_playable_demo PRIVATE /W4 /permissive-)
        if(TPS_ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(tps_playable_demo PRIVATE /WX)
        endif()
    else()
        target_compile_options(tps_playable_demo PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wshadow
            -Wnon-virtual-dtor
        )

        if(TPS_ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(tps_playable_demo PRIVATE -Werror)
        endif()
    endif()
else()
    message(STATUS "SDL2 not found: playable demo target will be skipped")
endif()
endif() # ORANGE_BUILD_LEGACY

if(ORANGE_BUILD_ENGINE)
    include(cmake/Engine.cmake)
endif()

if(ORANGE_BUILD_TOOLS)
    find_package(Threads REQUIRED)
    add_executable(orange_texcomp tools/orange_texcomp.cpp engine/assets/TextureCodec.cpp engine/core/Jobs.cpp ${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp ${bc7enc_rdo_SOURCE_DIR}/bc7decomp.cpp ${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp)
    target_link_libraries(orange_texcomp PRIVATE Threads::Threads)
    install(TARGETS orange_texcomp RUNTIME DESTINATION .)
    # For a server: needs nothing but this.
    add_executable(orange_relay tools/orange_relay.cpp engine/net/Relay.cpp engine/net/Sockets.cpp)
    target_include_directories(orange_relay PRIVATE ${PROJECT_SOURCE_DIR})
    if(WIN32)
        target_link_libraries(orange_relay PRIVATE ws2_32 iphlpapi bcrypt)
        target_link_options(orange_relay PRIVATE -static)
        target_link_options(orange_texcomp PRIVATE -static)
    endif()
    install(TARGETS orange_relay RUNTIME DESTINATION .)
    target_include_directories(orange_texcomp SYSTEM PRIVATE ${stb_SOURCE_DIR} ${bc7enc_rdo_SOURCE_DIR})
    target_include_directories(orange_texcomp PRIVATE ${PROJECT_SOURCE_DIR})
    set_source_files_properties(${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp ${bc7enc_rdo_SOURCE_DIR}/bc7decomp.cpp ${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp PROPERTIES COMPILE_OPTIONS "-w;-fno-strict-aliasing;-include;cstdint")
endif()
