/* Geometry from the retail list mesh and the SIS quads submitted by the game test. */
#include <melee/lb/lbvector.h>
#include <sysdolphin/baselib/pobj.h>

static bool mu_shield_test_enabled;
void (*mu_css_shield_test_glyph)(HSD_Text*, f32, f32, f32, f32);

static unsigned mu_shield_test_u16(const u8* p)
{
    return (unsigned) p[0] << 8 | p[1];
}

static void mu_shield_test_project(const Vec3* world, Vec3* screen)
{
    HSD_CObj* camera = mnCharSel_804D6CB8->hsd_obj;
    mu_lbVector_WorldToScreenAsDrawn(camera, world, screen, 0);
}

static void mu_shield_test_text_rect(HSD_Text* text, f32 left, f32 top, f32 right, f32 bottom)
{
    if (mnCharSel_804D6CEC % 4 != 0) {
        return;
    }
    for (int port = 0; port < (mnCharSel_804D6CF5 == 1 ? 1 : 4); ++port) {
        if (text != mnCharSel_803F0E8C[port].data->name_ls) {
            continue;
        }
        const Vec3 first = { left, -top, text->pos_z };
        const Vec3 last = { right, -bottom, text->pos_z };
        Vec3 a, b;
        mu_shield_test_project(&first, &a);
        mu_shield_test_project(&last, &b);
        GXColor color = text->active_color;
        OSReport("shield test glyph %u %d %.3f %.3f %.3f %.3f %u %u %u\n",
                 mnCharSel_804D6CEC, port, a.x, a.y, b.x, b.y, color.r, color.g, color.b);
    }
}

static void mu_shield_test_hand(const struct CSSCursorData* hand, HSD_JObj* joint)
{
    if (mnCharSel_804D6CEC % 4 == 0) {
        Vec3 world, pos;
        lb_8000B1CC(joint, NULL, &world);
        mu_shield_test_project(&world, &pos);
        OSReport("shield test hand %u %d %.3f %.3f\n", mnCharSel_804D6CEC, hand->x4, pos.x, pos.y);
    }
}

static void mu_shield_test_plate(const CSSTagData* tag)
{
    if (mnCharSel_804D6CEC % 4 != 0 || (mnCharSel_804D6CF5 == 1 && tag->port != 0)) {
        return;
    }
    Vec3 plate, a, b, label_a, label_b;
    const HSD_Text* label = tag->text;
    mnCharSel_TagPlateOrigin(tag->port, &plate);
    mu_shield_test_project(&(Vec3){plate.x - 4.7f, plate.y + 2.0f, plate.z}, &a);
    mu_shield_test_project(&(Vec3){plate.x + 5.2f, plate.y - 1.0f, plate.z}, &b);
    mu_shield_test_project(&(Vec3){ label->pos_x, -label->pos_y, label->pos_z }, &label_a);
    mu_shield_test_project(&(Vec3){ label->pos_x + label->box_size_x * label->font_size.x,
        -label->pos_y - label->box_size_y * label->font_size.y, label->pos_z }, &label_b);
    OSReport("shield test plate %u %d %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
             mnCharSel_804D6CEC, tag->port, a.x, a.y, b.x, b.y, label_a.x, label_a.y, label_b.x, label_b.y);
}

static void mu_shield_test_box(const CSSTagData* tag)
{
    if (mnCharSel_804D6CEC % 4 != 0) {
        return;
    }
    HSD_JObj* joint = mnCharSel_TagListBox(tag->port);
    const HSD_PObj* polygon = HSD_JObjGetDObj(joint)->pobj;
    const HSD_VtxDescList* pos = polygon->verts;
    const u8* list = polygon->display;
    /* The rectangle starts the fixture's display list, with indexed XYZ and direct RGBA6. */
    if (pos->attr != GX_VA_POS || pos->attr_type != GX_INDEX16 || pos->comp_type != GX_F32 ||
        pos->stride != sizeof(Vec3) || pos[1].attr != GX_VA_CLR0 || pos[1].attr_type != GX_DIRECT ||
        pos[1].comp_type != GX_RGBA6 || pos[2].attr != GX_VA_NULL || list[0] != GX_QUADS) {
        return;
    }
    const unsigned count = mu_shield_test_u16(list + 1);
    const u8* vertices = DP(pos->vertex);
    float left = 10000.0f, top = 10000.0f, right = -10000.0f, bottom = -10000.0f;
    for (unsigned i = 0; i < count; ++i) {
        const u8* vertex = vertices + sizeof(Vec3) * mu_shield_test_u16(list + 3 + 5 * i);
        u32 bits[3];
        Vec3 local, world, screen;
        __builtin_memcpy(bits, vertex, sizeof bits);
        for (int axis = 0; axis < 3; ++axis) {
            bits[axis] = __builtin_bswap32(bits[axis]);
        }
        __builtin_memcpy(&local, bits, sizeof local);
        lb_8000B1CC(joint, &local, &world);
        mu_shield_test_project(&world, &screen);
        if (screen.x < left) left = screen.x;
        if (screen.y < top) top = screen.y;
        if (screen.x > right) right = screen.x;
        if (screen.y > bottom) bottom = screen.y;
    }
    HSD_JObj* up = mnCharSel_TagJoint(mnCharSel_803F0EBC.xc7, mnCharSel_803F0E8C[tag->port].x7);
    HSD_JObj* down = mnCharSel_TagJoint(mnCharSel_803F0EBC.xc8, mnCharSel_803F0E8C[tag->port].kostar_text_joint);
    const bool up_visible = !(HSD_JObjGetFlags(up) & JOBJ_HIDDEN);
    const bool down_visible = !(HSD_JObjGetFlags(down) & JOBJ_HIDDEN);
    Vec3 world, up_pos, down_pos;
    lb_8000B1CC(up, NULL, &world);
    mu_shield_test_project(&world, &up_pos);
    lb_8000B1CC(down, NULL, &world);
    mu_shield_test_project(&world, &down_pos);
    OSReport("shield test arrows %u %d %.3f %.3f %.3f %.3f\n",
             mnCharSel_804D6CEC, tag->port, up_pos.x, up_pos.y, down_pos.x, down_pos.y);
    OSReport("shield test box %u %d %.3f %.3f %.3f %.3f %.3f %d %d\n", mnCharSel_804D6CEC,
             tag->port, left, top, right, bottom, tag->x8, up_visible, down_visible);
}
