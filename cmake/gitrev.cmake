# Run at every build, so that the image names the commit it was built from and whether the tree
# had changes.
execute_process(COMMAND git rev-parse --short=10 HEAD
                OUTPUT_VARIABLE rev OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
if(failed)
  set(rev nogit)
endif()
execute_process(COMMAND git diff --quiet HEAD ERROR_QUIET RESULT_VARIABLE dirty)
if(dirty)
  string(APPEND rev +)
endif()
file(CONFIGURE OUTPUT ${OUT} CONTENT "#define GITREV \"${rev}\"\n")
