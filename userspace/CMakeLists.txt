add_library(brianslinux_userspace INTERFACE)
target_include_directories(brianslinux_userspace INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/init
    ${CMAKE_CURRENT_SOURCE_DIR}/bpkg
)
