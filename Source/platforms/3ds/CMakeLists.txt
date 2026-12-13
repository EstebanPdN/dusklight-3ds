cmake_minimum_required(VERSION 3.25)
project(dusklight_native_3ds LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(DUSK_EXPERIMENT_GC_SECTIONS "Request section garbage collection explicitly at link" OFF)
option(DUSK_EXPERIMENT_HOT_OPT "Build J3D at -O3 and align hot GX stream/processor loops" OFF)
option(DUSK_EXPERIMENT_MATH_LTO "Use LTO within the native matrix and vector library" OFF)
option(DUSK_EXPERIMENT_HOT_ORDER "Place selected hot GX and J3D sections together at link" OFF)
# Profile-guided optimization from a console run (runtime/pgo.hpp; the block
# after DUSK_PICA_GAME_DRAW below).
set(DUSK_PGO "" CACHE STRING "Profile-guided optimization: empty, generate or use")
set_property(CACHE DUSK_PGO PROPERTY STRINGS "" generate use)
if(DUSK_PGO AND NOT DUSK_PGO STREQUAL "generate" AND NOT DUSK_PGO STREQUAL "use")
    message(FATAL_ERROR "DUSK_PGO is '${DUSK_PGO}': leave it empty or give generate or use")
endif()
# Enums are int-sized, as the game code assumes (its GameCube original and the
# PC port): it reads enums out of file data and keeps out-of-range values in
# them. devkitARM defaults to -fshort-enums, which made every such read zero
# (the cutscene camera lost its interpolation and stepped from key to key).
# libctru and Citro3D stay prebuilt with short enums: runtime/ctru_abi.hpp
# mirrors their few structs whose layout differs.
add_compile_options(-fno-short-enums)
add_link_options(-Wl,--no-enum-size-warning)
get_filename_component(DUSK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
get_filename_component(WORKSPACE "${DUSK_ROOT}/.." ABSOLUTE)
set(DEVKITPRO "/opt/devkitpro" CACHE PATH "Existing devkitPro installation")
find_program(THREEDSXTOOL 3dsxtool HINTS "${DEVKITPRO}/tools/bin" REQUIRED)
find_program(SMDHTOOL smdhtool HINTS "${DEVKITPRO}/tools/bin" REQUIRED)
find_program(PICASSO picasso HINTS "${DEVKITPRO}/tools/bin" REQUIRED)
# Every compiled shader must pass the console output rule before it is used:
# all four components of each output register written on every path to END
# (the PICA never finishes such a vertex on a New 3DS; Azahar accepts it).
find_program(DUSK_SHADER_PYTHON python3 REQUIRED)
get_filename_component(DUSK_SHADER_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/check_pica_shader.py" ABSOLUTE)

# Independent native renderer. The game-model integration option below links
# this library and redirects real packet entrypoints; asset/input migration is
# incomplete. Building this target alone never creates a game executable.
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/native/scene.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" native/scene.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene_shader.cpp" -DSYMBOL=native_scene_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/native_scene.shbin" embed_shader.cmake VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/native/scene_rigid.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" native/scene_rigid.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid_shader.cpp" -DSYMBOL=native_scene_rigid_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid.shbin" embed_shader.cmake VERBATIM)
foreach(native_variant IN ITEMS uv rigid_uv projective rigid_projective)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin"
        COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin.unchecked"
            "${CMAKE_CURRENT_SOURCE_DIR}/native/scene_${native_variant}.v.pica"
        COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin.unchecked"
        COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin"
        DEPENDS "${DUSK_SHADER_CHECK}" "native/scene_${native_variant}.v.pica" VERBATIM)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}_shader.cpp"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}_shader.cpp"
            "-DSYMBOL=native_scene_${native_variant}_shader" -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/native_scene_${native_variant}.shbin" embed_shader.cmake VERBATIM)
endforeach()
add_library(dusk_pica_engine STATIC EXCLUDE_FROM_ALL
    native/contracts.cpp native/renderer.cpp native/quad_batch.cpp native/pack.cpp native/texture_pack.cpp native/material_pack.cpp native/model.cpp native/model_plan.cpp native/scene.cpp native/pose.cpp native/game_draw.cpp native/game_source.cpp native/asset_pack.cpp native/game_assets.cpp native/camera.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/native_scene_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid_shader.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/native_scene_uv_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid_uv_shader.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/native_scene_projective_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/native_scene_rigid_projective_shader.cpp")
target_include_directories(dusk_pica_engine PRIVATE "${DEVKITPRO}/libctru/include")
target_compile_options(dusk_pica_engine PRIVATE -O2 -ffunction-sections -fdata-sections
    -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fstack-usage)

add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/preview.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" preview.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/preview_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/preview.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/preview_shader.cpp" -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/preview.shbin" embed_shader.cmake VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/gx_color.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" gx_color.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_color_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_color_shader.cpp" -DSYMBOL=gx_color_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gx_color.shbin" embed_shader.cmake VERBATIM)

add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" gx_rigid.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_shader.cpp" -DSYMBOL=gx_rigid_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid.shbin" embed_shader.cmake VERBATIM)

# The general multi-texture program first (program 0), then its variants in the
# order of runtime/gx_vertex_variant.hpp (vertexVariants), then their shared
# parts: one binary, so that a change of variant sends no shader code
# (Citro3D sends the code only for another binary; the vertex unit holds 512
# words for all of them, picasso refuses more).
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt.v.pica" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt_tex_fog.v.pica" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt_tex_ramp.v.pica" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt_projected_ramp.v.pica" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt_projected_tex2.v.pica" "${CMAKE_CURRENT_SOURCE_DIR}/gx_rigid_mt_parts.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" gx_rigid_mt.v.pica gx_rigid_mt_tex_fog.v.pica gx_rigid_mt_tex_ramp.v.pica gx_rigid_mt_projected_ramp.v.pica
        gx_rigid_mt_projected_tex2.v.pica gx_rigid_mt_parts.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt_shader.cpp" -DSYMBOL=gx_rigid_mt_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt.shbin" embed_shader.cmake VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin"
    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/gx_caster.v.pica"
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin.unchecked"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin"
    DEPENDS "${DUSK_SHADER_CHECK}" gx_caster.v.pica VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gx_caster_shader.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/gx_caster_shader.cpp" -DSYMBOL=gx_caster_shader -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
    DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gx_caster.shbin" embed_shader.cmake VERBATIM)

