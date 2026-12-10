#ifndef PORT_SOUND_WII_AUDIO_H
#define PORT_SOUND_WII_AUDIO_H

// Wii audio output: a thread fed by the audio interface's DMA interrupt mixes the sound effects (SPU emulation)
// and the music (ADX) into 48 kHz stereo.

// Starts the output. Called once, from SPU_Init.
void Wii_AudioStart(void);

// Byte-swaps the compiled-in little-endian sound tables (PHD banks, SPU map) on big-endian. Called once at start-up,
// before the sound system is initialised.
void Wii_FixupSoundTables(void);

// Implemented in spu.c / adx_wii.c, called from the audio thread.
void SPU_Mix(short* out, int frames);
void ADX_Mix(short* out, int frames);

#endif
