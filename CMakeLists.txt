cmake_minimum_required(VERSION 3.20)
project(ps2-web-recomp CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PS2_GENERATED "" CACHE PATH "Folder with the C++ generated for a game")

if(EMSCRIPTEN)
    add_compile_options(-msimd128 -mtail-call -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -pthread)
    add_link_options(-msimd128 -mtail-call -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -pthread)
endif()

if(NOT EMSCRIPTEN)
    add_executable(eerecomp
        recomp/main.cpp
        recomp/r5900.cpp
        recomp/elf.cpp
        recomp/analysis.cpp
        recomp/codegen.cpp
        recomp/snr2.cpp)
    target_compile_options(eerecomp PRIVATE -Wall -Wextra)

    add_executable(eetemplates recomp/templates.cpp)
    target_compile_options(eetemplates PRIVATE -Wall -Wextra)

    find_package(ZLIB)
    if(ZLIB_FOUND)
        add_executable(mgs_stages recomp/mgs_stages.cpp)
        target_link_libraries(mgs_stages PRIVATE ZLIB::ZLIB)
    endif()

    add_executable(vujit_dump recomp/vujit_dump.cpp runtime/src/vu_jit.cpp)
    target_include_directories(vujit_dump PRIVATE runtime/include runtime/src)
    add_executable(vurecomp recomp/vurecomp.cpp)
    target_include_directories(vurecomp PRIVATE runtime/include)
    target_compile_options(vurecomp PRIVATE -Wall -Wextra)
endif()

add_library(ps2runtime STATIC
    runtime/src/memory.cpp
    runtime/src/dispatch.cpp
    runtime/src/interp.cpp
    recomp/r5900.cpp
    runtime/src/system.cpp
    runtime/src/kernel.cpp
    runtime/src/hw.cpp
    runtime/src/cop.cpp
    runtime/src/disc.cpp
    runtime/src/dmac.cpp
    runtime/src/vif.cpp
    runtime/src/vu_micro.cpp
    runtime/src/vu_jit.cpp
    runtime/src/vu_jit_web.cpp
    runtime/src/ipu/ipu.cpp
    runtime/src/gs/gs.cpp
    runtime/src/gs/gif.cpp
    runtime/src/gs/queue.cpp
    runtime/src/gs/raster.cpp
    runtime/src/iop/cpu.cpp
    runtime/src/iop/kernel.cpp
    runtime/src/iop/libs.cpp
    runtime/src/iop/hw.cpp
    runtime/src/iop/spu2.cpp
    runtime/src/iop/sio2.cpp
    runtime/src/iop/io.cpp
    runtime/src/iop/cdvd.cpp
    runtime/src/iop/sif.cpp
    runtime/src/iop/cdvdfsv.cpp)
target_include_directories(ps2runtime PUBLIC runtime/include)
target_include_directories(ps2runtime PRIVATE recomp)
target_compile_options(ps2runtime PRIVATE -Wall -Wextra)

set(PS2_WGPU_DIR "${CMAKE_SOURCE_DIR}/third_party/wgpu-native" CACHE PATH "wgpu-native release folder")
set(PS2_WGPU_LIB "")
if(WIN32 AND EXISTS "${PS2_WGPU_DIR}/lib/libwgpu_native.dll.a")
    set(PS2_WGPU_LIB "${PS2_WGPU_DIR}/lib/libwgpu_native.dll.a")
elseif(EXISTS "${PS2_WGPU_DIR}/lib/libwgpu_native.a")
    set(PS2_WGPU_LIB "${PS2_WGPU_DIR}/lib/libwgpu_native.a")
