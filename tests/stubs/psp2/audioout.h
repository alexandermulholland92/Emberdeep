/* Minimal audioout surface, host type-check only. Anything declared here
   must be reachable from the SDK's own psp2/audioout.h - see
   tools/check_stubs.sh. */
#ifndef STUB_PSP2_AUDIOOUT_H
#define STUB_PSP2_AUDIOOUT_H
typedef enum SceAudioOutPortType {
    SCE_AUDIO_OUT_PORT_TYPE_MAIN = 0,
    SCE_AUDIO_OUT_PORT_TYPE_BGM = 1,
    SCE_AUDIO_OUT_PORT_TYPE_VOICE = 2
} SceAudioOutPortType;
typedef enum SceAudioOutMode {
    SCE_AUDIO_OUT_MODE_MONO = 0,
    SCE_AUDIO_OUT_MODE_STEREO = 1
} SceAudioOutMode;
typedef enum SceAudioOutChannelFlag {
    SCE_AUDIO_VOLUME_FLAG_L_CH = 0x1,
    SCE_AUDIO_VOLUME_FLAG_R_CH = 0x2
} SceAudioOutChannelFlag;
int sceAudioOutOpenPort(SceAudioOutPortType type, int len, int freq, SceAudioOutMode mode);
int sceAudioOutReleasePort(int port);
int sceAudioOutOutput(int port, const void *buf);
int sceAudioOutSetVolume(int port, SceAudioOutChannelFlag ch, int *vol);
#endif
