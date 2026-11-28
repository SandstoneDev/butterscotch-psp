#include "metro_audio.h"

#include "fmod/fmod.h"
#include "log.h"
#include "stb_ds.h"

#include <pspaudio.h>
#include <pspkernel.h>
#include <pspsysmem.h>
#include <stdlib.h>
#include <string.h>

enum {
    SAMPLE_RATE = 22050,
    BLOCK_FRAMES = 512,
    SOURCE_FRAMES = BLOCK_FRAMES / 2,
    MAX_CLIPS = 64,
    MAX_BANK_BYTES = 16 * 1024 * 1024,
    MAX_VOICES = 9,
    FIRST_HANDLE = 100000,
    FIRST_STREAM = 300000,
    STREAM_SLOTS = 2,
    MONO_S16 = 1,
    STEREO_MULAW = 2,
    UNITY_GAIN = 4096,
    UNITY_PITCH = 65536,
};

static const char music_name[] = "Paris2.ogg";

typedef struct {
    char magic[4];
    uint32_t rate;
    uint32_t count;
    uint32_t payload_bytes;
} BankHeader;

typedef struct {
    char name[48];
    uint32_t offset;
    uint32_t frames;
    uint32_t format;
} BankEntry;

typedef struct {
    const BankEntry* clip;
    int32_t handle;
    int32_t sound;
    int32_t priority;
    uint32_t position;
    uint32_t fraction;
    uint32_t pitch;
    float gain;
    float target_gain;
    uint32_t fade_blocks;
    bool loop;
    bool paused;
} Voice;

typedef struct {
    bool active;
    float gain;
    uint32_t pitch;
} Stream;

typedef struct {
    AudioSystem base;
    BankEntry clips[MAX_CLIPS];
    Voice voices[MAX_VOICES];
    Stream streams[STREAM_SLOTS];
    int16_t mulaw[256];
    int8_t* sound_clips;
    const uint8_t* samples;
    const BankEntry* music;
    SceUID bank_memory;
    SceUID mutex;
    SceUID thread;
    int channel;
    uint32_t payload_bytes;
    uint32_t clip_count;
    int32_t next_handle;
    int voice_limit;
    float master;
    bool paused;
    bool suspended;
    bool stopping;
    uint32_t mixed_blocks;
    uint32_t music_plays;
    uint32_t effect_plays;
    uint32_t max_mix_us;
    int output_error;
} MetroAudio;

static AudioSystemVtable metro_vtable;
// The channel can still be consuming the preceding block while the next is mixed.
static int16_t output[2][BLOCK_FRAMES * 2] __attribute__((aligned(64)));

static void lock(MetroAudio* audio) {
    sceKernelWaitSema(audio->mutex, 1, NULL);
}

static void unlock(MetroAudio* audio) {
    sceKernelSignalSema(audio->mutex, 1);
}

static const BankEntry* find_clip(const MetroAudio* audio, const char* name) {
    if (!name) return NULL;
    for (uint32_t i = 0; i < audio->clip_count; ++i) {
        if (!strcmp(audio->clips[i].name, name)) return &audio->clips[i];
    }
    return NULL;
}

