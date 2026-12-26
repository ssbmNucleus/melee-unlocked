/* Native tables for fighters installed beside the game. */
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <melee/ft/forward.h>
#include <melee/ft/ftdata.h>
#include <melee/ft/types.h>
#include <melee/lb/lbfile.h>

#include <string.h>


extern Fighter_CostumeStrings* ftData_803C2360[FT_KIND_TABLE_MAX];

/* The layout types used by installed fighter tables are in mu_mex_data.h. */
#include "mu_mex_data.h"

#define MEX_MAX_COSTUMES 255

static MexData* mex;
static unsigned int mex_roster_generation;
MexData* mu_mex_roster_build(int count);
int mu_mex_roster_count(unsigned int* generation);
void mu_ak_roster_changed(void);
void mu_mex_roster_drop(void);
int mu_mex_roster_call(int ext);
static int mex_ext_count;
/* The kinds with costume tables here: the retail ones, and in the experimental build the kinds of
 * the fighters m-ex adds (mexft/mexft_roster.c). */
#ifdef MU_FIGHTER_PLUGINS
#define MEX_KINDS FT_KIND_TABLE_MAX
#else
#define MEX_KINDS Ft_Kind_Max
#endif
static u8 mex_widened[MEX_KINDS];
static u8 mex_costume_count[MEX_KINDS];
static u8 mex_vis[MEX_KINDS][MEX_MAX_COSTUMES];
static UnkCostumeStruct mex_costume_pool[MEX_KINDS][MEX_MAX_COSTUMES];
static Fighter_CostumeStrings mex_costume_strings[MEX_KINDS][MEX_MAX_COSTUMES];
/* The retail tables a widened kind replaced, restored when the installed roster changes. */
static struct UnkCostumeList mex_retail_lists[MEX_KINDS];
static Fighter_CostumeStrings* mex_retail_strings[MEX_KINDS];

int mu_mex_fighters_active(void)
{
    return mex != NULL;
}

static int mex_ptr_ok(u32 raw);

/* Follow a pointer only when it belongs to the installed roster's tables. */
static void* mex_follow(u32 raw)
{
    static int said;
    if (raw == 0) {
        return NULL;
    }
    if (!mex_ptr_ok(raw)) {
        if (!said) {
            said = 1;
            OSReport("[roster] table pointer (%08X) outside the installed roster\n",
                     (unsigned) raw);
        }
        return NULL;
    }
    return (void*) MU_Z(raw);
}
#define MP(slot) ((__typeof__((slot).type_[0])) mex_follow((slot).raw))

static const char* mex_name(int ext)
{
    MexStr* names = MP(MP(mex->fighter)->names);
    const char* name = names != NULL ? MP(names[ext]) : NULL;
    return name != NULL ? name : "?";
}

static int mex_ptr_ok(u32 raw)
{
    return mu_mex_roster_holds(raw);
}

/* Whether a file name from the disc's table is one the game can open. lbFileGetFullName builds the
 * disc name in 32 bytes: a name with an extension is kept whole (31 characters at most), one
 * without (or ending in ".") gets ".usd" or ".dat" after its 27 characters at most. A longer name
 * is no file; said once. */
static int mex_file_name_ok(const char* name)
{
    static int said;
    const char* dot = NULL;
    int n;
    for (n = 0; n < 32 && name[n] != '\0'; n++) {
        if (dot == NULL && name[n] == '.') {
            dot = name + n;
        }
    }
    if (name[n] == '\0' &&
        (dot != NULL && dot[1] != '\0' ? n <= 31 : (dot != NULL ? (int) (dot - name) : n) <= 27))
    {
        return 1;
    }
    if (!said) {
        said = 1;
        OSReport("[mex] installed fighter file name %.40s... is longer than the game's file names: no such file\n",
                 name);
    }
    return 0;
}

