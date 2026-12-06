cmake_minimum_required(VERSION 3.20)
project(engine LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Android builds come from Gradle (android/), which runs this file with the
# NDK's toolchain for each ABI. They make libengine.so for a NativeActivity
# instead of an executable, and Gradle compiles the shaders into the APK.
if(NOT ANDROID)
find_package(Vulkan REQUIRED)
find_package(glfw3 3.3 QUIET)
if(NOT glfw3_FOUND)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GLFW REQUIRED IMPORTED_TARGET glfw3)
    add_library(glfw ALIAS PkgConfig::GLFW)
endif()

# ---------------------------------------------------------------------------
# Shaders: GLSL -> SPIR-V
# ---------------------------------------------------------------------------
find_program(GLSLC glslc HINTS $ENV{VULKAN_SDK}/bin)
find_program(GLSLANG glslangValidator HINTS $ENV{VULKAN_SDK}/bin)
if(NOT GLSLC AND NOT GLSLANG)
    message(FATAL_ERROR "Need glslc or glslangValidator to compile shaders")
endif()

set(SHADER_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(SHADER_OUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(GLOB SHADER_SOURCES CONFIGURE_DEPENDS
    ${SHADER_SRC_DIR}/*.vert ${SHADER_SRC_DIR}/*.frag ${SHADER_SRC_DIR}/*.comp)

# Shared code pulled in with #include (GL_GOOGLE_include_directive).
file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS ${SHADER_SRC_DIR}/*.glsl)

set(SPIRV_OUTPUTS)
foreach(SHADER ${SHADER_SOURCES})
    get_filename_component(NAME ${SHADER} NAME)
    set(SPIRV ${SHADER_OUT_DIR}/${NAME}.spv)
    if(GLSLC)
        set(COMPILE_CMD ${GLSLC} --target-env=vulkan1.1 -o ${SPIRV} ${SHADER})
    else()
        set(COMPILE_CMD ${GLSLANG} -V --target-env vulkan1.1 -o ${SPIRV} ${SHADER})
    endif()
    add_custom_command(
        OUTPUT ${SPIRV}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT_DIR}
        COMMAND ${COMPILE_CMD}
        DEPENDS ${SHADER} ${SHADER_INCLUDES}
        COMMENT "Compiling shader ${NAME}"
        VERBATIM)
    list(APPEND SPIRV_OUTPUTS ${SPIRV})
endforeach()
add_custom_target(shaders DEPENDS ${SPIRV_OUTPUTS})
endif()

# ---------------------------------------------------------------------------
# Engine: an executable on desktops, a shared library on Android
# ---------------------------------------------------------------------------
# Vendored single-header libraries, built without our warning flags.
add_library(third_party STATIC third_party/third_party.c)
target_include_directories(third_party SYSTEM PUBLIC third_party)
if(UNIX)
    target_link_libraries(third_party PUBLIC m)
endif()

set(ENGINE_SOURCES
    src/app.c
    src/core/log.c
    src/core/file.c
    src/core/key_value.c
    src/platform/window_common.c
    src/scene/demo_scene.c
    src/scene/fly_camera.c
    src/scene/character.c
    src/scene/collision.c
    src/scene/navigation.c
    src/scene/npc.c
    src/render/light_clusters.c
    src/render/adaptive_resolution.c
    src/render/occlusion.c
    src/render/ssr.c
    src/render/gpu_context.c
    src/render/gpu_resources.c
    src/render/swapchain.c
    src/render/pipeline.c
    src/render/render_pass.c
    src/render/texture.c
    src/render/image_decoder.c
    src/render/texture_cache.c
    src/render/texture_compress.c
    src/render/model.c
    src/render/geometry.c
    src/render/gltf_loader.c
    src/render/environment.c
    src/render/shadows.c
    src/render/ssao.c
    src/render/oit.c
    src/render/fog.c
    src/render/probes.c
    src/render/transmission.c
    src/render/particles.c
    src/render/flipbook.c
    src/scene/effect.c
    src/scene/effect_instance.c
    src/scene/entity.c
    src/scene/scene_edit.c
    src/world.c
    src/render/taa.c
    src/render/postfx.c
    src/render/overlay.c
    src/render/menu.c
    src/render/astc.c
    src/render/skinning.c
    src/render/animation.c
    src/render/renderer.c
)

if(ANDROID)
    # The NDK's glue between NativeActivity's callbacks and android_main.
    set(GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)
    add_library(native_app_glue STATIC ${GLUE_DIR}/android_native_app_glue.c)
    target_include_directories(native_app_glue SYSTEM PUBLIC ${GLUE_DIR})

    add_library(engine SHARED src/platform/android_main.c src/platform/window_android.c
                       src/platform/crash_report.c src/platform/error_screen.c ${ENGINE_SOURCES})
    target_link_libraries(engine PRIVATE native_app_glue third_party vulkan android nativewindow log m)
    # Nothing in our code calls the activity's entry point, so tell the linker to keep it.
    target_link_options(engine PRIVATE "-uANativeActivity_onCreate")
    # Shaders are packed into the APK's assets/shaders (see android/app/build.gradle.kts).
    target_compile_definitions(engine PRIVATE SHADER_DIR="shaders")
else()
    add_executable(engine src/main.c src/platform/window_glfw.c ${ENGINE_SOURCES})
    add_dependencies(engine shaders)
    # Threads: pipelines are made on a worker thread (pipeline.c). Android's
    # libc has them built in.
    find_package(Threads REQUIRED)
    target_link_libraries(engine PRIVATE Vulkan::Vulkan glfw third_party Threads::Threads)
    if(UNIX)
        target_link_libraries(engine PRIVATE m)
    endif()
    target_compile_definitions(engine PRIVATE SHADER_DIR="${SHADER_OUT_DIR}")
endif()
target_include_directories(engine PRIVATE src)

if(MSVC)
    target_compile_options(engine PRIVATE /W4)
else()
    target_compile_options(engine PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter)
endif()

# ---------------------------------------------------------------------------
# Tests (CPU only): ctest --test-dir build
if(NOT ANDROID)
enable_testing()
add_executable(animation_test tests/animation_test.c src/render/animation.c src/scene/character.c src/scene/collision.c
    src/scene/navigation.c src/scene/npc.c
    src/render/light_clusters.c src/render/texture_cache.c src/render/adaptive_resolution.c src/render/flipbook.c
    src/scene/effect.c src/scene/entity.c src/scene/scene_edit.c src/core/key_value.c src/render/menu.c src/core/log.c
    src/render/astc.c)
target_include_directories(animation_test PRIVATE src)
# Header-only stb_easy_font (the menu measures text with it), as a system header: its warnings aren't ours.
target_include_directories(animation_test SYSTEM PRIVATE third_party)
# Headers only (model.h pulls in Vulkan types); nothing is called.
target_include_directories(animation_test PRIVATE $<TARGET_PROPERTY:Vulkan::Vulkan,INTERFACE_INCLUDE_DIRECTORIES>)
if(UNIX)
    target_link_libraries(animation_test PRIVATE m)
endif()
if(NOT MSVC)
    target_compile_options(animation_test PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter)
endif()
add_test(NAME animation COMMAND animation_test)
endif()
