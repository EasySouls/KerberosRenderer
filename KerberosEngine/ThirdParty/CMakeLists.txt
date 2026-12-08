set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

if(KBR_ENABLE_TRACY)
    set(TRACY_ENABLE ON CACHE BOOL "Enable Tracy profiling." FORCE)
    set(TRACY_STATIC ON CACHE BOOL "Build Tracy as a static library." FORCE)
    set(TRACY_ON_DEMAND ON CACHE BOOL "Only record while a profiler is connected." FORCE)
    add_subdirectory(tracy EXCLUDE_FROM_ALL)
endif()

# These are source dependencies, so keep their build products out of the
# default build unless one of our targets consumes them.
set(BASISU_SSE OFF CACHE BOOL "Disable Basis Universal SSE support." FORCE)

# Optional instrumentation for third-party libraries.
# This is intentionally directory-scoped so it propagates into each vendor
# subdirectory without patching upstream CMake files.
if(KBR_ENABLE_THIRDPARTY_INSTRUMENTATION)
    if(KBR_ENABLE_ASAN)
        add_compile_options(
            $<$<CXX_COMPILER_ID:MSVC>:/fsanitize=address>
            $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fsanitize=address -fno-omit-frame-pointer>
        )
        add_link_options(
            $<$<CXX_COMPILER_ID:MSVC>:/fsanitize=address>
            $<$<OR:$<CXX_COMPILER_ID:Clang>,$<CXX_COMPILER_ID:GNU>>:-fsanitize=address -fno-omit-frame-pointer>
        )
    endif()

    if(KBR_ENABLE_FUZZING)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            add_compile_options(-fsanitize=fuzzer-no-link)
            add_link_options(-fsanitize=fuzzer-no-link)
        else()
            message(WARNING "KBR_ENABLE_FUZZING is ON, but third-party fuzzing instrumentation is only enabled with Clang.")
        endif()
    endif()
endif()

# GLFW
set(GLFW_LIBRARY_TYPE STATIC CACHE STRING "Build GLFW as a static library." FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
add_subdirectory(GLFW EXCLUDE_FROM_ALL)

# YAML-CPP
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_BUILD_SHARED_LIBS OFF CACHE BOOL "Build yaml-cpp as a shared library." FORCE)
set(YAML_MSVC_SHARED_RT ON CACHE BOOL "" FORCE)
add_subdirectory(yaml-cpp EXCLUDE_FROM_ALL)

# Assimp
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
# clang-cl matches MSVC but diagnoses more aggressively, so don't promote
# third-party warnings to errors for it.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(Assimp EXCLUDE_FROM_ALL)

# KTX
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_TESTS OFF CACHE BOOL "" FORCE)
set(KTX_FEATURE_TOOLS OFF CACHE BOOL "" FORCE)
set(BASISU_SUPPORT_SSE OFF CACHE BOOL "" FORCE)
add_subdirectory(ktx EXCLUDE_FROM_ALL)

# dfdutils uses include_directories() (directory-scoped) rather than
# target_include_directories(PUBLIC), so <KHR/khr_df.h> is not propagated
# to consumers of ktx (e.g. ktx.h includes it with angle brackets).
# Similarly, ktx/lib/CMakeLists.txt line 301 uses ${CMAKE_SOURCE_DIR}/external/dfdutils
# which only resolves correctly when KTX is the top-level project.
# Patch the ktx target here without modifying any third-party sources.
target_include_directories(ktx SYSTEM PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/ktx/external/dfdutils>
)

# FreeType
add_subdirectory(freetype EXCLUDE_FROM_ALL)
add_library(Freetype::Freetype ALIAS freetype)

