cmake_minimum_required(VERSION 3.28...3.30)

list(APPEND CMAKE_MODULE_PATH
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/common"
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows"
)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(obs-udpjpeg-stream VERSION ${_version})
set(SENDER_TARGET obs-udpjpeg-stream)
cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH TURBOJPEG_PLUGIN_ROOT)

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

function(find_turbojpeg_include out_var)
  set(candidates
    "${CMAKE_CURRENT_SOURCE_DIR}/deps"
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/include"
    "C:/libjpeg-turbo64/include"
  )

  if(DEFINED ENV{PATH})
    string(REPLACE ";" "|" _path_entries "$ENV{PATH}")
    string(REPLACE "|" ";" _path_entries "${_path_entries}")
    foreach(path_entry IN LISTS _path_entries)
      if(path_entry STREQUAL "")
        continue()
      endif()

      list(APPEND candidates "${path_entry}")
      cmake_path(GET path_entry PARENT_PATH _parent)
      if(NOT _parent STREQUAL "")
        list(APPEND candidates "${_parent}/include")
      endif()
    endforeach()
  endif()

  find_path(${out_var}
    NAMES turbojpeg.h
    HINTS ${candidates}
    NO_DEFAULT_PATH
  )

  if(NOT ${out_var})
    find_path(${out_var} NAMES turbojpeg.h)
  endif()
endfunction()

find_turbojpeg_include(TURBOJPEG_INCLUDE_DIR)
if(NOT TURBOJPEG_INCLUDE_DIR)
  message(FATAL_ERROR "turbojpeg.h not found. Install libjpeg-turbo to C:/libjpeg-turbo64 or put its bin/root on PATH.")
endif()

set(TURBOJPEG_STATIC_LIB "${CMAKE_CURRENT_SOURCE_DIR}/deps/turbojpeg-static.lib")
if(NOT EXISTS "${TURBOJPEG_STATIC_LIB}")
  message(FATAL_ERROR "Missing TurboJPEG static library at ${TURBOJPEG_STATIC_LIB}")
endif()

add_library(${SENDER_TARGET} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${SENDER_TARGET} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${SENDER_TARGET} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core REQUIRED)
  target_link_libraries(${SENDER_TARGET} PRIVATE Qt6::Core Qt6::Widgets)
  set_target_properties(${SENDER_TARGET} PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON)
endif()

target_sources(${SENDER_TARGET} PRIVATE
  src/plugin-main.cpp
  src/obs_frame_capture.cpp
  src/h264_udp_output.cpp
  src/turbojpeg_encoder.cpp
  src/udp_packet_sender.cpp
  src/udp_stream_dock.cpp
  src/udp_stream_sender.cpp
)

target_include_directories(${SENDER_TARGET} PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${TURBOJPEG_INCLUDE_DIR}"
)

# Keep Windows' function-like min/max macros from colliding with standard-library calls.
target_compile_definitions(${SENDER_TARGET} PRIVATE NOMINMAX)

target_link_libraries(${SENDER_TARGET} PRIVATE
  "${TURBOJPEG_STATIC_LIB}"
  ws2_32
)
set_property(TARGET ${SENDER_TARGET} PROPERTY
  MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

if(TARGET plugin-support)
  target_link_libraries(${SENDER_TARGET} PRIVATE plugin-support)
  set_property(TARGET plugin-support PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
  )
endif()

set_target_properties(${SENDER_TARGET} PROPERTIES
  OUTPUT_NAME obs-udpjpeg-stream
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/sender"
  LIBRARY_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/sender"
  ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/sender"
  PDB_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/sender"
)

target_install_resources(${SENDER_TARGET})

# OBS 33+ loads Windows plugin modules directly from each plugin root.
install(
  TARGETS ${SENDER_TARGET}
  RUNTIME DESTINATION "${SENDER_TARGET}"
  LIBRARY DESTINATION "${SENDER_TARGET}"
)