static void mex_commit_costumes(int kind, int count)
{
    mex_retail_lists[kind] = CostumeListsForeachCharacter[kind];
    mex_retail_strings[kind] = ftData_803C2360[kind];
    mex_costume_count[kind] = (u8) count;
    CostumeListsForeachCharacter[kind].costume_list = mex_costume_pool[kind];
    CostumeListsForeachCharacter[kind].numCostumes = (u8) count;
    ftData_803C2360[kind] = mex_costume_strings[kind];
    mex_widened[kind] = 1;
}

#ifdef MU_FIGHTER_PLUGINS
/* Register an installed fighter's costumes using its native kind and internal roster id. The
 * costume count is the external fighter's, the files are the internal fighter's. The parts
 * index of each costume is the disc's own: it indexes the tables of the fighter's own file.
 * Returns the usable costume count, 0 when the fighter has none (it must then stay locked). */
int mu_mex_register_costumes(int kind, int mex_internal)
{
    MexFighter* ft;
    MexCostumeFiles* files;
    MexCostumeFile* list;
    MexCostumeInfo* info;
    int ext, count, c;
    if (mex == NULL || kind < Ft_Kind_Max || kind >= MEX_KINDS || mex_internal < 0 ||
        mex_internal >= mu_mex_fighter_internal_count() || mex_widened[kind])
    {
        return 0;
    }
    ft = MP(mex->fighter);
    files = MP(ft->costume_files);
    info = MP(ft->costume_info);
    ext = mu_mex_external_of_internal(mex_internal);
    if (files == NULL || info == NULL || ext < 0 || !mex_ptr_ok(files[mex_internal].raw) ||
        (list = MP(files[mex_internal])) == NULL) {
        return 0;
    }
    count = info[ext].count < MEX_MAX_COSTUMES ? info[ext].count : MEX_MAX_COSTUMES;
    for (c = 0; c < count; c++) {
        const u32 vis = list[c].visibility;
        char* file;
        if (!mex_ptr_ok(list[c].file.raw) || !mex_ptr_ok(list[c].joint.raw) ||
            (list[c].matanim.raw && !mex_ptr_ok(list[c].matanim.raw))) {
            OSReport("[mex] %s costume %d: its table entry is not a costume (%08X); stopping at %d costumes\n",
                     mex_name(ext), c, (unsigned) list[c].file.raw, c);
            break;
        }
        file = MP(list[c].file);
        if (file == NULL || MP(list[c].joint) == NULL || !mex_file_name_ok(file) ||
            DVDConvertPathToEntrynum(lbFileGetFullName(file)) < 0)
        {
            OSReport("[mex] %s costume %d: file %.40s is not on the disc; stopping at %d costumes\n",
                     mex_name(ext), c, file ? file : "(none)", c);
            break;
        }
        mex_costume_strings[kind][c].dat_filename = file;
        mex_costume_strings[kind][c].joint_name = MP(list[c].joint);
        mex_costume_strings[kind][c].matanim_joint_name = MP(list[c].matanim);
        mex_vis[kind][c] = vis < 256 ? (u8) vis : 0;
    }
    if (c == 0) {
        return 0;
    }
    memset(mex_costume_pool[kind], 0, sizeof mex_costume_pool[kind]);
    mex_commit_costumes(kind, c);
    return c;
}
#endif

/* Restore the original retail costume tables before replacing the roster. */
static void mex_restore_retail(void)
{
    int kind;
    for (kind = 0; kind < MEX_KINDS; kind++) {
        if (!mex_widened[kind]) {
            continue;
        }
        CostumeListsForeachCharacter[kind] = mex_retail_lists[kind];
        ftData_803C2360[kind] = mex_retail_strings[kind];
        mex_widened[kind] = 0;
        mex_costume_count[kind] = 0;
    }
}

