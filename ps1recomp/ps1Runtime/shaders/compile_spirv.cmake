# Compiles one presenter shader to a SPIR-V C header (cmake -P script, run by
# the build; see ps1Runtime/CMakeLists.txt).
#
# An error in the shader stops the build. Only when glslangValidator cannot
# do the job at all (it does not run, or it is too old to know -g0 or
# --target-env) is the pre-built header used instead, with a warning, so the
# build still succeeds without a working glslang.
#
#   -DGLSLANG=<exe> -DSRC=<present.frag> -DOUT=<header> -DVAR=<array name>
#   -DINCLUDE_DIR=<shaders/> -DFALLBACK=<shaders/spv/header>

function(use_fallback why)
    message(WARNING "${why}; using the pre-built ${FALLBACK} "
                    "(edits to the shaders are not in this build)")
    configure_file(${FALLBACK} ${OUT} COPYONLY)
endfunction()

# Does it run?
execute_process(
    COMMAND ${GLSLANG} -v
    RESULT_VARIABLE probe
    OUTPUT_VARIABLE probe_out
    ERROR_VARIABLE probe_out)
if(NOT probe EQUAL 0)
    use_fallback("glslangValidator (${GLSLANG}) does not run: ${probe} ${probe_out}")
    return()
endif()

execute_process(
    COMMAND ${GLSLANG} -V -g0 --target-env vulkan1.0 --vn ${VAR} -I${INCLUDE_DIR}
            -o ${OUT} ${SRC}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output)
if(result EQUAL 0)
    return()
endif()
# Compile errors are reported as "ERROR: <file>:<line>: ..."; a command
# line it does not understand as "<exe>: Error: unrecognized ...".
if(output MATCHES "ERROR:")
    message(FATAL_ERROR "${SRC} does not compile:\n${output}")
endif()
use_fallback("glslangValidator cannot compile ${SRC} (too old for -g0 / --target-env?):\n${output}")
