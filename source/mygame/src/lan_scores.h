#pragma once
#include <stdint.h>
typedef struct {
    int32_t kills,deaths,points,score;
} LanScore;
typedef struct {
    LanScore row[4];
    int32_t team_score[2];
    uint8_t team[4],valid,teams;
} LanScores;
extern LanScores netplay_local_scores,netplay_match_scores;
extern int netplay_apply_scores;
