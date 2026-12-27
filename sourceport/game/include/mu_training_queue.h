#ifndef MU_TRAINING_QUEUE_H
#define MU_TRAINING_QUEUE_H

int mu_training_queue_can_keep(int mode, int connection);
/* OPPONENT: the connected player's name, NULL while still searching. */
int mu_training_queue_keep(int mode, const char* opponent, char* reason, unsigned reason_size);
unsigned mu_training_queue_new_holds(unsigned held);
int mu_training_queue_took_zelda(void);
int mu_training_queue_next_chat(int* player_index);
int mu_training_queue_away(void);
void mu_training_queue_save_pick(int fighter, int color, int nametag);
void mu_training_queue_begin_major(int mode);
void mu_training_queue_begin_scene(void);
void mu_training_queue_frame(void);
void mu_training_queue_restore_pad(void);
void mu_practice_request_major(int mode);
int mu_tmce_available(void);

#endif
