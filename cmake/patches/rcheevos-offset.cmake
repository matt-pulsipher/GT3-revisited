# rcheevos 12.5.0 computes the offset of a trailing array through a null
# pointer. Use standard offsetof so UBSan can check conditions and values.
# The dependency is a tarball inside a checkout, so git apply would skip it.
set(header "src/rcheevos/rc_internal.h")
file(READ "${header}" source)
string(REPLACE "RC_OFFSETOF((*(container_type*)NULL),trailing_field)"
               "offsetof(container_type, trailing_field)" patched "${source}")
if(NOT patched STREQUAL source)
  string(REPLACE "#include \"rc_util.h\"" "#include \"rc_util.h\"\n#include <stddef.h>" patched "${patched}")
  file(WRITE "${header}" "${patched}")
endif()
