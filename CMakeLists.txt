cmake_minimum_required(VERSION 3.20)
project(engine LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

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

# ---------------------------------------------------------------------------
# Engine executable
# ---------------------------------------------------------------------------
# Vendored single-header libraries, built without our warning flags.
add_library(third_party STATIC third_party/third_party.c)
target_include_directories(third_party SYSTEM PUBLIC third_party)
if(UNIX)
    target_link_libraries(third_party PUBLIC m)
endif()

add_executable(engine
    src/main.c
    src/core/log.c
    src/core/file.c
    src/platform/window.c
    src/scene/fly_camera.c
    src/render/gpu_context.c
    src/render/gpu_resources.c
    src/render/swapchain.c
    src/render/pipeline.c
    src/render/render_pass.c
    src/render/texture.c
    src/render/model.c
    src/render/geometry.c
    src/render/gltf_loader.c
    src/render/environment.c
    src/render/shadows.c
    src/render/ssao.c
    src/render/postfx.c
    src/render/skinning.c
    src/render/animation.c
    src/render/renderer.c
)
add_dependencies(engine shaders)

target_include_directories(engine PRIVATE src)
target_link_libraries(engine PRIVATE Vulkan::Vulkan glfw third_party)
if(UNIX)
    target_link_libraries(engine PRIVATE m)
endif()
target_compile_definitions(engine PRIVATE SHADER_DIR="${SHADER_OUT_DIR}")

if(MSVC)
    target_compile_options(engine PRIVATE /W4)
else()
    target_compile_options(engine PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter)
endif()

# ---------------------------------------------------------------------------
# Tests (CPU only): ctest --test-dir build
enable_testing()
add_executable(animation_test tests/animation_test.c src/render/animation.c src/core/log.c)
target_include_directories(animation_test PRIVATE src)
# Headers only (model.h pulls in Vulkan and GLFW types); nothing is called.
target_include_directories(animation_test PRIVATE $<TARGET_PROPERTY:Vulkan::Vulkan,INTERFACE_INCLUDE_DIRECTORIES>
                                                  $<TARGET_PROPERTY:glfw,INTERFACE_INCLUDE_DIRECTORIES>)
if(UNIX)
    target_link_libraries(animation_test PRIVATE m)
endif()
if(NOT MSVC)
    target_compile_options(animation_test PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter)
endif()
add_test(NAME animation COMMAND animation_test)