void mu_mex_boot(void)
{
#ifdef MU_FIGHTER_PLUGINS
    unsigned int generation = 0;
    const int count = mu_mex_roster_count(&generation);
    if (mex != NULL && generation != mex_roster_generation) {
        mex_restore_retail();
        mex = NULL;
        mu_mex_roster_drop();
        mu_ak_roster_changed();
        mu_ak_apply();
    }
    mex_roster_generation = generation;
    if (mex == NULL) {
        if (count > 0 && (mex = mu_mex_roster_build(count)) != NULL) {
            mex_ext_count = (int) MP(mex->metadata)->ft_external;
            mu_ak_apply();
        }
    } else {
        int mexft_plugins_rescan(void);
        if (mexft_plugins_rescan() > 0) {
            mu_ak_apply();
        }
    }
#endif
}

int mu_mex_special_kind_shift(void)
{
    if (mex == NULL) {
        return 0;
    }
    {
        const int shift = (int) MP(mex->metadata)->ft_internal - Ft_Kind_Max;
        return shift > 0 ? shift : 0;
    }
}

/* The emblem frame m-ex gives an external fighter id. */
int mu_mex_insignia(int ext)
{
    MexFighter* ft;
    if (mex == NULL || ext < 0 || ext >= mex_ext_count) {
        return 0;
    }
    ft = MP(mex->fighter);
    return MP(ft->insignia) != NULL ? MP(ft->insignia)[ext] : 0;
}

/* The retail costume whose parts tables costume `costume` of `kind` uses. */
int mu_mex_parts_costume(int kind, int costume)
{
    if (kind >= 0 && kind < MEX_KINDS && mex_widened[kind] && costume >= 0 && costume < mex_costume_count[kind]) {
        return mex_vis[kind][costume];
    }
    return costume;
}

/* Costume count and team colors for a retail character select kind whose costumes m-ex widened;
 * -1 when the retail table applies. which: 0 count, 1 red, 2 blue, 3 green. */
int mu_mex_costume_info(int ckind, int which)
{
    MexCostumeInfo* info;
    int kind;
#ifdef MU_FIGHTER_PLUGINS
    if (MU_AK_CKIND(ckind)) {
        /* An added character: its costumes are the ones mu_mex_register_costumes found, its team
         * colors the disc's, by its external id. 0 costumes when it has none. */
        const int ext = mu_ak_mex_external(ckind);
        kind = MU_AK_KIND_BASE + (ckind - MU_AK_CKIND_BASE);
        if (mex == NULL || ext < 0 || ext >= mex_ext_count || !mex_widened[kind]) {
            return 0;
        }
        info = MP(MP(mex->fighter)->costume_info);
        if (info == NULL) {
            return 0;
        }
        info += ext;
        switch (which) {
        case 0: return mex_costume_count[kind];
        case 1: return info->red < mex_costume_count[kind] ? info->red : 0;
        case 2: return info->blue < mex_costume_count[kind] ? info->blue : 0;
        default: return info->green < mex_costume_count[kind] ? info->green : 0;
        }
    }
#endif
    return -1;
}

/* ---- the tables behind the fighters m-ex adds (sourceport/game/mexft/mexft_roster.c) ---- */

static u32 mex_be32(const u8* p)
{
    return (u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3];
}

int mu_mex_fighter_internal_count(void)
{
    return mex != NULL ? (int) MP(mex->metadata)->ft_internal : 0;
}

/* The fighter file of an m-ex internal fighter id, NULL when the slot is empty (or names a file
 * longer than the game can open, mex_file_name_ok). */
const char* mu_mex_fighter_file(int mex_internal)
{
    MexPlFile* files;
    const char* name;
    if (mex == NULL || mex_internal < 0 || mex_internal >= mu_mex_fighter_internal_count()) {
        return NULL;
    }
    files = MP(MP(mex->fighter)->pl_files);
    name = files != NULL ? MP(files[mex_internal].file) : NULL;
    return name != NULL && name[0] != '\0' && mex_file_name_ok(name) ? name : NULL;
}

/* m-ex's default for ftFunction slot `table` of an internal fighter: a console address (a retail
 * function or table), 0 when empty. Only compared, never called. */
