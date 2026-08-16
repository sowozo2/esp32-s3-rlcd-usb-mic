#include "ui.h"
#include "st7305.h"
#include "font5x7.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

/* ---------------- layout constants (400x300), matched to UI.jpg ---------------- */
#define SCR_W   400
#define SCR_H   300

/* left disc panel: white rounded SQUARE (per design) */
#define PANEL_X0 2
#define PANEL_Y0 2
#define PANEL_X1 220
#define PANEL_Y1 220
#define DISC_CX  111
#define DISC_CY  111
#define DISC_R   104

/* right dot-matrix grid (replaces the old transcription text box) */
#define TBOX_X0 228
#define TBOX_Y0 2
#define TBOX_X1 396
#define TBOX_Y1 136

/* ON/OFF indicator (pixel font, active one boxed) */
#define ONOFF_TEXT_Y 184
#define ON_BOX_X0  244
#define ON_BOX_Y0  176
#define ON_BOX_X1  296
#define ON_BOX_Y1  202
#define OFF_BOX_X0 316
#define OFF_BOX_Y0 176
#define OFF_BOX_X1 388
#define OFF_BOX_Y1 202
#define ON_TEXT_X  258
#define OFF_TEXT_X 332

/* bottom waveform bar */
#define WBAR_X0 4
#define WBAR_Y0 226
#define WBAR_X1 395
#define WBAR_Y1 263

/* footer title */
#define TITLE_Y 278

#define WF_COUNT 40
#define SPIN_STEP 20        /* degrees per frame while recording */
#define SUN_SPOKES 48

/* dot-matrix grid geometry */
#define GRID_COLS 13
#define GRID_ROWS 9
#define GRID_DOT_R 3        /* black dot radius (drawn on the white card) */

/* ---------------- state ---------------- */
static bool     s_mic_on = true;
static bool     s_dirty  = true;
static int      s_angle  = 0;
static int      s_wf[WF_COUNT];
static bool     s_wf_new = false;
static float    s_lvl    = 0.0f;   /* smoothed overall volume 0..1 */
static float    s_bal    = 0.0f;   /* smoothed L/R balance -1..+1 */

/* ---------------- primitives ---------------- */
static int isqrt(int v){ int r=0; while((r+1)*(r+1)<=v) r++; return r; }

static void px(int x,int y,uint8_t c){ st7305_set_pixel(x,y,c); }

static void fill_rect(int x0,int y0,int x1,int y1,uint8_t c){
    if(x0>x1){int t=x0;x0=x1;x1=t;}
    if(y0>y1){int t=y0;y0=y1;y1=t;}
    if(x0<0)x0=0;
    if(y0<0)y0=0;
    if(x1>=SCR_W)x1=SCR_W-1;
    if(y1>=SCR_H)y1=SCR_H-1;
    for(int y=y0;y<=y1;y++) for(int x=x0;x<=x1;x++) px(x,y,c);
}

static void fill_circle(int cx,int cy,int r,uint8_t c){
    for(int dy=-r;dy<=r;dy++){ int dx=isqrt(r*r-dy*dy);
        for(int x=cx-dx;x<=cx+dx;x++) px(x,cy+dy,c); }
}

static void fill_rrect(int x0,int y0,int x1,int y1,int r,uint8_t c){
    fill_rect(x0+r,y0,x1-r,y1,c);
    fill_rect(x0,y0+r,x1,y1-r,c);
    fill_circle(x0+r,y0+r,r,c);
    fill_circle(x1-r,y0+r,r,c);
    fill_circle(x0+r,y1-r,r,c);
    fill_circle(x1-r,y1-r,r,c);
}

static void draw_line(int x0,int y0,int x1,int y1,uint8_t c){
    int dx=abs(x1-x0), sx=x0<x1?1:-1;
    int dy=-abs(y1-y0), sy=y0<y1?1:-1;
    int err=dx+dy;
    for(;;){ px(x0,y0,c); if(x0==x1&&y0==y1)break; int e2=2*err;
        if(e2>=dy){err+=dy;x0+=sx;} if(e2<=dx){err+=dx;y0+=sy;} }
}

static void draw_char(int x,int y,char ch,uint8_t c,int scale){
    const uint8_t *g=font5x7_glyph(ch);
    for(int col=0;col<FONT5X7_W;col++){ uint8_t b=g[col];
        for(int row=0;row<FONT5X7_H;row++){ if(b&(1<<row)){
            fill_rect(x+col*scale, y+row*scale, x+col*scale+scale-1, y+row*scale+scale-1, c); } } }
}

