#pragma once

#include "rgb_lighting.h"

namespace MusicRgbLightingPrefs {

void EnsureLoaded();

bool IsRandomPerTrackEnabled();
void SetRandomPerTrackEnabled(bool on);

rgb_lighting_mode_t GetLockedMode();
void SetLockedMode(rgb_lighting_mode_t mode);

rgb_lighting_mode_t PickMusicPlaybackMode();

}  // namespace MusicRgbLightingPrefs
