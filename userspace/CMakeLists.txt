add_compile_options(-Wall -Wextra)

# Portable: also builds and runs on macOS, where packages can be made and tested.
add_executable(bpkg bpkg/bpkg.cpp)
install(TARGETS bpkg RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(brians-init init/main.cpp init/supervisor.cpp)
    add_executable(brians-initctl init/initctl.cpp)

    add_executable(brians-net net/brians_net.cpp)
    target_link_libraries(brians-net PRIVATE bslinux_net)

    add_executable(brians-session desktop/brians_session.cpp)
    target_include_directories(brians-session PRIVATE init)

    add_executable(brians-verify verify/brians_verify.cpp)
    target_include_directories(brians-verify PRIVATE common ${PROJECT_SOURCE_DIR}/kernel/drivers)

    # PID 1 and its helpers must work whatever state the libraries are in.
    foreach(t brians-init brians-initctl brians-net brians-verify bpkg)
        target_link_options(${t} PRIVATE -static)
    endforeach()
    install(TARGETS brians-init brians-initctl brians-net RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
    install(TARGETS brians-session brians-verify RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

    install(FILES desktop/brians-session.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/wayland-sessions)

    find_path(LIBBPF_INCLUDE bpf/libbpf.h)
    find_library(LIBBPF_LIB bpf)
    if(LIBBPF_INCLUDE AND LIBBPF_LIB)
        add_executable(brians-sched sched/brians_sched.c)
        target_include_directories(brians-sched PRIVATE ${PROJECT_SOURCE_DIR}/kernel/sched_ext ${LIBBPF_INCLUDE})
        target_link_libraries(brians-sched PRIVATE ${LIBBPF_LIB})
        install(TARGETS brians-sched RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
    else()
        message(WARNING "libbpf not found (libbpf-dev); brians-sched won't be built")
    endif()
endif()

if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(kernel_policy_test tests/kernel_policy_test.cpp)
    target_include_directories(kernel_policy_test PRIVATE
        common ${PROJECT_SOURCE_DIR}/kernel/drivers ${PROJECT_SOURCE_DIR}/kernel/sched_ext)
    target_link_libraries(kernel_policy_test PRIVATE Threads::Threads)
    add_executable(units_test tests/units_test.cpp)
    target_include_directories(units_test PRIVATE common init desktop)
    add_executable(bpkg_test tests/bpkg_test.cpp)
    target_include_directories(bpkg_test PRIVATE common bpkg)
    foreach(t kernel_policy_test units_test bpkg_test)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME supervisor_test COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/supervisor_test.sh
            $<TARGET_FILE:brians-init> $<TARGET_FILE:brians-initctl>)
        add_test(NAME unit_files COMMAND brians-init --check ${PROJECT_SOURCE_DIR}/distro/rootfs/etc/brians-init)
        add_test(NAME session_test COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_test.sh $<TARGET_FILE:brians-session>)
        set_tests_properties(session_test PROPERTIES SKIP_RETURN_CODE 77)
        set_tests_properties(supervisor_test session_test PROPERTIES TIMEOUT 90)
    endif()
endif()
