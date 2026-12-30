cmake_minimum_required(VERSION 3.20)
project(BriansLinux VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(userspace)

add_library(bslinux_net STATIC deps/BriansSoftwareNet/src/bs_net.c)
target_include_directories(bslinux_net PUBLIC deps/BriansSoftwareNet/include)
