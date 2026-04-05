cmake_minimum_required(VERSION 3.28...3.30)

project(obs-turbojpeg-workspace LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_subdirectory(sender)
add_subdirectory(receiver)
