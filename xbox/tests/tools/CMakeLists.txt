# SPDX-License-Identifier: MIT
# The Xbox tools' Python (xbox/tools/*.py) and the switch tables. Host only: Python runs on the build machine.
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_FOUND)
    message(STATUS "Python 3 not found: the Xbox tools' tests are skipped")
    return()
endif()

# the host's run watch (xbox/tools/host_run.py): a run ends itself, after a fail line, with no progress, at its limit
add_test(NAME test_host_run
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_host_run.py)
set_tests_properties(test_host_run PROPERTIES LABELS unit)

# an SD card run's one-page report (xbox/tools/card_report.py): categories, .debug_aranges, the log's times,
# the run's summary and a profile window's page on a synthetic run, and the command line over a small ELF
add_test(NAME test_card_report
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_card_report.py)
set_tests_properties(test_card_report PROPERTIES LABELS unit)

# an SD card's pictures against its captures' replays (xbox/tools/card_compare.py): the layout from the log, the
# console's columns and the replay's frame resampled alike, a planted difference found, the sets' lines and flight
# faults, against a stand-in replay (skipped without numpy)
add_test(NAME test_card_compare
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_card_compare.py)
set_tests_properties(test_card_compare PROPERTIES LABELS unit SKIP_RETURN_CODE 77)

# captures drawn by an independent reference and by our GX path, compared (xbox/tools/ref_compare.py): the table's
# numbers for a planted difference and the draw that made it named, against stand-ins for both renderers (skipped
# without numpy)
add_test(NAME test_ref_compare
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_ref_compare.py)
set_tests_properties(test_ref_compare PROPERTIES LABELS unit SKIP_RETURN_CODE 77)
# a run's draws by kind and a console's frames lined up with a replay's (xbox/tools/draw_kinds.py) on synthetic lines
add_test(NAME test_draw_kinds
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_draw_kinds.py)
set_tests_properties(test_draw_kinds PROPERTIES LABELS unit)
# an SD card read whole (xbox/tools/card_read.py: the copy's layout and its hashes, the apps matched to their logs, how
# each run ended, the tools skipped without their input) and judged before staging (a wrong app's name, run=, step,
# switch, level or checkpoint refused); two cards' logs by message kind (xbox/tools/log_diff.py), on synthetic cards
add_test(NAME test_card_read
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_card_read.py)
set_tests_properties(test_card_read PROPERTIES LABELS unit)
# the lockstep compare's two logs lined up (xbox/tools/lockstep_compare.py): the first differing frame, regions named
# by the mapping and the XBE, the GPU's flip, a window's pages, dumps' words, the watch's changes, the next round
add_test(NAME test_lockstep_compare
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_lockstep_compare.py)
set_tests_properties(test_lockstep_compare PROPERTIES LABELS unit)

# a stream of the console's pictures into PNGs and contact sheets (xbox/tools/shotstream.py) on a synthetic stream
add_test(NAME test_shotstream
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_shotstream.py)
set_tests_properties(test_shotstream PROPERTIES LABELS unit)

# one-frame drawing faults in such a stream (xbox/tools/frame_faults.py): a planted slab, streaks, tint, spike and
# moved digit found in their frame only, a clean pan, a flash, a lasting effect and a fast turn found clean (skipped
# without numpy)
add_test(NAME test_frame_faults
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_frame_faults.py)
set_tests_properties(test_frame_faults PROPERTIES LABELS unit SKIP_RETURN_CODE 77)

# the xboxrecomp sync tool (xbox/tools/xboxrecomp_sync.py): vendoring, briefs, merges, patches, the triage
# cursor and the refusals, against a synthetic upstream git repository
add_test(NAME test_xboxrecomp_sync
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xboxrecomp_sync.py)
# the recompilation driver (xbox/tools/xbox_recomp.py) on upstream's synthetic XBE: stages, caching, the
# title config, the patched pipeline (skipped without capstone)
add_test(NAME test_xbox_recomp_driver
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xbox_recomp.py)
set_tests_properties(test_xboxrecomp_sync test_xbox_recomp_driver PROPERTIES LABELS unit SKIP_RETURN_CODE 77)

# the runtime's switches and variables against xbox/README.md's tables (each one read has a row, each
# row's is still read), and the xboxrecomp patch files numbered without a gap
add_test(NAME check_switch_docs
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_switch_docs.py ${PROJECT_SOURCE_DIR})
set_tests_properties(check_switch_docs PROPERTIES LABELS unit)
# check_switch_docs itself on a copy of the tree: a switch of either draw-path word without its row fails, two
# switches of one word on one bit fail
add_test(NAME test_check_switch_docs
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_check_switch_docs.py)
set_tests_properties(test_check_switch_docs PROPERTIES LABELS unit)

# the FP self-test's table as fpselftest_model.py makes it now, the model's arithmetic, a console log read back
# (xbox/tools/fptrace_check.py: xbox/runtime/fpselftest.h, xbox/gpu/nv2a_fptrace.h)
add_test(NAME test_fptrace_check
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_fptrace_check.py)
set_tests_properties(test_fptrace_check PROPERTIES LABELS unit)

# the console as a GX player's host side (xbox/tools/gxplay.py): options as gxfifo_play's flags, the default plays, a
# summary read back; with gxfifo_play, the play list made from a synthetic recording and the console's files (made as
# the host's GX draws) compared back identical
if(TARGET gxfifo_play)
    add_test(NAME test_gxplay
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_gxplay.py $<TARGET_FILE:gxfifo_play>)
else()
    add_test(NAME test_gxplay COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_gxplay.py)
endif()
set_tests_properties(test_gxplay PROPERTIES LABELS unit)

# XAPI's fibers found by signatures and bound by address (xbox/tools/xdk_xapi.py match) on a synthetic XBE: one site,
# the copy whose kernel import is the right ordinal, the TLS values under the relocations
add_test(NAME test_xdk_xapi
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_xdk_xapi.py)
set_tests_properties(test_xdk_xapi PROPERTIES LABELS unit)
