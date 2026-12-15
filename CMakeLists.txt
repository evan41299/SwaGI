cmake_minimum_required(VERSION 3.21)   # PROJECT_IS_TOP_LEVEL
project(swaggi VERSION 0.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options. Standalone builds get tests + the raylib example; as a subproject
# (add_subdirectory(extern/swaggi)) you only get the library, and nothing is fetched.
# ---------------------------------------------------------------------------
option(SWAGGI_BUILD_TESTS     "Headless tests + benchmark (no raylib needed)" ${PROJECT_IS_TOP_LEVEL})
option(SWAGGI_BUILD_EXAMPLE   "raylib example"                                ${PROJECT_IS_TOP_LEVEL})
option(SWAGGI_FETCH_RAYLIB    "Example only: FetchContent raylib if find_package fails (standalone builds only)" ${PROJECT_IS_TOP_LEVEL})
option(SWAGGI_ENABLE_AVX2     "Compile the tinybvh wrapper with AVX2/FMA (x86-64 desktop only)" ON)
option(SWAGGI_WARNINGS_AS_ERRORS "Treat warnings in SwagGI's own targets as errors" OFF)

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# Engine-agnostic core. The folder must stay named "swaggi": code includes "swaggi/probe_grid.h".
# Library code is C++17; it builds fine under C++20/23 consumers.
# ---------------------------------------------------------------------------
add_library(swaggi STATIC
  swaggi/probe_grid.cpp
  swaggi/light.cpp
  swaggi/settings.cpp
  swaggi/gtao.cpp
  swaggi/bvh_scene.cpp)
add_library(swaggi::swaggi ALIAS swaggi)
target_include_directories(swaggi PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
# tinybvh is vendored and only included by bvh_scene.cpp; SYSTEM keeps its warnings out of strict builds.
target_include_directories(swaggi SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_compile_features(swaggi PUBLIC cxx_std_17)

function(swaggi_set_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${SWAGGI_WARNINGS_AS_ERRORS}>:/WX>)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor
      -Wold-style-cast -Woverloaded-virtual $<$<BOOL:${SWAGGI_WARNINGS_AS_ERRORS}>:-Werror>)
  endif()
endfunction()
swaggi_set_warnings(swaggi)

# tinybvh picks SIMD kernels at compile time, so only that translation unit gets the flags.
if(SWAGGI_ENABLE_AVX2 AND NOT EMSCRIPTEN AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  if(MSVC)
    set_source_files_properties(swaggi/bvh_scene.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
  else()
    set_source_files_properties(swaggi/bvh_scene.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
  endif()
endif()

# Engine-facing GLSL (probe sampling + GTAO passes): not compiled by CMake, splice it into your shader pipeline.
set(SWAGGI_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders" CACHE INTERNAL "SwagGI GLSL directory")

# ---------------------------------------------------------------------------
# Headless tests + benchmark
# ---------------------------------------------------------------------------
if(SWAGGI_BUILD_TESTS)
  enable_testing()
  add_executable(swaggi_test tests/test_core.cpp)
  target_link_libraries(swaggi_test PRIVATE swaggi)
  target_include_directories(swaggi_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME swaggi_core COMMAND swaggi_test)

  add_executable(swaggi_bench tests/bench.cpp)
  target_link_libraries(swaggi_bench PRIVATE swaggi)
  target_include_directories(swaggi_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
endif()

# ---------------------------------------------------------------------------
# raylib example (standalone builds only fetch raylib)
# ---------------------------------------------------------------------------
if(SWAGGI_BUILD_EXAMPLE)
  find_package(raylib 5.5 QUIET)
  if(NOT raylib_FOUND AND NOT TARGET raylib)
    if(NOT SWAGGI_FETCH_RAYLIB)
      message(FATAL_ERROR "SWAGGI_BUILD_EXAMPLE needs raylib: install it, make the target available, or set SWAGGI_FETCH_RAYLIB=ON")
    endif()
    include(FetchContent)
    FetchContent_Declare(raylib GIT_REPOSITORY https://github.com/raysan5/raylib.git GIT_TAG 5.5 GIT_SHALLOW TRUE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(raylib)
  endif()

  add_executable(swaggi_raylib example/main.cpp)
  target_link_libraries(swaggi_raylib PRIVATE swaggi raylib)
  target_include_directories(swaggi_raylib PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/example)
  # shaders/ next to the executable (main() chdir's there): the library's GLSL plus the example's lit shader
  add_custom_command(TARGET swaggi_raylib POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/shaders"         "$<TARGET_FILE_DIR:swaggi_raylib>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/example/shaders" "$<TARGET_FILE_DIR:swaggi_raylib>/shaders")
endif()
