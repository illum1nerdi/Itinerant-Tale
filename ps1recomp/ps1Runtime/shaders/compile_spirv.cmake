# Compiles one presenter shader to a SPIR-V C header (cmake -P script, run by
# the build; see ps1Runtime/CMakeLists.txt). If glslangValidator fails (an
# old version without -g0, a broken install), the pre-built header is used
# instead, with a warning, so the build still succeeds.
#
#   -DGLSLANG=<exe> -DSRC=<present.frag> -DOUT=<header> -DVAR=<array name>
#   -DINCLUDE_DIR=<shaders/> -DFALLBACK=<shaders/spv/header>

execute_process(
    COMMAND ${GLSLANG} -V -g0 --target-env vulkan1.0 --vn ${VAR} -I${INCLUDE_DIR}
            -o ${OUT} ${SRC}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output)
if(NOT result EQUAL 0)
    message(WARNING "glslangValidator failed on ${SRC}; using the pre-built "
                    "${FALLBACK} (edits to the shader are not in this build):\n${output}")
    configure_file(${FALLBACK} ${OUT} COPYONLY)
endif()