static bool read_bank(MetroAudio* audio, const char* path) {
    FILE* file = path ? fopen(path, "rb") : NULL;
    if (!file) {
        logWarn("event=audio phase=bank status=missing\n");
        return false;
    }
    BankHeader header;
    bool valid = fread(&header, sizeof(header), 1, file) == 1
        && !memcmp(header.magic, "MAB1", 4) && header.rate == SAMPLE_RATE
        && header.count && header.count <= MAX_CLIPS
        && header.payload_bytes && header.payload_bytes <= MAX_BANK_BYTES
        && fread(audio->clips, sizeof(BankEntry), header.count, file) == header.count;
    uint32_t offset = 0;
    for (uint32_t i = 0; valid && i < header.count; ++i) {
        const BankEntry* entry = &audio->clips[i];
        // Mono PCM16 and stereo mu-law both store two bytes per source frame.
        valid = entry->name[0] && memchr(entry->name, 0, sizeof(entry->name))
            && entry->offset == offset && entry->frames
            && entry->frames <= (header.payload_bytes - offset) / 2
            && (entry->format == MONO_S16 || entry->format == STEREO_MULAW);
        if (valid) offset += entry->frames * 2;
    }
    if (valid && offset == header.payload_bytes) {
        audio->clip_count = header.count;
        audio->music = find_clip(audio, music_name);
        valid = audio->music && audio->music->format == STEREO_MULAW;
    } else {
        valid = false;
    }
    if (valid) {
        // Keep the bank outside the fixed newlib heap used by the VM and renderer.
        audio->bank_memory = sceKernelAllocPartitionMemory(PSP_MEMORY_PARTITION_USER,
            "Metro audio bank", PSP_SMEM_High, header.payload_bytes, NULL);
        if (audio->bank_memory >= 0) {
            void* samples = sceKernelGetBlockHeadAddr(audio->bank_memory);
            valid = samples && fread(samples, 1, header.payload_bytes, file) == header.payload_bytes
                && fgetc(file) == EOF && !ferror(file);
            if (valid) {
                audio->samples = samples;
                audio->payload_bytes = header.payload_bytes;
            }
        } else {
            logWarn("event=audio phase=bank status=alloc_failed bytes=%u error=0x%08x\n",
                header.payload_bytes, (unsigned)audio->bank_memory);
            valid = false;
        }
    }
    fclose(file);
    if (!valid) logWarn("event=audio phase=bank status=unavailable\n");
    return valid;
}

static int16_t decode_mulaw(unsigned code) {
    code ^= 255;
    const int magnitude = (((code & 15) << 3) + 0x84) << ((code >> 4) & 7);
    return code & 128 ? 0x84 - magnitude : magnitude - 0x84;
}

static float clip_gain(float gain) {
    if (!(gain > 0)) return 0;
    return gain <= 4 ? gain : 4;
}

static uint32_t fixed_pitch(float pitch) {
    if (!(pitch > 0.125f)) return UNITY_PITCH / 8;
    if (pitch > 4) return UNITY_PITCH * 4;
    return (uint32_t)(pitch * UNITY_PITCH);
}

static int16_t clip_sample(int sample) {
    if (sample < -32768) return -32768;
    if (sample > 32767) return 32767;
    return (int16_t)sample;
}

static void mix_voice(MetroAudio* audio, Voice* voice, int mixed[SOURCE_FRAMES][2]) {
    if (!voice->clip || voice->paused) return;
    if (voice->fade_blocks) {
        voice->gain += (voice->target_gain - voice->gain) / (float)voice->fade_blocks;
        --voice->fade_blocks;
    }
    const BankEntry* clip = voice->clip;
    const uint8_t* samples = audio->samples + clip->offset;
    const int gain = (int)(clip_gain(voice->gain * audio->master *
        AudioSystem_soundGroupGain(&audio->base, voice->sound)) * UNITY_GAIN);
    uint32_t position = voice->position;
    uint32_t fraction = voice->fraction;
    for (unsigned i = 0; i < SOURCE_FRAMES; ++i) {
        if (position >= clip->frames) {
            if (!voice->loop) break;
            position %= clip->frames;
        }
        if (clip->format == MONO_S16) {
            const int sample = ((const int16_t*)samples)[position] * gain >> 12;
            mixed[i][0] += sample;
            mixed[i][1] += sample;
        } else {
            mixed[i][0] += audio->mulaw[samples[position * 2]] * gain >> 12;
            mixed[i][1] += audio->mulaw[samples[position * 2 + 1]] * gain >> 12;
        }
        fraction += voice->pitch;
        position += fraction >> 16;
        fraction &= UNITY_PITCH - 1;
    }
    if (position >= clip->frames) {
        if (voice->loop) position %= clip->frames;
        else voice->clip = NULL;
    }
    voice->position = position;
    voice->fraction = fraction;
}

