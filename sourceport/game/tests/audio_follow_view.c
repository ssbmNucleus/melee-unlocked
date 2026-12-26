/* The sound scripts and banks follow the content view (lb/lbaudio_ax.c, mu_audio_follow_view), run
 * from the production functions with the audio driver replaced. A mod disc's smash2.sem names
 * samples by their place in its own banks; after an online match in the retail view the game kept
 * the scripts of one view with the banks of the other and fighters played the wrong sounds
 * (Hero88go/melee-unlocked aafcb31b). Each loaded file's entry is compared with the one the view
 * serves now; any difference reads the scripts and the always-loaded banks again, and with one
 * view nothing happens. */
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int reports;
static void OSReport(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    ++reports;
}

/* lbaudio_ax.static.h / lbaudio_ax.c state the production functions read. */
#define LB_SSM_CAP 128
static char cur_ssm_file[0x40] = "/audio/us/";
static int ssm_stem_pos = 10;
static const char* ssm_files[LB_SSM_CAP];
static int lb_ssm_n = 60;
#define LB_SSM_N lb_ssm_n
static int lbl_80433984[LB_SSM_CAP];   /* load state: 1 or more loaded */
static int lbl_80433A64[LB_SSM_CAP];   /* the entry each bank was read from */
static int lbl_804D3878 = -1;          /* the language the scripts were read for */
static int mu_sem_entry = -1;
#define MU_AUDIO_NAME(path, at, name) mu_audio_name((path), (at), (name))

/* The disc: the retail view serves every file at its retail entry, the mod view serves the files the
 * mod changes at other entries. */
static const char* files[] = { "smash2.sem", "main.ssm", "nr_name.ssm", "peach.ssm", "pokemon.ssm",
                               "end.ssm", "added.ssm" };
static int view;                       /* 1: retail */
static const char* changed[4];         /* the mod disc's own copies */
static int DVDConvertPathToEntrynum(const char* path)
{
    size_t i, j;
    if (strncmp(path, "/audio/us/", 10) != 0) {
        return -1;
    }
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        if (strcmp(path + 10, files[i]) == 0) {
            if (view && strcmp(files[i], "added.ssm") == 0) {
                return -1;   /* a bank only the mod disc has */
            }
            if (!view) {
                for (j = 0; j < 4; j++) {
                    if (changed[j] && strcmp(changed[j], files[i]) == 0) {
                        return 1000 + (int) i;
                    }
                }
            }
            return (int) i;
        }
    }
    return -1;
}

static int keyoffs, settles, unloads[3], loads[3], rereads;
static void HSD_AudioSFXKeyOffAll(void) { ++keyoffs; }
static void lbAudioAx_80027648(void) { ++settles; }
static void HSD_SynthSFXUnloadBank(int bank) { ++unloads[bank]; }
static int HSD_SynthSFXLoad(const char* path, int bank, void* cb, int mode)
{
    (void) cb;
    (void) mode;
    ++loads[bank];
    return DVDConvertPathToEntrynum(path);
}
static void lb_800195D0(void) {}
static void HSD_SynthSFXWaitForLoadCompletion(void (*callback)(void)) { callback(); }

static void load_bank(int row, int bank)
{
    strcpy(&cur_ssm_file[ssm_stem_pos], ssm_files[row]);
    lbl_80433A64[row] = HSD_SynthSFXLoad(cur_ssm_file, bank, NULL, 0);
    lbl_80433984[row] = 2;
}
/* The language-change path, as production runs it: the scripts again, rows past the common bank
 * forgotten, the always-loaded banks read again. */
static void lbAudioAx_80027AB0(int id)
{
    int i;
    assert(id == 0x83D61 && lbl_804D3878 == -1);
    ++rereads;
    lbl_804D3878 = 0;
    strcpy(&cur_ssm_file[ssm_stem_pos], "smash2.sem");
    mu_sem_entry = DVDConvertPathToEntrynum(cur_ssm_file);
    for (i = 1; i < LB_SSM_N; i++) {
        lbl_80433984[i] = -1;
        lbl_80433A64[i] = -1;
    }
    load_bank(1, 1);
}