unsigned int mu_mex_fighter_function(int table, int mex_internal)
{
    MexWords* tables;
    const u8* words;
    if (mex == NULL || table < 0 || table >= 64 || mex_internal < 0 ||
        mex_internal >= mu_mex_fighter_internal_count())
    {
        return 0;
    }
    tables = MP(mex->fighter_function);
    words = tables != NULL ? MP(tables[table]) : NULL;
    return words != NULL ? mex_be32(words + 4 * mex_internal) : 0;
}

/* ---- the creation layer's tables (CREATION_LAYER_PLAN.md) ---- */

static int mex_internal_ok(int mex_internal)
{
    return mex != NULL && mex_internal >= 0 && mex_internal < mu_mex_fighter_internal_count();
}

static int mex_external_ok(int ext)
{
    return mex != NULL && ext >= 0 && ext < mex_ext_count;
}

/* The fighter file's ftData symbol ("ftDataWolf"), NULL when the slot is empty. */
const char* mu_mex_fighter_symbol(int mex_internal)
{
    MexPlFile* files;
    if (!mex_internal_ok(mex_internal) || (files = MP(MP(mex->fighter)->pl_files)) == NULL) {
        return NULL;
    }
    return MP(files[mex_internal].symbol);
}

/* The animation file (PlXxAJ.dat) and its animation count. */
const char* mu_mex_fighter_anim_file(int mex_internal)
{
    MexStr* files;
    const char* name;
    if (!mex_internal_ok(mex_internal) || (files = MP(MP(mex->fighter)->anim_files)) == NULL) {
        return NULL;
    }
    name = MP(files[mex_internal]);
    return name != NULL && mex_file_name_ok(name) ? name : NULL;
}

int mu_mex_fighter_anim_count(int mex_internal)
{
    const u8* words;
    if (!mex_internal_ok(mex_internal) || (words = MP(MP(mex->fighter)->anim_num)) == NULL) {
        return 0;
    }
    /* Each entry is the retail pair of words {loaded data (0 on the disc), count}, eight bytes
     * per fighter, not one word. Read on the Akaneia 1.0.1 disc: Wolf (internal 27) has 327. */
    return (int) mex_be32(words + 8 * mex_internal + 4);
}

/* The fighter's effect file index (into mexData.effect.files), -1 when none. */
int mu_mex_fighter_effect_file(int mex_internal)
{
    const u8* bytes;
    if (!mex_internal_ok(mex_internal) || (bytes = MP(MP(mex->fighter)->effect_index)) == NULL) {
        return -1;
    }
    return bytes[mex_internal];
}

/* Effect file `index` of the disc's effect table (the index mu_mex_fighter_effect_file gives):
 * its file and the symbol of its table. Returns 0 when the index is out of range, the entry is
 * empty or the file is not on the disc. */
int mu_mex_effect_file(int index, const char** file, const char** symbol)
{
    MexEffect* effect;
    MexEffectFile* files;
    const char* name;
    const char* table;
    if (mex == NULL || index < 0 || index >= (int) MP(mex->metadata)->effects ||
        (effect = MP(mex->effect)) == NULL || (files = MP(effect->files)) == NULL)
    {
        return 0;
    }
    name = MP(files[index].file);
    table = MP(files[index].symbol);
    if (name == NULL || name[0] == '\0' || table == NULL || table[0] == '\0' || !mex_file_name_ok(name) ||
        DVDConvertPathToEntrynum(lbFileGetFullName((char*) name)) < 0)
    {
        return 0;
    }
    *file = name;
    *symbol = table;
    return 1;
}

/* The demo fighter's animation symbols: which 0 result, 1 intro, 2 ending, 3 wait. */
const char* mu_mex_fighter_demo(int mex_internal, int which)
{
    MexFtDemoPtr* demos;
    MexFtDemo* demo;
    if (!mex_internal_ok(mex_internal) || which < 0 || which > 3 ||
        (demos = MP(MP(mex->fighter)->ftdemo)) == NULL || (demo = MP(demos[mex_internal])) == NULL)
    {
        return NULL;
    }
    switch (which) {
    case 0: return MP(demo->result);
    case 1: return MP(demo->intro);
    case 2: return MP(demo->ending);
    default: return MP(demo->wait);
    }
}

