/* Native options for offline practice, CPU AI and Frozen Stadium. */
#include <dolphin/os.h>
#include <melee/gm/gmmain_lib.h>

#include "mu_test_env.h"
#include "mu_native.h"

int mu_replay_abi_active(void);
unsigned char gm_GetCurrentGameMode(void);

static int in_tmce_event(void)
{
    return mu_tmce_enabled() && gm_GetCurrentGameMode() == 0x2B; /* GM_EVENT */
}
int mu_option2_offline(unsigned int bit)
{
    if (!(mu_game_options2() & bit) || (mu_game_options() & MU_OPTION_VANILLA) || in_tmce_event()) {
        return 0;
    }
    if (mu_online_active() || mu_online_pending() || mu_slippi_in_online_mode()) {
        return 0;
    }
    {
        static unsigned int used = 0;
        if (!(used & bit)) {
            used |= bit;
            OSReport("[20xx] option2 %08X in effect\n", bit);
        }
    }
    return 1;
}

/* Slippi's Frozen Pokemon Stadium as an offline option. The countdown test (mu_replay_ps_frozen)
 * and the recording's isFrozenPS (mu_ps_frozen_toggle) both take it, so a replay recorded with it
 * plays back frozen here and in Slippi's player alike; in playback only the replay's value counts. */
int mu_stadium_frozen_option(void)
{
    return !mu_replay_abi_active() && mu_option2_offline(MU_OPTION2_STADIUM_FROZEN);
}

/* The third option word (the 20XX Hack Pack training options for CPUs, shim/mu_20xx_cpu.c) when it
 * is in effect, else 0. The same limits as mu_option2_offline: the normal game, offline, not while
 * online is pending or in Slippi's online menus, never in a TM-CE event. In replay playback the
 * host passes the recorded word. */
unsigned int mu_game_options3(void);

unsigned int mu_options3_offline(void)
{
    const unsigned int word = mu_game_options3();
    if (word == 0 || (mu_game_options() & MU_OPTION_VANILLA) || in_tmce_event()) {
        return 0;
    }
    if (mu_online_active() || mu_online_pending() || mu_slippi_in_online_mode()) {
        return 0;
    }
    return word;
}

/* Tests only: seed mixed-width, one- to four-letter names before CSS counts them. */
void mu_test_seed_nametags(void)
{
    static const char names[][8] = { "W", "Ii", "Mia", "Will", "I", "WW", "Lena" };
    const char* spec = mu_test_getenv("MELEE_TEST_NAMETAGS");
    if (spec == NULL) {
        return;
    }
    const int count = spec[0] - '0';
    for (int i = 0; i < count && i < (int) (sizeof names / sizeof names[0]); ++i) {
        char* dst = (char*) GetPersistentNameData(i) + 0x198;   /* NameTagData.namedata */
        __builtin_memcpy(dst, names[i], sizeof names[i]);
    }
}
