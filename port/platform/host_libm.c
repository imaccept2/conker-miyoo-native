/* The C-library functions the game's code refers to by address (in its tables) or calls without defining
 * them: defined here, in the program, so no game data points into a shared library. Correctly rounded or exact,
 * as the N64's instructions are (sqrt.s); the game's own sinf/cosf/expf/... stay the game's. */
#include <math.h>
#include <string.h>

float sqrtf(float x) { return __builtin_sqrtf(x); }
double sqrt(double x) { return __builtin_sqrt(x); }
float fabsf(float x) { return __builtin_fabsf(x); }
double fabs(double x) { return __builtin_fabs(x); }
