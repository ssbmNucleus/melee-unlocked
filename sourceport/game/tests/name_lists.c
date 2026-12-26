/* The name entry's random and refused name lists (mn/mnname.c, mnName_LoadArchiveNameLists), run
 * from the production functions. The disc's Japanese random-name list holds 483 names, more than
 * the native table once held: the list was dropped (AutoNamesList NULL) and Japanese name entry
 * stopped with a null read (Hero88go/melee-unlocked aafcb31b). A list past the table is cut there,
 * an empty name ending it, and every retail-sized list loads whole. */
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned char u8;
typedef uint32_t u32;
typedef uint32_t be_u32;   /* the fixture's lists hold their addresses in host order */
#define BEV(v) (v)
typedef struct HSD_Archive { int unused; } HSD_Archive;

/* 32-bit disc addresses: index + 1 into the fixture's names (0 is the null address). */
enum { NAMES = 4096 };
static char names[NAMES][8];
#define MU_Z(address) ((void*) names[(address) - 1])

static int reports;
static void OSReport(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    ++reports;
}

/* The production table size, copied from mnname.c's own #define at build time: with the old 256 the
 * 483-name case below fails, as Japanese name entry did. */
#include "MN_NAME_ARCHIVE_LIST_MAX_body.h"
static be_u32* mnName_AutoNamesArchiveList;
static be_u32* mnName_NotAllowedArchiveList;
static u8* mnName_NativeAutoNames[MN_NAME_ARCHIVE_LIST_MAX];
static char* mnName_NativeNotAllowedNames[MN_NAME_ARCHIVE_LIST_MAX];
static char** NotAllowedNamesList;
static u8** AutoNamesList;

static be_u32 auto_list[NAMES + 1];
static be_u32 refused_list[64];
static void lbArchive_LoadSections(HSD_Archive* archive, void** auto_out, const char* auto_name,
                                   void** refused_out, const char* refused_name, void* end)
{
    (void) archive;
    (void) end;
    assert(!strcmp(auto_name, "mnNameAutoName") && !strcmp(refused_name, "mnNameRefuseName"));
    *auto_out = auto_list;
    *refused_out = refused_list;
}

#include "mnName_ConvertAutoNames_body.h"
#include "mnName_ConvertNotAllowedNames_body.h"
#include "mnName_LoadArchiveNameLists_body.h"

/* A list of `count` names, then the empty name the retail lists end with. */
static void make_list(be_u32* list, int count)
{
    int i;
    for (i = 0; i < count; ++i) {
        snprintf(names[i], sizeof names[i], "n%d", i);
        list[i] = (be_u32) (i + 1);
    }
    names[count][0] = '\0';
    list[count] = (be_u32) (count + 1);
}

static void load(int auto_count, int refused_count)
{
    HSD_Archive archive = { 0 };
    AutoNamesList = NULL;
    NotAllowedNamesList = NULL;
    make_list(auto_list, auto_count);
    /* The refused names come after the random ones in the fixture's name store. */
    {
        int i;
        for (i = 0; i < refused_count; ++i) {
            snprintf(names[auto_count + 1 + i], sizeof names[0], "r%d", i);
            refused_list[i] = (be_u32) (auto_count + 2 + i);
        }
        refused_list[refused_count] = 0;   /* a null address ends a list too */
    }
    mnName_LoadArchiveNameLists(&archive, "mnNameAutoName", "mnNameRefuseName");
}

int main(void)
{
    int i;
    /* The Japanese disc's lists: 483 random names, 30 refused. Both whole, each ended by "". */
    load(483, 30);
    assert(AutoNamesList != NULL && NotAllowedNamesList != NULL);
    assert(!strcmp((char*) AutoNamesList[0], "n0") && !strcmp((char*) AutoNamesList[482], "n482"));
    assert(AutoNamesList[483][0] == '\0');
    assert(!strcmp(NotAllowedNamesList[29], "r29") && NotAllowedNamesList[30][0] == '\0');
    assert(reports == 0);

    /* A mod disc's list longer than the table: cut at the table's end, never dropped. */
    load(NAMES - 100, 20);
    assert(AutoNamesList != NULL);
    for (i = 0; i < MN_NAME_ARCHIVE_LIST_MAX - 1; ++i) {
        assert(AutoNamesList[i][0] != '\0');
    }
    assert(AutoNamesList[MN_NAME_ARCHIVE_LIST_MAX - 1][0] == '\0');
    assert(NotAllowedNamesList != NULL && NotAllowedNamesList[20][0] == '\0');
    assert(reports == 1);
    puts("name lists: the 483-name Japanese list loads whole, an overlong list is cut, never dropped");
    return 0;
}
