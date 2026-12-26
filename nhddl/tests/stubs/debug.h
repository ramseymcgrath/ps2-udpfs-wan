#pragma once
#include <stdarg.h>
// Only logString uses the debug screen, and no test calls it.
#define scr_vprintf(str, args) (void)(args)
