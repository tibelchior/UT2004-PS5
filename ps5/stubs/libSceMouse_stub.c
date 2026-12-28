// The payload SDK has no stub for the console's mouse library: this names the imports ps5/glue/ps5_kbm.cpp makes.
// Link only, never packaged or run: the console's own module answers them.
#include <stdint.h>
int sceMouseInit(void) { return -1; }
int sceMouseOpen(int32_t user, int32_t type, int32_t index, const void *params) { return -1; }
int sceMouseRead(int32_t handle, void *samples, int32_t capacity) { return -1; }
