cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

# OBS ships FindFFmpeg.cmake in its own tree; reuse it for the preview decoder.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/finders")

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Build the legacy Qt dock (not required by the GOUI plugin)" OFF)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

# The replay buffer/frame decoder pull in libavcodec, libavutil and libswscale.
find_package(FFmpeg REQUIRED COMPONENTS avcodec avutil swscale)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale)

if(TARGET OBS::w32-pthreads)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::w32-pthreads)
endif()

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_FRONTEND_API AND ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE OBS_REPLAY_PRO_UI)
endif()

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.c
    src/replay-controller.cpp
    src/replay-controller.h
    src/core-bridge.c
    src/core-bridge.h
    src/ffmpeg-mux.h
    src/replay-buffer.c
    src/replay-buffer.h
    src/replay-frame-decoder.c
    src/replay-frame-decoder.h
    src/replay-interface.h
    src/replay-output.c
    src/replay-output.h
)

if(ENABLE_FRONTEND_API AND ENABLE_QT)
  target_sources(
    ${CMAKE_PROJECT_NAME}
    PRIVATE
      src/replay-dock.cpp
      src/replay-dock.h
      src/replay-timeline.cpp
      src/replay-timeline.hpp
      res/replay-icons.qrc
  )
endif()

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

# The Go core (including the in-process GOUI host) is built as a C shared
# library and loaded by the plugin through src/core-bridge.c. The UI runs in
# the OBS process; no desktop executable or IPC transport is used. The current
# Go shared-library integration is enabled on Windows only.
option(ENABLE_GO_CORE "Build and load the Go replay core" ON)

if(WIN32 AND ENABLE_GO_CORE)
  find_program(GO_EXECUTABLE NAMES go DOC "Go compiler used to build the replay core")
  if(NOT GO_EXECUTABLE)
    message(
      FATAL_ERROR
      "The Go replay core needs a Go toolchain. Install Go or pass -DGO_EXECUTABLE=<path to go.exe>, or configure with -DENABLE_GO_CORE=OFF."
    )
  endif()

  set(go_core_dir "${CMAKE_CURRENT_SOURCE_DIR}/core")
  file(
    GLOB_RECURSE go_core_sources CONFIGURE_DEPENDS
    "${go_core_dir}/*.go"
    "${go_core_dir}/go.mod"
    "${go_core_dir}/go.sum"
  )
  set(go_core_output "${CMAKE_CURRENT_BINARY_DIR}/go/$<CONFIG>/obs-replay-core.dll")

  add_custom_command(
    OUTPUT "${go_core_output}"
    COMMAND "${GO_EXECUTABLE}" mod tidy
    COMMAND
      ${CMAKE_COMMAND} -E env CGO_ENABLED=1 "${GO_EXECUTABLE}" build
      -buildmode=c-shared -trimpath -o "${go_core_output}" .
    WORKING_DIRECTORY "${go_core_dir}"
    DEPENDS ${go_core_sources}
    COMMENT "Building the Go replay core"
    VERBATIM
  )

  add_custom_target(obs-replay-core ALL DEPENDS "${go_core_output}")

  # Keep the core next to the plugin in the developer rundir so OBS finds it
  # when the plugin is loaded straight from the build tree.
  add_custom_command(
    TARGET obs-replay-core
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/rundir/$<CONFIG>"
    COMMAND
      ${CMAKE_COMMAND} -E copy_if_different "${go_core_output}"
      "${CMAKE_CURRENT_BINARY_DIR}/rundir/$<CONFIG>/"
    COMMENT "Copying the Go replay core to the rundir"
    VERBATIM
  )

  add_dependencies(${CMAKE_PROJECT_NAME} obs-replay-core)
  install(FILES "${go_core_output}" DESTINATION "${CMAKE_PROJECT_NAME}/bin/64bit")
else()
  message(STATUS "Go replay core disabled: GOUI and its replay controller will not be started")
endif()