static int audio_thread(SceSize argument_bytes, void* arguments) {
    if (argument_bytes != sizeof(MetroAudio*)) return -1;
    MetroAudio* audio = *(MetroAudio**)arguments;
    unsigned buffer = 0;
    int previous[2] = {0, 0};
    for (;;) {
        lock(audio);
        if (audio->stopping) {
            unlock(audio);
            return 0;
        }
        const uint32_t begin = sceKernelGetSystemTimeLow();
        int mixed[SOURCE_FRAMES][2] = {0};
        if (!audio->paused && !audio->suspended) {
            for (int i = 0; i < audio->voice_limit; ++i) {
                mix_voice(audio, &audio->voices[i], mixed);
            }
        }
        int16_t* block = output[buffer];
        for (unsigned i = 0; i < SOURCE_FRAMES; ++i) {
            const int left = clip_sample(mixed[i][0]);
            const int right = clip_sample(mixed[i][1]);
            block[4 * i] = (previous[0] + left) >> 1;
            block[4 * i + 1] = (previous[1] + right) >> 1;
            block[4 * i + 2] = left;
            block[4 * i + 3] = right;
            previous[0] = left;
            previous[1] = right;
        }
        const uint32_t elapsed = sceKernelGetSystemTimeLow() - begin;
        if (elapsed > audio->max_mix_us) audio->max_mix_us = elapsed;
        ++audio->mixed_blocks;
        unlock(audio);
        sceKernelDcacheWritebackRange(block, sizeof(output[buffer]));
        const int result = sceAudioOutputBlocking(audio->channel, PSP_AUDIO_VOLUME_MAX, block);
        if (result < 0) {
            lock(audio);
            audio->output_error = result;
            unlock(audio);
            return result;
        }
        buffer ^= 1;
    }
}

static Stream* find_stream(MetroAudio* audio, int32_t sound) {
    if (sound < FIRST_STREAM || sound >= FIRST_STREAM + STREAM_SLOTS) return NULL;
    Stream* stream = &audio->streams[sound - FIRST_STREAM];
    return stream->active ? stream : NULL;
}

static const BankEntry* sound_clip(MetroAudio* audio, int32_t sound) {
    if (find_stream(audio, sound)) return audio->music;
    const DataWin* data = audio->base.dw;
    if (!data || !audio->sound_clips || sound < 0 || (uint32_t)sound >= data->sond.count) return NULL;
    const int clip = audio->sound_clips[sound];
    return clip >= 0 ? &audio->clips[clip] : NULL;
}

static bool voice_matches(const Voice* voice, int32_t sound) {
    return voice->clip && (voice->handle == sound || voice->sound == sound);
}

static Voice* first_voice(MetroAudio* audio, int32_t sound) {
    for (int i = 0; i < audio->voice_limit; ++i) {
        if (voice_matches(&audio->voices[i], sound)) return &audio->voices[i];
    }
    return NULL;
}

static void metro_init(AudioSystem* base, DataWin* data, MAYBE_UNUSED FileSystem* fs) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    base->dw = data;
    arrput(base->audioGroups, data);
    if (data->sond.count) audio->sound_clips = malloc(data->sond.count);
    unsigned mapped = 0;
    if (audio->sound_clips) {
        for (uint32_t i = 0; i < data->sond.count; ++i) {
            const Sound* sound = &data->sond.sounds[i];
            const BankEntry* clip = sound->present ? find_clip(audio, sound->name) : NULL;
            audio->sound_clips[i] = clip ? (int8_t)(clip - audio->clips) : -1;
            if (clip) ++mapped;
        }
    }
    unlock(audio);
    logInfo("event=audio phase=init effects_mapped=%u effects_banked=%u\n",
        mapped, audio->clip_count - 1);
}

static int32_t play_sound(AudioSystem* base, int32_t sound, int32_t priority, bool loop) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    const BankEntry* clip = sound_clip(audio, sound);
    if (!clip || audio->output_error) {
        unlock(audio);
        return -1;
    }
    Stream* stream = find_stream(audio, sound);
    Voice* voice = &audio->voices[0];
    if (!stream) {
        voice = NULL;
        for (int i = 1; i < audio->voice_limit; ++i) {
            Voice* candidate = &audio->voices[i];
            if (!candidate->clip) {
                voice = candidate;
                break;
            }
            if (candidate->priority <= priority && (!voice || candidate->priority < voice->priority
                || (candidate->priority == voice->priority && candidate->handle < voice->handle))) {
                voice = candidate;
            }
        }
    }
    if (!voice) {
        unlock(audio);
        return -1;
    }
    const int32_t handle = audio->next_handle;
    if (handle == INT32_MAX) audio->next_handle = FIRST_HANDLE;
    else if (handle == FIRST_STREAM - 1) audio->next_handle = FIRST_STREAM + STREAM_SLOTS;
    else ++audio->next_handle;
    const float gain = stream ? stream->gain : clip_gain(base->dw->sond.sounds[sound].volume);
    *voice = (Voice){
        .clip = clip, .handle = handle, .sound = sound, .priority = priority,
        .pitch = stream ? stream->pitch : UNITY_PITCH, .gain = gain, .loop = loop,
    };
    if (stream) ++audio->music_plays;
    else ++audio->effect_plays;
    unlock(audio);
    return handle;
}

