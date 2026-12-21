# SPDX-License-Identifier: MIT
# The Xbox side's build helpers: wl_add_xbox_title and wl_xbox_wii_link. Included by the top level
# (with WL_XBOX on) right after cmake/WiiLibs.cmake, so its directory-wide options reach every WiiLibs
# target as before.

# wl_add_xbox_title(<target> XBE <default.xbe> [TITLE_CONFIG <json>] [OPT <-Os|-O2|...>]
#                   [SOURCES <files>...] [RUNTIME <targets>...] [CHUNKS <n>] [NO_EXECUTABLE])
# Recompiles an Xbox title for this platform. At build time xbox/tools/xbox_recomp.py runs xboxrecomp's
# pipeline (vendored in xbox/recomp, WiiLibs' patches applied in the build tree) on the
# XBE: parse, disassemble every executable section, identify, recover the calling conventions,
# lift to C. Its output stays in the build tree (${CMAKE_CURRENT_BINARY_DIR}/<target>_recomp/:
# derived from the title's code, never commit it); each stage reruns only when its inputs change.
# The C is compiled into the object library <target>_code with the flags it needs
# (-ffp-contract=off -fno-strict-aliasing -w, OPT, default -Os; on the Wii -msdata=eabi,
# WL_XB_EA_BASE_ZERO and no unwind tables) against WiiLibs' big-endian runtime header (xbox/runtime/recomp/recomp_types.h,
# README.md there lists the symbols a runtime must define). Then the executable <target>: SOURCES
# (the title project's own code: hand-written overrides, data) plus the generated code, linked with
# RUNTIME (default WiiLibs::xboxrt). On the Wii it also gets its .dol (ogc_create_dol).
# TITLE_CONFIG is the title's JSON (xbox/tools/xbox_recomp.py documents the keys: manual functions,
# seeds, extra options). CHUNKS (default 32) is how many translation units the code is spread over.
# The functions the config's "hot_functions" names (or the file in the cache variable
# WL_XBOX_HOT_FUNCTIONS: sub_XXXXXXXX names, a profile report cut to them will do) are compiled at
# WL_XBOX_HOT_OPT (default -O2) in a unit of their own, tu/recomp_tu_hot.c.
# The cache variable WL_XBOX_RECOMP_OFF (a list of the config's option keys, as ret_unread) turns
# those recompiler options off whatever the config says: the old code again, for an A/B.
# NO_EXECUTABLE makes only <target>_code. The driver's Python needs capstone; set
# WL_XBOX_RECOMP_PYTHON to choose the interpreter.
# The title config's "vertex_programs" names the list of the title's NV2A vertex programs (relative
# to the config; the runtime appends each program it draws with that is not compiled in to
# <hard disk folder>/vsh_programs.inc, so a config gives "hdd/vsh_programs.inc"): at build time
# xbox/tools/xbox_vsh_codegen.c (built for the build machine with WL_HOST_C_COMPILER, default cc) makes
# it C, ${CMAKE_CURRENT_BINARY_DIR}/<target>_recomp/vsh/vsh_natives.c (derived from the title: never
# commit it or the list), compiled into the executable (-O2, no fused multiply-adds: the same bits
# as the interpreter), whose wl_xb_title_vsh_natives the runtime finds them by. A list that is not
# there yet is an empty table. The executable also gets sqrtf and sqrt as wl_sqrtf_exact and
# wl_sqrt_exact (wl_gfx_wrap_sqrtf, wl_gfx_wrap_sqrt: the same bits, faster on the Wii). The cache
# variable WL_XBOX_VSH_FORMS names the title's fused forms (the lines xbox_nv2a_replay --fused-forms
# prints, derived from the title: never commit it): on the Wii each gets one loop that reads the
# arrays, runs the program and writes GX's words (xbox_vsh_codegen --fused).
# WL_XBOX_VSH_CODEGEN_FLAGS: more of its options (its --no-* switches: the forms as an older build made them).
# WL_XBOX_HOT_LAYOUT (the Wii only) names a file of functions, hottest first (sub_XXXXXXXX names, the
# runtime's own, a clone's whole name such as fetch.part.0; # starts a comment; a word holding "(" is
# an input-section pattern of its own, e.g. *libc.a:lib_a-memcpy.o(.text)): they are placed in that
# order in one block at the start of .text, between __wl_hot_start and __wl_hot_end, so the code a
# frame runs is contiguous instead of spread over the 7 MB of the DOL (the 750CL's 32 KB L1
# instruction cache and 256 KB L2 then hold it without conflicts). WiiLibs, the title's code and its
# vertex programs are compiled with -ffunction-sections for it (each function a section the linker
# can place; the instructions stay the same), and the title is linked with the Wii's own linker script
# (rvl.ld and libogc_common.ld, from the compiler) with the list put in front of .text's other input.
# (a cache entry: a project that adds WiiLibs with add_subdirectory calls the functions below from its
# own scope, where a plain variable of this directory is not seen)
set(WL_XBOX_HOT_LAYOUT "" CACHE FILEPATH
    "The Wii only: a file of functions, hottest first, placed together at the start of .text")
