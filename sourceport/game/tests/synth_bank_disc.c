/* Exercise rounded DVD reads into a retail-style file's final block through shim/mu_dvd.c.
 * Substitute the host's disc, queue and poll. Reads past the image fail as they do with fread. */
#include <dolphin/dvd.h>

#include "mu_shim.h"
#include "mu_test_env.h"

const MuHostApi* mu_host;
void mu_post(MuEventFn fn, void* a, intptr_t b) { fn(a, b); }
void mu_poll(void) {}
const char* mu_test_getenv(const char* name) { (void) name; return NULL; }

static u8 disc_image[0x400];
static u32 disc_size, file_start, file_length, asked_offset, asked_size;
static s32 read_result;

static int32_t test_disc_file(int32_t entrynum, uint32_t* start, uint32_t* length)
{
    if (entrynum != 1) return 0;
    *start = file_start;
    *length = file_length;
    return 1;
}

static void test_disc_read(uint32_t offset, void* dst, uint32_t size, MuDiscDone done, void* user)
{
    asked_offset = offset;
    asked_size = size;
    if ((u64) offset + size > disc_size) { done(-1, user); return; }
    __builtin_memcpy(dst, disc_image + offset, size);
    done((int32_t) size, user);
}

static void test_disc_read_file(int32_t entry, uint32_t offset, void* dst, uint32_t size,
                                MuDiscDone done, void* user)
{
    if (entry != 1) { done(-1, user); return; }
    test_disc_read(offset, dst, size, done, user);
}

static void test_read_done(s32 result, DVDFileInfo* info) { (void) info; read_result = result; }

static void rounded_read(u32 short_by, int at_image_end, void (*report)(int, const char*))
{
    static MuHostApi host;
    const u32 size = 0x40, first = 0xA0;
    u8 buffer[0x40 + 0x20];
    DVDFileInfo info;
    u32 i;
    int tail_zero = 1;
    host.disc_file = test_disc_file;
    host.disc_read = at_image_end ? test_disc_read : NULL;
    host.disc_read_file = at_image_end ? NULL : test_disc_read_file;
    mu_host = &host;
    __builtin_memset(disc_image, 0xA5, sizeof disc_image);   /* the next file */
    file_start = 0x100;
    file_length = first + size - short_by;
    disc_size = at_image_end ? file_start + file_length : (u32) sizeof disc_image;
    for (i = 0; i < file_length; i++) disc_image[file_start + i] = (u8) ((i * 7 + 1) | 1);
    report(DVDFastOpen(1, &info) && info.length == file_length, "the file opens with its exact length");
    __builtin_memset(buffer, 0x5A, sizeof buffer);
    read_result = 0;
    DVDReadAsyncPrio(&info, buffer, (s32) size, (s32) first, test_read_done, 2);
    report(read_result == (s32) size, at_image_end ? "a rounded read at the image's end succeeds"
                                                      : "a rounded read before other data succeeds");
    report(info.cb.transferredSize == size, "the transfer count includes the zeroed tail");
    report(asked_offset == file_start + first && asked_size == size - short_by,
           "only the file's own bytes are asked of the disc");
    report(__builtin_memcmp(buffer, disc_image + file_start + first, size - short_by) == 0,
           "the read contains the file's bytes");
    for (i = size - short_by; i < size; i++) tail_zero &= buffer[i] == 0;
    report(tail_zero, at_image_end ? "the last block's tail at the image's end is zeros"
                                   : "the last block's tail is zeros, not the next file's bytes");
    report(buffer[size] == 0x5A, "nothing past the read is written");

    /* A read inside the file, and one a whole block past it, go to the disc as they are. */
    DVDReadAsyncPrio(&info, buffer, 0x20, 0, test_read_done, 2);
    report(read_result == 0x20 && asked_size == 0x20, "a read inside the file is unchanged");
    DVDReadAsyncPrio(&info, buffer, (s32) (size + 0x20), (s32) first, test_read_done, 2);
    report(asked_size == size + 0x20, "a read a whole block past the file is not clamped");
}

void dvd_read_tail_checks(void (*report)(int condition, const char* why))
{
    rounded_read(8, 0, report);
    rounded_read(16, 0, report);
    rounded_read(8, 1, report);
    rounded_read(16, 1, report);
}
