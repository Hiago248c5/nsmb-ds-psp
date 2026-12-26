#ifndef DISPATCH_H
#define DISPATCH_H
#include "cpu.h"
typedef struct { u32 addr; Fn fn; } Entry;
typedef struct { const char *name; u32 base, end; const Entry *entries; int count; const u32 *sample; int samples; } Module;
extern const Module modules[];
extern const int module_count;
#endif