static void draw_text(int x,int y,const char*s,uint8_t c,int scale){
    int cx=x; for(const char*p=s;*p;p++){ draw_char(cx,y,*p,c,scale); cx+=6*scale; }
}

/* 1px arc from angle a0 to a1 (degrees, 0=east, CCW positive). Wrap-safe. */
static void draw_arc(int cx,int cy,int r,float a0,float a1,uint8_t c){
    while(a0>=360.0f) a0-=360.0f;
    while(a0<0.0f)   a0+=360.0f;
    while(a1>=360.0f) a1-=360.0f;
    while(a1<0.0f)   a1+=360.0f;
    if(a1<a0)a1+=360.0f;                     /* crossing 0deg: draw through wrap */
    float step=0.5f;                         /* ~0.66px per step at r~95 */
    for(float a=a0;a<=a1;a+=step){
        float rad=a*(float)M_PI/180.0f;
        px(cx+(int)(r*cosf(rad)), cy+(int)(r*sinf(rad)), c);
    }
}

/* ---------------- widgets ---------------- */
/* design: clean black disc, NO grooves, NO orbit dot.
 * - two thin double-arcs at the rim (top-left & bottom-right), rotate when recording
 * - dense white sunburst spokes around a small white label with black spindle hole */
static void draw_disc(int angle){
    fill_circle(DISC_CX,DISC_CY,DISC_R,0);                 /* black vinyl */
    /* rim double-arcs (the visible rotation cue) */
    float base=(float)angle;
    for(int ring=0;ring<2;ring++){
        int r=DISC_R-3-ring*4;
        draw_arc(DISC_CX,DISC_CY,r, base+175.0f, base+265.0f, 1);   /* top-left group */
        draw_arc(DISC_CX,DISC_CY,r, base+355.0f, base+85.0f,  1);   /* bottom-right group */
    }
    /* sunburst spokes (dense, per design) */
    for(int k=0;k<SUN_SPOKES;k++){
        float rad=(angle + k*(360/SUN_SPOKES))*(float)M_PI/180.0f;
        draw_line(DISC_CX+(int)(20*cosf(rad)), DISC_CY+(int)(20*sinf(rad)),
                  DISC_CX+(int)(36*cosf(rad)), DISC_CY+(int)(36*sinf(rad)), 1);
    }
    fill_circle(DISC_CX,DISC_CY,14,1);                     /* white label */
    fill_circle(DISC_CX,DISC_CY,6,0);                      /* black spindle hole */
}

/* Dot-matrix grid: a blob of black dots whose SIZE tracks overall volume and
 * whose HORIZONTAL OFFSET tracks L/R direction (which mic is louder).
 * Drawn on the white card, so lit dots are black, unlit = card (white). */
static void draw_grid(void){
    int x0 = TBOX_X0 + 10, y0 = TBOX_Y0 + 10;
    int x1 = TBOX_X1 - 10, y1 = TBOX_Y1 - 10;
    int gw = x1 - x0, gh = y1 - y0;
    int hmin = gw < gh ? gw : gh;

    /* centroid: horizontal bias by balance, vertical centered */
    float cx = (float)(x0 + x1) * 0.5f + s_bal * (gw * 0.5f) * 0.85f;
    float cy = (float)(y0 + y1) * 0.5f;

    /* radius grows with volume (sqrt curve for perceptual response) */
    float rad = s_lvl * (hmin * 0.5f) * 1.02f;

    float dx = (float)gw / (GRID_COLS - 1);
    float dy = (float)gh / (GRID_ROWS - 1);
    for (int r = 0; r < GRID_ROWS; r++) {
        for (int c = 0; c < GRID_COLS; c++) {
            float gx = x0 + dx * c;
            float gy = y0 + dy * r;
            float d = sqrtf((gx - cx) * (gx - cx) + (gy - cy) * (gy - cy));
            if (d <= rad) {
                fill_circle((int)(gx + 0.5f), (int)(gy + 0.5f), GRID_DOT_R, 0);
            }
        }
    }
}

static void draw_onoff(void){
    if(s_mic_on){
        fill_rrect(ON_BOX_X0,ON_BOX_Y0,ON_BOX_X1,ON_BOX_Y1,4,1);   /* ON boxed = active */
        draw_text(ON_TEXT_X,ONOFF_TEXT_Y,"ON",0,2);
        draw_text(OFF_TEXT_X,ONOFF_TEXT_Y,"OFF",1,2);
    } else {
        draw_text(ON_TEXT_X,ONOFF_TEXT_Y,"ON",1,2);
        fill_rrect(OFF_BOX_X0,OFF_BOX_Y0,OFF_BOX_X1,OFF_BOX_Y1,4,1); /* OFF boxed = active */
        draw_text(OFF_TEXT_X,ONOFF_TEXT_Y,"OFF",0,2);
    }
}