if(WL_XBOX_HOT_LAYOUT AND WL_PLATFORM STREQUAL "wii")
    add_compile_options(-ffunction-sections) # WiiLibs' own targets (this directory and below)
endif()

# No contracted multiply-adds anywhere in an Xbox build. GCC fuses a * b + c into one multiply-add (one
# rounding instead of two) wherever the processor has one, unasked, in GNU C (-ffp-contract=fast, the
# default of the gnu dialects; ISO -std=c11 defaults to off): on PowerPC (the Wii and ppc-be) and not on
# x86-64 (no -mfma), so the same C gave the Wii other bits than the host. The recompiled code (gnu11)
# and the vertex programs' C had -ffp-contract=off, WiiLibs' targets are ISO C11 (and the GPU path's
# DETERMINISTIC besides), but a title's own SOURCES (wl_add_xbox_title: a title project's plugin and
# level runner, whose bot steers by the distances it computes) were compiled in the compiler's default
# dialect: Halo's level runner had 115 fused multiply-adds on the Wii and none on the host, and a host
# build that fuses them as the Wii did plays a different game from the same checkpoint. Now they are
# -ffp-contract=off, and every WiiLibs target too (a target moved to a gnu dialect stays off), so a
# host run and a Wii run of one play script are the same game. Fused operations written on purpose
# (__builtin_fma, the paired singles' ps_madd) stay. WL_XBOX_FP_CONTRACT ON is the build before.
option(WL_XBOX_FP_CONTRACT
    "Leave a title's own sources and WiiLibs' targets to the compiler's default contraction (the build before; off: -ffp-contract=off)"
    OFF)
if(NOT WL_XBOX_FP_CONTRACT)
    add_compile_options(-ffp-contract=off) # WiiLibs' own targets (this directory and below)
endif()

# The Wii's link of a title (wl_xbox_wii_link, from wl_add_xbox_title): the compiler's own linker script (rvl.ld
# and libogc_common.ld, read from the compiler and written out as one) with two additions:
# - WL_XBOX_HOT_LAYOUT's functions first in .text (above);
# - a big title's cold code in MEM2. MEM1 is 24 MB, and a recompiled title's image can fill it: Midnight Club
#   3's 15.8 MB of recompiled code left 3.8 MB of MEM1, under what the runtime's start needs (wl_mem's 4 MB floor
#   and its heaps), and it stopped at wl_mem_init. WL_XBOX_MEM1_RECOMP_MB (default 12) is the most recompiled code
#   a title keeps in MEM1: past it, xbox/tools/xbox_mem2_code.py's plan (the link's PRE_LINK step) moves the
#   numbered code units, the last first, into the output section .wl_mem2 at MEM2's bottom (0x90002000, inside the
#   first 16 MB the SDK lets code run from, OS guide 3.5), and MEM2's arena starts past it. The hot unit and any
#   unit holding a hot-layout function stay. Its split (POST_BUILD) makes the DOL without that code and
#   <target>.mem2, which the runtime reads at boot (wl/platform's wl_platform_mem2_code_load: beside the DOL as
#   <dol name>.mem2, else the title folder's boot.mem2); both lines name the layout. A title under the budget
#   (Halo: 5.2 MB) links as before and has no .mem2. 0 turns it off (everything in MEM1).
set(WL_XBOX_MEM1_RECOMP_MB 12 CACHE STRING
    "The Wii only: the most recompiled code (MB) a title keeps in MEM1; its cold units past it go to MEM2 (0: none)")
