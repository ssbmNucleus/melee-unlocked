/* Run the production bank-removal path with overlapping IDs and hash collisions.
 * Static allocations let us inspect freed-node reachability without dereferencing
 * released storage. Only the allocator and diagnostic sink are substituted.
 * Also rounded disc reads through the production DVD shim. */
#include "sysdolphin/baselib/synth.c"

extern int printf(const char*, ...);
static void* freed[8];
static int free_count, failures;
void mu_native_free(void* p) { freed[free_count++] = p; }
void OSReport(char* fmt, ...) { (void) fmt; }

static void check(int condition, const char* why)
{
    if (!condition) { printf("FAIL: %s\n", why); failures++; }
}

static void scenario(int remove_newest)
{
    struct SfxEntryHost older[2] = { 0 }, newer[2] = { 0 }, collision = { 0 };
    struct SfxBankNode first = { 0 }, second = { 0 };
    int i;
    memset(hsd_SynthSFXDataHash, 0, sizeof(hsd_SynthSFXDataHash));
    memset(HSD_Synth_804C2AE0, 0, sizeof(HSD_Synth_804C2AE0));
    free_count = 0;
    first.entrynum = 101; first.base = 295; first.count = 2; first.entries = older;
    second.entrynum = 102; second.base = 295; second.count = 2; second.entries = newer;
    first.next = &second;
    HSD_Synth_804C2AE0[3] = &first;
    collision.unk4 = 327;
    hsd_SynthSFXDataHash[327 & 31] = &collision;
    for (i = 0; i < 2; i++) {
        int id = 295 + i;
        older[i].unk4 = newer[i].unk4 = id;
        older[i].next = hsd_SynthSFXDataHash[id & 31];
        newer[i].next = &older[i];
        hsd_SynthSFXDataHash[id & 31] = &newer[i];
    }
    HSD_SynthSFXGroupDataRemove(remove_newest ? 102 : 101);
    for (i = 0; i < 2; i++) {
        struct SfxEntryHost* survivor = remove_newest ? &older[i] : &newer[i];
        check(hsd_SynthSFXDataHash[(295 + i) & 31] == survivor,
              "removing a bank preserves the other bank's same-ID entry");
        check(survivor->next == (i ? NULL : &collision),
              "no freed bank entry remains reachable; collision survives");
    }
    check(free_count == 2 && freed[0] == (void*)(remove_newest ? newer : older),
          "removed bank releases its own entries and descriptor");
    HSD_SynthSFXGroupDataRemove(remove_newest ? 101 : 102);
    check(free_count == 4 && HSD_Synth_804C2AE0[3] == NULL,
          "both descriptors removed exactly once");
    check(hsd_SynthSFXDataHash[295 & 31] == &collision &&
          hsd_SynthSFXDataHash[296 & 31] == NULL,
          "all bank entries removed with collision retained");
    HSD_SynthSFXDataUnlink(327);
    check(hsd_SynthSFXDataHash[327 & 31] == NULL,
          "explicit unlink by ID retains its original behavior");
}

static void put32(u8* p, u32 v)
{
    p[0] = (u8) (v >> 24); p[1] = (u8) (v >> 16); p[2] = (u8) (v >> 8); p[3] = (u8) v;
}

/* A bank's head and sound table: a well-formed two-sound bank passes; one number past what it
 * holds is refused instead of sizing memory from it. */