static void stop_sound(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    for (int i = 0; i < audio->voice_limit; ++i) {
        if (voice_matches(&audio->voices[i], sound)) audio->voices[i].clip = NULL;
    }
    unlock(audio);
}

static void stop_all(AudioSystem* base) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    memset(audio->voices, 0, sizeof(audio->voices));
    unlock(audio);
}

static bool is_playing(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    bool playing = false;
    if (!audio->output_error && !audio->paused && !audio->suspended) {
        for (int i = 0; i < audio->voice_limit; ++i) {
            const Voice* voice = &audio->voices[i];
            if (voice_matches(voice, sound) && !voice->paused) {
                playing = true;
                break;
            }
        }
    }
    unlock(audio);
    return playing;
}

static void set_paused(AudioSystem* base, int32_t sound, bool paused) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    for (int i = 0; i < audio->voice_limit; ++i) {
        if (voice_matches(&audio->voices[i], sound)) audio->voices[i].paused = paused;
    }
    unlock(audio);
}

static void pause_sound(AudioSystem* base, int32_t sound) { set_paused(base, sound, true); }
static void resume_sound(AudioSystem* base, int32_t sound) { set_paused(base, sound, false); }

static void set_all_paused(AudioSystem* base, bool paused) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    audio->paused = paused;
    unlock(audio);
}

static void pause_all(AudioSystem* base) { set_all_paused(base, true); }
static void resume_all(AudioSystem* base) { set_all_paused(base, false); }

static void set_suspended(AudioSystem* base, bool suspended) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    audio->suspended = suspended;
    unlock(audio);
}

static void suspend_audio(AudioSystem* base) { set_suspended(base, true); }
static void resume_audio(AudioSystem* base) { set_suspended(base, false); }

static void set_sound_gain(AudioSystem* base, int32_t sound, float gain, uint32_t time_ms) {
    MetroAudio* audio = (MetroAudio*)base;
    const uint32_t blocks = ((uint64_t)time_ms * SAMPLE_RATE + SOURCE_FRAMES * 1000 - 1)
        / (SOURCE_FRAMES * 1000);
    gain = clip_gain(gain);
    lock(audio);
    Stream* stream = find_stream(audio, sound);
    if (stream) stream->gain = gain;
    for (int i = 0; i < audio->voice_limit; ++i) {
        Voice* voice = &audio->voices[i];
        if (!voice_matches(voice, sound)) continue;
        voice->target_gain = gain;
        voice->fade_blocks = blocks;
        if (!blocks) voice->gain = gain;
    }
    unlock(audio);
}

static float get_sound_gain(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    const Voice* voice = first_voice(audio, sound);
    const Stream* stream = find_stream(audio, sound);
    const float gain = voice ? voice->gain : stream ? stream->gain : 0;
    unlock(audio);
    return gain;
}

static void set_sound_pitch(AudioSystem* base, int32_t sound, float pitch) {
    MetroAudio* audio = (MetroAudio*)base;
    const uint32_t rate = fixed_pitch(pitch);
    lock(audio);
    Stream* stream = find_stream(audio, sound);
    if (stream) stream->pitch = rate;
    for (int i = 0; i < audio->voice_limit; ++i) {
        if (voice_matches(&audio->voices[i], sound)) audio->voices[i].pitch = rate;
    }
    unlock(audio);
}

static float get_sound_pitch(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    const Voice* voice = first_voice(audio, sound);
    const Stream* stream = find_stream(audio, sound);
    const uint32_t pitch = voice ? voice->pitch : stream ? stream->pitch : UNITY_PITCH;
    unlock(audio);
    return (float)pitch / UNITY_PITCH;
}

static float get_position(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    const Voice* voice = first_voice(audio, sound);
    const float seconds = voice ? (float)voice->position / SAMPLE_RATE : 0;
    unlock(audio);
    return seconds;
}