endif()
if(EMSCRIPTEN OR PS2_WGPU_LIB)
    set(PS2_GS_WGSL "${CMAKE_BINARY_DIR}/gs_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_GS_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/gs.wgsl -DOUT=${PS2_GS_WGSL} -DNAME=kGsShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/gs.wgsl cmake/embed.cmake)
    set(PS2_BLIT_WGSL "${CMAKE_BINARY_DIR}/blit_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_BLIT_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/blit.wgsl -DOUT=${PS2_BLIT_WGSL} -DNAME=kBlitShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/blit.wgsl cmake/embed.cmake)
    target_sources(ps2runtime PRIVATE runtime/src/gs/gpu/gpu.cpp "${PS2_GS_WGSL}" "${PS2_BLIT_WGSL}")
    target_compile_definitions(ps2runtime PUBLIC PS2_GPU)
    if(EMSCRIPTEN)
        target_compile_options(ps2runtime PUBLIC --use-port=emdawnwebgpu)
        target_link_options(ps2runtime PUBLIC --use-port=emdawnwebgpu)
    else()
        target_include_directories(ps2runtime PRIVATE "${PS2_WGPU_DIR}/include")
        if(WIN32)
            target_link_libraries(ps2runtime PUBLIC "${PS2_WGPU_LIB}")
        else()
            target_link_libraries(ps2runtime PUBLIC "${PS2_WGPU_LIB}" dl pthread m)
        endif()
        if(APPLE)
            target_link_libraries(ps2runtime PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreFoundation" "-framework IOKit" "-framework IOSurface" objc)
        endif()
    endif()
endif()

option(PS2_BUILD_TESTS "Build native synthetic runtime tests (no game data required)" OFF)
if(PS2_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()
    foreach(name IN ITEMS sif_scratchpad kernel_exit_delete_thread spu2_mix spu2_effects vu_clip_flag vu_exact memory_card console_clock gs_readback gs_batches gt3_initialization gt3_state)
        add_executable(${name}_test tests/${name}_test.cpp)
        target_include_directories(${name}_test PRIVATE runtime/src)
        target_link_libraries(${name}_test PRIVATE ps2runtime)
        if(WIN32 AND EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.dll")
            add_custom_command(TARGET ${name}_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${PS2_WGPU_DIR}/lib/wgpu_native.dll"
                "$<TARGET_FILE_DIR:${name}_test>")
        endif()
        add_test(NAME ${name} COMMAND ${name}_test)
    endforeach()
    add_test(NAME gs_readback_stepwise COMMAND gs_readback_test)
    set_tests_properties(gs_readback_stepwise PROPERTIES ENVIRONMENT "PS2_NO_SUSPEND=1")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME gt3_core COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/gt3_core_test.py")
    endif()
endif()

if(PS2_GENERATED)
    file(GLOB PS2_UNITS CONFIGURE_DEPENDS "${PS2_GENERATED}/*.cpp")
    add_library(ps2game STATIC ${PS2_UNITS})
    target_include_directories(ps2game PRIVATE "${PS2_GENERATED}")
    target_link_libraries(ps2game PUBLIC ps2runtime)
    target_compile_options(ps2game PRIVATE -Wno-unused-label -Wno-unused-variable)
    set(PS2_GAME_FLAGS "" CACHE STRING "Extra compiler flags for the translated game code, e.g. -O1 for a faster build")
    separate_arguments(PS2_GAME_FLAGS_LIST NATIVE_COMMAND "${PS2_GAME_FLAGS}")
    target_compile_options(ps2game PRIVATE ${PS2_GAME_FLAGS_LIST})
    if(EMSCRIPTEN)
        # The page's translation has many small files (scripts/web_units.py), and most of the time would go into reading the same header
        set(PS2_WHOLE_UNITS ${PS2_UNITS})
        list(FILTER PS2_WHOLE_UNITS EXCLUDE REGEX "/(m_.*_)?unit_[0-9A-F]+\\.cpp$")
        set_source_files_properties(${PS2_WHOLE_UNITS} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
        set_target_properties(ps2game PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 4)
    endif()

    if(EMSCRIPTEN)
        set(PS2_WEB_ELF "" CACHE FILEPATH "Game executable preloaded as /game/core.elf; leave empty to read it from the player's disc")
        set(PS2_WEB_DISC_ELF "" CACHE FILEPATH "Text file naming the disc's executable and its SHA-256, preloaded as /game/disc-elf.txt, for builds that read the executable from the player's disc")
        set(PS2_WEB_BOOT_FILE "" CACHE FILEPATH "Text file holding the argv[0] the game sees, preloaded as /game/boot.txt")
        set(PS2_WEB_PATCHES "" CACHE FILEPATH "Patch list the runtime writes into memory, preloaded as /game/patches.txt")
        set(PS2_WEB_HOT "" CACHE FILEPATH "The functions the game spends its time in and the batches it draws the most, preloaded as /game/hot.txt; scripts/web_hot.mjs finds them")
        add_executable(ps2web host/web.cpp)
        if(PS2_WEB_BOOT_FILE)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_BOOT_FILE}@/game/boot.txt\"")
        endif()
        if(PS2_WEB_PATCHES)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_PATCHES}@/game/patches.txt\"")
        endif()
        if(PS2_WEB_HOT)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_HOT}@/game/hot.txt\"")
        endif()
        if(PS2_WEB_ELF)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_ELF}@/game/core.elf\"")
        elseif(PS2_WEB_DISC_ELF)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_DISC_ELF}@/game/disc-elf.txt\"")
        else()
            message(FATAL_ERROR "the web build needs PS2_WEB_ELF (the executable to embed) or PS2_WEB_DISC_ELF (the disc executable it reads)")
        endif()
        target_link_libraries(ps2web PRIVATE ps2game ps2runtime)
        target_link_options(ps2web PRIVATE --profiling-funcs -sJSPI -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=335544320 -sPTHREAD_POOL_SIZE=2 -sALLOW_TABLE_GROWTH=1 -lidbfs.js -sSTACK_SIZE=16777216 -sENVIRONMENT=web
            -sEXPORTED_FUNCTIONS=_main,_ps2web_pad,_ps2web_pad_connected,_ps2web_resize,_ps2web_gpu_ms,_ps2web_frames,_ps2web_primitives,_ps2web_audio_ring,_ps2web_audio_queued_ms,_ps2web_audio_gaps,_ps2web_disc_waits,_ps2web_idle_ms,_ps2web_vu_interpreted,_ps2web_quick_state,_ps2web_heap_mb,_ps2web_video_options,_ps2web_stream,_ps2web_tick
            -sEXPORTED_RUNTIME_METHODS=callMain,addRunDependency,removeRunDependency,HEAPU8,ENV
            --pre-js ${CMAKE_SOURCE_DIR}/web/suspend.js --shell-file ${CMAKE_SOURCE_DIR}/web/shell.html)
        set(PS2_WEB_LINK_DEPENDS ${CMAKE_SOURCE_DIR}/web/shell.html ${CMAKE_SOURCE_DIR}/web/suspend.js)
        foreach(preloaded PS2_WEB_ELF PS2_WEB_DISC_ELF PS2_WEB_BOOT_FILE PS2_WEB_PATCHES PS2_WEB_HOT)
            if(${preloaded})
                list(APPEND PS2_WEB_LINK_DEPENDS "${${preloaded}}")
            endif()
        endforeach()
        set_target_properties(ps2web PROPERTIES SUFFIX ".html" LINK_DEPENDS "${PS2_WEB_LINK_DEPENDS}")
        return()
    endif()

    add_executable(ps2run host/main.cpp)
    target_link_libraries(ps2run PRIVATE ps2game ps2runtime)
    if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_sources(ps2run PRIVATE host/profile.cpp)
        target_compile_definitions(ps2run PRIVATE PS2_PROFILE)
    endif()
    if(WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32")
        list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32")
    endif()
    find_package(SDL2 QUIET)
    if(SDL2_FOUND AND NOT EMSCRIPTEN)
        target_sources(ps2run PRIVATE host/window.cpp)
        target_compile_definitions(ps2run PRIVATE PS2_WINDOW)
        target_link_libraries(ps2run PRIVATE SDL2::SDL2)
        if(WIN32)
            target_link_libraries(ps2run PRIVATE psapi)
            if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/bin/SDL2.dll")
                add_custom_command(TARGET ps2run POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_SOURCE_DIR}/third_party/SDL2/x86_64-w64-mingw32/bin/SDL2.dll"
                    "$<TARGET_FILE_DIR:ps2run>")
            endif()
        endif()
    endif()
    if(WIN32 AND NOT EMSCRIPTEN AND EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.dll")
        add_custom_command(TARGET ps2run POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PS2_WGPU_DIR}/lib/wgpu_native.dll"
            "$<TARGET_FILE_DIR:ps2run>")
    endif()
endif()
