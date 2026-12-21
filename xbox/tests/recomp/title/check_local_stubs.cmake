# SPDX-License-Identifier: MIT
# cmake -DNM=<nm> -DOBJ=<stub_probe.c's object> -P check_local_stubs.cmake
# recomp_types.h's register-convention stubs are local to each object (stub_probe.c says why): the
# object defines some, and none is global or weak.
execute_process(COMMAND ${NM} ${OBJ} OUTPUT_VARIABLE syms RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${NM} ${OBJ} failed")
endif()
string(REGEX MATCHALL "[^\n]* [A-Za-z] (wl_xb_ea_|recomp_fp24_)[^\n]*" stubs "${syms}")
list(LENGTH stubs n)
if(n EQUAL 0)
    message(FATAL_ERROR "no stub in ${OBJ}: the probe no longer makes one\n${syms}")
endif()
foreach(s IN LISTS stubs)
    if(NOT s MATCHES " t (wl_xb_ea_|recomp_fp24_)")
        message(FATAL_ERROR "a stub shared between objects: ${s}")
    endif()
endforeach()
message(STATUS "${n} stubs, all local")