add_library(dusk_native_kernel OBJECT
    runtime/video_retrace.cpp
    runtime/bootstrap.cpp
    runtime/archive_bootstrap.cpp runtime/dvd_provider.cpp
    runtime/jas_critical_section.cpp
    runtime/audio_control.cpp
    runtime/pad_mapping.cpp runtime/pad_clamp.cpp runtime/pad_native.cpp runtime/pad_bootstrap.cpp
    "${DUSK_ROOT}/libs/JSystem/src/JUtility/JUTGamePad.cpp"
    "${DUSK_ROOT}/src/m_Do/m_Do_controller_pad.cpp"
    runtime/game_clock_native.cpp runtime/stage_data.cpp "${DUSK_ROOT}/src/dusk/game_clock.cpp"
    "${DUSK_ROOT}/src/helpers/offset_ptr.cpp"
    gx_api.cpp j2d_probe.cpp j2d_picture_probe.cpp
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DGrafContext.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DOrthoGraph.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DPicture.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DPane.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DScreen.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J2DGraph/J2DManage.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JUtility/JUTTexture.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DTexture.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DGD.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JUtility/JUTPalette.cpp"
    "${DUSK_ROOT}/src/helpers/string.cpp"
    "${DUSK_ROOT}/src/dusk/version.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JSupport/JSUList.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRHeap.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRExpHeap.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRSolidHeap.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRArchivePri.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRArchivePub.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRMemArchive.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRFileLoader.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRFileFinder.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRDvdFile.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRDecomp.cpp"
    "${DUSK_ROOT}/libs/JSystem/src/JKernel/JKRDisposer.cpp")
target_include_directories(dusk_native_kernel PRIVATE
    "${DUSK_ROOT}/include" "${DUSK_ROOT}/libs/JSystem/include"
    "${DUSK_ROOT}/extern/aurora/include" "${DUSK_ROOT}/extern/aurora/include/dolphin"
    "${DUSK_ROOT}/sdk/include" "${DUSK_ROOT}/src" "${DEVKITPRO}/libctru/include")
target_compile_definitions(dusk_native_kernel PRIVATE TARGET_PC=1 DUSK_TARGET_3DS=1
    DUSK_BUILDING_GAME=1 VERSION=0 PARTIAL_DEBUG=1 AVOID_UB=1 MTX_USE_PS=1)
target_compile_options(dusk_native_kernel PRIVATE
    "SHELL:-include \"${DUSK_ROOT}/extern/aurora/include/dolphin/types.h\""
    "SHELL:-include \"${DUSK_ROOT}/include/global.h\""
    -Wno-multichar -Wno-deprecated-declarations)



