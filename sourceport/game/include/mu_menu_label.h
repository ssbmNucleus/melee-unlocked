/* Native SIS description parsing. */
#ifndef MU_MENU_LABEL_H
#define MU_MENU_LABEL_H

struct HSD_Text;
void mu_menu_description_lines(struct HSD_Text* text, const char* first, const char* second);
void mu_menu_description_event(struct HSD_Text* text, const char* message);
void mu_menu_description_catalog(struct HSD_Text* text, int preserve_colors);

#define MU_DESCRIPTION_MAX_CHARS 100

/* SIS command lengths from HSD_SisLib_803A6478. Read operands, including
 * embedded zeroes, rather than treating an encoded stream as a C string. */
static inline int mu_menu_sis_command_size(unsigned op)
{
    switch (op) {
    case 5: return 3;
    case 6: case 7: case 8: case 9: case 10: case 14: return 5;
    case 12: return 4;
    default: return 1;
    }
}

#endif