static void bank_checks(void)
{
    u8 head[0x20] = { 0 }, table[2 * 0x48] = { 0 };
    const u64 file = 0xA0 + 0x40, aram = 0x100000;
    put32(head, 0x90); put32(head + 4, 0x40); put32(head + 8, 2);
    check(synth_sfx_head_check((const be_u32*) head, file, aram) == NULL, "well-formed bank head passes");
    check(synth_sfx_head_check((const be_u32*) head, 0, aram) == NULL, "unknown file length is not refused");
    put32(head + 8, 3);
    check(synth_sfx_head_check((const be_u32*) head, file, aram) != NULL, "a sound count one past the table is refused");
    put32(head + 8, 2); put32(head + 4, 0x41);
    check(synth_sfx_head_check((const be_u32*) head, file, aram) != NULL, "a sample size off the block size is refused");
    put32(head + 4, 0x40);
    check(synth_sfx_head_check((const be_u32*) head, file - 1, aram) != NULL, "samples past the file are refused");
    check(synth_sfx_head_check((const be_u32*) head, file, 0x20) != NULL, "samples past the sound memory are refused");
    put32(head, 0x100004);
    check(synth_sfx_head_check((const be_u32*) head, 0, aram) != NULL, "a table past 1 MB is refused");

    put32(table, 1); put32(table + 4, 32000);
    put32(table + 0x48, 1); put32(table + 0x48 + 4, 48000);
    check(synth_sfx_table_check(table, sizeof(table), 2) == NULL, "well-formed sound table passes");
    check(synth_sfx_table_check(table, sizeof(table), 3) != NULL, "a third sound past the table is refused");
    put32(table + 0x48 + 4, 48001);
    check(synth_sfx_table_check(table, sizeof(table), 2) != NULL, "a rate one past 48 kHz is refused");
    put32(table + 0x48 + 4, 3999);
    check(synth_sfx_table_check(table, sizeof(table), 2) != NULL, "a rate under 4 kHz is refused");
    put32(table + 0x48 + 4, 48000); put32(table + 0x48, 3);
    check(synth_sfx_table_check(table, sizeof(table), 2) != NULL, "a sound with three channels is refused");
    put32(table + 0x48, 2);
    check(synth_sfx_table_check(table, sizeof(table), 2) != NULL, "a second channel past the table is refused");

    /* A music block fills one 64 KB stream slot at most, in whole 32-byte transfers. */
    BEV(*(be_s32*) &pstHakoHeader[1].x0) = 0x10000;
    check(synth_hako_ok(1), "a 64 KB music block passes");
    BEV(*(be_s32*) &pstHakoHeader[1].x0) = 0x10020;
    check(!synth_hako_ok(1), "a music block one transfer past 64 KB is refused");
    BEV(*(be_s32*) &pstHakoHeader[1].x0) = 0x1F;
    check(!synth_hako_ok(1), "a music block off the transfer size is refused");
    BEV(*(be_s32*) &pstHakoHeader[1].x0) = 0;
    check(!synth_hako_ok(1), "an empty music block is refused");
}

static u8 sample_markers[MU_VOICE_SLOTS];
static AXVPB ax_voices[2];
static unsigned int ax_count, ax_freed;
static u32 ax_start;

BOOL OSDisableInterrupts(void) { return 0; }
BOOL OSRestoreInterrupts(BOOL enabled) { return enabled; }
void HSD_Panic(const char* file, u32 line, const char* message) {}
void __assert(const char* file, u32 line, const char* message) {}
void mu_trace_native_synth_voice(int id, int channel, int channels, int rate, const u16* desc) {}
AXVPB* AXAcquireVoice(u32 priority, void (*callback)(void*), u32 user_context)
{
    return &ax_voices[ax_count++];
}
void AXFreeVoice(AXVPB* voice) { ax_freed++; }
void AXSetVoicePriority(AXVPB* voice, u32 priority) {}
void AXSetVoiceVe(AXVPB* voice, AXPBVE* volume) {}
void AXSetVoiceSrc(AXVPB* voice, AXPBSRC* rate) {}
void AXSetVoiceAddr(AXVPB* voice, AXPBADDR* addr)
{
    ax_start = synth_addr_pair(addr->currentAddressHi, addr->currentAddressLo);
}
void AXSetVoiceAdpcm(AXVPB* voice, AXPBADPCM* adpcm) {}
void AXSetVoiceAdpcmLoop(AXVPB* voice, AXPBADPCMLOOP* loop) {}
void AXSetVoiceState(AXVPB* voice, u16 state) {}
void AXSetVoiceMix(AXVPB* voice, AXPBMIX* mix) {}
void AXSetVoiceItdOn(AXVPB* voice) {}
void AXSetVoiceItdTarget(AXVPB* voice, u16 left, u16 right) {}
float mu_sqrtf_accurate(float value) { return __builtin_sqrtf(value); }

void mu_voice_store_samples(u32 addr, const void* data, u32 size)
{
    const u32 slot = (addr - MU_HOST_ARAM_BYTES) / MU_VOICE_SAMPLE_BYTES;
    check(slot < MU_VOICE_SLOTS && size <= MU_VOICE_SAMPLE_BYTES, "costume sample DMA fits its own ARAM slot");
    if (slot < MU_VOICE_SLOTS) sample_markers[slot] = *(const u8*)data;
}

enum { VOICE_BANK = 11, FIRST_SOUND = 516, STOCK_START = 0x1000 };

static void play_voice(u32 handle, int bank, int id, u32 addr, unsigned int channels, const char* why)
{
    int node;
    ax_count = 0;
    ax_start = 0;
    mu_synth_voice_select(handle, bank, id);
    node = HSD_Synth_80389334(id, 128, 128, 128, 1, 0, 1, 1, 1, 0, 0);
    check(node > 0 && ax_start == addr && ax_count == channels, why);
}