add_library(dusk_native_math OBJECT
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/mtx/mtx.c"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/mtx/mtx44.c"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/mtx/mtxvec.c"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/mtx/vec.c"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/mtx/quat.c")
target_include_directories(dusk_native_math PRIVATE "${DUSK_ROOT}/extern/aurora/include")
target_compile_definitions(dusk_native_math PRIVATE TARGET_PC=1 DUSK_TARGET_3DS=1 MTX_USE_PS=1)

# Original Aurora command parsing/batching, without desktop GPU dependencies.
add_library(dusk_native_display_list OBJECT
    runtime/gd_native.cpp
    runtime/gx_rigid_decode.cpp runtime/gx_vertex_decode.cpp
    runtime/gx_vertex_transform.cpp
    runtime/gx_geometry.cpp
    runtime/gx_gpu_geometry.cpp
    runtime/gx_geometry_pack.cpp
    runtime/gx_texture_commands.cpp
    runtime/gx_texture_cache.cpp
    runtime/gx_raster_plan.cpp
    runtime/gx_raster_color.cpp
    gx_command_draw.cpp gx_command_probe.cpp
    runtime/gx_commands.cpp
    runtime/gx_worker.cpp
    runtime/native_packets.cpp
    runtime/packet_tape.cpp
    runtime/pica_blocks.cpp
    runtime/link_pica.cpp
    runtime/gx_stream.cpp
    runtime/gx_transform_commands.cpp
    runtime/gx_vertex_commands.cpp
    runtime/gx_lighting_commands.cpp
    runtime/gx_light_objects.cpp
    runtime/gx_queries.cpp
    runtime/gx_tev_commands.cpp
    runtime/gx_pixel_commands.cpp
    runtime/gx_initial_state.cpp
    runtime/gx_gpu_sync.cpp
    runtime/gx_framebuffer_scale.cpp
    runtime/gx_framebuffer.cpp runtime/gx_framebuffer_api.cpp
    runtime/gx_copy_pixels.cpp runtime/fused_color.cpp runtime/gx_copy_execution.cpp runtime/copy_lifecycle_probe.cpp
    runtime/gx_misc.cpp
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/thp/THPDec.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/thp/THPAudio.cpp"
    runtime/gx_copy_commands.cpp
    runtime/gx_material.cpp
    runtime/gx_pica_material.cpp
    gx_command_api.cpp
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/gd/GDGeometry.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/gd/GDTev.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/gd/GDIndirect.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/dolphin/gx/GXDraw.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/gx/dl.cpp"
    "${DUSK_ROOT}/extern/aurora/lib/gx/attr_fmt.cpp")
target_include_directories(dusk_native_display_list PRIVATE "${DUSK_ROOT}/extern/aurora/include"
    "${DUSK_ROOT}/extern/aurora/include/dolphin" "${DUSK_ROOT}/libs/JSystem/include")
target_compile_definitions(dusk_native_display_list PRIVATE TARGET_PC=1 DUSK_TARGET_3DS=1)

add_executable(dusklight-native
    main.cpp diagnostics.cpp preview.cpp gx_pica.cpp gx_texture_pica.cpp gx_material_pica.cpp gx_geometry_pica.cpp
    runtime/gx_state.cpp runtime/gx_pica_math.cpp runtime/gx_pica_tev.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/gx_color_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/gx_rigid_mt_shader.cpp" "${CMAKE_CURRENT_BINARY_DIR}/gx_caster_shader.cpp" runtime/disc.cpp runtime/dump_io.cpp runtime/developer_script.cpp runtime/title_screen.cpp
    runtime/resource_archive.cpp runtime/texture_ia8.cpp runtime/texture_i4.cpp runtime/texture_gx.cpp "${CMAKE_CURRENT_BINARY_DIR}/preview_shader.cpp"
    runtime/os_sync.cpp runtime/os_thread.cpp runtime/thread_backend_ctru.cpp runtime/loader_core.cpp runtime/eh_globals.cpp
    runtime/os_time.cpp runtime/os_arena.cpp runtime/primitives_ctru.cpp runtime/video_retrace_ctru.cpp runtime/gpu_sync_ctru.cpp runtime/gpu_list_capture_ctru.cpp runtime/gx_worker_ctru.cpp runtime/gx_front_ctru.cpp runtime/gx_front_wrap.cpp runtime/gpu_canary_ctru.cpp runtime/hud_tape_ctru.cpp runtime/screen_tape_ctru.cpp runtime/core_probe_ctru.cpp runtime/core_idle_ctru.cpp runtime/durable_file_ctru.cpp runtime/freeze_guard_ctru.cpp
    runtime/gx_framebuffer_ctru.cpp runtime/font_pages.cpp runtime/font_batch.cpp runtime/texture_resources.cpp
    runtime/os_system.cpp runtime/os_system_ctru.cpp runtime/video_mode.cpp
    $<TARGET_OBJECTS:dusk_native_kernel> $<TARGET_OBJECTS:dusk_native_math>
    $<TARGET_OBJECTS:dusk_native_display_list>)
set_target_properties(dusklight-native PROPERTIES SUFFIX ".elf")
# SDK structs whose layout depends on the enum size are read through
# runtime/ctru_abi.hpp only; a direct member access fails the build here.
get_filename_component(DUSK_ABI_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/check_ctru_abi.py" ABSOLUTE)
add_custom_target(dusk_check_ctru_abi
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_ABI_CHECK}" "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Checking SDK struct access (enum size boundary)" VERBATIM)
add_dependencies(dusklight-native dusk_check_ctru_abi)
# The exact check behind the name gate (P31): the compiler, with every moved SDK
# member renamed in a shadow copy of the headers, compiles each platform source
# with its flags from this build's compile_commands.json. About 7 s; it runs
# again only when a platform source, an SDK header list or the gate changes.
# It needs clang (the layout oracle targets armv6k); without clang it is left
# out with a note and the name gate above still runs. forge.test protocol builds
# turn it off (DUSK_CTRU_ABI_EXACT=OFF): the forge port adds <3ds/svc.h> to two
# game sources for its trace timers, which the exact check refuses outside
# Source/platforms/3ds.
option(DUSK_CTRU_ABI_EXACT "Run the exact SDK struct check (test_ctru_abi_gate.py) before linking" ON)
find_program(DUSK_ABI_CLANG clang)
if(DUSK_ABI_CLANG AND DUSK_CTRU_ABI_EXACT)
    get_filename_component(DUSK_ABI_EXACT "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/test_ctru_abi_gate.py" ABSOLUTE)
    file(GLOB_RECURSE DUSK_ABI_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/*.h")
    list(FILTER DUSK_ABI_SOURCES EXCLUDE REGEX "/tests/")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ctru_abi_exact.stamp"
        COMMAND ${CMAKE_COMMAND} -E env "DEVKITPRO=${DEVKITPRO}"
                "${DUSK_SHADER_PYTHON}" -I "${DUSK_ABI_EXACT}" --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
        COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_CURRENT_BINARY_DIR}/ctru_abi_exact.stamp"
        DEPENDS ${DUSK_ABI_SOURCES} "${DUSK_ABI_EXACT}" "${DUSK_ABI_CHECK}"
        COMMENT "Checking SDK struct access exactly (enum size boundary, compiler)" VERBATIM)
    add_custom_target(dusk_check_ctru_abi_exact DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/ctru_abi_exact.stamp")
    add_dependencies(dusklight-native dusk_check_ctru_abi_exact)
else()
    message(STATUS "exact SDK struct check (test_ctru_abi_gate.py) left out: clang missing or DUSK_CTRU_ABI_EXACT=OFF")
endif()
# Code that runs once per vertex must be part of its loop. Whether the
# compiler inlines it depends on the size of the code around it, so the linked
# image is what is checked (three silent regressions while Alpha 9 was written).
get_filename_component(DUSK_INLINING_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/check_hot_inlining.py" ABSOLUTE)
add_custom_command(TARGET dusklight-native POST_BUILD
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_INLINING_CHECK}" "${CMAKE_NM}" "$<TARGET_FILE:dusklight-native>"
    COMMENT "Checking that per-vertex code is inlined" VERBATIM)
get_filename_component(DUSK_HOT_TLS_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/check_hot_tls.py" ABSOLUTE)
set_property(TARGET dusklight-native APPEND PROPERTY LINK_DEPENDS "${DUSK_HOT_TLS_CHECK}")
# A profile-guided build inlines by its counts, so a body's call sites say
# nothing about its hot path any more: there the check only reports.
set(DUSK_HOT_TLS_MODE "")
if(DUSK_PGO STREQUAL "use")
    set(DUSK_HOT_TLS_MODE "--report")
endif()
add_custom_command(TARGET dusklight-native POST_BUILD
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_HOT_TLS_CHECK}" ${DUSK_HOT_TLS_MODE} "${CMAKE_OBJDUMP}" "$<TARGET_FILE:dusklight-native>"
    COMMENT "Checking thread-pointer call budgets in hot code" VERBATIM)
# Every exception-state access of libstdc++ goes to the per-thread block of
# runtime/eh_globals.cpp: concurrent unwinds (the worker barrier at exit)
# aborted on the console with the shared one (Alpha 13, Alpha 15).
get_filename_component(DUSK_EH_GLOBALS_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds/check_eh_globals.py" ABSOLUTE)
add_custom_command(TARGET dusklight-native POST_BUILD
    COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_EH_GLOBALS_CHECK}" "$<TARGET_FILE:dusklight-native>"
    COMMENT "Checking that C++ exception state is per thread" VERBATIM)
target_include_directories(dusklight-native PRIVATE
    "${DUSK_ROOT}/include" "${DUSK_ROOT}/extern/aurora/include" "${DUSK_ROOT}/src" "${DEVKITPRO}/libctru/include")
target_compile_definitions(dusklight-native PRIVATE TARGET_PC=1 DUSK_TARGET_3DS=1 DUSK_NATIVE_THREAD_RUNTIME=1)
# -fno-math-errno: sqrtf becomes the VFP instruction instead of a call into
# newlib's bit-by-bit routine (both round correctly, so results are equal);
# the original game sources, which take these options from the kernel target
# below, normalize vectors and measure distances in every actor.
foreach(target dusk_native_kernel dusk_native_math dusk_native_display_list dusklight-native)
    target_compile_options(${target} PRIVATE -O2 -g -mword-relocations
        -ffunction-sections -fdata-sections -fno-strict-aliasing -fno-math-errno)
endforeach()
# The native GX translation runs per draw and per vertex; small fixed loops
# must unroll on the ARM11. Original game sources keep their -O2 build.
# DUSK_NATIVE_O2 (a trial, off): the same targets at the game's -O2; with a
# console profile GCC knows the hot loops, and two sample files are 15 %
# shorter (alpha33-host/pgo_size_probe.py).
option(DUSK_NATIVE_O2 "Compile the native translation at -O2 instead of -O3" OFF)
if(NOT DUSK_NATIVE_O2)
    foreach(target dusk_native_math dusk_native_display_list dusklight-native)
        target_compile_options(${target} PRIVATE -O3 -fno-math-errno)
    endforeach()
endif()
target_link_directories(dusklight-native PRIVATE "${DEVKITPRO}/libctru/lib")
set(dusk_3dsx_specs 3dsx.specs)
if(DUSK_EXPERIMENT_HOT_ORDER OR DUSK_PGO STREQUAL "use")
    set(hot_order "${CMAKE_CURRENT_SOURCE_DIR}/compile/hot_functions.ld")
    foreach(sdk_file IN ITEMS ld specs)
        execute_process(COMMAND "${CMAKE_C_COMPILER}" "-print-file-name=3dsx.${sdk_file}"
            OUTPUT_VARIABLE sdk_${sdk_file} OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${hot_order}" "${sdk_ld}" "${sdk_specs}")
    set(hot_sections "")
    if(DUSK_EXPERIMENT_HOT_ORDER)
        file(READ "${hot_order}" hot_sections)
    endif()
    if(DUSK_PGO STREQUAL "use")
        # The SDK script takes every .text.* in the objects' order. With a
        # profile GCC names its sections by how the code ran: what never ran
        # and the cold halves of hot functions (.text.unlikely), then the hot
        # code in one piece (.text.hot), as GNU ld's own scripts order them.
        string(APPEND hot_sections "\n\t\t*(.text.unlikely .text.*_unlikely .text.unlikely.*)"
            "\n\t\t*(.text.startup .text.startup.*)\n\t\t*(.text.hot .text.hot.*)")
    endif()
    file(READ "${sdk_ld}" sdk_script)
    file(READ "${sdk_specs}" sdk_driver)
    string(FIND "${sdk_script}" "*(.text.*)" text_sections)
    string(FIND "${sdk_driver}" "3dsx.ld%s" driver_script)
    if(text_sections LESS 0 OR driver_script LESS 0)
        message(FATAL_ERROR "Cannot locate the SDK's ordinary text input sections or 3dsx.ld spec")
    endif()
    # Keep the SDK startup first at the .code entry address. Insert only
    # before the wildcard for ordinary function sections.
    string(REPLACE "*(.text.*)" "${hot_sections}\n\t\t*(.text.*)" ordered_script "${sdk_script}")
    string(REPLACE "3dsx.ld%s" "dusk-ordered-3dsx.ld" ordered_driver "${sdk_driver}")
    set(dusk_3dsx_specs "${CMAKE_CURRENT_BINARY_DIR}/dusk-ordered-3dsx.specs")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dusk-ordered-3dsx.ld" CONTENT "${ordered_script}")
    file(GENERATE OUTPUT "${dusk_3dsx_specs}" CONTENT "${ordered_driver}")
    set_property(TARGET dusklight-native APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_BINARY_DIR}/dusk-ordered-3dsx.ld" "${dusk_3dsx_specs}")
endif()
target_link_options(dusklight-native PRIVATE "-specs=${dusk_3dsx_specs}"
    "-Wl,--wrap=GX_BindQueue"
    "-Wl,--wrap=GX_ProcessCommandList"
    "-Wl,--wrap=C3D_DrawElements"
    "-Wl,--wrap=gfxScreenSwapBuffers"
    # main.cpp: report silent process ends (abort, exit, _exit) in the log.
    "-Wl,--wrap=__assert_func"
    "-Wl,--wrap=abort"
    "-Wl,--wrap=exit"
    "-Wl,--wrap=_exit"
    # runtime/disc.cpp: every SD read call timed by size (Native SD file reads).
    "-Wl,--wrap=FSFILE_Read"
    # runtime/freeze_guard_ctru.cpp: a finished SD write of the game thread is progress for the freeze guard.
    "-Wl,--wrap=FSFILE_Write"
    # runtime/eh_globals.cpp: the C++ exception state per thread (libstdc++
    # falls back to one block for the process without pthread keys).
    "-Wl,--wrap=__cxa_get_globals"
    "-Wl,--wrap=__cxa_get_globals_fast"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.map")
if(DUSK_EXPERIMENT_GC_SECTIONS)
    # Current devkitARM's 3dsx.specs already supplies this flag.
    target_link_options(dusklight-native PRIVATE "-Wl,--gc-sections")
endif()
if(DUSK_EXPERIMENT_MATH_LTO)
    # Only the pure Dolphin matrix, vector and quaternion sources are LTO
    # input. Their symbols are absent from the GX/SDK --wrap lists. Retain
    # native objects for inspection by the shared-state build gates.
    target_compile_options(dusk_native_math PRIVATE -flto -ffat-lto-objects)
    target_link_options(dusklight-native PRIVATE -flto=5)
endif()
# The second painter (runtime/gx_front_wrap.cpp): every GX entry point the
# game reaches is wrapped. The names are read from the wrapper file's FRONT_
# lines, so the list and the wrappers cannot part.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx_front_wrap.cpp" gx_front_lines REGEX "^FRONT_[A-Z0-9]+\\([A-Za-z_][A-Za-z0-9_]*")
set(gx_front_wraps "")
foreach(line IN LISTS gx_front_lines)
    string(REGEX REPLACE "^FRONT_[A-Z0-9]+\\(([A-Za-z_][A-Za-z0-9_]*).*" "\\1" name "${line}")
    list(APPEND gx_front_wraps "-Wl,--wrap=${name}")
endforeach()
list(REMOVE_DUPLICATES gx_front_wraps)
list(LENGTH gx_front_wraps gx_front_wrap_count)
message(STATUS "Second painter: ${gx_front_wrap_count} GX entry points wrapped")
target_link_options(dusklight-native PRIVATE ${gx_front_wraps})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx_front_wrap.cpp")
# Its wrappers and thread are built for size: the executable's static size
# has no room to spare (main.cpp: code, data and the 100 MiB of heaps fill the
# New 3DS application region; Alpha 26 saw a build 56 KiB over it fail to
# start), and the second painter is off unless chosen.
set_source_files_properties(runtime/gx_front_wrap.cpp runtime/gx_front_ctru.cpp PROPERTIES COMPILE_OPTIONS "-Os")
# The texture registry's state and queries (a few hundred calls a picture,
# none per vertex) at the game's own -O2: the second painter's written-object
# views took it 14 KiB up at -O3.
set_source_files_properties(runtime/gx_state.cpp PROPERTIES COMPILE_OPTIONS "-O2")
# Keep the pinned queue body unchanged. A strong public IRQ forwarding gate is
# necessary: --wrap cannot intercept the event TU's co-located weak default.
set_source_files_properties(runtime/ctru_gxqueue.c PROPERTIES
    COMPILE_DEFINITIONS "gxCmdQueueInterrupt=duskOriginalGxCmdQueueInterrupt")
target_sources(dusklight-native PRIVATE runtime/ctru_gxqueue.c)
target_link_libraries(dusklight-native PRIVATE citro3d ctru m)
# Packaging consumes only the owner-supplied icon. No ISO, cache or ROMFS content.
set(ICON "${WORKSPACE}/assets/3ds/icon-48.png" CACHE FILEPATH "Owner-supplied icon")
option(DUSK_GAME_DIAGNOSTICS "Boot the game with the test console on the lower screen" OFF)
set(release_header "${CMAKE_CURRENT_SOURCE_DIR}/runtime/release.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${release_header}")
if(DUSK_GAME_STARTUP)
    file(STRINGS "${release_header}" release_name REGEX "^#define DUSKLIGHT_RELEASE_UPPER ")
    string(REPLACE "#define DUSKLIGHT_RELEASE_UPPER " "" release_name "${release_name}")
    string(REPLACE "\"" "" release_name "${release_name}")
    set(smdh_title "DuskLight ${release_name}")
    set(smdh_description "${release_name}")
    if(DUSK_GAME_DIAGNOSTICS)
        set(smdh_description "START+SELECT: Test everything, A: capture")
    endif()
else()
    set(smdh_title "Dusklight New3DS")
    set(smdh_description "Native diagnostic bootstrap - not gameplay")
endif()
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.smdh"
    COMMAND "${SMDHTOOL}" --create "${smdh_title}" "${smdh_description}"
        "Twilit Realm / local port" "${ICON}" "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.smdh"
    DEPENDS "${ICON}" "${release_header}" "${CMAKE_CURRENT_LIST_FILE}" VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.3dsx"
    COMMAND "${THREEDSXTOOL}" "$<TARGET_FILE:dusklight-native>"
        "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.3dsx"
        "--smdh=${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.smdh"
    DEPENDS dusklight-native "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.smdh" VERBATIM)
add_custom_target(native_3dsx ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/dusklight-native.3dsx")

option(DUSK_COMMAND_PROBE_STARTUP "Start in synthetic native command/GPU diagnostic" OFF)
if(DUSK_COMMAND_PROBE_STARTUP)
    target_compile_definitions(dusklight-native PRIVATE DUSK_COMMAND_PROBE_STARTUP=1)
endif()

# Optional bounded admission run exercises normal GPU/worker destruction.
# The interactive diagnostic and original game retain their normal lifetime.
set(DUSK_DIAGNOSTIC_EXIT_FRAMES "0" CACHE STRING "Diagnostic frames before normal exit; 0 disables")
if(NOT DUSK_DIAGNOSTIC_EXIT_FRAMES MATCHES "^[0-9]+$")
    message(FATAL_ERROR "DUSK_DIAGNOSTIC_EXIT_FRAMES must be an integer")
endif()
if(DUSK_DIAGNOSTIC_EXIT_FRAMES GREATER 0)
    if(DUSK_DIAGNOSTIC_EXIT_FRAMES LESS 600 OR DUSK_DIAGNOSTIC_EXIT_FRAMES GREATER 3600)
        message(FATAL_ERROR "Bounded diagnostic admission requires 600..3600 frames")
    endif()
    if(NOT DUSK_COMMAND_PROBE_STARTUP)
        message(FATAL_ERROR "Bounded diagnostic requires the alternating command/J2D probe")
    endif()
    target_compile_definitions(dusklight-native PRIVATE DUSK_DIAGNOSTIC_EXIT_FRAMES=${DUSK_DIAGNOSTIC_EXIT_FRAMES})
endif()

option(DUSK_SCENE_TEXTURES "Render original Ordon material commands" ON)
option(DUSK_SCENE_STARTUP "Load original Ordon scene on native target" OFF)
if(DUSK_SCENE_STARTUP AND DUSK_DIAGNOSTIC_EXIT_FRAMES GREATER 0)
    message(FATAL_ERROR "Bounded diagnostic admission cannot replace original scene lifetime")
endif()
if(DUSK_SCENE_STARTUP)
    target_compile_definitions(dusklight-native PRIVATE DUSK_SCENE_STARTUP=1)
    if(DUSK_SCENE_TEXTURES)
        target_compile_definitions(dusk_native_kernel PRIVATE DUSK_SCENE_TEXTURES=1)
    endif()
    target_sources(dusk_native_kernel PRIVATE scene_bootstrap.cpp runtime/j3d_presentation.cpp
        "${DUSK_ROOT}/libs/JSystem/src/JUtility/JUTNameTab.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JMath/JMath.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JMath/JMATrigonometric.cpp"
        "${DUSK_ROOT}/extern/aurora/lib/dolphin/gd/GDLight.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DDrawBuffer.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DMatBlock.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DMaterial.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DPacket.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DShape.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DShapeDraw.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DShapeMtx.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DStruct.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DSys.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DTevs.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DTransform.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/J3DVertex.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DAnimation.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DCluster.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DJoint.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DJointTree.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DMaterialAnm.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DMaterialAttach.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DModel.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DModelData.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DMtxBuffer.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DShapeTable.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/J3DSkinDeform.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DAnmLoader.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DClusterLoader.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DJointFactory.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DMaterialFactory.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DMaterialFactory_v21.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DModelLoader.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DModelLoaderCalcSize.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphLoader/J3DShapeFactory.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DU/J3DUClipper.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DU/J3DUDL.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DU/J3DUFur.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DU/J3DUMotion.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DU/J3DUShadow.cpp"
)
endif()

if(DUSK_EXPERIMENT_HOT_OPT)
    file(GLOB hot_j3d_sources CONFIGURE_DEPENDS
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphBase/*.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/J3DGraphAnimator/*.cpp")
    set_property(SOURCE ${hot_j3d_sources} APPEND PROPERTY COMPILE_OPTIONS "-O3")
    # These two translation units already use -O3 in dusk_native_display_list.
    set_property(SOURCE runtime/gx_stream.cpp runtime/gx_commands.cpp
        APPEND PROPERTY COMPILE_OPTIONS "-falign-loops=16")
endif()

option(DUSK_SCENE_ENVIRONMENT_STARTUP "Link original environment owners and initialize room light state" OFF)
if(DUSK_SCENE_ENVIRONMENT_STARTUP)
    if(NOT DUSK_SCENE_STARTUP OR NOT DUSK_SCENE_TEXTURES)
        message(FATAL_ERROR "Original environment startup requires the material scene build")
    endif()
    get_target_property(kernel_sources dusk_native_kernel SOURCES)
    get_target_property(math_sources dusk_native_math SOURCES)
    get_target_property(display_sources dusk_native_display_list SOURCES)
    set(existing_sources ${kernel_sources} ${math_sources} ${display_sources})
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/compile/environment_sources.json" environment_manifest)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/compile/environment_sources.json")
    string(JSON environment_count LENGTH "${environment_manifest}" sources)
    math(EXPR environment_last "${environment_count} - 1")
    set(environment_sources)
    foreach(index RANGE 0 ${environment_last})
        string(JSON relative GET "${environment_manifest}" sources ${index} path)
        set(source "${DUSK_ROOT}/${relative}")
        if(NOT source IN_LIST existing_sources)
            list(APPEND environment_sources "${source}")
        endif()
    endforeach()
    add_library(dusk_original_environment STATIC ${environment_sources})
    foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
        get_target_property(value dusk_native_kernel ${property})
        set_target_properties(dusk_original_environment PROPERTIES ${property} "${value}")
    endforeach()
    target_include_directories(dusk_original_environment PRIVATE "${DUSK_ROOT}/assets/GZ2E01")
    target_compile_definitions(dusk_native_kernel PRIVATE DUSK_SCENE_ENVIRONMENT_STARTUP=1)
    # Retain the actual environment/material providers and their constructors.
    # This option does not claim complete world or player startup.
    target_link_options(dusklight-native PRIVATE
        "-Wl,-u,_Z15dKy_tevstr_initP12dKy_tevstr_cah"
        "-Wl,-u,_ZN18dScnKy_env_light_c11setLight_bgEP12dKy_tevstr_cP10GXColorS10S3_PfS4_"
        "-Wl,-u,_ZN18dScnKy_env_light_c25setLightTevColorType_MAJIEP12J3DModelDataP12dKy_tevstr_c")
    target_link_libraries(dusklight-native PRIVATE dusk_original_environment citro3d ctru m)
endif()


option(DUSK_SCENE_FOG_INSPECTION "Inspect original scene textures with fog explicitly omitted; not gameplay" OFF)
if(DUSK_SCENE_FOG_INSPECTION)
    if(NOT DUSK_SCENE_ENVIRONMENT_STARTUP)
        message(FATAL_ERROR "Fog inspection requires the original scene environment")
    endif()
    target_compile_definitions(dusk_native_kernel PRIVATE DUSK_SCENE_FOG_INSPECTION=1)
endif()

# This gate requires an actual final executable link of the original process,
# player, camera and play-scene roots. Missing actors/services are linker errors;
# no profile substitutions or successful no-op game callbacks are supplied.
option(DUSK_GAMEPLAY_LINK_GATE "Require original gameplay roots at executable link; not gameplay acceptance" OFF)
option(DUSK_GAME_STARTUP "Run original machine/process startup and game loop" OFF)
set(DUSK_PROFILE_LINK_SELECTION "" CACHE FILEPATH "Private profile selection for bounded native LINK probe; empty retains full game")
if(DUSK_PROFILE_LINK_SELECTION AND NOT DUSK_GAMEPLAY_LINK_GATE)
    message(FATAL_ERROR "Bounded original-profile link probe requires the gameplay link gate")
endif()
if(DUSK_GAMEPLAY_LINK_GATE)
    # Full original owners replace the diagnostic-only JUT console/panic adapters.
    set_property(SOURCE runtime/bootstrap.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS DUSK_NATIVE_ORIGINAL_JUT=1)
    if(NOT DUSK_SCENE_ENVIRONMENT_STARTUP)
        message(FATAL_ERROR "Gameplay link gate requires the original scene/environment owners")
    endif()
    get_target_property(environment_sources dusk_original_environment SOURCES)
    list(APPEND existing_sources ${environment_sources})
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/compile/gameplay_sources.json" gameplay_manifest)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/compile/gameplay_sources.json")
    string(JSON gameplay_count LENGTH "${gameplay_manifest}" sources)
    math(EXPR gameplay_last "${gameplay_count} - 1")
    set(gameplay_sources)
    foreach(index RANGE 0 ${gameplay_last})
        string(JSON relative GET "${gameplay_manifest}" sources ${index} path)
        set(source "${DUSK_ROOT}/${relative}")
        if(NOT source IN_LIST existing_sources)
            list(APPEND gameplay_sources "${source}")
        endif()
    endforeach()
    if(DUSK_PROFILE_LINK_SELECTION)
        find_program(DUSK_HOST_PYTHON python3 REQUIRED)
        set(profile_generator "${WORKSPACE}/Tools/3ds/generate_profile_link_probe.py")
        set(profile_list "${DUSK_ROOT}/src/f_pc/f_pc_profile_lst.cpp")
        set(probe_source "${CMAKE_CURRENT_BINARY_DIR}/bounded_original_profiles.cpp")
        execute_process(COMMAND "${DUSK_HOST_PYTHON}" "${profile_generator}"
            --selection "${DUSK_PROFILE_LINK_SELECTION}" --output "${probe_source}"
            RESULT_VARIABLE profile_result OUTPUT_VARIABLE profile_output ERROR_VARIABLE profile_error)
        if(NOT profile_result EQUAL 0)
            message(FATAL_ERROR "Original-profile probe generation failed: ${profile_error}")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${profile_generator}" "${profile_list}" "${DUSK_PROFILE_LINK_SELECTION}")
        list(REMOVE_ITEM gameplay_sources "${profile_list}")
        list(APPEND gameplay_sources "${probe_source}")
    endif()
    add_library(dusk_original_gameplay STATIC ${gameplay_sources})
    foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
        get_target_property(value dusk_native_kernel ${property})
        set_target_properties(dusk_original_gameplay PROPERTIES ${property} "${value}")
    endforeach()
    if(DUSK_PROFILE_LINK_SELECTION)
        set_source_files_properties("${probe_source}" "${DUSK_ROOT}/src/f_pc/f_pc_profile.cpp"
            PROPERTIES COMPILE_DEFINITIONS DUSK_PROFILE_LINK_PROBE=1)
    endif()
    target_include_directories(dusk_original_gameplay PRIVATE "${DUSK_ROOT}/assets/GZ2E01")
    target_link_options(dusklight-native PRIVATE
        "-Wl,-u,g_profile_ALINK" "-Wl,-u,g_profile_MIDNA"
        "-Wl,-u,g_profile_CAMERA" "-Wl,-u,g_profile_PLAY_SCENE"
        "-Wl,-u,_Z12fapGm_Createv" "-Wl,-u,_Z13fapGm_Executev")
    target_link_libraries(dusklight-native PRIVATE
        "-Wl,--start-group" dusk_original_gameplay dusk_original_environment
        "-Wl,--end-group" citro3d ctru m)
endif()
if(DUSK_GAME_STARTUP)
    if(DUSK_GAME_DIAGNOSTICS)
        target_compile_definitions(dusk_native_kernel PRIVATE DUSK_GAME_DIAGNOSTICS=1)
        target_compile_definitions(dusklight-native PRIVATE DUSK_GAME_DIAGNOSTICS=1)
        # The original game targets copied the kernel's definitions before this point, so game
        # code that names the macro (the Zora water probe of d_a_bg_obj.cpp) gets it here (P44,
        # I-BUILD-11; Tools/3ds/check_diagnostics_off.py checks this order).
        foreach(game_target dusk_original_gameplay dusk_original_environment)
            if(TARGET ${game_target})
                target_compile_definitions(${game_target} PRIVATE DUSK_GAME_DIAGNOSTICS=1)
            endif()
        endforeach()
    else()
        add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lower_screen.cpp"
            COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/native/lower_screen.zst"
                "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/lower_screen.cpp" -DSYMBOL=lower_screen
                -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_shader.cmake"
            DEPENDS native/lower_screen.zst embed_shader.cmake VERBATIM)
        target_sources(dusk_native_kernel PRIVATE runtime/beta_screen.cpp "${CMAKE_CURRENT_BINARY_DIR}/lower_screen.cpp")
        set_property(SOURCE runtime/beta_screen.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${DEVKITPRO}/portlibs/3ds/include")
    endif()
    set(DUSK_DUMP_BUILD_ID "unavailable-unsealed-native-integration" CACHE STRING
        "Private candidate/source fingerprint recorded in application RAM dumps")
    target_sources(dusk_native_kernel PRIVATE
        runtime/application_dump.cpp runtime/application_dump_ctru.cpp runtime/dev_console.cpp runtime/memory_peaks_ctru.cpp
        runtime/memory_census_ctru.cpp)
    set_property(SOURCE runtime/application_dump_ctru.cpp runtime/dev_console.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS DUSK_DUMP_BUILD_ID="${DUSK_DUMP_BUILD_ID}")
    set_property(SOURCE runtime/game_startup.cpp runtime/companion_game.cpp runtime/companion_map_game.cpp
        runtime/companion_collect_game.cpp APPEND PROPERTY
        INCLUDE_DIRECTORIES "${DUSK_ROOT}/assets/GZ2E01")
    # Packed application dumps compress their blocks (zstd from portlibs).
    set_property(SOURCE runtime/application_dump_ctru.cpp APPEND PROPERTY
        INCLUDE_DIRECTORIES "${DEVKITPRO}/portlibs/3ds/include")
    target_link_directories(dusklight-native PRIVATE "${DEVKITPRO}/portlibs/3ds/lib")
    target_link_libraries(dusklight-native PRIVATE zstd)
    if(NOT DUSK_GAMEPLAY_LINK_GATE OR DUSK_PROFILE_LINK_SELECTION)
        message(FATAL_ERROR "Original game startup requires the complete original profile list")
    endif()
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/opendsp_component.cpp"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/vendor/opendsp/opendsp.cdc"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/opendsp_component.cpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_audio.cmake"
        DEPENDS vendor/opendsp/opendsp.cdc embed_audio.cmake embed_shader.cmake VERBATIM)
    target_sources(dusk_native_kernel PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/opendsp_component.cpp")
    target_sources(dusk_native_kernel PRIVATE runtime/model_lod.cpp runtime/model_lod_store.cpp)
    target_sources(dusk_native_kernel PRIVATE runtime/companion_bridge.cpp runtime/companion_game_hooks.cpp runtime/companion_game.cpp runtime/companion_view.cpp runtime/companion_map.cpp runtime/companion_map_game.cpp runtime/companion_collect.cpp runtime/companion_collect_game.cpp runtime/lower_canvas.cpp runtime/game_startup.cpp runtime/scene_transition.cpp runtime/entry_window.cpp runtime/frame_telemetry.cpp runtime/tour_cadence.cpp runtime/fused_color_config.cpp runtime/aram.cpp runtime/gx_fifo.cpp runtime/card.cpp runtime/audio_ndsp.cpp
        "${DUSK_ROOT}/src/dusk/audio/DuskDsp.cpp"
        "${DUSK_ROOT}/src/dusk/audio/Adpcm.cpp"
        "${DUSK_ROOT}/libs/freeverb/revmodel.cpp"
        "${DUSK_ROOT}/libs/freeverb/comb.cpp"
        "${DUSK_ROOT}/libs/freeverb/allpass.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUInitializer.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUAudioArcInterpreter.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUAudioArcLoader.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUStreamFileTable.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUSeqCollection.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JAUBankTable.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASWSParser.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASBNKParser.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASVoiceBank.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASSimpleWaveBank.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASBasicBank.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASBasicInst.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASDrumSet.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASProbe.cpp"
        "${DUSK_ROOT}/libs/JSystem/src/JAudio2/JASCmdStack.cpp"
        "${DUSK_ROOT}/src/Z2AudioLib/Z2AudioArcLoader.cpp")
    target_include_directories(dusk_native_kernel PRIVATE "${DUSK_ROOT}/libs/freeverb/include" "${DUSK_ROOT}/libs/freeverb/include/freeverb")
    target_compile_definitions(dusklight-native PRIVATE DUSK_GAME_STARTUP=1)
    # Second-core worker (runtime/gx_worker.hpp): the drawing side runs on
    # another core while the game thread issues the picture. Every variable
    # both can reach is listed from the objects just built and must have a
    # verdict in Tools/3ds/shared_state_judged.tsv; a new one stops the build
    # until both call chains are read (Tools/3ds/audit_shared_state.py).
    get_filename_component(DUSK_SHARED_STATE_TOOLS "${CMAKE_CURRENT_SOURCE_DIR}/../../../Tools/3ds" ABSOLUTE)
    get_filename_component(DUSK_TOOLCHAIN_BIN "${CMAKE_NM}" DIRECTORY)
    # Not in a profile-guided build: it inlines functions the audit finds by
    # name (its roots), and it compiles the sources the normal build audits.
    if(NOT DUSK_PGO STREQUAL "use")
    add_custom_command(TARGET dusklight-native POST_BUILD
        COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHARED_STATE_TOOLS}/audit_shared_state.py" "${CMAKE_CURRENT_BINARY_DIR}"
            --roots "${DUSK_SHARED_STATE_TOOLS}/shared_state_roots.tsv" --judged "${DUSK_SHARED_STATE_TOOLS}/shared_state_judged.tsv"
            --cxxfilt "${DUSK_TOOLCHAIN_BIN}/arm-none-eabi-c++filt" --quiet
            --wrapped "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx_front_wrap.cpp"
        COMMENT "Checking the state shared with the second-core worker" VERBATIM)
    # The second painter (runtime/gx_front.hpp): the front thread against the
    # game thread's code that neither writes its call nor takes the front end
    # back first.
    add_custom_command(TARGET dusklight-native POST_BUILD
        COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHARED_STATE_TOOLS}/audit_shared_state.py" "${CMAKE_CURRENT_BINARY_DIR}"
            --roots "${DUSK_SHARED_STATE_TOOLS}/shared_state_front_roots.tsv" --judged "${DUSK_SHARED_STATE_TOOLS}/shared_state_front_judged.tsv"
            --cxxfilt "${DUSK_TOOLCHAIN_BIN}/arm-none-eabi-c++filt" --quiet
            --wrapped "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx_front_wrap.cpp"
        COMMENT "Checking the state shared with the second painter's front thread" VERBATIM)
    endif()
    target_compile_definitions(dusk_native_kernel PRIVATE DUSK_GAME_STARTUP=1)
endif()
option(DUSK_SCENE_MATERIAL_INSPECTION "Inspect admitted scene meshes with unsupported materials omitted; not gameplay" OFF)
if(DUSK_SCENE_MATERIAL_INSPECTION)
    if(NOT DUSK_SCENE_FOG_INSPECTION)
        message(FATAL_ERROR "Partial material inspection requires the explicitly marked fog inspection")
    endif()
    target_compile_definitions(dusk_native_kernel PRIVATE DUSK_SCENE_MATERIAL_INSPECTION=1)
endif()

# Experimental native 3D integration: real game model packets dispatch prepared
# native resources. UI/effects migration is still unfinished and missing model
# bindings fail at the title ("native .dna asset missing"), so the playable
# builds (public betas and the console test builds) keep it OFF.
option(DUSK_PICA_GAME_DRAW "Use native PICA draws for original game model packets (experimental)" OFF)
if(DUSK_GAME_STARTUP AND DUSK_PICA_GAME_DRAW)
    foreach(native_game_target IN ITEMS dusklight-native dusk_native_kernel dusk_native_math
            dusk_native_display_list dusk_original_gameplay dusk_original_environment)
        if(TARGET ${native_game_target})
            target_compile_definitions(${native_game_target} PRIVATE DUSK_PICA_GAME_DRAW=1)
        endif()
    endforeach()
    target_link_libraries(dusklight-native PRIVATE dusk_pica_engine citro3d ctru m)
endif()
# Profile-guided optimization from a console run (runtime/pgo.hpp).
# generate: the game's code counts its arcs and the automatic test writes them
# to pgo.gcfn at its end; never in a build that is played.
# use: compile from the .gcda files that `arm-none-eabi-gcov-tool merge-stream`
# wrote beside this build folder's objects (the same folder that counted).
option(DUSK_PGO_WHOLE_TRAINING "Profile-guided build: compile code the training runs never reached for size" OFF)
if(DUSK_PGO)
    foreach(pgo_target IN ITEMS dusklight-native dusk_native_kernel dusk_native_math
            dusk_native_display_list dusk_original_gameplay dusk_original_environment)
        if(TARGET ${pgo_target})
            if(DUSK_PGO STREQUAL "generate")
                target_compile_options(${pgo_target} PRIVATE -fprofile-arcs -fprofile-info-section=duskgcov
                    -fprofile-update=single)
                target_compile_definitions(${pgo_target} PRIVATE DUSK_PGO_GENERATE=1)
            else()
                # -fprofile-partial-training: code the console run never
                # reached is compiled as without a profile, not for size.
                # -fprofile-correction: two threads count without atomics.
                # The actor files counted nothing (see generate below) and
                # -fprofile-use alone made them 9 % longer: they are compiled
                # as in a normal build.
                # -fno-unroll-loops -fno-tracer: -fprofile-use turns both on,
                # and they are over half of what the profile adds to the code
                # (ten sample files: +30 % with them, +13 % without;
                # alpha33-host/pgo_size_probe.py). Loop peeling, which -O3
                # has without a profile too, stays.
                set(pgo_use_options -fprofile-use -fprofile-correction
                    -fno-unroll-loops -fno-tracer
                    -Wno-missing-profile -Wno-coverage-mismatch)
                # DUSK_PGO_WHOLE_TRAINING (a trial, off): without
                # -fprofile-partial-training GCC compiles what the console
                # runs never reached for size (ten sample files: 9 % less
                # code), which is only right if the runs reached every
                # path that matters.
                if(NOT DUSK_PGO_WHOLE_TRAINING)
                    list(APPEND pgo_use_options -fprofile-partial-training)
                endif()
                if(pgo_target STREQUAL "dusk_original_gameplay")
                    get_target_property(pgo_gameplay_sources dusk_original_gameplay SOURCES)
                    foreach(pgo_source IN LISTS pgo_gameplay_sources)
                        if(NOT pgo_source MATCHES "/src/d/actor/")
                            set_property(SOURCE "${pgo_source}" APPEND PROPERTY COMPILE_OPTIONS ${pgo_use_options})
                        endif()
                    endforeach()
                else()
                    target_compile_options(${pgo_target} PRIVATE ${pgo_use_options})
                endif()
                # memory_budget.hpp: the longer image is paid by the libc heap.
                target_compile_definitions(${pgo_target} PRIVATE DUSK_PGO_USE=1)
            endif()
        endif()
    endforeach()
    if(DUSK_PGO STREQUAL "generate")
        # The 758 actor files are 8 MB of the game's 13 MB of code and 3 % of a
        # console profile's samples (Build notes, alpha33): counted too, the
        # image grows by 22 MB and no longer fits the application region.
        # They count nothing and are compiled without a profile afterwards.
        if(TARGET dusk_original_gameplay)
            get_target_property(pgo_gameplay_sources dusk_original_gameplay SOURCES)
            foreach(pgo_source IN LISTS pgo_gameplay_sources)
                if(pgo_source MATCHES "/src/d/actor/")
                    set_property(SOURCE "${pgo_source}" APPEND PROPERTY COMPILE_OPTIONS "-fno-profile-arcs")
                endif()
            endforeach()
        endif()
        target_sources(dusk_native_kernel PRIVATE runtime/pgo_dump.cpp)
        set_source_files_properties(runtime/pgo_dump.cpp PROPERTIES COMPILE_OPTIONS "-fno-profile-arcs")
        target_link_libraries(dusklight-native PRIVATE gcov)
    endif()
endif()
# Function profiler for the console (runtime/profile.hpp): every game function
# calls the profiler at entry. Never in a build that is played.
option(DUSK_PROFILE "Compile the game with -pg for the console function profiler" OFF)
if(DUSK_PROFILE)
    foreach(profiled_target IN ITEMS dusklight-native dusk_native_kernel dusk_native_math
            dusk_native_display_list dusk_original_gameplay dusk_original_environment)
        if(TARGET ${profiled_target})
            target_compile_options(${profiled_target} PRIVATE -pg)
            target_compile_definitions(${profiled_target} PRIVATE DUSK_PROFILE=1)
        endif()
    endforeach()
    target_sources(dusk_native_kernel PRIVATE runtime/profile_sampler.cpp)
endif()
# A trial, off: the original actor files compiled for size. They are 8 MB of
# the game's 13 MB of code and 3 % of a console profile's samples; ten of
# them come out 26 % shorter at -Os (alpha33-host/pgo_size_probe.py). The
# option follows the target's -O2 on the command line, so it is the one used.
option(DUSK_ACTORS_FOR_SIZE "Compile the original actor files with -Os" OFF)
if(DUSK_ACTORS_FOR_SIZE AND TARGET dusk_original_gameplay)
    get_target_property(size_gameplay_sources dusk_original_gameplay SOURCES)
    foreach(size_source IN LISTS size_gameplay_sources)
        if(size_source MATCHES "/src/d/actor/")
            set_property(SOURCE "${size_source}" APPEND PROPERTY COMPILE_OPTIONS "-Os")
        endif()
    endforeach()
endif()