/* The sound bank (SSM id) of a fighter, -1 when none. The table is indexed by the EXTERNAL
 * fighter id, like the retail table it replaces (the m-ex header says internal; the disc and
 * every m-ex reader say external: Wolf, external 26, has bank 62, wolf.ssm). */
int mu_mex_fighter_ssm(int ext)
{
    MexSsmFile* files;
    if (!mex_external_ok(ext) || (files = MP(MP(mex->fighter)->ssm_files)) == NULL) {
        return -1;
    }
    return files[ext].ssm_id;
}

/* Whether a sound bank or song file name fits the 0x40-byte path the game copies it into after
 * its folder (lbaudio_ax.c cur_ssm_file, cur_hps_file): "/audio/us/" (10 characters) for a bank,
 * "/audio/" (7) for a song. A longer name is no file; said once. */
static int mex_audio_name_ok(const char* name, int folder)
{
    static int said;
    int n = 0;
    while (n < 0x40 && name[n] != '\0') {
        n++;
    }
    if (folder + n < 0x40) {
        return 1;
    }
    if (!said) {
        said = 1;
        OSReport("[mex] the sound or music file %.32s... is longer than the game's path; not played\n", name);
    }
    return 0;
}

/* The disc's sound bank table (mexData.ssm): how many banks, and for bank `id` its file name
 * (no folder), its sample data size and its row {group, load priority, unload priority, pitch
 * threshold}. Returns 0 when there is no such bank. */
int mu_mex_ssm_count(void)
{
    return mex != NULL ? (int) MP(mex->metadata)->ssm : 0;
}

int mu_mex_ssm_bank(int id, const char** file, unsigned int* size, signed char row[4])
{
    MexSsm* ssm;
    MexStr* files;
    const u8* sizes;
    const u8* rows;
    const char* name;
    if (mex == NULL || id < 0 || id >= mu_mex_ssm_count() || (ssm = MP(mex->ssm)) == NULL ||
        (files = MP(ssm->files)) == NULL || (sizes = MP(ssm->sizes)) == NULL ||
        (rows = MP(ssm->rows)) == NULL)
    {
        return 0;
    }
    name = MP(files[id]);
    if (name == NULL || name[0] == 0 || !mex_audio_name_ok(name, 10)) {
        return 0;
    }
    *file = name;
    *size = mex_be32(sizes + 8 * id);
    row[0] = (signed char) rows[4 * id];
    row[1] = (signed char) rows[4 * id + 1];
    row[2] = (signed char) rows[4 * id + 2];
    row[3] = (signed char) rows[4 * id + 3];
    return 1;
}

/* External-id tables: the display name, results file and scale, victory theme, announcer call. */
const char* mu_mex_fighter_name(int ext)
{
    return mex_external_ok(ext) ? mex_name(ext) : NULL;
}

const char* mu_mex_fighter_result_file(int ext)
{
    MexStr* files;
    const char* file;
    if (!mex_external_ok(ext) || (files = MP(MP(mex->fighter)->result_file)) == NULL) {
        return NULL;
    }
    /* Only a file the disc has: the results screen opens it without a check. */
    file = MP(files[ext]);
    if (file == NULL || file[0] == 0 || !mex_file_name_ok(file) || DVDConvertPathToEntrynum(lbFileGetFullName(file)) < 0) {
        return NULL;
    }
    return file;
}

float mu_mex_fighter_result_scale(int ext)
{
    const u8* words;
    u32 bits;
    float value;
    if (!mex_external_ok(ext) || (words = MP(MP(mex->fighter)->result_scale)) == NULL) {
        return 1.0f;
    }
    bits = mex_be32(words + 4 * ext);
    __builtin_memcpy(&value, &bits, 4);
    return value;
}

