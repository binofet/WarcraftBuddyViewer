#include "opcodes.h"

const char* op::name(uint32_t code) {
  switch (code) {
#define X(name, value) \
  case value:          \
    return #name;
    WB_OPCODES(X)
#undef X
    default: return "UNKNOWN";
  }
}
