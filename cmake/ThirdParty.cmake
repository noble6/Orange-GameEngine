include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# SOURCE_SUBDIR points at a folder that does not exist, so CMake downloads without add_subdirectory().
function(orange_fetch name url hash)
    FetchContent_Declare(${name} URL ${url} URL_HASH SHA256=${hash} SOURCE_SUBDIR orange-none)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR ${${name}_SOURCE_DIR} PARENT_SCOPE)
endfunction()

orange_fetch(nlohmann_json https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
orange_fetch(stb https://github.com/nothings/stb/archive/31c1ad37456438565541f4919958214b6e762fb4.tar.gz
    e4e3bba9c572a4a4148373a914d88ea0f0d11de8cc2c66739926e7eca0223319)
orange_fetch(vulkan_headers https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.350.1.tar.gz
    6d1bb65e49520344cc0a48af3dc02e993781efff14c7ebdcb8ae9fa23ddf7e83)

add_library(nlohmann_json INTERFACE)
add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
target_include_directories(nlohmann_json SYSTEM INTERFACE ${nlohmann_json_SOURCE_DIR}/include)

# Headers are pinned, only the loader comes from the system.
find_library(ORANGE_VULKAN_LOADER NAMES vulkan vulkan-1 libvulkan.so.1)
if(NOT ORANGE_VULKAN_LOADER AND MINGW AND vulkan_headers_SOURCE_DIR)
    # vulkan-1.dll comes with the graphics driver. To link with it, the names of what is in it are enough.
    file(READ ${vulkan_headers_SOURCE_DIR}/include/vulkan/vulkan_core.h ORANGE_VULKAN_TEXT)
    string(REGEX MATCHALL "VKAPI_CALL vk[A-Za-z0-9]+\\(" ORANGE_VULKAN_NAMES "${ORANGE_VULKAN_TEXT}")
    list(TRANSFORM ORANGE_VULKAN_NAMES REPLACE "VKAPI_CALL (vk[A-Za-z0-9]+)\\(" "\\1")
    list(REMOVE_DUPLICATES ORANGE_VULKAN_NAMES)
    list(JOIN ORANGE_VULKAN_NAMES "\n" ORANGE_VULKAN_NAMES)
    file(WRITE ${CMAKE_BINARY_DIR}/vulkan-1.def "LIBRARY vulkan-1.dll\nEXPORTS\n${ORANGE_VULKAN_NAMES}\n")
    execute_process(COMMAND ${CMAKE_DLLTOOL} -d ${CMAKE_BINARY_DIR}/vulkan-1.def -l ${CMAKE_BINARY_DIR}/libvulkan-1.a RESULT_VARIABLE ORANGE_DLLTOOL_RESULT)
    if(ORANGE_DLLTOOL_RESULT EQUAL 0)
        set(ORANGE_VULKAN_LOADER ${CMAKE_BINARY_DIR}/libvulkan-1.a)
    endif()
endif()
if(ORANGE_VULKAN_LOADER)
    add_library(orange_vulkan INTERFACE)
    target_include_directories(orange_vulkan SYSTEM INTERFACE ${vulkan_headers_SOURCE_DIR}/include)
    target_link_libraries(orange_vulkan INTERFACE ${ORANGE_VULKAN_LOADER})
endif()

if(ORANGE_BUILD_TOOLS OR ORANGE_BUILD_ENGINE)
    orange_fetch(bc7enc_rdo https://github.com/richgel999/bc7enc_rdo/archive/dbe416d28a5530b4e8cc45b14bf034dc6b96bbde.tar.gz
        e997e7682259d5e2efefea4c4b626fafbe2c37b13853f93dbf5d7c29ee787171)
endif()

if(ORANGE_BUILD_ENGINE)
    orange_fetch(imgui https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1-docking.tar.gz
        055a0b9023905e7ad9c0852706a7b19ca4cc8a34e56f4b25732edb9d8efda961)
    orange_fetch(imguizmo https://github.com/CedricGuillemet/ImGuizmo/archive/5b473bc30438dc128520b90b688745bca85c4a91.tar.gz
        a266af89749e7098a5c54c93da2ef03631963bf1f6bd5cb4433e39f5dd0fd17c)
    orange_fetch(lua https://github.com/lua/lua/archive/refs/tags/v5.4.7.tar.gz
        5c39111b3fc4c1c9e56671008955a1730f54a15b95e1f1bd0752b868b929d8e3)
    orange_fetch(meshoptimizer https://github.com/zeux/meshoptimizer/archive/refs/tags/v1.1.tar.gz
        b787011f81b4b3069c2f9065b7c191efdd4189a49be32ba5282dd5579f05261a)
    orange_fetch(cgltf https://github.com/jkuhlmann/cgltf/archive/refs/tags/v1.15.tar.gz
        84e352092e5cd6aab7f66de62ddb66beb5e6f18d412ca9d12950d7a55bfef25a)
    orange_fetch(monocypher https://github.com/LoupVaillant/Monocypher/releases/download/4.0.2/monocypher-4.0.2.tar.gz
        38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c)
    orange_fetch(draco https://github.com/google/draco/archive/refs/tags/1.5.7.tar.gz
        bf6b105b79223eab2b86795363dfe5e5356050006a96521477973aba8f036fe1)
endif()
