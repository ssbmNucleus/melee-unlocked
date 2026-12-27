/* Private Rotation on the Custom Rules panel. Room state lives across scene changes,
 * graphics only live until the next Major. Only the server moves a player. */
#include "mu_rotation.h"
#include "mu_ranked_widgets.h"
#include <mu_commands.h>
#include <mu_native.h>
#include <mu_wire.gen.h>
#include <melee/gm/gm_1601.h>
#include <melee/gm/gm_1A36.h>
#include <melee/lb/lbspdisplay.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/mn/mnmain.h>
#include <melee/mn/types.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <stdio.h>
#include <string.h>

void mu_rotation_rule(int i, int selected, float x, float y, float size, int create);
void mu_online_abi_log(const char* text);

enum { CLOSED, ENTRY, CODE, CONNECTING, ERROR_PAGE, ROOM, ROSTER, DEPARTING };
static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTVWXYZ";
static int page, row, digit, digits[10];
static unsigned last_round;
static u8 state[MUW_ROTATION_RX_SIZE];
static GXColor gold = {254, 202, 52, 255}, white = {255,255,255,255}, ink = {20,12,5,255};
static const int x[] = {144,314,494};
static struct {
    HSD_GObj* panel;
    int canvas, used;
    HSD_Text *labels[72], *title, *code, *game, *detail, *prompt, *notice, *clock;
    HSD_Text *name[3], *score[3], *rule[2], *vs, *series;
    HSD_Text *heading[4], *cell[8][4], *number[11];
    unsigned revision;
    char said[MUW_ROTATION_RX_NOTICE_BYTES];
} view;

#define field(key) muw_rotation_rx_##key(state)
static const char* name(int i) {
    static char names[8][11];
    memcpy(names[i],muw_rotation_rx_members_name(state,i),10);
    return names[i];
}

static void send(unsigned op, int value)
{
    u8 b[MUW_ROTATION_TX_SIZE] = {0};
    unsigned got = 0;
    muw_rotation_tx_set_op(b,op);
    muw_rotation_tx_set_value(b,value);
    muw_rotation_tx_set_round(b,mu_rotation_round ? mu_rotation_round : field(round));
    if (op == MU_ROT_JOIN && mu_rotation_hosted) {
        u8* invite=muw_rotation_tx_invite_mut(b);
        invite[5]='-';
        for (int i=0;i<10;++i) invite[i+(i>=5)]=alphabet[digits[i]];
    } else if (op == MU_ROT_JOIN)
        muw_rotation_tx_set_local_code(b,1000*digits[0]+100*digits[1]+10*digits[2]+digits[3]);
    mu_slippi_cmd(MU_CMD_ROTATION,b,sizeof b,state,sizeof state,&got);
    if (got != sizeof state) muw_rotation_rx_set_error(state,1);
}

int mu_rotation_connected(void)
{
    send(MU_ROT_POLL,0);
    return !field(error) && field(round)==mu_rotation_round && field(phase)==MU_ROT_SELECT;
}

void mu_rotation_pick(unsigned char fighter) { send(MU_ROT_PICK,fighter); }
void mu_rotation_cancel(void) { if (mu_rotation_round) send(MU_ROT_CANCEL,0); }

static HSD_Text* label(float left, float y, float size)
{
    HSD_Text* t = HSD_SisLib_803A6754(0, view.canvas);
    view.labels[view.used++] = t;
    t->pos_x = left;
    t->pos_y = y;
    t->font_size.x = t->font_size.y = size;
    t->default_alignment = t->default_kerning = 1;
    HSD_SisLib_803A6B98(t,0,0,"%s"," ");
    return t;
}

static void show(HSD_Text* t, const char* value, GXColor* color)
{
    t->hidden = 0;
    HSD_SisLib_803A70A0(t,0,"%s",value);
    HSD_SisLib_803A74F0(t,0,color);
}

