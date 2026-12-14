#ifndef TTY_WASM_MATH_H
#define TTY_WASM_MATH_H

#define INFINITY __builtin_inf()
#define isfinite __builtin_isfinite
#define fabs __builtin_fabs
#define floor __builtin_floor
#define floorf __builtin_floorf
#define ceil __builtin_ceil
#define ceilf __builtin_ceilf
#define sqrt __builtin_sqrt

double cos(double), sin(double), pow(double, double);
static inline double fmin(double a, double b) { return a < b || __builtin_isnan(b) ? a : b; }
static inline double fmax(double a, double b) { return a > b || __builtin_isnan(b) ? a : b; }

#endif
