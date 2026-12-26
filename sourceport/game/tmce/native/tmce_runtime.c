/* Training Mode CE, native build: what the console's m-ex loader provided.
 *
 * On the console TM-CE's C is compiled into .dat files (TM/eventMenu.dat, TM/lab.dat, ...) and a
 * patched Start.dol loads them, relocates their code and hands the game a table of their functions.
 * Natively the same C is compiled into the game (tools/tmce/link_module.py gives each module its own
 * prefix), so loading a module means: load the .dat file for its data (models, menus: the player's
 * TM-CE disc) and hand back the functions compiled in. Compiled against the native MexTK headers;
 * m-ex's C library and argument-order wrappers are tmce/mex/mex_runtime.c.
 *
 * TM-CE: Training Mode - Community Edition, by UnclePunch and the TM-CE contributors. */
#include <stddef.h>
#include "../MexTK/mex.h"
#include "../src/events.h"

/* the event state every module reaches through event_vars (a fixed console address on the console) */
void *mu_tmce_event_vars;

/* ---- the modules ---- */
/* Name only callbacks the pinned drills provide. MinGW's relocatable link can
 * leave a weak fallback pointing at an unrelated symbol (L-Cancel called Combo
 * Training on the first frame). Missing callbacks must be literal nulls. */
#define EV_MODULES(X)                  \
    X(lab, INIT, UPDATE)               \
    X(lcancel, INIT, NONE)             \
    X(ledgedash, INIT, UPDATE)         \
    X(wavedash, INIT, NONE)            \
    X(powershield, NONE, NONE)         \
    X(dthrowknee, INIT, NONE)          \
    X(edgeguard, INIT, NONE)           \
    X(fc, INIT, NONE)                  \
    X(sweetspot, INIT, NONE)           \
    X(laserland, INIT, NONE)           \
    X(eggs, INIT, NONE)                \
    X(techchase, INIT, UPDATE)         \
    X(slalom, INIT, NONE)

#define EV_DECL(m, init, update)         \
    void tmce_##m##_Event_Init(GOBJ *);  \
    void tmce_##m##_Event_Update(void);  \
    void tmce_##m##_Event_Think(GOBJ *); \
    extern EventMenu *tmce_##m##_Event_Menu;
EV_MODULES(EV_DECL)

typedef struct EventModule {
    const char *file;
    evFunction functions;
} EventModule;

#define EV_INIT(m) tmce_##m##_Event_Init
#define EV_UPDATE(m) tmce_##m##_Event_Update
#define EV_NONE(m) NULL
#define EV_ROW(m, init, update) \
    { "TM/" #m ".dat", { EV_##init(m), EV_##update(m), tmce_##m##_Event_Think, &tmce_##m##_Event_Menu } },
static const EventModule event_modules[] = {
    EV_MODULES(EV_ROW)
};

void tmce_labCSS_OnCSSLoad(HSD_Archive *archive);

int mu_tmce_dvd_entrynum(const char *path) __asm__("DVDConvertPathToEntrynum");

static int same_file(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        char y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y)
            return 0;
        if (x == 0)
            return 1;
    }
}

/* m-ex's MEX_LoadRelArchive: load the module's file and fill `functions` with its entry points.
 * A module with no data of its own may have no file on the disc (a newer TM-CE than the player's
 * disc): its code is here all the same, and its archive is NULL. */
HSD_Archive *MEX_LoadRelArchive(char *file, void *functions, char *symbol)
{
    HSD_Archive *archive = 0;
    if (mu_tmce_dvd_entrynum(file) >= 0)
        archive = Archive_LoadFile(file);
    if (__builtin_strcmp(symbol, "cssFunction") == 0) {
        *(void **) functions = (void *) tmce_labCSS_OnCSSLoad;
        return archive;
    }
    for (unsigned i = 0; i < sizeof event_modules / sizeof event_modules[0]; i++) {
        if (same_file(event_modules[i].file, file)) {
            /* Slalom uses the Wavedash pole and animations. The pinned data ships them
             * in wavedash.dat, while Slalom has its own compiled event functions. */
            if (!archive && same_file(file, "TM/slalom.dat"))
                archive = Archive_LoadFile("TM/wavedash.dat");
            __builtin_memcpy(functions, &event_modules[i].functions, sizeof(evFunction));
            return archive;
        }
    }
    OSReport("[tmce] no native module for %s\n", file);
    __builtin_memset(functions, 0, sizeof(evFunction));
    return archive;
}

/* TM-CE's current event page, kept in a spare byte of the save file (MexTK TM_EventPage, twin-mapped) */
int mu_tmce_event_page(void) { return stc_memcard->TM_EventPage; }
void mu_tmce_set_event_page(int page) { stc_memcard->TM_EventPage = (u8) page; }
