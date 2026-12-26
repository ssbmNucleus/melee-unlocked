/* Draw endpoints follow a snapshot, including a blend already in flight.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sysdolphin/baselib/psstructs.h>
#ifdef _WIN32
#define _SSIZE_T_DEFINED
#endif
#include <mu_host.h>
#include <mu_player_fx.h>

void* calloc(size_t count, size_t size);
void free(void* ptr);

#define CHECK(test) do { if (!(test)) { printf("line %d: %s\n", __LINE__, #test); exit(1); } } while (0)

_Static_assert(sizeof(HSD_Particle) == 0xb8 && offsetof(HSD_Particle, cmdList) == 0x28 &&
               offsetof(HSD_Particle, gen) == 0x98, "native particle pool layout");

typedef struct {
    u32 lifetime;
    GXColor from[2], to[2];
    unsigned channels;
} ParticleDraw;

enum { PORTS = 4, LIVE = 3072, MEM1_SIZE = 40 << 20 };
static HSD_Particle particles[LIVE + 1];
#define last_particle particles[LIVE]
static ParticleDraw* particle_draws;
static unsigned particle_draw_count, particle_trace;
static int trace;
unsigned char mu_fx_particle_picks;

/* Place the fixture particles in modeled MEM1 slots, including one at the end. */
#undef mu_addr32
static u32 mu_addr32(const HSD_Particle* p)
{
    return 0x80000000u + (p == &last_particle ? MEM1_SIZE - sizeof(*p) :
                         (const u8*) p - (const u8*) particles);
}

static const u8 stock[] = {4, 10, 20, 30, 40}, picked[] = {110, 120, 130, 140};
static const u8 env_stock[] = {0, 42}, env_pick[] = {84};

static const u8* replacement(const void* source, unsigned kind, unsigned owner, unsigned track)
{
    CHECK(kind == MU_FX_PARTICLE_COLOR && track == 0);
    if (owner != 1) return NULL;
    if (source == stock + 1) return picked;
    return source == env_stock + 1 ? env_pick : NULL;
}

static unsigned mu_online_effect_trace_loads(void) { return 0; }
static int mu_replay_match_frame(void) { return 0; }
static unsigned mu_mem1_size(void) { return MEM1_SIZE; }
#define OSReport printf

#include "particle_bytes_body.h"
#include "particle_dirty_pages_body.h"
#include "particle_pages_body.h"
#include "particle_init_body.h"
#include "particle_enable_body.h"
#include "particle_forget_body.h"
#include "particle_slot_body.h"
#include "particle_draw_body.h"
#include "particle_mark_dirty_body.h"
#include "particle_color_body.h"
#include "mu_fx_particle_remove_body.h"
#include "mu_fx_particle_recolored_body.h"
#include "mu_fx_particle_command_body.h"
#include "mu_fx_particle_colors_body.h"
#include "mu_fx_particle_snapshot_body.h"

static void quiet_log(const char* text) { (void) text; }
static uint32_t fixture_size(void) { return sizeof(particles); }
static const MuHostApi fixture_host = {.log = quiet_log, .mem1_size = fixture_size};
static const MuHostApi* mu_host = &fixture_host;
static const char* mu_test_getenv(const char* key) { (void) key; return NULL; }
static void HSD_GetNextArena(void** lo, void** hi)
{
    *lo = particles;
    *hi = particles + LIVE + 1;
}
unsigned int mexft_plugin_ranges(void* out, unsigned int capacity)
{
    (void) out;
    (void) capacity;
    return 0;
}

#undef MU_Z
#define MU_Z(address) ((uintptr_t) particles)
#define __data_start__ ((char*) particles)
#define __data_end__ __data_start__
#define __bss_start__ __data_start__
#define __bss_end__ __data_start__
#include "mu_snapshot_ranges_body.h"

void begin_states(void);
void capture_state(int32_t frame);
int load_state(int32_t frame, int keep);
unsigned state_chunks(void);
void keep_reference(void);
int reference_matches(void);

static void run_command(HSD_Particle* p)
{
    static u32 lifetime;
    p->mu_fx_lifetime = ++lifetime;
    p->mu_fx_owner = 1;
    mu_fx_particle_command(p, stock, 15, 0);
}

int main(void)
{
    /* A first Lab save starts the engine in a Standard match. A later match
     * loads a pick without starting the engine again. */
    begin_states();
    capture_state(0);
    CHECK(!state_chunks());
    particle_enable(MEM1_SIZE);
    for (unsigned i = 0; i < LIVE; ++i) run_command(&particles[i]);
    run_command(&last_particle);
    for (unsigned i = 0; i < LIVE; ++i) CHECK(mu_fx_particle_recolored(&particles[i]));
    CHECK(mu_fx_particle_recolored(&last_particle));

    HSD_Particle* first = &particles[0];
    first->primColCount = 4;
    first->primColRemain = 2;
    mu_fx_particle_command(first, env_stock, 1, 1);
    const HSD_Particle saved = *first;
    capture_state(1);
    keep_reference();
    mu_fx_particle_remove(first);
    CHECK(reference_matches());
    /* Reuse a different painted slot without clearing its draw entry. */
    HSD_Particle* reused = &particles[1];
    reused->mu_fx_lifetime = UINT32_MAX;
    CHECK(!mu_fx_particle_recolored(reused));
    mu_fx_particle_command(first, stock, 15, 0);
    CHECK(mu_fx_particle_recolored(first));
    GXColor prim = {1, 2, 3, 4}, env = {5, 6, 7, 8};
    mu_fx_particle_colors(reused, &prim, &env);
    CHECK(prim.r == 1 && env.r == 5);

    /* The first cache-page boundary cuts through a draw entry. A capture
     * and a seek must restore its two halves even when only it changed. */
    HSD_Particle* split = &particles[MU_SNAPSHOT_PAGE_SIZE / sizeof(ParticleDraw)];
    CHECK(mu_fx_particle_recolored(split));
    mu_fx_particle_remove(split);
    capture_state(2);
    CHECK(load_state(1, 1));
    mu_fx_particle_colors(first, &prim, &env);
    CHECK(prim.r == 55 && prim.g == 60 && prim.b == 65 && prim.a == 70);
    CHECK(env.r == 84 && env.g == 0 && env.b == 0 && env.a == 0);
    CHECK(memcmp(&saved, first, sizeof(saved)) == 0);
    CHECK(mu_fx_particle_recolored(reused) && mu_fx_particle_recolored(split));
    capture_state(3);
    CHECK(!state_chunks());
    CHECK(load_state(0, 0));
    CHECK(!mu_fx_particle_recolored(first) && !mu_fx_particle_recolored(&last_particle));

    particle_forget();
    particle_enable(MEM1_SIZE);
    CHECK(!mu_fx_particle_recolored(first) && !mu_fx_particle_recolored(&last_particle));
    free(particle_draws);
    printf("particle draw: %u live slots, late picks, identity, dirty pages, Lab load and replay seek passed\n", LIVE);
    return 0;
}
