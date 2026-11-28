#ifndef METRO_AUDIO_H
#define METRO_AUDIO_H

#include "audio_system.h"

AudioSystem* metro_audio_create(const char* bank_path);
void metro_audio_start_music(AudioSystem* audio);

#endif
