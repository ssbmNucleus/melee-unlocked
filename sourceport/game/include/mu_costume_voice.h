#ifndef MU_COSTUME_VOICE_H
#define MU_COSTUME_VOICE_H

#include <dolphin/types.h>

struct Fighter;
u32 mu_port_costume_voice(const struct Fighter*);
int mu_fighter_play_voice(const struct Fighter*, int id, int vol, int pan, int track);
void mu_ax_voice_request(u32 request);
u32 mu_synth_voice_load(int bank, const u8* data, u32 size);
void mu_synth_voice_select(u32 request, int bank, int sample);
void mu_synth_voice_reset(void);

#endif
