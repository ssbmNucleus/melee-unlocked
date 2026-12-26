/* The disc. The host owns the image and its filesystem table; the game names files by path or entry
 * number exactly as on the console, and reads complete through the event queue as the drive's
 * interrupt did. */
#include <dolphin/dvd.h>

#include "mu_shim.h"
#include "mu_test_env.h"

void OSReport(const char* msg, ...);

static int trace_archive(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = mu_test_getenv("MELEE_TEST_TRACE_ARCHIVES") != 0;
    return enabled;
}

void DVDInit(void) {}
BOOL DVDCheckDisk(void) { mu_poll(); return 1; }
s32 DVDGetDriveStatus(void) { mu_poll(); return mu_host->disc_status(); }
s32 DVDConvertPathToEntrynum(const char* path) { return mu_host->disc_entrynum(path); }

/* The disc header the console's boot loader copied to the start of MEM1; the host does the same. */
struct DVDDiskID* DVDGetCurrentDiskID(void) { return (struct DVDDiskID*) MU_Z(0x80000000u); }

BOOL DVDFastOpen(s32 entrynum, DVDFileInfo* fileInfo)
{
    uint32_t start, length;
    fileInfo->cb.command = 0;
    if (!mu_host->disc_file(entrynum, &start, &length))
        return 0;
    fileInfo->cb.command = (u32) entrynum;  /* Native entry generation for this open. */
    fileInfo->startAddr = start;
    fileInfo->length = length;
    fileInfo->callback = 0;
    fileInfo->cb.state = 0;   /* DVD_STATE_END: idle */
    if (trace_archive())
        OSReport("archive trace: DVD open %d %08X %u\n", entrynum, start, length);
    return 1;
}

BOOL DVDClose(DVDFileInfo* fileInfo)
{
    (void) fileInfo;
    return 1;
}

static void mu_dvd_finish(void* a, intptr_t result)
{
    DVDFileInfo* fileInfo = (DVDFileInfo*) a;
    if (result >= 0 && (u32) result == fileInfo->cb.currTransferSize)
        result = (intptr_t) fileInfo->cb.length;
    fileInfo->cb.state = result < 0 ? -1 : 0;
    fileInfo->cb.transferredSize = result < 0 ? 0 : (u32) result;
    if (trace_archive())
        OSReport("archive trace: DVD complete %08X %d\n", fileInfo->cb.offset, (int) result);
    if (fileInfo->callback)
        fileInfo->callback((s32) result, fileInfo);
}

/* From the host, inside poll(): queued so it runs when the interrupt would have. */
static void mu_dvd_done(int32_t result, void* user)
{
    mu_post(mu_dvd_finish, user, result);
}

BOOL DVDReadAsyncPrio(DVDFileInfo* fileInfo, void* addr, s32 length, s32 offset, DVDCallback callback, s32 prio)
{
    const u32 at = (u32) offset;
    u32 size = (u32) length;
    (void) prio;
    fileInfo->callback = callback;
    fileInfo->cb.state = 1;   /* DVD_STATE_BUSY */
    fileInfo->cb.addr = addr;
    fileInfo->cb.length = (u32) length;
    fileInfo->cb.offset = fileInfo->startAddr + at;
    fileInfo->cb.transferredSize = 0;
    /* Rounded DVD reads can extend into the file's last block.
     * Supply that tail as zeros even if the image ends or another file starts there. */
    if (fileInfo->cb.command && at < fileInfo->length && size > fileInfo->length - at &&
        size - (fileInfo->length - at) < DVD_MIN_TRANSFER_SIZE)
    {
        const u32 have = fileInfo->length - at;
        __builtin_memset((u8*) addr + have, 0, size - have);
        size = have;
    }
    fileInfo->cb.currTransferSize = size;
    if (trace_archive())
        OSReport("archive trace: DVD queue %08X %d\n", fileInfo->cb.offset, length);
    if (!fileInfo->cb.command) {
        mu_dvd_done(-1, fileInfo);
    } else if (mu_host->disc_read_file) {
        mu_host->disc_read_file((s32) fileInfo->cb.command, fileInfo->cb.offset,
                                addr, size, mu_dvd_done, fileInfo);
    } else {
        mu_host->disc_read(fileInfo->cb.offset, addr, size, mu_dvd_done, fileInfo);
    }
    return 1;
}