# msdf-atlas-gen
set(MSDF_ATLAS_BUILD_STANDALONE OFF CACHE BOOL "" FORCE)
set(MSDFGEN_BUILD_STANDALONE OFF CACHE BOOL "" FORCE)
set(MSDF_ATLAS_USE_SKIA OFF CACHE BOOL "" FORCE)
set(MSDF_ATLAS_DYNAMIC_RUNTIME ON CACHE BOOL "" FORCE)
set(MSDFGEN_BUILD_STANDALONE OFF CACHE BOOL "" FORCE)
set(MSDFGEN_DISABLE_SVG ON CACHE BOOL "" FORCE)
set(MSDFGEN_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(MSDFGEN_USE_SKIA OFF CACHE BOOL "" FORCE)
set(FT2_BUILD_LIBRARY ON CACHE BOOL "" FORCE)
set(MSDFGEN_USE_CPP11 ON CACHE BOOL "" FORCE)
add_subdirectory(msdf-atlas-gen EXCLUDE_FROM_ALL)

# These vendor headers are only consumed by the engine. Mark them SYSTEM so
# their warnings don't fail the engine's clang-cl -Werror build.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set_property(TARGET msdf-atlas-gen APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/msdf-atlas-gen>)
    if(TARGET msdfgen-core)
        set_property(TARGET msdfgen-core APPEND PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/msdf-atlas-gen/msdfgen>)
    endif()
endif()

# EnTT
set(ENTT_INCLUDE_NATVIS ON CACHE BOOL "" FORCE)
set(ENTT_BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(entt EXCLUDE_FROM_ALL)

# Jolt Physics
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "Build Jolt as a shared library." FORCE)
set(JPH_DEBUG_RENDERER ON CACHE BOOL "" FORCE)
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
# Jolt enables /Wall /WX whenever MSVC is detected. clang-cl matches that but
# maps /Wall to -Weverything, so don't promote third-party warnings to errors.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(JoltPhysics/Build EXCLUDE_FROM_ALL)

# ImGui
add_library(imgui STATIC)

target_sources(imgui PRIVATE
    imgui/imgui.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_tables.cpp
    imgui/imgui_widgets.cpp
    imgui/backends/imgui_impl_glfw.cpp
    imgui/backends/imgui_impl_vulkan.cpp
)

target_include_directories(imgui SYSTEM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui
)

target_include_directories(imgui SYSTEM PRIVATE
    ${KBR_VULKAN_DIR}/Include
)

target_link_libraries(imgui PUBLIC glfw)

# Disable warnings for ImGui
if(MSVC)
    target_compile_options(imgui PRIVATE /w)
else()
    target_compile_options(imgui PRIVATE -w)
endif()

# ImGuizmo
add_library(ImGuizmo STATIC)

target_compile_definitions(ImGuizmo PRIVATE "IMGUI_API=__declspec(dllexport)")

target_sources(ImGuizmo PRIVATE
    ImGuizmo/src/ImGuizmo.cpp
    ImGuizmo/src/ImGuizmo.h
)

target_include_directories(ImGuizmo SYSTEM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ImGuizmo/src
)

target_include_directories(ImGuizmo SYSTEM PRIVATE
    ${CMAKE_SOURCE_DIR}/KerberosEngine/ThirdParty/imgui
)

target_link_libraries(ImGuizmo PUBLIC imgui)

# imgui-node-editor
add_library(imgui_node_editor STATIC)

target_sources(imgui_node_editor PRIVATE
    imgui-node-editor/crude_json.cpp
    imgui-node-editor/crude_json.h
    imgui-node-editor/imgui_bezier_math.h
    imgui-node-editor/imgui_bezier_math.inl
    imgui-node-editor/imgui_canvas.cpp
    imgui-node-editor/imgui_canvas.h
    imgui-node-editor/imgui_extra_math.h
    imgui-node-editor/imgui_extra_math.inl
    imgui-node-editor/imgui_node_editor.cpp
    imgui-node-editor/imgui_node_editor.h
    imgui-node-editor/imgui_node_editor_api.cpp
    imgui-node-editor/imgui_node_editor_internal.h
    imgui-node-editor/imgui_node_editor_internal.inl
)

target_include_directories(imgui_node_editor SYSTEM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui-node-editor
)

target_link_libraries(imgui_node_editor PUBLIC imgui)

if(MSVC)
    target_compile_options(imgui_node_editor PRIVATE /w)
else()
    target_compile_options(imgui_node_editor PRIVATE -w)
endif()

# Header-only libraries

# glm
add_library(glm INTERFACE)
target_include_directories(glm SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/glm
)
target_compile_definitions(glm INTERFACE
        GLM_FORCE_DEPTH_ZERO_TO_ONE
        GLM_ENABLE_EXPERIMENTAL
        # GLM_FORCE_RADIANS
)

# tinygltf
add_library(tinygltf INTERFACE)
target_include_directories(tinygltf SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/tinygltf
)

# stb_image
add_library(stb INTERFACE)
target_include_directories(stb SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/stb
)

# spdlog
add_library(spdlog INTERFACE)
target_include_directories(spdlog SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/spdlog
)

# filewatch
add_library(filewatch INTERFACE)
target_include_directories(filewatch SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/filewatch
)

# miniaudio
add_library(miniaudio INTERFACE)
target_include_directories(miniaudio SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/miniaudio
)

# dotnet
add_library(dotnet INTERFACE)
target_include_directories(dotnet SYSTEM INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/dotnet/include
)
target_link_libraries(dotnet INTERFACE
    $<$<CONFIG:Debug>:${CMAKE_CURRENT_SOURCE_DIR}/dotnet/lib/Debug/nethost.lib>
    $<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/dotnet/lib/Release/nethost.lib>
    $<$<CONFIG:RelWithDebInfo>:${CMAKE_CURRENT_SOURCE_DIR}/dotnet/lib/Release/nethost.lib>
    $<$<CONFIG:MinSizeRel>:${CMAKE_CURRENT_SOURCE_DIR}/dotnet/lib/Release/nethost.lib>
    $<$<CONFIG:Dist>:${CMAKE_CURRENT_SOURCE_DIR}/dotnet/lib/Release/nethost.lib>
)

set_target_properties(
    glfw imgui imgui_node_editor yaml-cpp msdf-atlas-gen freetype ktx
    ImGuizmo assimp Jolt tinygltf stb spdlog glm
    filewatch miniaudio EnTT dotnet
    PROPERTIES FOLDER "KerberosEngine/ThirdParty"
)
