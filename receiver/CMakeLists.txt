cmake_minimum_required(VERSION 3.28...3.30)

project(udp-jpeg-receiver LANGUAGES C CXX)

if(NOT DEFINED TURBOJPEG_PLUGIN_ROOT)
  cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH TURBOJPEG_PLUGIN_ROOT)
endif()

function(find_turbojpeg_include out_var)
  set(candidates
    "${TURBOJPEG_PLUGIN_ROOT}/sender/deps"
    "${TURBOJPEG_PLUGIN_ROOT}/sender/deps/include"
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

set(TURBOJPEG_STATIC_LIB "${TURBOJPEG_PLUGIN_ROOT}/sender/deps/turbojpeg-static.lib")
if(NOT EXISTS "${TURBOJPEG_STATIC_LIB}")
  message(FATAL_ERROR "Missing TurboJPEG static library at ${TURBOJPEG_STATIC_LIB}")
endif()

add_executable(udp-jpeg-receiver WIN32 udp_jpeg_receiver.cpp)

target_include_directories(udp-jpeg-receiver PRIVATE
  "${TURBOJPEG_PLUGIN_ROOT}/sender/src"
  "${TURBOJPEG_INCLUDE_DIR}"
)

target_link_libraries(udp-jpeg-receiver PRIVATE
  "${TURBOJPEG_STATIC_LIB}"
  d3d11
  d3dcompiler
  dxgi
  ws2_32
)
set_property(TARGET udp-jpeg-receiver PROPERTY
  MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

set_target_properties(udp-jpeg-receiver PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/receiver"
  LIBRARY_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/receiver"
  ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/receiver"
  PDB_OUTPUT_DIRECTORY_RELEASE "${TURBOJPEG_PLUGIN_ROOT}/build/Release/receiver"
)
