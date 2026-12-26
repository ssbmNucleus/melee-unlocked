#ifndef MU_ROTATION_H
#define MU_ROTATION_H
extern unsigned int mu_rotation_round;
void mu_rotation_menu_loaded(void);
extern int mu_rotation_hosted;
void mu_rotation_open(int hosted);
int mu_rotation_input(void);
int mu_rotation_connected(void);
void mu_rotation_cancel(void);
void mu_rotation_pick(unsigned char fighter);
#endif
