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

    /* The shell's sequences: windows are created on open, stacked bottom to
     * top, raised by focus, and removed on close. Ids 0..2 as in main.c. */
    wm_init(&m,1024,768,730);
    assert(wm_create(&m,1,(struct wm_rect){10,10,300,200})==0);
    assert(wm_create(&m,0,(struct wm_rect){50,50,300,200})==0);
    assert(wm_create(&m,2,(struct wm_rect){90,90,300,200})==0);
    /* Create order is bottom to top; the last created is focused. */
    assert(m.count==3 && m.windows[0].id==1 && m.windows[1].id==0 && m.windows[2].id==2);
    assert(find(&m,2)->focused && !find(&m,0)->focused && !find(&m,1)->focused);
    assert(m.focused_id==2);
    /* Focus raises to the top and moves nothing else. */
    assert(wm_focus(&m,1)==0);
    assert(m.windows[0].id==0 && m.windows[1].id==2 && m.windows[2].id==1);
    assert(find(&m,1)->focused && m.focused_id==1 && !find(&m,2)->focused);
    /* Focusing the top window again changes nothing. */
    assert(wm_focus(&m,1)==0 && m.windows[2].id==1 && m.count==3);
    /* Closing the focused (top) window compacts the array and focuses the
     * next visible window down. */
    assert(wm_close(&m,1)==0 && m.count==2);
    assert(m.windows[0].id==0 && m.windows[1].id==2);
    assert(m.windows[2].id==0 && !m.windows[2].open);
    assert(find(&m,2)->focused && m.focused_id==2 && wm_mode(&m,1)==-1);
    /* With the top window minimized, closing it focuses the next visible one;
     * id 0 is focused through its flag. */
    assert(wm_minimize(&m,2)==0 && find(&m,0)->focused && m.focused_id==0);
    assert(wm_create(&m,1,(struct wm_rect){10,10,300,200})==0);
    assert(m.windows[0].id==0 && m.windows[1].id==2 && m.windows[2].id==1);
    assert(find(&m,1)->focused);
    assert(wm_close(&m,1)==0 && m.count==2 && find(&m,0)->focused && m.focused_id==0);
    assert(!find(&m,2)->focused && wm_mode(&m,2)==WM_MINIMIZED);
    /* Closing an unfocused window keeps focus and the order of the rest. */
    assert(wm_restore(&m,2)==0 && wm_create(&m,1,(struct wm_rect){10,10,300,200})==0);
    assert(m.windows[0].id==0 && m.windows[1].id==2 && m.windows[2].id==1);
    assert(wm_close(&m,0)==0 && m.count==2);
    assert(m.windows[0].id==2 && m.windows[1].id==1 && find(&m,1)->focused);
    /* As show_window closes: an unfocused maximized window is restored first
     * (which raises it), then closed; focus and order return to before. */
    assert(wm_create(&m,0,(struct wm_rect){50,50,300,200})==0);
    assert(wm_maximize(&m,2)==0 && wm_focus(&m,0)==0);
    assert(m.windows[0].id==1 && m.windows[1].id==2 && m.windows[2].id==0);
    assert(find(&m,0)->focused && wm_mode(&m,2)==WM_MAXIMIZED);
    assert(wm_restore(&m,2)==0 && wm_mode(&m,2)==WM_NORMAL);
    assert(wm_bounds(&m,2,&r)==0 && r.x==90 && r.w==300);
    assert(wm_close(&m,2)==0 && m.count==2);
    assert(m.windows[0].id==1 && m.windows[1].id==0 && find(&m,0)->focused);
    /* The same for an unfocused window minimized from maximized: two restores
     * bring it back to normal, then it closes. */
    assert(wm_create(&m,2,(struct wm_rect){90,90,300,200})==0);
    assert(wm_maximize(&m,2)==0 && wm_minimize(&m,2)==0 && find(&m,0)->focused);
    assert(wm_restore(&m,2)==0 && wm_mode(&m,2)==WM_MAXIMIZED);
    assert(wm_restore(&m,2)==0 && wm_mode(&m,2)==WM_NORMAL);
    assert(wm_bounds(&m,2,&r)==0 && r.x==90 && r.y==90);
    assert(wm_close(&m,2)==0);
    assert(m.count==2 && m.windows[0].id==1 && m.windows[1].id==0 && find(&m,0)->focused);
    /* Closing a window that is not open fails and changes nothing. */
    assert(wm_close(&m,2)==-1 && m.count==2 && find(&m,0)->focused);
    /* Close then create reopens in normal mode, on top, with focus, at the
     * given bounds, even after closing while maximized. */
    assert(wm_maximize(&m,1)==0 && wm_close(&m,1)==0 && m.count==1);
    assert(wm_create(&m,1,(struct wm_rect){10,10,300,200})==0);
    assert(wm_mode(&m,1)==WM_NORMAL && m.windows[m.count-1].id==1 && find(&m,1)->focused);
    assert(!find(&m,0)->focused && m.focused_id==1);
    assert(wm_bounds(&m,1,&r)==0 && r.x==10 && r.y==10 && r.w==300 && r.h==200);
    assert(!find(&m,1)->minimized_from_maximized);

    puts("HADEED_WM_STATE_TEST=PASS");
    return 0;
}