static void costume_voice_checks(void)
{
    enum { TABLE = 2 * 0x48, SAMPLE_DATA = 0xA0, SAMPLES = 32 * 1024, SOUND = 0x10 };
    static _Alignas(u32) u8 raw[SAMPLE_DATA + SAMPLES];
    static struct SfxEntryHost stock[2];
    u32 handles[MU_VOICE_SLOTS], i, handle;
    ax_voices[1].index = 1;
    put32(raw, TABLE);
    put32(raw + 4, SAMPLES);
    put32(raw + 8, 2);
    put32(raw + 12, FIRST_SOUND);
    for (i = 0; i < 2; i++) {
        u8* group = raw + SOUND + i * 0x48;
        put32(group, 1);
        put32(group + 4, 32000);
        put32(group + 16, 63);
        stock[i].unk4 = FIRST_SOUND + i;
        stock[i].unk8 = 1;
        stock[i].unkC = 32000;
        stock[i].voice[0].x10.currentAddressLo = STOCK_START;
        stock[i].voice[0].x10.endAddressLo = STOCK_START + 63;
        hsd_SynthSFXDataHash[stock[i].unk4 & 31] = &stock[i];
    }
    for (i = 0; i < MU_VOICE_SLOTS; i++) {
        raw[SAMPLE_DATA] = i + 1;
        handles[i] = mu_synth_voice_load(VOICE_BANK, raw, sizeof raw);
        check(handles[i] != 0, "a separate costume bank loaded");
    }
    for (i = 0; i < MU_VOICE_SLOTS; i++) {
        play_voice(handles[i], VOICE_BANK, FIRST_SOUND, 2 * (MU_HOST_ARAM_BYTES + i * MU_VOICE_SAMPLE_BYTES),
                   1, "the same sound ID plays its own costume bank through AX");
        check(sample_markers[i] == i + 1, "each bank's sample data reached its own ARAM slot");
    }
    check(mu_synth_voice_load(VOICE_BANK, raw, sizeof raw) == 0, "a bank past the cap takes the stock route");
    play_voice(handles[0], VOICE_BANK + 1, FIRST_SOUND, STOCK_START, 1, "a different bank plays stock");
    stock[0].unk8 = 2;
    stock[0].voice[1] = stock[0].voice[0];
    play_voice(handles[0], VOICE_BANK, FIRST_SOUND, STOCK_START, 2, "a channel mismatch plays both stock channels");
    stock[0].unk8 = 1;
    play_voice(handles[0], VOICE_BANK, FIRST_SOUND, 2 * MU_HOST_ARAM_BYTES, 1, "a compatible voice plays");
    mu_synth_voice_reset();
    check(ax_freed != 0, "reset stops active costume samples before their slots can be reused");
    handle = mu_synth_voice_load(VOICE_BANK, raw, sizeof raw);
    play_voice(handles[0], VOICE_BANK, FIRST_SOUND, STOCK_START, 1, "a stale handle after reset plays stock");
    play_voice(handle, VOICE_BANK, FIRST_SOUND, 2 * MU_HOST_ARAM_BYTES, 1, "the handle for the new scene plays");
    mu_synth_voice_reset();

    /* A replacement loops only when the stock sound does; that one sound plays stock and its
     * neighbor in the same pack still plays. Its length and rate are not limited: the last two are
     * far longer than the stock sound (64 times; the whole bank at the lowest rate, 14 seconds). */
    const struct {
        u32 loop, rate, end, stock_loop, pack;
        const char* why;
    } replacements[] = {
        {0x10000, 32000, 63, 0, 0, "a loop replacing a stock one-shot plays stock"},
        {0, 32000, 63, 1, 0, "a one-shot replacing a stock loop plays stock"},
        {0x10000, 32000, 127, 1, 1, "a stock loop can be replaced by a longer loop"},
        {0, 32000, 4095, 0, 1, "a replacement far longer than the stock sound plays"},
        {0, 4000, 2 * SAMPLES - 1, 0, 1, "a replacement as long as the bank's samples at the lowest rate plays"},
    };
    for (i = 0; i < ARRAY_SIZE(replacements); i++) {
        put32(raw + SOUND + 4, replacements[i].rate);
        put32(raw + SOUND + 8, replacements[i].loop);
        put32(raw + SOUND + 16, replacements[i].end);
        stock[0].voice[0].x10.loopFlag = replacements[i].stock_loop;
        handle = mu_synth_voice_load(VOICE_BANK, raw, sizeof raw);
        check(handle != 0, "a well-formed bank loads whatever its sounds' lengths");
        play_voice(handle, VOICE_BANK, FIRST_SOUND, replacements[i].pack ? 2 * MU_HOST_ARAM_BYTES : STOCK_START, 1,
                   replacements[i].why);
        play_voice(handle, VOICE_BANK, FIRST_SOUND + 1, 2 * MU_HOST_ARAM_BYTES, 1,
                   "the neighbor in the same pack still plays");
        mu_synth_voice_reset();
    }
    put32(raw + SOUND + 4, 32000);
    put32(raw + SOUND + 16, 63);
    stock[0].voice[0].x10.loopFlag = 0;

    /* An address outside the bank's samples never reaches AX: that sound plays stock, its neighbor
     * still plays from the pack. The last one would wrap back into the slot when relocated. */
    const struct {
        u32 loop, end, start;
        const char* why;
    } outside[] = {
        {0, 2 * SAMPLES, 0, "an end address one past the samples plays stock"},
        {0, 0xFFFFFFFF, 0, "an end address far past the samples plays stock"},
        {0, 63, 64, "a start address past the end plays stock"},
        {64, 63, 0, "a loop address past the end plays stock"},
        {0, 63, 1, "a start address inside a block header plays stock"},
        {0xFFFFFFF0, 0xFFFFFFFF, 0xFFFFFFF0, "addresses that wrap to just below the slot play stock"},
    };
    put32(raw + SOUND + 8, 0);
    for (i = 0; i <= ARRAY_SIZE(outside); i++) {
        if (i == ARRAY_SIZE(outside)) { /* Leave both sounds as they were. */
            put32(raw + SOUND + 12, 0);
            put32(raw + SOUND + 16, 63);
            put32(raw + SOUND + 20, 0);
            break;
        }
        put32(raw + SOUND + 12, outside[i].loop);
        put32(raw + SOUND + 16, outside[i].end);
        put32(raw + SOUND + 20, outside[i].start);
        handle = mu_synth_voice_load(VOICE_BANK, raw, sizeof raw);
        check(handle != 0, "a bank with one sound outside its samples still loads");
        play_voice(handle, VOICE_BANK, FIRST_SOUND, STOCK_START, 1, outside[i].why);
        play_voice(handle, VOICE_BANK, FIRST_SOUND + 1, 2 * MU_HOST_ARAM_BYTES, 1,
                   "the neighbor of a sound outside the samples still plays");
        mu_synth_voice_reset();
    }

    /* A bank as large as its slot: the last block is the last one of the slot, and one block more
     * is refused. Slot 1, so a sound past the slot would be in the next one. */
    enum { FULL = MU_VOICE_SAMPLE_BYTES };
    static _Alignas(u32) u8 large[SAMPLE_DATA + FULL + 32];
    memcpy(large, raw, SAMPLE_DATA);
    put32(large + 4, FULL);
    put32(large + SOUND + 0x48 + 12, 2 * FULL - 64);
    put32(large + SOUND + 0x48 + 16, 2 * FULL - 1);
    put32(large + SOUND + 0x48 + 20, 2 * FULL - 64);
    stock[1].voice[0].x10.endAddressLo = STOCK_START + 63;
    check(mu_synth_voice_load(VOICE_BANK, raw, sizeof raw) != 0, "a bank takes the first slot");
    handle = mu_synth_voice_load(VOICE_BANK, large, SAMPLE_DATA + FULL);
    check(handle != 0, "a bank that fills its slot loads");
    play_voice(handle, VOICE_BANK, FIRST_SOUND + 1,
               2 * (MU_HOST_ARAM_BYTES + 2 * MU_VOICE_SAMPLE_BYTES) - 64, 1,
               "the last sound of a full bank plays from the end of its own slot");
    check(2 * (u64) (MU_HOST_ARAM_BYTES + 2 * MU_VOICE_SAMPLE_BYTES) <= 2 * (u64) MU_HOST_ARAM_BACKING_BYTES,
          "and that is inside the backing");
    mu_synth_voice_reset();
    put32(large + 4, FULL + 32);
    check(mu_synth_voice_load(VOICE_BANK, large, sizeof large) == 0, "a bank one block larger than a slot is refused");

    enum { MANY = 65, MANY_TABLE = MANY * 0x48, MANY_DATA = (0x10 + MANY_TABLE + 31) & ~31 };
    static _Alignas(u32) u8 oversized[MANY_DATA + 32];
    put32(oversized, MANY_TABLE);
    put32(oversized + 4, 32);
    put32(oversized + 8, MANY);
    put32(oversized + 12, FIRST_SOUND);
    for (i = 0; i < MANY; i++) {
        put32(oversized + SOUND + i * 0x48, 1);
        put32(oversized + SOUND + i * 0x48 + 4, 32000);
        put32(oversized + SOUND + i * 0x48 + 16, 63);
    }
    check(mu_synth_voice_load(VOICE_BANK, oversized, sizeof oversized) == 0, "a 65-sound bank is refused");
}

/* In a separate file because the host ABI's headers and the game's cannot share one. */
void dvd_read_tail_checks(void (*report)(int condition, const char* why));

int main(void)
{
    scenario(0);
    scenario(1);
    bank_checks();
    costume_voice_checks();
    dvd_read_tail_checks(check);
    printf("native sound banks: %d failures\n", failures);
    return failures ? 1 : 0;
}
