#include "wm.h"
#include <assert.h>
#include <stdio.h>
static struct wm_window *find(struct wm *m, uint32_t id) {
    for (uint32_t i=0;i<m->count;i++) if (m->windows[i].id==id) return &m->windows[i];
    return 0;
}
int main(void) {
    struct wm m;
    wm_init(&m,1024,768,730);
    assert(wm_create(&m,0,(struct wm_rect){10,20,400,300})==0);
    assert(wm_create(&m,1,(struct wm_rect){100,80,500,400})==0);
    assert(wm_create(&m,1,(struct wm_rect){100,80,500,400})==-1);
    assert(wm_create(&m,2,(struct wm_rect){1000,700,100,100})==-1);
    assert(wm_focus(&m,0)==0 && m.windows[m.count-1].id==0 && find(&m,0)->focused);
    assert(wm_maximize(&m,0)==0 && find(&m,0)->bounds.h==730 && find(&m,0)->mode==WM_MAXIMIZED);
    assert(wm_minimize(&m,0)==0 && find(&m,1)->focused);
    assert(wm_focus(&m,0)==-1);
    assert(wm_restore(&m,0)==0 && find(&m,0)->mode==WM_MAXIMIZED);
    assert(wm_restore(&m,0)==0 && find(&m,0)->bounds.x==10 && find(&m,0)->bounds.h==300);
    assert(wm_minimize(&m,0)==0);
    assert(wm_maximize(&m,0)==0 && find(&m,0)->mode==WM_MAXIMIZED);
    assert(wm_close(&m,0)==0 && m.count==1 && find(&m,1)->focused);
    assert(wm_close(&m,0)==-1);
    assert(wm_close(&m,1)==0 && m.count==0);
    for (uint32_t i=0;i<HADEED_WM_MAX_WINDOWS;i++)
        assert(wm_create(&m,i,(struct wm_rect){0,0,1,1})==0);
    assert(wm_create(&m,100,(struct wm_rect){0,0,1,1})==-1);
    assert(wm_close(&m,0)==0);
    assert(wm_create(&m,100,(struct wm_rect){0,0,1,1})==0);
    assert(wm_close(&m,100)==0);
    assert(wm_create(&m,100,(struct wm_rect){10,20,400,300})==0);
    assert(wm_minimize(&m,100)==0);
    assert(wm_restore(&m,100)==0);
    assert(find(&m,100)->mode==WM_NORMAL);
    assert(find(&m,100)->bounds.w==400);
    assert(find(&m,100)->bounds.h==300);
    assert(wm_maximize(&m,100)==0);
    assert(wm_minimize(&m,100)==0);
    assert(wm_maximize(&m,100)==0);
    assert(find(&m,100)->mode==WM_MAXIMIZED);
    assert(wm_restore(&m,100)==0);
    assert(find(&m,100)->mode==WM_NORMAL);

    /* Moves are for normal windows only, and must stay in the workspace. */
    struct wm_rect r;
    wm_init(&m,1024,768,730);
    assert(wm_create(&m,7,(struct wm_rect){208,16,400,302})==0);
    assert(wm_move(&m,7,(struct wm_rect){300,40,400,302})==0);
    assert(wm_bounds(&m,7,&r)==0 && r.x==300 && r.y==40);
    assert(wm_move(&m,7,(struct wm_rect){700,40,400,302})==-1);
    assert(wm_move(&m,7,(struct wm_rect){0,500,400,302})==-1);
    assert(wm_move(&m,8,(struct wm_rect){0,0,10,10})==-1);
    assert(wm_maximize(&m,7)==0 && wm_mode(&m,7)==WM_MAXIMIZED);
    assert(wm_move(&m,7,(struct wm_rect){0,0,10,10})==-1);
    /* Mirroring keeps a maximized window full width and flips where it
     * restores to; a second mirror undoes the first. */
    wm_mirror(&m);
    assert(wm_bounds(&m,7,&r)==0 && r.x==0 && r.w==1024 && r.h==730);
    assert(wm_restore(&m,7)==0 && wm_bounds(&m,7,&r)==0 && r.x==1024-300-400 && r.y==40);
    wm_mirror(&m);
    assert(wm_bounds(&m,7,&r)==0 && r.x==300);
    assert(wm_minimize(&m,7)==0 && wm_mode(&m,7)==WM_MINIMIZED);
    assert(wm_mode(&m,9)==-1 && wm_bounds(&m,9,&r)==-1 && wm_bounds(&m,7,0)==-1);
    assert(wm_restore(&m,7)==0 && wm_mode(&m,7)==WM_NORMAL);

    puts("HADEED_WM_STATE_TEST=PASS");
    return 0;
}