function(wl_xbox_wii_link target out code_target)
    foreach(name rvl common)
        set(file ${name}.ld)
        if(name STREQUAL "common")
            set(file libogc_common.ld)
        endif()
        execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=${file}
            OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT IS_ABSOLUTE "${path}" OR NOT EXISTS "${path}")
            message(FATAL_ERROR "wl_xbox_wii_link(${target}): the compiler has no ${file}")
        endif()
        file(READ ${path} ${name}) # (not a list: a linker script is full of semicolons)
    endforeach()
    string(FIND "${rvl}" "INCLUDE libogc_common.ld" inc)
    set(init_anchor "\t.init : {")
    set(phdr_anchor "\tbss  PT_LOAD;")
    string(FIND "${common}" "${init_anchor}" init_at)
    string(FIND "${common}" "${phdr_anchor}" phdr_at)
    if(inc LESS 0 OR init_at LESS 0 OR phdr_at LESS 0)
        message(FATAL_ERROR "wl_xbox_wii_link(${target}): the compiler's rvl.ld or libogc_common.ld is not laid out "
            "as expected (no INCLUDE, no .init section or no bss segment)")
    endif()
    string(REPLACE "INCLUDE libogc_common.ld" "" rvl "${rvl}")
    set(what "the compiler's")
    set(hot_list "")
    if(WL_XBOX_HOT_LAYOUT)
        get_filename_component(hot_list "${WL_XBOX_HOT_LAYOUT}" ABSOLUTE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${hot_list})
        file(STRINGS ${hot_list} lines)
        set(rules "\t\t__wl_hot_start = .;\n")
        set(n 0)
        foreach(line IN LISTS lines)
            string(REGEX REPLACE "#.*" "" line "${line}")
            string(REGEX MATCHALL "[^ \t]+" words "${line}")
            foreach(w IN LISTS words)
                if(w MATCHES "\\(")
                    string(APPEND rules "\t\t${w}\n")
                elseif(w MATCHES "^[A-Za-z_.$][A-Za-z0-9_.$]*$")
                    string(APPEND rules "\t\t*(.text.${w})\n")
                else()
                    message(FATAL_ERROR "wl_xbox_wii_link(${target}): \"${w}\" in ${hot_list} is not a function name")
                endif()
                math(EXPR n "${n} + 1")
            endforeach()
        endforeach()
        string(APPEND rules "\t\t__wl_hot_end = .;\n")
        set(anchor "\t\t*(.text.unlikely .text.*_unlikely .text.unlikely.*)")
        string(FIND "${common}" "${anchor}" at)
        if(at LESS 0)
            message(FATAL_ERROR "wl_xbox_wii_link(${target}): the compiler's libogc_common.ld has no .text.unlikely "
                "line in .text")
        endif()
        string(REPLACE "${anchor}" "${rules}${anchor}" common "${common}")
        target_compile_options(${target} PRIVATE -ffunction-sections)
        set(what "${hot_list}'s ${n} functions first in .text;")
        message(STATUS "${target}: ${n} functions first in .text (${hot_list})")
    endif()
    # the MEM2 code's segment and its fragment, written by the plan at each link (an empty one until then)
    set(fragment ${out}/mem2_code.ld)
    if(NOT EXISTS ${fragment})
        file(WRITE ${fragment} "/* xbox_mem2_code.py plan: not run yet */\n")
    endif()
    string(REPLACE "${phdr_anchor}" "${phdr_anchor}\n\tmem2 PT_LOAD FLAGS(5);" common "${common}")
    string(REPLACE "${init_anchor}" "\tINCLUDE ${fragment}\n\n${init_anchor}" common "${common}")
    set(script ${out}/wii_link.ld)
    file(CONFIGURE OUTPUT ${script} CONTENT "/* rvl.ld and libogc_common.ld (${what} xbox_mem2_code.py's MEM2 code) */\n${rvl}\n${common}" @ONLY)
    # -T to the driver: its own -T rvl.ld is then left out
    target_link_options(${target} PRIVATE -T ${script})
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${script})
    get_filename_component(wl_root "${WL_CMAKE_DIR}/.." ABSOLUTE)
    set(tool ${wl_root}/xbox/tools/xbox_mem2_code.py)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    if(NOT ELF2DOL_EXE)
        message(FATAL_ERROR "wl_xbox_wii_link(${target}): no elf2dol (devkitPro's gamecube-tools)")
    endif()
    set(budget ${WL_XBOX_MEM1_RECOMP_MB})
    if(NOT budget)
        set(budget 0)
    endif()
    set(hot_arg "")
    if(hot_list)
        set(hot_arg --hot-layout ${hot_list})
    endif()
    add_custom_command(TARGET ${target} PRE_LINK
        COMMAND ${Python3_EXECUTABLE} ${tool} plan --out ${fragment} --budget-mb ${budget} --name ${target} ${hot_arg}
            $<TARGET_OBJECTS:${code_target}>
        COMMENT "Placing ${target}'s code (MEM1, or MEM2 past ${budget} MB)"
        VERBATIM COMMAND_EXPAND_LISTS)
    set(dol ${CMAKE_CURRENT_BINARY_DIR}/${target}.dol)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${tool} split --elf $<TARGET_FILE:${target}> --dol ${dol}
            --mem2 ${CMAKE_CURRENT_BINARY_DIR}/${target}.mem2 --elf2dol ${ELF2DOL_EXE} --objcopy ${CMAKE_OBJCOPY}
            --name ${target}
        BYPRODUCTS ${dol}
        COMMENT "Converting ${target} to .dol format"
        VERBATIM)
    if(COMMAND dkp_set_target_file)
        dkp_set_target_file(${target} ${dol})
    endif()
