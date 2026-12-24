#pragma once
#include <stdint.h>

static inline int stalingrad_tree_has_wind(uint64_t hash)
{
    return hash == 0x55f04df013a896f1ULL || hash == 0x72f5a874c7bd4bfbULL ||
           hash == 0x80e448fb3ada10b4ULL || hash == 0xb9c5beadf93ac717ULL ||
           hash == 0x00ac1154e7bafd5bULL ||
           /* Ardennes, levels 1_21 / 1_22 / 1_24 (mods\recomp\trees\Trees-1_2x, tools\tree_preview\levels.py) */
           hash == 0x0ff39fa5c43d937eULL || hash == 0x2012c487fdee93f0ULL ||
           hash == 0x216e4426942300bbULL || hash == 0x2983f6c71d5b178bULL ||
           hash == 0x3ca1b0bb6890a382ULL || hash == 0x3e7d046f508511f2ULL ||
           hash == 0x5f0b3704a87c43afULL || hash == 0x658394f7cc4bcb73ULL ||
           hash == 0x66e265c8a5624c0fULL || hash == 0x8f2adfd5e9df1b35ULL ||
           hash == 0x9ed2a791439c0ffeULL || hash == 0x9f38afde0688bed0ULL ||
           hash == 0xa92858f7a141d1e2ULL || hash == 0xc710104d056a639eULL ||
           hash == 0xc8bf7223fc3cea40ULL || hash == 0xdee460bf8d3fd558ULL ||
           hash == 0x03e2e040005b756dULL || hash == 0x0cd78d6bf94488cfULL ||
           hash == 0x0e79bd0da5a82757ULL || hash == 0x6f0dc06e3fa65313ULL ||
           hash == 0x71533abeb16808c4ULL || hash == 0xa9e13759b78b4760ULL ||
           hash == 0xf5f12ec4405ef498ULL;
}

/* grass and bushes (Russia and Ardennes): they only move; no added twigs, no colour change. No normal map on disk: nv2a_gpu.c makes a flat one. */
static const uint64_t k_grass_wind[] = {
    0x7268c7a76713e78aULL, 0x80ad9296cd0482bbULL, 0xa1699c110f98cc27ULL,     /* 1_11 / 1_15 (the reeds: 1_22 too) */
    0x860878736d719a70ULL, 0x13dd9efd039c66d5ULL, 0x55a818a84a7a82b0ULL,     /* 1_21 / 1_24 */
    0x72cfd598ee9d20e2ULL, 0xf0fa83df49fa51abULL, 0xf7ee213080f74e7eULL,     /* 1_21, 1_22, 1_24 */
};
#define GRASS_WIND_N ((int)(sizeof k_grass_wind / sizeof k_grass_wind[0]))

static inline int grass_has_wind(uint64_t hash)
{
    for (int i = 0; i < GRASS_WIND_N; i++)
        if (k_grass_wind[i] == hash)
            return 1;
    return 0;
}