static void set_position(AudioSystem* base, int32_t sound, float seconds) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    for (int i = 0; i < audio->voice_limit; ++i) {
        Voice* voice = &audio->voices[i];
        if (!voice_matches(voice, sound)) continue;
        const float frame = seconds * SAMPLE_RATE;
        if (!(frame > 0)) voice->position = 0;
        else if (frame >= voice->clip->frames) voice->position = voice->clip->frames - 1;
        else voice->position = (uint32_t)frame;
        voice->fraction = 0;
    }
    unlock(audio);
}

static float get_length(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    const Voice* voice = first_voice(audio, sound);
    const BankEntry* clip = voice ? voice->clip : sound_clip(audio, sound);
    const float seconds = clip ? (float)clip->frames / SAMPLE_RATE : 0;
    unlock(audio);
    return seconds;
}

static void set_master_gain(AudioSystem* base, float gain) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    audio->master = clip_gain(gain);
    unlock(audio);
}

static void set_listener_gain(AudioSystem* base, float gain, MAYBE_UNUSED int32_t listener) {
    set_master_gain(base, gain);
}

static void set_channels(AudioSystem* base, int32_t count) {
    MetroAudio* audio = (MetroAudio*)base;
    if (count < 1) count = 1;
    if (count >= MAX_VOICES) count = MAX_VOICES - 1;
    const int limit = count + 1;
    lock(audio);
    for (int i = limit; i < audio->voice_limit; ++i) audio->voices[i].clip = NULL;
    audio->voice_limit = limit;
    unlock(audio);
}

static void set_group_gain(AudioSystem* base, int32_t group, float gain, uint32_t time_ms) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    AudioSystem_setGroupGain(base, group, clip_gain(gain), time_ms);
    unlock(audio);
}

static void update_audio(AudioSystem* base, float dt) {
    if (!base->groupGainCount) return;
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    AudioSystem_updateGroupGains(base, dt);
    unlock(audio);
}

static void group_load(MAYBE_UNUSED AudioSystem* base, MAYBE_UNUSED int32_t group) {}

static bool group_is_loaded(MAYBE_UNUSED AudioSystem* base, int32_t group) {
    return group == 0;
}

static int32_t create_stream(AudioSystem* base, const char* path) {
    const char* filename = path;
    if (!filename) return -1;
    for (const char* cursor = path; *cursor; ++cursor) {
        if (*cursor == '/' || *cursor == '\\') filename = cursor + 1;
    }
    if (strcmp(filename, music_name)) return -1;
    MetroAudio* audio = (MetroAudio*)base;
    int32_t sound = -1;
    lock(audio);
    for (int i = 0; i < STREAM_SLOTS; ++i) {
        if (!audio->streams[i].active) {
            audio->streams[i] = (Stream){.active = true, .gain = 1.0f, .pitch = UNITY_PITCH};
            sound = FIRST_STREAM + i;
            break;
        }
    }
    unlock(audio);
    return sound;
}

static bool destroy_stream(AudioSystem* base, int32_t sound) {
    MetroAudio* audio = (MetroAudio*)base;
    lock(audio);
    Stream* stream = find_stream(audio, sound);
    if (stream) {
        if (voice_matches(&audio->voices[0], sound)) audio->voices[0].clip = NULL;
        stream->active = false;
    }
    unlock(audio);
    return stream != NULL;
}

static void set_spatial(MAYBE_UNUSED AudioSystem* base, MAYBE_UNUSED int32_t handle,
        MAYBE_UNUSED float x, MAYBE_UNUSED float y, MAYBE_UNUSED float z,
        MAYBE_UNUSED float vx, MAYBE_UNUSED float vy, MAYBE_UNUSED float vz,
        MAYBE_UNUSED float reference, MAYBE_UNUSED float max, MAYBE_UNUSED float factor) {}

static void set_listener(AudioSystem* base, float x, float y, float z) {
    base->listenerX = x;
    base->listenerY = y;
    base->listenerZ = z;
}

static int32_t play_encoded(MAYBE_UNUSED AudioSystem* base, MAYBE_UNUSED const uint8_t* data,
        MAYBE_UNUSED size_t bytes, MAYBE_UNUSED bool loop) {
    return -1;
}

