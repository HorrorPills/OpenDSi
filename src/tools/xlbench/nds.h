// Host stand-in for the DS SDK parts xlate.c uses (translation benchmark only).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#define BUS_CLOCK 33513982
static inline void DC_FlushRange(const void *p, unsigned n) { (void)p; (void)n; }
static inline void IC_InvalidateRange(const void *p, unsigned n) { (void)p; (void)n; }
static inline uint32_t cpuGetTiming(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)((uint64_t)t.tv_sec * BUS_CLOCK + (uint64_t)t.tv_nsec * BUS_CLOCK / 1000000000ull); }
