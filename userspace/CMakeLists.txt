add_library(brianslinux_userspace INTERFACE)
target_include_directories(brianslinux_userspace INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/init
    ${CMAKE_CURRENT_SOURCE_DIR}/bpkg
    ${CMAKE_CURRENT_SOURCE_DIR}/desktop
)

add_executable(brians-init init/brians_init.cpp)
target_link_libraries(brians-init PRIVATE brianslinux_userspace)

add_executable(bpkg bpkg/bpkg.cpp)
target_link_libraries(bpkg PRIVATE brianslinux_userspace)

add_executable(wayland_session_test desktop/wayland_session_test.cpp)
target_link_libraries(wayland_session_test PRIVATE brianslinux_userspace)