static void labels(void)
{
    static const int columns[] = {160,284,398,494};
    view.canvas = HSD_SisLib_803A611C(0,NULL,9,8,0,15,128,19);
    view.title = label(320,19,.55f);
    view.code = label(132,19,.52f);
    view.game = label(510,19,.49f);
    view.notice = label(320,350,.48f);
    view.clock = label(229,207,.52f);
    view.detail = label(216,402,.34f);
    view.prompt = label(393,402,.34f);
    for (int i=0;i<3;++i) {
        view.name[i] = label(x[i],90,.60f);
        view.score[i] = label(x[i]+(i<2?10:0),207,.52f);
    }
    for (int i=0;i<2;++i) view.rule[i] = label(423,264+i*57,.53f);
    view.vs = label(229,133,.72f);
    view.series = label(229,173,.55f);
    for (int j=0;j<11;++j)
        view.number[j] = label(mu_rotation_hosted?362+j*15:394+j*24,MU_ROSTER_Y+MU_ROSTER_STEP*4-8,mu_rotation_hosted?.42f:.50f);
    for (int j=0;j<4;++j) {
        view.heading[j] = label(columns[j],87,.48f);
        for (int i=0;i<8;++i) view.cell[i][j] = label(columns[j],MU_ROSTER_Y+MU_ROSTER_STEP*i-8,.47f);
    }
}

static void roster(void)
{
    static const char* const places[] = {"Playing","Playing","Up Next","2nd","3rd","4th","5th","6th"};
    static const char* const headings[] = {"Status","Player","Set Wins","Streak"};
    char line[40];
    for (int j=0;j<4;++j) show(view.heading[j],headings[j],&gold);
    for (int i=0;i<field(count);++i) {
        GXColor* color = i==field(me) ? &ink : &white;
        show(view.cell[i][0],i>=field(end)?"Watching":places[i],color);
        show(view.cell[i][1],name(i),color);
        sprintf(line,"%d",muw_rotation_rx_members_wins(state,i));
        show(view.cell[i][2],line,&white);
        sprintf(line,"%d",muw_rotation_rx_members_streak(state,i));
        show(view.cell[i][3],line,&white);
    }
    sprintf(line,"Host   %s",name(field(owner)));
    show(view.detail,line,&white);
    show(view.prompt,"B  Back",&white);
}

static void countdown(void)
{
    char line[8];
    if (!(view.clock->hidden = page!=ROOM || !field(left))) {
        sprintf(line,"%d:%02d",field(left)/60,field(left)%60);
        show(view.clock,line,&gold);
    }
}

static void lineup(void)
{
    char line[80], live[96];
    int games[2] = {muw_rotation_rx_games(state,0),muw_rotation_rx_games(state,1)};
    int end = field(end), me = field(me);
    if (field(length)>1) sprintf(line,"Game %d",1+games[0]+games[1]);
    else sprintf(line,"Host  %s",name(field(owner)));
    if (!games[0] && !games[1] && field(last) && !*field(notice)) sprintf(line,"%s won",name(field(last)-1));
    show(view.game,line,&white);
    for (int i=0;i<3 && i<field(count);++i) {
        show(view.name[i], name(i), i==me?&gold:&white);
        if (i>=end) strcpy(line,"Watching");
        else if (i==2) strcpy(line,"Up Next");
        else if (field(phase)==MU_ROT_PLAY && mu_rotation_hosted) strcpy(line,"Playing");
        else if (field(phase)==MU_ROT_PLAY)
            sprintf(line,"x%d    %d%%",muw_rotation_rx_stocks(state,i),muw_rotation_rx_percent(state,i));
        else if (field(phase)==MU_ROT_SELECT) strcpy(line,"Picking");
        else if (field(phase)==MU_ROT_FINISH) strcpy(line,"Finishing");
        else strcpy(line, field(ready)&(1<<i) ? "Ready" : "Waiting");
        show(view.score[i],line,i==2?&gold:&white);
        if (!mu_rotation_hosted && field(phase)==MU_ROT_PLAY && i<2) {
            if (!i) sprintf(live,"rotation: live %u %s",field(round),line);
            else {
                sprintf(live+strlen(live)," vs %s",line);
                mu_online_abi_log(live);
            }
        }
    }
    if (end>=2) {
        show(view.vs,"VS",&gold);
        if (games[0] || games[1]) {
            sprintf(line,"%d - %d",games[0],games[1]);
            show(view.series,line,&white);
        }
    }
    show(view.rule[0],field(loser)?"Loser stays":"Winner stays",&white);
    show(view.rule[1],field(length)==5?"Best of 5":field(length)==3?"Best of 3":"Single Game",&white);
    if (me>=end) strcpy(line,"A  Join Line");
    else if (end<2) strcpy(line,mu_rotation_hosted && field(count)<2?"Share the code":"Waiting for players");
    else if (me<2 && field(ready)&(1<<me)) sprintf(line,"Waiting for %s",name(1-me));
    else if (me<2) strcpy(line,"Start  Ready");
    else sprintf(line,"%s plays the %s.",name(2),field(loser)?"loser":"winner");
    show(view.detail,line,&white);
    sprintf(line,"%s%sZ Leave",mu_rotation_hosted && me==field(owner)?"L New Code  ":"",
            me>=end?"":mu_rotation_hosted && field(ready)&(1<<me)?"B Cancel  ":"B Watch  ");
    show(view.prompt,line,&white);
    countdown();
}