static void draw_waveform(void){
    fill_rrect(WBAR_X0,WBAR_Y0,WBAR_X1,WBAR_Y1,6,1);
    int ix0=WBAR_X0+4, ix1=WBAR_X1-4, iy0=WBAR_Y0+4, iy1=WBAR_Y1-4;
    int w=ix1-ix0+1, bw=w/WF_COUNT; if(bw<2)bw=2;
    for(int i=0;i<WF_COUNT;i++){
        int lvl=s_wf[i]; if(lvl<0)lvl=0; if(lvl>32767)lvl=32767;
        int h=(lvl*(iy1-iy0))/32767;
        int bx0=ix0+i*bw, bx1=bx0+bw-2; if(bx1>ix1)bx1=ix1;
        for(int x=bx0;x<=bx1;x++) for(int y=iy1;y>iy1-h;y--) px(x,y,0);
    }
}

static void draw_title(void){
    const char *t="MICROPHONE RECORDING";
    int w=(int)strlen(t)*7*2;                       /* wider tracking, pixel look */
    int x=(SCR_W-w)/2; if(x<0)x=0;
    int cx=x;
    for(const char*p=t;*p;p++){ draw_char(cx,TITLE_Y,*p,1,2); cx+=7*2; }
}

/* ---------------- public API ---------------- */
void ui_init(void){
    memset(s_wf,0,sizeof(s_wf));
    s_mic_on=true; s_dirty=true; s_angle=0; s_wf_new=false;
    s_lvl=0.0f; s_bal=0.0f;
}

void ui_set_mic_on(bool on){ if(on!=s_mic_on){ s_mic_on=on; s_dirty=true; } }
bool ui_get_mic_on(void){ return s_mic_on; }

/* left/right channel peak (0..32767). Updates smoothed volume + balance.
 * volume  = sqrt(max(L,R)/16000)    (perceptual, clipped 0..1)
 * balance = (L-R)/(L+R)             (-1 = left louder, +1 = right louder) */
void ui_push_lr(int left, int right){
    if (left < 0) left = 0;
    if (right < 0) right = 0;
    if (left > 32767) left = 32767;
    if (right > 32767) right = 32767;

    int mx = left > right ? left : right;
    float norm = (float)mx / 16000.0f;
    if (norm > 1.0f) norm = 1.0f;
    float inst = sqrtf(norm);

    int sum = left + right;
    float b = (sum > 0) ? (float)(left - right) / (float)sum : 0.0f;

    /* EMA smoothing (capture calls this many times/sec) */
    s_lvl = s_lvl * 0.80f + inst * 0.20f;
    s_bal = s_bal * 0.85f + b    * 0.15f;

    /* waveform bar: 40-sample scrolling history with fast-attack / slow-decay
     * envelope. Sensitive range: normal speech already fills most of the bar
     * (the old code never fed s_wf, so the bar was a dead flat line). */
    float wv = (float)mx / 3500.0f;            /* normal speech sits high on the bar */
    if (wv > 1.0f) wv = 1.0f;
    int val = (int)(wv * 32767.0f);
    for (int i = 0; i < WF_COUNT - 1; i++) s_wf[i] = s_wf[i + 1];
    int prev = s_wf[WF_COUNT - 1];
    int out = (val > prev) ? val : (prev > 200 ? prev - (prev >> 4) : 0);
    s_wf[WF_COUNT - 1] = out;
    s_wf_new = true;

    s_dirty = true;
}

bool ui_render_frame(void){
    if(!s_dirty && !s_mic_on && !s_wf_new) return false;   /* idle: nothing to redraw */
    if(s_mic_on) s_angle=(s_angle+SPIN_STEP)%360;
    st7305_clear(0);                                       /* black background */
    fill_rrect(PANEL_X0,PANEL_Y0,PANEL_X1,PANEL_Y1,10,1);  /* left white panel */
    draw_disc(s_angle);
    fill_rrect(TBOX_X0,TBOX_Y0,TBOX_X1,TBOX_Y1,8,1);       /* white card for the grid */
    draw_grid();
    draw_onoff();
    draw_waveform();
    draw_title();
    s_dirty=false; s_wf_new=false;
    return true;
}
