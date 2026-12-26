/* The Nucleus app's auto CSS layout (cssGridLayout.js / menu_grid.py). */
#ifndef MU_CSS_GRID_H
#define MU_CSS_GRID_H

#define MU_CSS_GRID_WIDTH 63.45
#define MU_CSS_GRID_CENTER_X 0.05

typedef struct MuCssCell {
    double x, y, scale_x, scale_y;
    double left, right, top, bottom;
} MuCssCell;

/* The draw passes -1 for retail and maps added icons to their roster index. */
static inline int mu_css_grid_random_allows(int fighter, unsigned int selectable)
{
    return fighter < 0 || (selectable & (1u << fighter)) != 0;
}

static inline int mu_css_grid_draw(int count, unsigned int selectable,
                                   int (*draw)(int), int (*allows)(int, unsigned int))
{
    int icon;
    do {
        icon = draw(count);
    } while (!allows(icon, selectable));
    return icon;
}

/* Write count cells in row order into the caller's array. The bounds describe
 * the token's center, in the same world coordinates as the drawn tiles. */
static inline void mu_css_grid_layout(int count, MuCssCell* cells)
{
    const double height = 21.6, base_w = 7.05, base_h = 7.2;
    double best = 0.0, sx, sy, width, row_height;
    int columns = 1, rows, i;
    if (count <= 0) {
        return;
    }
    for (rows = 1; rows <= 8 && rows <= count; ++rows) {
        const int cols = 1 + (count - 1) / rows;
        const double x = MU_CSS_GRID_WIDTH / (cols * base_w);
        const double y = height / (rows * base_h);
        const double score = x < y ? x : y;
        if (score > best + 1e-9) {
            best = score;
            columns = cols;
        }
    }
    rows = 1 + (count - 1) / columns;
    sx = MU_CSS_GRID_WIDTH / (columns * base_w);
    sy = height / (rows * base_h);
    width = base_w * sx;
    row_height = base_h * sy;
    for (i = 0; i < count; ++i) {
        const int row = i / columns, col = i % columns;
        const int in_row = row == rows - 1 ? count - row * columns : columns;
        MuCssCell* cell = &cells[i];
        cell->x = MU_CSS_GRID_CENTER_X + (col + 0.5 - in_row * 0.5) * width;
        cell->y = 9.5 + (rows * 0.5 - row - 0.5) * row_height;
        cell->scale_x = sx;
        cell->scale_y = sy;
        cell->left = cell->x - width * 0.5;
        cell->right = cell->x + width * 0.5;
        cell->top = cell->y + row_height * 0.5;
        cell->bottom = cell->y - row_height * 0.5;
    }
}

#endif
