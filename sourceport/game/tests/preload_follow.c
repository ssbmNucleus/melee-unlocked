/* Where a fighter's raw preloaded animation file is now (lb/lbdvd.c, lbDvd_FollowPreloadedFile), run
 * from the production function with the disc and the preloader's step replaced. Compacting a heap
 * moves its raw files toward the heap start, and a fighter that kept the old address read zeros or
 * another file there ("HSD_ArchiveParse error!" in ftData_80085CD8, then a crash; Hero88go/
 * melee-unlocked b39d59e0). The file's current place is returned, after any running compaction of
 * its heap; anything else keeps the address it was handed. */
#include <melee/lb/lbmemory.h>
#include <melee/lb/types.h>
#include <stdio.h>
#include <string.h>

static PreloadCache preloadCache;

static const char* last_name;
static char* lbFileGetFullName(const char* basename)
{
    last_name = basename;
    return (char*) basename;
}
static int DVDConvertPathToEntrynum(const char* path)
{
    if (strcmp(path, "PlFxAJ.dat") == 0) return 120;
    if (strcmp(path, "PlMsAJ.dat") == 0) return 121;
    if (strcmp(path, "GrNBa.dat") == 0) return 300;
    return -1;
}

/* The preloader's step: a running compaction of heap 1 ends after three steps, the file moved. */
static HSD_AllocEntry block;
static char old_place[64], new_place[64];
static int steps;
static void lb_800195D0(void)
{
    ++steps;
    if (steps == 3) {
        block.addr = new_place;
        preloadCache.persistent_heap = -1;
    }
}

#include "lbDvd_FollowPreloadedFile_body.h"

static int failures;
#define CHECK(v) do { if (!(v)) { printf("FAIL line %d: %s\n", __LINE__, #v); ++failures; } } while (0)

int main(void)
{
    char handed[16];
    PreloadEntry* fox = &preloadCache.entries[7];
    preloadCache.persistent_heap = -1;

    /* Not on the disc, or not preloaded: the address the caller has. */
    CHECK(lbDvd_FollowPreloadedFile("PlZzAJ.dat", handed) == handed);
    CHECK(lbDvd_FollowPreloadedFile("PlMsAJ.dat", handed) == handed);

    /* Fox's AJ file, raw in heap 1, moved by an earlier compaction: its new place. */
    fox->state = 3;
    fox->entry_num = 120;
    fox->heap = 1;
    fox->raw_data = &block;
    block.addr = old_place;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == old_place && steps == 0);
    block.addr = new_place;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == new_place && steps == 0);
    CHECK(strcmp(last_name, "PlFxAJ.dat") == 0);

    /* A compaction of that heap is running: wait for it, then the place it ends at. */
    block.addr = old_place;
    preloadCache.persistent_heap = 1;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == new_place && steps == 3);
    CHECK(preloadCache.persistent_heap == -1);

    /* One of another heap does not wait. */
    steps = 10;
    preloadCache.persistent_heap = 0;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == new_place && steps == 10);
    preloadCache.persistent_heap = -1;

    /* A parsed archive stays in place (lbDvd_IsPreloadBlockPinned), and an entry still loading or
     * gone is not followed. */
    fox->archive = &block;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == handed);
    fox->archive = NULL;
    fox->state = 2;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == handed);
    fox->state = 3;
    fox->raw_data = NULL;
    CHECK(lbDvd_FollowPreloadedFile("PlFxAJ.dat", handed) == handed);

    if (failures) return 1;
    printf("preload follow: a moved raw file is found where it is now, after a running compaction\n");
    return 0;
}
