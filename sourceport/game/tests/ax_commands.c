/* Run disc command bytes through the production interpreter and observe the
 * exact sample/volume sent to synthesis. No disc, renderer or audio device. */
#include "sysdolphin/baselib/axdriver.c"
#include <melee/ft/types.h>
#include <melee/gm/types.h>

extern int printf(const char*, ...);
extern void abort(void);
static int calls, sample, volume, priority_seen;
static u32 request_seen;
static int bank_seen;
static struct gm_80479D58_t engine;
static int online;

struct gm_80479D58_t* mu_gm_engine_state(void) { return &engine; }
int mu_online_active(void) { return online; }
int mu_online_resim_active(void) { return online; }
const char* mu_test_getenv(const char* name) { return NULL; }
void mu_online_abi_log(const char* line) {}
void mu_trace_native_audio_start(int id, int vol, int pan, int track, int channel) {}
void mu_trace_native_ax_request(int id, int vol, int pan, int track, int channel) {}
int mu_experiment_defer_native_sound(int id) { return 0; }
u32 mu_native_retrace_count(void) { return 0; }
void mu_addr32_failed(const void* ptr, const char* file, int line) { abort(); }
BOOL OSDisableInterrupts(void) { return 0; }
BOOL OSRestoreInterrupts(BOOL enabled) { return enabled; }
u32 mu_port_costume_voice(const Fighter* fp) { return 27 + fp->player_idx; }
int lbAudioAx_80023870(int id, int vol, int pan, int track)
{
    return HSD_AudioSFXStartParam(id, vol, pan, track, 7);
}

void mu_synth_voice_select(u32 request, int bank, int id)
{
    request_seen = request;
    bank_seen = bank;
}
float mu_sqrtf(float value) { return __builtin_sqrtf(value); }

void HSD_Panic(const char* file, u32 line, const char* message) { abort(); }
void __assert(const char* file, u32 line, const char* message) { abort(); }
void OSReport(char* fmt, ...) {}
void HSD_SynthSFXKeyOff(int id) {}
void HSD_SynthSFXSetPriority(int id, int priority) {}
void HSD_SynthSFXSetVolumeFade(int id, u8 vol, int flag) {}
void HSD_SynthSFXSetPan(int id, u8 vol) {}
void HSD_SynthSFXSetPitchRatio(int id, int flag, float ratio) {}
void HSD_SynthSFXSetMix(int id, float main, float a, float b) {}
bool HSD_SynthSFXPlayWithGroup(int id, u8 vol, u8 vol2, u8 pan,
                             int priority, int itd, int group,
                             float p1, float p2, float main, float a, float b)
{
    ++calls;
    sample = id;
    volume = vol;
    priority_seen = priority;
    return 1;
}

