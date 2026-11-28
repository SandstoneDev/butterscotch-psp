cmake_minimum_required(VERSION 3.16)
project(butterscotch_psp_demo C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(BUTTERSCOTCH_SOURCE "" CACHE PATH "Pinned Butterscotch source directory")
set(bs "${BUTTERSCOTCH_SOURCE}")
if(NOT EXISTS "${bs}/src/vm.c")
    message(FATAL_ERROR "Set BUTTERSCOTCH_SOURCE to the extracted source")
endif()

file(GLOB core CONFIGURE_DEPENDS "${bs}/src/*.c")
list(REMOVE_ITEM core "${bs}/src/loop.c")
add_library(butterscotch_core STATIC
    ${core}
    platform_log.c
    metro_body_cache.c
    "${bs}/src/physics/physics.c"
    "${bs}/src/physics/disabled/physics_disabled.c"
    "${bs}/src/video/null_video.c"
    "${bs}/vendor/md5/md5.c"
    "${bs}/vendor/sha1/sha1.c"
    "${bs}/vendor/base64/base64.c"
    "${bs}/vendor/miniz/miniz.c"
    "${bs}/vendor/miniz/miniz_tdef.c"
    "${bs}/vendor/miniz/miniz_tinfl.c"
)
target_include_directories(butterscotch_core PUBLIC "${bs}/src" "${bs}/src/video")
target_include_directories(butterscotch_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(butterscotch_core SYSTEM PUBLIC
    "${bs}/vendor/stb/ds" "${bs}/vendor/md5" "${bs}/vendor/sha1"
    "${bs}/vendor/base64" "${bs}/vendor/miniz"
)
target_compile_definitions(butterscotch_core PUBLIC ENABLE_WAD16 MINIZ_NO_ARCHIVE_APIS MINIZ_NO_STDIO METRO_BODY_CACHE)
target_link_libraries(butterscotch_core PUBLIC m)
set_source_files_properties("${bs}/vendor/sha1/sha1.c" PROPERTIES COMPILE_OPTIONS "-w")

if(PSP)
    target_compile_definitions(butterscotch_core PRIVATE METRO_PROFILE)
    add_executable(butterscotch_demo psp_main.c metro_controls.c metro_ge.c metro_ge_renderer.c
                   metro_profile.c metro_hud.c metro_audio.c)
    target_include_directories(butterscotch_demo SYSTEM PRIVATE "${bs}/vendor/stb/image")
    target_link_libraries(butterscotch_demo PRIVATE
        butterscotch_core pspdebug pspgu pspge pspdisplay pspctrl psppower pspaudio
    )
    target_link_options(butterscotch_demo PRIVATE "-Wl,-Map,${CMAKE_BINARY_DIR}/butterscotch_demo.map")
    create_pbp_file(TARGET butterscotch_demo TITLE "Butterscotch Metro B23" MEMSIZE 1 BUILD_PRX)
else()
    add_executable(vm_smoke vm_smoke.c metro_controls.c)
    add_executable(metro_playable_smoke metro_playable_smoke.c metro_controls.c)
    add_executable(body_cache_test body_cache_test.c body_cache_reference.c)
    target_include_directories(body_cache_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(body_cache_test PRIVATE butterscotch_core)
    target_compile_options(body_cache_test PRIVATE -UNDEBUG)
    # Needs the real gameplay WAD: metro_grid_test out/.../metro.win
    add_executable(metro_grid_test metro_grid_test.c)
    target_include_directories(metro_grid_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(metro_grid_test PRIVATE butterscotch_core)
    target_include_directories(vm_smoke SYSTEM PRIVATE "$ENV{PSPDEV}/psp/sdk/include")
    target_include_directories(metro_playable_smoke SYSTEM PRIVATE "$ENV{PSPDEV}/psp/sdk/include")
    target_link_libraries(vm_smoke PRIVATE butterscotch_core)
    target_link_libraries(metro_playable_smoke PRIVATE butterscotch_core)
    enable_testing()
    add_test(NAME synthetic_room COMMAND vm_smoke "${CMAKE_BINARY_DIR}/data.win")
    add_test(NAME metro_room COMMAND vm_smoke "${CMAKE_BINARY_DIR}/metro.win" metro)
    add_test(NAME body_cache COMMAND body_cache_test)
endif()
