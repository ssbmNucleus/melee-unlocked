/* Training Mode CE, native build: the "Additional Codes" (ASM/Additional Codes in TM-CE's source).
 *
 * On the console each is a PowerPC patch; natively each is a call from the decomp statement its
 * address lands on, gated on mu_tmce_active() at the site (or, for the pass-through ones, inside
 * the hook, which then returns the vanilla value unchanged). With TM-CE off nothing here runs.
 * Ledger: run-source/tmce-port/ledger_T4.md. Bodies: sourceport/game/shim/mu_tmce_codes.c.
 *
 * TM-CE: Training Mode - Community Edition, by UnclePunch and the TM-CE contributors. */
#ifndef MU_TMCE_CODES_H
#define MU_TMCE_CODES_H

struct Fighter;
struct HitCapsule;

/* ---- Hitbox Visualizer, Display Ungrabbable Hurtboxes (ft/ftdrawcommon.c) ---- */
/* Reverse Hitbox ID Order: the i-th drawn hitbox is x914[3 - i]. */
struct HitCapsule* mu_tmce_code_hitbox_order(struct HitCapsule* hitboxes, int i);
/* Main.asm, after the hitbox loop: Link's returning boomerang, Popo's up-B search radius. */
void mu_tmce_code_hitbox_extras(struct Fighter* fp);
/* Main.asm (ungrabbable): called around fighter hurtbox draw. */
void mu_tmce_code_fighter_hurt_pass(int on);

/* ---- fighters ---- */
/* Disable FoD Reflection: the reflection render callback, or none with 4 or more fighters. */
void* mu_tmce_code_fod_reflection(void* render_cb);

#endif