int mu_mex_fighter_victory_theme(int ext)
{
    const u8* words;
    if (!mex_external_ok(ext) || (words = MP(MP(mex->fighter)->victory_theme)) == NULL) {
        return -1;
    }
    return (int) mex_be32(words + 4 * ext);
}

int mu_mex_fighter_announcer(int ext)
{
    const u8* words;
    if (mex_external_ok(ext)) {
        /* An installed fighter: its own call while the files that have it are loaded
         * (shim/mu_mex_roster.c), else its base fighter's. */
        const int call = mu_mex_roster_call(ext);
        if (call >= 0) {
            return call;
        }
    }
    if (!mex_external_ok(ext) || (words = MP(MP(mex->fighter)->announcer_call)) == NULL) {
        return -1;
    }
    return (int) mex_be32(words + 4 * ext);
}

/* The m-ex external id of an internal fighter (the first external id that maps to it), -1 if none. */
int mu_mex_external_of_internal(int mex_internal)
{
    MexExtMap* map;
    int ext;
    if (!mex_internal_ok(mex_internal) || (map = MP(MP(mex->fighter)->ext_map)) == NULL) {
        return -1;
    }
    for (ext = 0; ext < mex_ext_count; ext++) {
        if (map[ext].internal == mex_internal) {
            return ext;
        }
    }
    return -1;
}

/* The m-ex internal fighter of an external id, -1 when out of range. */
int mu_mex_internal_of_external(int ext)
{
    MexExtMap* map;
    if (!mex_external_ok(ext) || (map = MP(MP(mex->fighter)->ext_map)) == NULL) {
        return -1;
    }
    return map[ext].internal;
}

/* The game's item kind for article `local` of an internal fighter, -1 when it has none. */
int mu_mex_fighter_item(int mex_internal, int local)
{
    MexItemLookup* lookup;
    const u8* ids;
    if (mex == NULL || mex_internal < 0 || mex_internal >= mu_mex_fighter_internal_count() || local < 0) {
        return -1;
    }
    lookup = MP(MP(mex->fighter)->item_lookup);
    if (lookup == NULL || (u32) local >= lookup[mex_internal].count) {
        return -1;
    }
    ids = MP(lookup[mex_internal].ids);
    return ids != NULL ? (int) (ids[2 * local] << 8 | ids[2 * local + 1]) : -1;
}

#ifdef MU_FIGHTER_PLUGINS
/* ---- Kirby's copies (sourceport/game/mexft/common/mu_ak_kirby.c) ---- */

/* The hat file of an internal fighter and the symbol of its hat data. Returns 0 when the fighter
 * has none or the file is not on the disc. */
int mu_mex_kirby_cap(int mex_internal, const char** file, const char** symbol)
{
    MexKirby* kirby;
    MexPlFile* files;
    const char* name;
    const char* data;
    if (!mex_internal_ok(mex_internal) || (kirby = MP(mex->kirby)) == NULL ||
        (files = MP(kirby->cap_files)) == NULL)
    {
        return 0;
    }
    name = MP(files[mex_internal].file);
    data = MP(files[mex_internal].symbol);
    if (name == NULL || name[0] == '\0' || data == NULL || data[0] == '\0' || !mex_file_name_ok(name) ||
        DVDConvertPathToEntrynum(lbFileGetFullName((char*) name)) < 0)
    {
        return 0;
    }
    *file = name;
    *symbol = data;
    return 1;
}

/* The effect file Kirby loads with the hat of an internal fighter: an index into the game's effect
 * file table, 0xFF when the disc names none, -1 when the table is missing. */
int mu_mex_kirby_effect_file(int mex_internal)
{
    MexKirby* kirby;
    const u8* bytes;
    if (!mex_internal_ok(mex_internal) || (kirby = MP(mex->kirby)) == NULL ||
        (bytes = MP(kirby->effect_ids)) == NULL)
    {
        return -1;
    }
    return bytes[mex_internal];
}
#endif