endfunction()

function(wl_add_xbox_title target)
    cmake_parse_arguments(A "NO_EXECUTABLE" "XBE;TITLE_CONFIG;OPT;CHUNKS" "SOURCES;RUNTIME" ${ARGN})
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "wl_add_xbox_title(${target}): unexpected arguments ${A_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT A_XBE)
        message(FATAL_ERROR "wl_add_xbox_title(${target}): XBE is required")
    endif()
    get_filename_component(xbe "${A_XBE}" ABSOLUTE)
    if(NOT A_OPT)
        set(A_OPT -Os)
    endif()
    if(NOT A_CHUNKS)
        set(A_CHUNKS 32)
    endif()
    get_filename_component(wl_root "${WL_CMAKE_DIR}/.." ABSOLUTE)
    set(driver ${wl_root}/xbox/tools/xbox_recomp.py)
    if(WL_XBOX_RECOMP_PYTHON)
        set(python ${WL_XBOX_RECOMP_PYTHON})
    else()
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(python ${Python3_EXECUTABLE})
    endif()
    execute_process(COMMAND ${python} -c "import capstone" RESULT_VARIABLE no_capstone
                    OUTPUT_QUIET ERROR_QUIET)
    if(no_capstone)
        message(FATAL_ERROR "wl_add_xbox_title(${target}): ${python} has no capstone module "
            "(pip install capstone), which xboxrecomp's disassembler needs; or set WL_XBOX_RECOMP_PYTHON")
    endif()

    set(out ${CMAKE_CURRENT_BINARY_DIR}/${target}_recomp)
    set(stamp ${out}/xbox_recomp.stamp)
    set(units "")
    math(EXPR last "${A_CHUNKS} - 1")
    foreach(i RANGE ${last})
        if(i LESS 10)
            set(i "0${i}")
        endif()
        list(APPEND units ${out}/tu/recomp_tu_${i}.c)
    endforeach()
    list(APPEND units ${out}/tu/recomp_tu_dispatch.c ${out}/tu/recomp_tu_stubs.c ${out}/tu/recomp_tu_patches.c
         ${out}/tu/recomp_tu_hot.c)
    # rerun when the pipeline, its patches or the driver change (the driver's own stage cache
    # decides what actually reruns)
    file(GLOB_RECURSE pipeline_files CONFIGURE_DEPENDS
        ${wl_root}/xbox/recomp/tools/*.py ${wl_root}/xbox/recomp/patches/*.patch)
    set(cmd ${python} ${driver} run ${xbe} -o ${out} --chunks ${A_CHUNKS} --stamp ${stamp} --quiet)
    set(deps ${xbe} ${driver} ${wl_root}/xbox/recomp/UPSTREAM.json ${pipeline_files})
    if(WL_XBOX_HOT_FUNCTIONS)
        get_filename_component(hot_list "${WL_XBOX_HOT_FUNCTIONS}" ABSOLUTE)
        list(APPEND cmd --hot-functions ${hot_list})
        list(APPEND deps ${hot_list})
    endif()
    # recompiler options turned off for an A/B build, whatever the config says (xbox_recomp.py --off:
    # -DWL_XBOX_RECOMP_OFF="ret_unread;callee_livein")
    foreach(key IN LISTS WL_XBOX_RECOMP_OFF)
        list(APPEND cmd --off ${key})
    endforeach()
    if(A_TITLE_CONFIG)
        get_filename_component(config "${A_TITLE_CONFIG}" ABSOLUTE)
        list(APPEND cmd --config ${config})
        list(APPEND deps ${config})
        # the files the config names are inputs too: a seed file the runtime added a function to
        # must rerun the pipeline (relative paths are relative to the config)
        get_filename_component(config_dir "${config}" DIRECTORY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${config})
        file(READ ${config} config_text)
        foreach(key seed_functions coalesce_functions manual_functions trace_functions icall_sites hot_functions)
            string(JSON kind ERROR_VARIABLE no_key TYPE "${config_text}" ${key})
            if(no_key)
                continue()
            endif()
            set(items "")
            if(kind STREQUAL "ARRAY")
                string(JSON n LENGTH "${config_text}" ${key})
                if(n GREATER 0)
                    math(EXPR last_item "${n} - 1")
                    foreach(k RANGE ${last_item})
                        string(JSON item GET "${config_text}" ${key} ${k})
                        list(APPEND items "${item}")
                    endforeach()
                endif()
            elseif(kind STREQUAL "STRING")
                string(JSON item GET "${config_text}" ${key})
                list(APPEND items "${item}")
            endif()
            foreach(item IN LISTS items)
                if(item MATCHES "^0[xX][0-9a-fA-F]+$" OR item MATCHES "^[0-9]+$")
                    continue() # an address, not a file
                endif()
                if(NOT IS_ABSOLUTE "${item}")
                    set(item "${config_dir}/${item}")
                endif()
                if(EXISTS "${item}")
                    list(APPEND deps "${item}")
                endif()
            endforeach()
        endforeach()
    endif()
    add_custom_command(OUTPUT ${stamp}
        BYPRODUCTS ${units}
        COMMAND ${cmd}
        DEPENDS ${deps}
        COMMENT "Recompiling ${xbe} (xboxrecomp pipeline)"
        VERBATIM)
    add_custom_target(${target}_recomp DEPENDS ${stamp})

    add_library(${target}_code OBJECT ${units})
    add_dependencies(${target}_code ${target}_recomp)
    set_source_files_properties(${units} PROPERTIES GENERATED TRUE)
    if(NOT WL_XBOX_HOT_OPT)
        set(WL_XBOX_HOT_OPT -O2)
    endif()
    # after the target's ${A_OPT}: the last -O wins
    set_source_files_properties(${out}/tu/recomp_tu_hot.c PROPERTIES COMPILE_OPTIONS "${WL_XBOX_HOT_OPT}")
    set_target_properties(${target}_code PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
    target_include_directories(${target}_code PUBLIC ${wl_root}/xbox/runtime/recomp ${out}/gen)
    target_compile_options(${target}_code PRIVATE ${A_OPT} -ffp-contract=off -fno-strict-aliasing -w)
    if(WL_PLATFORM STREQUAL "wii")
        # guest memory is mapped at effective address 0 (the runtime's MMU setup), and the register
        # globals are reached through r13 (devkitPPC's crt0 sets it; libogc's own code uses data)
        target_compile_definitions(${target}_code PUBLIC WL_XB_EA_BASE_ZERO)
        target_compile_options(${target}_code PRIVATE -msdata=eabi)
        # no unwind tables: C on the Wii never unwinds (backtraces follow the stack's back chain), and
        # devkitPPC's GCC otherwise puts .eh_frame in the DOL (Halo: 492 KB of MEM1, .eh_frame and its index)
        target_compile_options(${target}_code PRIVATE -fno-asynchronous-unwind-tables -fno-unwind-tables)
        if(WL_XBOX_HOT_LAYOUT)
            target_compile_options(${target}_code PRIVATE -ffunction-sections)
        endif()
    endif()
    if(A_NO_EXECUTABLE)
        return()
    endif()

    add_executable(${target} ${A_SOURCES})
    target_link_libraries(${target} PRIVATE ${target}_code)
    if(A_RUNTIME)
        target_link_libraries(${target} PRIVATE ${A_RUNTIME})
    elseif(TARGET WiiLibs::xboxrt)
        target_link_libraries(${target} PRIVATE WiiLibs::xboxrt)
    else()
        # TODO(xboxrt): WiiLibs' Xbox runtime (xbox/runtime, target WiiLibs::xboxrt: guest memory,
        # register file, threads, kernel, devices) is being written; until it exists a title links
        # whatever RUNTIME it passes, or its SOURCES must define the runtime ABI themselves
        # (xbox/runtime/recomp/README.md).
        message(WARNING "wl_add_xbox_title(${target}): WiiLibs::xboxrt does not exist yet and no "
            "RUNTIME was given; the link needs the runtime ABI from SOURCES")
    endif()
    target_link_libraries(${target} PRIVATE m)
    if(WL_PLATFORM STREQUAL "wii")
        target_compile_options(${target} PRIVATE -fno-asynchronous-unwind-tables -fno-unwind-tables)
    endif()
    if(NOT WL_XBOX_FP_CONTRACT)
        # (the title's SOURCES: the directory-wide option above reaches WiiLibs' targets only)
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    wl_gfx_wrap_sqrtf(${target})
    wl_gfx_wrap_sqrt(${target})
    # malloc through the wrap (heap_wrap_wii.c; its overflow heap left unarmed): an allocation that
    # would fail first has the guest frames the heap lent given back (frame_loan.h). With WiiLibs'
    # runtime only (a stand-in runtime may not link wl_platform, which holds the wrap)
    if(NOT A_RUNTIME OR A_RUNTIME MATCHES "xboxrt")
        wl_platform_heap_overflow(${target})
    endif()
    # the title's vertex programs compiled ahead of time
    set(vsh_list "")
    if(A_TITLE_CONFIG)
        string(JSON vsh_list ERROR_VARIABLE no_vsh_list GET "${config_text}" vertex_programs)
        if(no_vsh_list)
            set(vsh_list "")
        elseif(NOT IS_ABSOLUTE "${vsh_list}")
            set(vsh_list "${config_dir}/${vsh_list}")
        endif()
    endif()
    if(vsh_list)
        if(NOT WL_HOST_C_COMPILER)
            find_program(WL_HOST_C_COMPILER NAMES cc gcc clang)
        endif()
        if(NOT WL_HOST_C_COMPILER)
            message(FATAL_ERROR "wl_add_xbox_title(${target}): no C compiler for the build machine "
                "(xbox/tools/xbox_vsh_codegen.c); set WL_HOST_C_COMPILER")
        endif()
        set(vsh_dir ${out}/vsh)
        set(vsh_tool ${vsh_dir}/xbox_vsh_codegen${CMAKE_HOST_EXECUTABLE_SUFFIX})
        set(vsh_c ${vsh_dir}/vsh_natives.c)
        add_custom_command(OUTPUT ${vsh_tool}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${vsh_dir}
            COMMAND ${WL_HOST_C_COMPILER} -O1 -std=c11 -ffp-contract=off -I${wl_root}
                ${wl_root}/xbox/tools/xbox_vsh_codegen.c ${wl_root}/wl/gfx/gfx_sqrt.c -lm -o ${vsh_tool}
            DEPENDS ${wl_root}/xbox/tools/xbox_vsh_codegen.c ${wl_root}/xbox/tools/xbox_vsh_pairs.c
                ${wl_root}/xbox/gpu/vsh.c ${wl_root}/xbox/gpu/vsh.h
                ${wl_root}/xbox/gpu/vsh_native.h ${wl_root}/wl/gfx/gfx_sqrt.c ${wl_root}/wl/gfx/gfx_sqrt.h
            COMMENT "Building the vertex program compiler for the build machine"
            VERBATIM)
        set(vsh_fused)
        set(vsh_deps ${vsh_tool})
        if(WL_XBOX_VSH_FORMS)
            get_filename_component(vsh_forms "${WL_XBOX_VSH_FORMS}" ABSOLUTE)
            set(vsh_fused --fused ${vsh_forms})
            list(APPEND vsh_deps ${vsh_forms})
        endif()
        # (run at every build, the list being the runtime's; the C is replaced only when it changes)
        add_custom_target(${target}_vsh
            COMMAND ${vsh_tool} --if-exists ${WL_XBOX_VSH_CODEGEN_FLAGS} ${vsh_fused} --accessor wl_xb_title_vsh_natives ${vsh_list}
                ${vsh_c}.new wl_xb_vsh_natives
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${vsh_c}.new ${vsh_c}
            BYPRODUCTS ${vsh_c}
            DEPENDS ${vsh_deps}
            COMMENT "Compiling the vertex programs of ${vsh_list}"
            VERBATIM)
        target_sources(${target} PRIVATE ${vsh_c})
        set_source_files_properties(${vsh_c} PROPERTIES GENERATED TRUE COMPILE_OPTIONS "-O2;-ffp-contract=off")
        add_dependencies(${target} ${target}_vsh)
    endif()
    if(WL_PLATFORM STREQUAL "wii")
        wl_xbox_wii_link(${target} ${out} ${target}_code)
    endif()
endfunction()