static void entry(void)
{
    char code[2] = {0};
    show(view.title,"Rotation",&gold);
    show(view.cell[2][1],"Create",row==0?&ink:&white);
    show(view.cell[4][1],"Enter Code",row==1?&ink:&white);
    show(view.cell[2][2],"New Room",&white);
    for (int i=0;i<(mu_rotation_hosted?11:4);++i) {
        int index=i-(mu_rotation_hosted && i>5);
        code[0]=mu_rotation_hosted && i==5?'-':alphabet[digits[index]];
        show(view.number[i],code,page==CODE && digit==index && code[0]!='-'?&gold:&white);
    }
    if (page==ERROR_PAGE || page==CONNECTING) show(view.notice,(const char*)field(notice),&gold);
    show(view.detail,page==ERROR_PAGE && !*field(notice)?"Room unavailable":page==CONNECTING?"Connecting":
         page==CODE?"Move left / right":"Choose a room",&white);
    show(view.prompt,page==CODE?"Up / Down   A  Join":"A  Select    B  Back",&white);
}

static void draw(int create)
{
    u8 fighters[8] = {0};
    int inside = page==ROOM || page==ROSTER;
    int count = inside ? field(count) : 0;
    int editable = inside && field(owner)==field(me) && !field(phase) &&
                   !muw_rotation_rx_games(state,0) && !muw_rotation_rx_games(state,1);
    char line[200];
    for (int i=0;i<view.used;++i) view.labels[i]->hidden=1;
    for (int i=0;i<2;++i)
        mu_rotation_rule(i,editable && row==i,.7f,-3.3f-5.6f*i,2.05f,create);
    for (int i=0;i<8;++i) {
        int highlight = inside ? (i<count ? i==field(me) : -1) :
                        (i==2 || i==4 ? i==2+2*row : -1);
        mu_rotation_rule(i+2,highlight,.7f,(240-MU_ROSTER_Y-MU_ROSTER_STEP*i)/10.24f,1.72f,create);
        if (i<count) fighters[i]=muw_rotation_rx_members_fighter(state,i);
    }
    mu_rotation_icons(fighters,count,x,page!=ROOM,create);
    memcpy(view.said,field(notice),sizeof view.said);
    if (!inside) { entry(); return; }
    view.revision = field(revision);
    if (mu_rotation_hosted) sprintf(line,"%s",field(invite));
    else sprintf(line,"Code  %04d",field(local_code));
    show(view.code,line,&white);
    sprintf(line,"%sRoster   %d/8",page==ROOM?"Y   ":"",count);
    show(view.title,line,&gold);
    if (page==ROSTER) roster();
    else lineup();
    if ((!field(phase) || mu_rotation_hosted) && *field(notice)) {
        if (page==ROOM) show(view.notice,(const char*)field(notice),&gold);
        sprintf(line,"rotation: %s",field(notice));
        mu_online_abi_log(line);
    }
    int n=mu_rotation_hosted ? sprintf(line,"rotation: ") : sprintf(line,"rotation: code %04d ",field(local_code));
    n+=sprintf(line+n,"rev %u round %u phase %d me %d end %d %s",
                  field(revision),field(round),field(phase),field(me),field(end),page==ROOM?"room":"roster");
    for (int i=0;i<count;++i) n+=sprintf(line+n," %s",name(i));
    mu_online_abi_log(line);
    sprintf(line,"rotation: best of %d, %d-%d, leader wins %d",field(length),
            muw_rotation_rx_games(state,0),muw_rotation_rx_games(state,1),muw_rotation_rx_members_wins(state,0));
    mu_online_abi_log(line);
}

