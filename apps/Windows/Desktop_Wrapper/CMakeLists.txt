cmake_minimum_required(VERSION 3.25)
project(VeRsitileOSDesktopWindows LANGUAGES C)

include(CTest)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(DESKTOP_ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(DOOM_ROOT "${REPOSITORY_ROOT}/apps/VeRsitileOS_APPS/doom")
set(FILES_SOURCE "${REPOSITORY_ROOT}/apps/VeRsitileOS_APPS/files/files.c")
set(DESKTOP_SOURCE "${REPOSITORY_ROOT}/apps/Linux/Desktop_Wraper/src/main.c")
set(MANAGER_TEST_SOURCE
    "${REPOSITORY_ROOT}/apps/Linux/Desktop_Wraper/tests/desktop_manager_smoke.c")
set(FREEDOOM_IWAD
    "${REPOSITORY_ROOT}/system/usr/share/doom/freedoom1.wad")
set(PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package")
set(APPLICATION_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(TEST_DIRECTORY "${CMAKE_BINARY_DIR}/test-bin")

find_package(SDL2 CONFIG REQUIRED)
find_package(SDL2_mixer CONFIG REQUIRED)

function(set_runtime_directory target directory)
    set_target_properties("${target}" PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${directory}")
    foreach(configuration DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set_target_properties("${target}" PROPERTIES
            "RUNTIME_OUTPUT_DIRECTORY_${configuration}" "${directory}")
    endforeach()
endfunction()

function(set_windows_target_defaults target)
    target_compile_definitions("${target}" PRIVATE
        _CRT_SECURE_NO_WARNINGS
        WINVER=0x0A00
        _WIN32_WINNT=0x0A00)
    if(MSVC)
        target_compile_options("${target}" PRIVATE /W3)
    endif()
endfunction()

add_executable(vos-desktop
    "${DESKTOP_SOURCE}"
    src/platform_sdl_win.c)
set_target_properties(vos-desktop PROPERTIES OUTPUT_NAME "desktop-wrapper")
set_runtime_directory(vos-desktop "${APPLICATION_DIRECTORY}")
target_include_directories(vos-desktop PRIVATE src/compat)
target_compile_definitions(vos-desktop PRIVATE
    "DESKTOP_ASSET_ROOT=\"assets\""
    "VOS_FILES_BINARY=\"files.exe\""
    "VOS_DOOM_BINARY=\"doom.exe\""
    "VOS_DOOM_IWAD=\"assets/freedoom1.wad\""
    "VOS_DOOM_WORKDIR=\".\"")
set_windows_target_defaults(vos-desktop)
target_link_libraries(vos-desktop PRIVATE
    SDL2::SDL2
    SDL2::SDL2main)

add_executable(vos-files
    "${FILES_SOURCE}"
    src/files_compat_win.c)
set_target_properties(vos-files PROPERTIES OUTPUT_NAME "files")
set_runtime_directory(vos-files "${APPLICATION_DIRECTORY}")
target_include_directories(vos-files PRIVATE src/compat)
target_compile_definitions(vos-files PRIVATE VOS_WINDOWS_DESKTOP)
set_windows_target_defaults(vos-files)

file(STRINGS "${DOOM_ROOT}/Makefile.sdl" doom_object_line
    REGEX "^SRC_DOOM = ")
if(NOT doom_object_line)
    message(FATAL_ERROR "Could not read the SDL Doom source list from Makefile.sdl")
endif()
string(REGEX REPLACE "^SRC_DOOM = *" "" doom_objects "${doom_object_line}")
separate_arguments(doom_objects UNIX_COMMAND "${doom_objects}")
set(doom_sources)
foreach(object IN LISTS doom_objects)
    string(REGEX REPLACE "\\.o$" ".c" source "${object}")
    list(APPEND doom_sources "${DOOM_ROOT}/${source}")
endforeach()

add_executable(vos-doom ${doom_sources})
set_target_properties(vos-doom PROPERTIES OUTPUT_NAME "doom")
set_runtime_directory(vos-doom "${APPLICATION_DIRECTORY}")
target_include_directories(vos-doom PRIVATE
    "${DESKTOP_ROOT}/src/compat")
target_compile_definitions(vos-doom PRIVATE
    FEATURE_SOUND
    NORMALUNIX
    VOS_DESKTOP_EMBEDDED)
set_windows_target_defaults(vos-doom)
target_link_libraries(vos-doom PRIVATE
    SDL2::SDL2
    SDL2::SDL2main
    SDL2_mixer::SDL2_mixer
    ws2_32)

install(TARGETS vos-desktop vos-files vos-doom
    RUNTIME DESTINATION ".")
install(DIRECTORY "${DESKTOP_ROOT}/assets/"
    DESTINATION "assets")
install(FILES "${FREEDOOM_IWAD}"
    DESTINATION "assets"
    RENAME "freedoom1.wad")

if(BUILD_TESTING)
    add_executable(vos-desktop-manager-smoke
        "${DESKTOP_SOURCE}"
        "${MANAGER_TEST_SOURCE}")
    set_runtime_directory(vos-desktop-manager-smoke "${TEST_DIRECTORY}")
    target_include_directories(vos-desktop-manager-smoke PRIVATE src/compat)
    target_compile_definitions(vos-desktop-manager-smoke PRIVATE
        "DESKTOP_ASSET_ROOT=\"assets\"")
    set_windows_target_defaults(vos-desktop-manager-smoke)

    add_executable(vos-native-child tests/native_child_win.c)
    set_target_properties(vos-native-child PROPERTIES OUTPUT_NAME "native-child")
    set_runtime_directory(vos-native-child "${TEST_DIRECTORY}")
    set_windows_target_defaults(vos-native-child)

    add_library(vos-platform-test OBJECT src/platform_sdl_win.c)
    target_include_directories(vos-platform-test PRIVATE src/compat)
    target_compile_definitions(vos-platform-test PRIVATE
        SDL_MAIN_HANDLED
        VOS_WINDOWS_PROCESS_SMOKE_TEST
        "VOS_FILES_BINARY=\"files.exe\""
        "VOS_DOOM_BINARY=\"doom.exe\""
        "VOS_DOOM_IWAD=\"assets/freedoom1.wad\""
        "VOS_DOOM_WORKDIR=\".\"")
    set_windows_target_defaults(vos-platform-test)

    add_executable(vos-windows-process-smoke
        tests/process_smoke_win.c
        $<TARGET_OBJECTS:vos-platform-test>)
    set_runtime_directory(vos-windows-process-smoke "${TEST_DIRECTORY}")
    target_include_directories(vos-windows-process-smoke PRIVATE src/compat)
    target_compile_definitions(vos-windows-process-smoke PRIVATE
        "VOS_NATIVE_CHILD_BINARY=\"$<TARGET_FILE:vos-native-child>\"")
    set_windows_target_defaults(vos-windows-process-smoke)
    target_link_libraries(vos-windows-process-smoke PRIVATE SDL2::SDL2)
    add_dependencies(vos-windows-process-smoke
        vos-files vos-doom vos-native-child)

    add_test(NAME windows-desktop-manager
        COMMAND vos-desktop-manager-smoke)
    add_test(NAME windows-process-smoke
        COMMAND vos-windows-process-smoke)
    set_tests_properties(
        windows-desktop-manager
        windows-process-smoke
        PROPERTIES WORKING_DIRECTORY "${PACKAGE_DIRECTORY}")
    set_tests_properties(windows-process-smoke
        PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy")
endif()