int main(void)
{
    _Alignas(u32) unsigned char bytes[] = {
        0x04, 0x00, 0x00, 0x0F, /* priority 15 */
        0x06, 0x00, 0x00, 0x99, /* volume 153, no wait */
        0x01, 0x00, 0x03, 0x9A, /* play sample 922 */
        0x00, 0x00, 0x00, 0x01, /* execute, wait 1 */
        0x0E, 0x00, 0x00, 0x00, /* sleep */
    };
    static _Alignas(u32) unsigned char same_sound[] = {
        0x01, 0x00, 0x03, 0x9A, /* play sample 922 */
        0x00, 0x00, 0x00, 0x01, /* execute, wait 1 */
    };
    static be_u32 offsets[19];
    static __typeof__(*AXDriver_804D77BC) scripts[1];
    static Fighter p1, p2;
    const int id = 180000;
    int i;
    p1.x8_spawnNum = 1;
    p2.x8_spawnNum = 2;
    p2.player_idx = 1;
    AXDriver_804D77B0 = 19;
    AXDriver_804D77B4 = offsets;
    AXDriver_804D77B8 = 1;
    AXDriver_804D77BC = scripts;
    for (i = 7; i >= 0; i--)
        AXDriverLink(&AXDriver_804C45A0[i], &AXDriver_804D7790);
    DISC_SET(scripts[0], same_sound);
    const int first = mu_fighter_play_voice(&p1, id, 240, 128, 0);
    const int second = mu_fighter_play_voice(&p2, id, 240, 128, 0);
    const int stock = HSD_AudioSFXStartParam(id, 240, 128, 0, 7);
    if (first < 0 || second < 0 || stock < 0) return 6;
    const int instances[] = {second, first, stock};
    const u32 requests[] = {28, 27, 0};
    for (i = 0; i < 3; i++) {
        HSD_SM* pending = &AXDriver_804C45A0[instances[i] & 0x7F];
        pending->x30 = AXDriver_804D778C;
        AXDriverInterp(pending);
        if (request_seen != requests[i] || bank_seen != 18 || sample != 922) {
            printf("FAIL: fighter and stock AX starts must keep their own handle, bank, and sample\n");
            return 7;
        }
    }
    online = 1;
    mu_online_audio_match_start(0, 0);
    engine.unk_8 = 1;
    mu_online_audio_frame_begin();
    const int old_first = mu_fighter_play_voice(&p1, id, 240, 128, 0);
    const int old_second = mu_fighter_play_voice(&p2, id, 240, 128, 0);
    engine.unk_8++;
    mu_online_audio_frame_end();
    engine.unk_8 = 1;
    mu_online_audio_frame_begin();
    if (old_first < 0 || old_second < 0 ||
        mu_fighter_play_voice(&p2, id, 240, 128, 0) != old_second ||
        mu_fighter_play_voice(&p1, id, 240, 128, 0) != old_first)
    {
        printf("FAIL: rollback must adopt the same emitter's voice when starts reorder\n");
        return 9;
    }
    engine.unk_8++;
    mu_online_audio_frame_end();
    engine.unk_8 = 1;
    mu_online_audio_frame_begin();
    const int nonfighter = HSD_AudioSFXStartParam(id, 240, 128, 0, 7);
    if (nonfighter < 0 || nonfighter == old_first || nonfighter == old_second ||
        mu_fighter_play_voice(&p2, id, 240, 128, 0) != old_second)
    {
        printf("FAIL: a non-fighter sound must not adopt a fighter's voice\n");
        return 8;
    }
    engine.unk_8++;
    mu_online_audio_frame_end();
    online = 0;

    /* The interpreter's original priority, volume, wait, and sleep checks. */
    static _Alignas(u32) unsigned char script_bytes[sizeof bytes];
    memcpy(script_bytes, bytes, sizeof bytes);
    DISC_SET(scripts[0], script_bytes);
    const int scripted = mu_fighter_play_voice(&p1, id, 240, 128, 0);
    if (scripted < 0) return 10;
    HSD_SM* voice = &AXDriver_804C45A0[scripted & 0x7F];
    calls = 0;
    AXDriver_804D778C = 0;
    voice->x30 = AXDriver_804D778C;
    AXDriverInterp(voice);
    if (request_seen != 27 || bank_seen != 18 || calls != 1 || sample != 922 || volume != 153 || priority_seen != 15 ||
        voice->x30 != 1 || voice->cmd_stream != (u32*) script_bytes + 4) {
        printf("FAIL: calls=%d sample=%d volume=%d priority=%d wait=%d\n",
               calls, sample, volume, priority_seen, voice->x30);
        return 1;
    }
    AXDriver_804D778C = 1;
    AXDriverInterp(voice);
    if ((voice->flags & SMSTATE_MASK) != SMSTATE_SLEEP || calls != 1) return 2;

    /* Signed byte/halfword operands and a backward loop with timed waits.
     * The loop body runs three times: the initial pass plus two repeats. */
    _Alignas(u32) unsigned char loop_bytes[] = {
        0x02, 0x00, 0x00, 0x02, /* loop count 2 */
        0x07, 0x00, 0x01, 0xFF, /* wait 1, volume -= 1 */
        0x03, 0x00, 0x00, 0x02, /* branch back 2 words, then advance */
        0x05, 0x00, 0x00, 0xFE, /* priority -= 2 */
        0x09, 0x00, 0x00, 0xF6, /* pan -= 10 */
        0x0B, 0x00, 0x00, 0xFD, /* field x1E -= 3 */
        0x0C, 0x00, 0xFB, 0x50, /* pitch = -1200 */
        0x0D, 0x00, 0xFD, 0xA8, /* pitch -= 600 */
        0x11, 0x00, 0x00, 0xFE, /* aux A -= 2 */
        0x13, 0x00, 0x00, 0xFD, /* aux B -= 3 */
        0x00, 0x00, 0x00, 0x01, /* execute, wait 1 */
        0x0E, 0x00, 0x00, 0x00, /* sleep */
    };
    *voice = (HSD_SM) {0};
    voice->flags = SMSTATE_ACTIVE;
    voice->vID = 1;
    voice->x1A = 100;
    voice->pri = 15;
    voice->x1C = 128;
    voice->x1E = 20;
    voice->x24[0] = 10;
    voice->x24[1] = 20;
    voice->cmd_stream = (u32*) loop_bytes;
    AXDriver_804D603C = 0; /* allow both auxiliary mix commands */
    for (int tick = 0; tick < 4; ++tick) {
        AXDriver_804D778C = tick;
        AXDriverInterp(voice);
        if (voice->x30 != tick + 1) return 3;
    }
    if (voice->x2A != 0 || voice->x1A != 97 || voice->pri != 13 ||
        voice->x1C != 118 || voice->x1E != 17 || voice->x20 != -1800 ||
        voice->x24[0] != 8 || voice->x24[1] != 17 || calls != 1 ||
        voice->cmd_stream != (u32*) loop_bytes + 11) return 4;
    AXDriver_804D778C = 4;
    AXDriverInterp(voice);
    if ((voice->flags & SMSTATE_MASK) != SMSTATE_SLEEP) return 5;
    return 0;
}