void mu_rotation_open(int hosted)
{
    mu_rotation_hosted=hosted;
    int create = !view.panel;
    mn_8022BD6C();
    mn_804A04F0.cur_menu = MENU_KIND_RULES;
    mn_804A04F0.entering_menu = 1;
    if (create) {
        view.panel = mn_8022BE34();
        labels();
    }
    view.panel->gxlink_prios = 15;
    row = 0;
    if (page==DEPARTING) {
        send(MU_ROT_POLL,0);
        page = field(error) ? ERROR_PAGE : ROOM;
    } else {
        page = ENTRY;
        last_round = 0;
        memset(digits,0,sizeof digits);
        mu_online_abi_log("rotation: create or enter code");
    }
    draw(create);
}

/* The rules panel (mn_80229DC0) under the online menu's own two headings: "1-P Mode", "Online Play".
 * Restart its loop here (2920 to 2999), or its think shows its own headings for a frame first. */
static void heading(void)
{
    HSD_GObj* g=HSD_GObjPLinkHead[6];
    HSD_JObj* root=NULL;
    while (g && g->classifier!=5) g=g->next;
    if (!g) return;
    MainMenuPanelData* data=g->user_data;
    lb_80011E24(g->hsd_obj,&root,0x29,-1);
    if (data->cur_menu==MENU_KIND_RULES && (data->state!=2 || mn_8022F298(root)>=2990)) {
        data->state=2;
        HSD_JObjReqAnimAll(root,2920);
        HSD_JObjAnimAll(root);
    }
    for (int joint=84;joint<86;++joint) {
        HSD_JObj* part=NULL;
        lb_80011E24(g->hsd_obj,&part,joint,-1);
        if (!part) continue;
        HSD_JObjReqAnim(part,1720);
        HSD_JObjAnim(part);
    }
}

static void close_page(void)
{
    send(MU_ROT_LEAVE,0);
    memset(digits,0,sizeof digits);
    mu_rotation_hosted=0;
    page=CLOSED;
}

void mu_rotation_menu_loaded(void)
{
    memset(&view,0,sizeof view);
    mu_rotation_round = 0;
    if (page==DEPARTING) mu_rotation_open(mu_rotation_hosted);
    else if (page!=CLOSED) close_page(); /* L+R+Start already freed the graphics. */
}

static void leave(void)
{
    close_page();
    view.panel->gxlink_prios=0;
    mu_rotation_icons(NULL,-1,x,0,0);
    for (int i=0;i<view.used;++i) view.labels[i]->hidden=1;
    mn_8022BD8C();
    mn_804A04F0.entering_menu=0;
    mn_80229894(MENU_KIND_8,MU_SLP_OPT_LOGOUT,3);
}