#include "mu_audio_name_body.h"
#include "mu_audio_entry_body.h"
#include "mu_audio_follow_view_body.h"

static void reset_counts(void)
{
    keyoffs = settles = rereads = 0;
    memset(unloads, 0, sizeof unloads);
    memset(loads, 0, sizeof loads);
}
/* The first audio setup in the current view: scripts, common bank, a menu bank and a fighter's. */
static void setup(void)
{
    int i;
    for (i = 0; i < LB_SSM_CAP; i++) {
        lbl_80433984[i] = lbl_80433A64[i] = -1;
    }
    lbl_804D3878 = 0;
    mu_sem_entry = DVDConvertPathToEntrynum("/audio/us/smash2.sem");
    load_bank(0, 0);
    load_bank(1, 1);
    load_bank(9, 2);
    reset_counts();
}

int main(void)
{
    ssm_files[0] = "main.ssm";
    ssm_files[1] = "nr_name.ssm";
    ssm_files[9] = "peach.ssm";
    ssm_files[20] = "pokemon.ssm";
    ssm_files[56] = NULL;      /* an m-ex row the disc left out */
    ssm_files[57] = "added.ssm";

    /* Before the first audio setup nothing is read. */
    mu_audio_follow_view();
    assert(settles == 0 && rereads == 0 && keyoffs == 0);

    /* A mod disc whose scripts and Peach's bank are its own; the game starts in the mod view. */
    changed[0] = "smash2.sem";
    changed[1] = "peach.ssm";
    view = 0;
    setup();
    assert(mu_sem_entry == 1000 && lbl_80433A64[9] == 1003);
    mu_audio_follow_view();
    assert(settles == 1 && rereads == 0 && keyoffs == 0 && loads[0] == 0);   /* one view: nothing */

    /* An online major in the retail view: the scripts are read again from the retail copy. */
    view = 1;
    reset_counts();
    mu_audio_follow_view();
    assert(rereads == 1 && keyoffs == 1 && mu_sem_entry == 0);
    assert(unloads[0] == 0 && loads[0] == 0);              /* the common bank is the same file */
    assert(lbl_80433984[9] == -1);                         /* Peach's bank loads again when asked */
    mu_audio_follow_view();
    assert(rereads == 1);                                  /* settled: the next major does nothing */

    /* Back offline with Peach's retail bank still in audio memory: the mod's scripts again. */
    load_bank(9, 2);
    view = 0;
    reset_counts();
    mu_audio_follow_view();
    assert(rereads == 1 && mu_sem_entry == 1000 && lbl_80433984[9] == -1);

    /* A disc that changes only a fighter's bank: a loaded bank from the other view is enough... */
    changed[0] = NULL;
    view = 1;
    setup();
    view = 0;
    mu_audio_follow_view();
    assert(rereads == 1 && unloads[0] == 0);
    /* ...one that is not loaded is not (it is read from the right view when asked). */
    view = 1;
    setup();
    lbl_80433984[9] = -1;
    view = 0;
    mu_audio_follow_view();
    assert(rereads == 0 && keyoffs == 0);

    /* A disc that changes the common bank: that bank alone is read again, from the view's copy. */
    changed[1] = "main.ssm";
    view = 1;
    setup();
    view = 0;
    mu_audio_follow_view();
    assert(rereads == 0 && unloads[0] == 1 && loads[0] == 1 && lbl_80433A64[0] == 1001 &&
           lbl_80433984[0] == 2 && keyoffs == 1);

    /* An added m-ex row with no file is skipped; a loaded one from the mod view counts. */
    changed[1] = NULL;
    view = 0;
    setup();
    lbl_80433984[56] = 2;
    mu_audio_follow_view();
    assert(rereads == 0);
    load_bank(57, 2);
    view = 1;                                             /* the retail disc has no such file */
    reset_counts();
    mu_audio_follow_view();
    assert(rereads == 1);

    printf("audio follow view: one view inert, scripts, fighter and common banks follow a view change\n");
    return 0;
}
