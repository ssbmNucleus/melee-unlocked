#ifndef MU_TRAINING_QUEUE_H
#define MU_TRAINING_QUEUE_H

int mu_training_queue_can_keep(int mode, int connection);
int mu_training_queue_keep(int mode, char* reason, unsigned reason_size);
int mu_training_queue_away(void);
void mu_training_queue_save_pick(int fighter, int color, int nametag);
void mu_training_queue_begin_major(int mode);
void mu_training_queue_begin_scene(void);
void mu_training_queue_frame(void);
void mu_training_queue_restore_pad(void);
void mu_practice_request_major(int mode);
int mu_tmce_available(void);

#endif