int mu_rotation_input(void)
{
    if (!page) return 0;
    heading();
    if (page==DEPARTING) return 1;
    unsigned raw=gm_GetButtonsTriggered(gm_801677F0());
    unsigned pad=mu_ranked_pad_buttons(raw);
    if (page==CODE) /* hold to scroll, at the menus' own repeat rate */
        pad|=mu_ranked_pad_buttons(gm_801A36C0(gm_801677F0())) & (MU_SETUP_LEFT|MU_SETUP_RIGHT|MU_SETUP_UP|MU_SETUP_DOWN);
    if (page==ENTRY || page==ERROR_PAGE || page==CODE) {
        if (!pad) return 1;
        if (pad & MU_SETUP_B) {
            if (page!=CODE) { leave(); return 1; }
            page=ENTRY;
        } else if (pad & (MU_SETUP_A|MU_SETUP_START)) {
            if (row && page!=CODE) { page=CODE; digit=0; }
            else {
                send(row ? MU_ROT_JOIN : MU_ROT_CREATE,0);
                page=CONNECTING;
            }
        } else if (page==CODE) {
            int width=mu_rotation_hosted?10:4, base=mu_rotation_hosted?(int)sizeof alphabet-1:10;
            if (pad & (MU_SETUP_LEFT|MU_SETUP_RIGHT)) digit=(digit+(pad&MU_SETUP_LEFT?width-1:1))%width;
            if (pad & (MU_SETUP_UP|MU_SETUP_DOWN)) digits[digit]=(digits[digit]+(pad&MU_SETUP_UP?1:base-1))%base;
        } else if (pad & (MU_SETUP_UP|MU_SETUP_DOWN)) row ^= 1;
        lbAudioAx_80024030(pad & (MU_SETUP_A|MU_SETUP_START) ? 1 : 2);
        draw(0);
        return 1;
    }
    if (page==CONNECTING && (pad & MU_SETUP_B)) { leave(); return 1; }
    send(MU_ROT_POLL,0);
    if (field(error)) { page=ERROR_PAGE; draw(0); return 1; }
    if (!field(revision)) {
        if (memcmp(view.said,field(notice),sizeof view.said)) draw(0);
        return 1;
    }
    if (page==CONNECTING) { page=ROOM; row=0; last_round=0; view.revision=0; }
    if (field(phase)==MU_ROT_SELECT && field(me)<2 && field(round)!=last_round &&
        (!mu_rotation_hosted || field(handoff))) {
        page=DEPARTING;
        last_round=mu_rotation_round=field(round);
        MuSlippiMenuState* st=mu_slippi_state();
        st->mode=MU_SLP_MODE_DIRECT;
        /* Keep Direct's result for the next game in this set. A new set
         * starts with slot zero, even if we retained the same connection. */
        if (!muw_rotation_rx_games(state,0) && !muw_rotation_rx_games(state,1))
            st->is_winner=MU_SLP_WINNER_NULL;
        st->chose_stage=0;
        mu_slippi_find_opponent(MU_SLP_MODE_DIRECT,NULL);
        mn_80229860(GM_HANYU_CSS);
        return 1;
    }
    if (pad || (raw & 0x50)) {
        if ((pad & MU_SETUP_Y) || (page==ROSTER && (pad & MU_SETUP_B))) page=page==ROOM?ROSTER:ROOM;
        else if (page==ROOM) {
            if (raw & 0x10) { leave(); return 1; }
            if (mu_rotation_hosted && (raw & 0x40) && field(me)==field(owner)) send(MU_ROT_RENEW,0);
            else if (pad & MU_SETUP_B) send(mu_rotation_hosted && (field(ready)&(1<<field(me)))?MU_ROT_CANCEL:MU_ROT_WATCH,0);
            else if (pad & MU_SETUP_A) send(MU_ROT_LINE,0);
            else if (pad & MU_SETUP_START) send(MU_ROT_READY,0);
            else if (field(me)==field(owner)) {
                if (pad & (MU_SETUP_UP|MU_SETUP_DOWN)) row^=1;
                else if ((pad & MU_SETUP_X) || (!row && (pad & (MU_SETUP_LEFT|MU_SETUP_RIGHT))))
                    send(MU_ROT_RULE,!field(loser));
                else if (pad & (MU_SETUP_LEFT|MU_SETUP_RIGHT))
                    send(MU_ROT_LENGTH,1+(field(length)-1+(pad&MU_SETUP_LEFT?4:2))%6);
            }
        }
        lbAudioAx_80024030(2);
        draw(0);
    } else if (view.revision!=field(revision) || memcmp(view.said,field(notice),sizeof view.said)) draw(0);
    else countdown();
    return 1;
}