static void release_audio(MetroAudio* audio) {
    if (audio->thread >= 0) sceKernelDeleteThread(audio->thread);
    if (audio->channel >= 0) sceAudioChRelease(audio->channel);
    if (audio->mutex >= 0) sceKernelDeleteSema(audio->mutex);
    if (audio->bank_memory >= 0) sceKernelFreePartitionMemory(audio->bank_memory);
    free(audio->sound_clips);
    free(audio->base.groupGains);
    arrfree(audio->base.audioGroups);
    free(audio);
}

static void destroy_audio(AudioSystem* base) {
    MetroAudio* audio = (MetroAudio*)base;
    Fmod_audioDestroy(base);
    lock(audio);
    audio->stopping = true;
    unlock(audio);
    sceKernelWaitThreadEnd(audio->thread, NULL);
    logInfo("event=audio phase=shutdown music_plays=%u effect_plays=%u blocks=%u"
        " max_mix_us=%u output_error=0x%08x\n", audio->music_plays, audio->effect_plays,
        audio->mixed_blocks, audio->max_mix_us, (unsigned)audio->output_error);
    release_audio(audio);
}

static AudioSystemVtable metro_vtable = {
    .init = metro_init,
    .destroy = destroy_audio,
    .update = update_audio,
    .playSound = play_sound,
    .setSoundSpatial = set_spatial,
    .setListenerPosition = set_listener,
    .stopSound = stop_sound,
    .stopAll = stop_all,
    .isPlaying = is_playing,
    .pauseSound = pause_sound,
    .resumeSound = resume_sound,
    .pauseAll = pause_all,
    .resumeAll = resume_all,
    .suspend = suspend_audio,
    .resume = resume_audio,
    .setSoundGain = set_sound_gain,
    .getSoundGain = get_sound_gain,
    .setSoundPitch = set_sound_pitch,
    .getSoundPitch = get_sound_pitch,
    .getTrackPosition = get_position,
    .setTrackPosition = set_position,
    .getSoundLength = get_length,
    .setMasterGain = set_master_gain,
    .setMasterGainForListener = set_listener_gain,
    .setChannelCount = set_channels,
    .setGroupGain = set_group_gain,
    .groupLoad = group_load,
    .groupIsLoaded = group_is_loaded,
    .createStream = create_stream,
    .destroyStream = destroy_stream,
    .playEncoded = play_encoded,
};

AudioSystem* metro_audio_create(const char* path) {
    MetroAudio* audio = calloc(1, sizeof(*audio));
    if (!audio) {
        logWarn("event=audio phase=create status=alloc_failed\n");
        return NULL;
    }
    audio->bank_memory = audio->mutex = audio->thread = audio->channel = -1;
    audio->base.vtable = &metro_vtable;
    audio->master = 1.0f;
    audio->next_handle = FIRST_HANDLE;
    audio->voice_limit = MAX_VOICES;
    if (!read_bank(audio, path)) {
        release_audio(audio);
        return NULL;
    }
    for (unsigned i = 0; i < 256; ++i) audio->mulaw[i] = decode_mulaw(i);
    int error = audio->mutex = sceKernelCreateSema("Metro audio", 0, 1, 1, NULL);
    if (error >= 0)
        error = audio->channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL,
            BLOCK_FRAMES, PSP_AUDIO_FORMAT_STEREO);
    if (error >= 0)
        error = audio->thread = sceKernelCreateThread("Metro audio feeder", audio_thread,
            0x18, 16 * 1024, PSP_THREAD_ATTR_USER, NULL);
    if (error >= 0) error = sceKernelStartThread(audio->thread, sizeof(audio), &audio);
    if (error < 0) {
        logWarn("event=audio phase=create status=failed error=0x%08x\n", (unsigned)error);
        release_audio(audio);
        return NULL;
    }
    logInfo("event=audio phase=ready sample_bytes=%u rate=%u effects=%u channel=%d\n",
        audio->payload_bytes, SAMPLE_RATE, audio->clip_count - 1, audio->channel);
    return &audio->base;
}

void metro_audio_start_music(AudioSystem* base) {
    if (!base || base->vtable != &metro_vtable) return;
    const int32_t sound = create_stream(base, music_name);
    if (sound < 0) return;
    set_sound_gain(base, sound, 0.7f, 0);
    const int32_t handle = play_sound(base, sound, 100, true);
    if (handle < 0) destroy_stream(base, sound);
    logInfo("event=audio phase=music track=%s handle=%d\n", music_name, handle);
}
