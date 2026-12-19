// Audio output: Windows waveOut playback and/or a WAV file recording.
#pragma once
#include <stdint.h>

void audio_out_init(int sample_rate, bool play, const char* wav_path);
// Queue interleaved stereo 16-bit samples (frames = sample pairs).
void audio_out_push(const int16_t* stereo, int frames);
void audio_out_pause(bool on);       // the pause menu holds playback
// Sound output (the menu's Sound page): the PC's playback devices, and which one to use. "" = Automatic
// (Windows' default device, followed when it changes). A name that isn't there (unplugged) also means Automatic.
int audio_out_device_count(void);
const char* audio_out_device_name(int i);       // UTF-8
void audio_out_set_device(const char* name);    // switches straight away if the sound is already playing
void audio_out_close(void);
