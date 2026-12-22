/* SPDX-License-Identifier: GPL-2.0 */
/*
 * linoxs-window: a Wayland compositor whose windows are the Mac's (decision
 * 0013). server.m speaks Wayland; mac.m has the windows, Metal and the input;
 * keymap.m gives Linux programs the Mac's keyboard layout.
 * All of it runs on the main thread.
 */
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include "../guest/init/windows.h"

@class Client, Surface, Xdg, Win, Source, Bar, LMenu;

enum kind { DISPLAY = 1, REGISTRY, CALLBACK, COMPOSITOR, SUBCOMPOSITOR, SHM, SEAT, OUTPUT, DATA_MANAGER,
	WM_BASE, DECO_MANAGER, KDE_MANAGER, VIEWPORTER, SHAPES, ACTIVATION, GTK_SHELL,
	POOL, BUFFER, SURFACE, REGION, SUBSURFACE, POINTER, KEYBOARD, TOUCH, SOURCE, OFFER, DEVICE,
	POSITIONER, XDG_SURFACE, TOPLEVEL, POPUP, DECO, KDE_DECO, VIEWPORT, SHAPE_DEVICE, TOKEN, GTK_SURFACE,
	DMABUF, PARAMS, PS_MANAGER, PS_SOURCE, PS_OFFER, PS_DEVICE,
	DC_MANAGER, DC_SOURCE, DC_OFFER, DC_DEVICE, ICON_MANAGER, TOPLEVEL_ICON };

@interface Obj : NSObject { @public
	uint32_t oid;
	int kind, version;
	__weak Client *client;
	__weak id link;		/* what it is about: a surface, an offer's source... */
}
@end

/* A program's connection */
@interface Client : NSObject { @public
	uint32_t cid, next_server_id, pid;
	NSMutableDictionary<NSNumber *, Obj *> *objs;
	NSMutableData *in, *out;
	NSMutableArray *fds;	/* Memory, or NSNumber: a pipe */
	id waits;		/* Memory that is to come first */
	BOOL dead;
	NSSize want;		/* its first window's size, if it asked (LINOXS_WINDOW_SIZE) */
	NSString *title;	/* the title of all its windows, if it asked (LINOXS_WINDOW_TITLE) */
}
@end

@interface Memory : NSObject { @public
	uint32_t mid;
	uint8_t *at;
	size_t size;
	id<MTLBuffer> metal;	/* the same memory, for the GPU; then it has AT */
}
@end

@interface Buffer : Obj { @public
	Memory *mem;
	size_t offset;
	int w, h, stride;
	BOOL opaque;
	BOOL drawn;		/* by the GPU: shown as it is, without a copy */
	id<MTLTexture> tex;
}
@end

/* xdg_toplevel_icon_v1: a name in the environment's themes, or pictures */
@interface Icon : Obj { @public
	NSString *name;
	NSData *png;		/* the largest picture it was given */
	int size;
}
@end

/* A picture that a GPU has drawn, as its program describes it */
@interface Params : Obj { @public
	Memory *mem;
	uint32_t offset, stride;
	BOOL bad, used;		/* not one that we can show */
}
@end

@interface Region : Obj { @public
	NSMutableArray *rects;	/* NSValue, with the sign of its effect in signs */
	NSMutableArray<NSNumber *> *signs;
}
- (BOOL)has:(NSPoint)p;
@end

/* What wl_surface.commit applies at once */
@interface State : NSObject { @public
	BOOL attached, has_scale, has_input, has_source, has_dest, all;
	Buffer *buffer;
	NSRect damage, bdamage;	/* in the surface's and the buffer's units */
	NSMutableArray<Obj *> *frames;
	int scale;
	Region *input;
	NSRect source;
	NSSize dest;
}
@end

@interface Surface : Obj { @public
	State *pending, *cached;
	id<MTLTexture> tex;
	Buffer *shown;			/* whose picture tex is, if it is no copy */
	id<MTLCommandBuffer> used;	/* the last drawing with tex */
	int bw, bh, scale;
	BOOL opaque;
	NSRect source;			/* empty: all of it */
	NSSize dest;
	Region *input;
	NSMutableArray<Obj *> *frames;
	NSMutableArray<Surface *> *stack;	/* itself and what is on and below it */
	__weak Surface *parent;
	NSPoint sub, next_sub;
	BOOL sync;
	__weak Xdg *xdg;
	Bar *bar;			/* its menus */
	BOOL is_cursor, is_icon;
	NSPoint hot;
}
- (NSSize)size;			/* in points */
- (Surface *)root;
- (NSPoint)offset;		/* in its root */
- (Surface *)at:(NSPoint)p;	/* the topmost with input there, or nil */
@end

@interface Positioner : Obj { @public
	NSSize size;
	NSRect anchor_rect;
	int anchor, gravity, adjust;
	NSPoint offset;
}
@end

/* xdg_surface with its role */
@interface Xdg : Obj { @public
	Surface *surface;
	NSRect geometry;
	BOOL has_geometry, configured;
	NSSize want;		/* LINOXS_WINDOW_SIZE, once it shows (window.h, Client) */
	uint32_t serial, acked, size_serial;
	Win *win;
	Obj *role;
	/* toplevel */
	NSString *title;
	__weak Xdg *parent;	/* and a popup's */
	NSSize min, max;
	BOOL server_deco;
	Obj *deco, *kde;
	/* popup */
	NSRect place;		/* in the parent's geometry */
	BOOL grab;
}
- (NSRect)geo;
- (void)configure:(NSSize)s;
- (void)close;
@end

@interface Source : Obj { @public
	NSMutableArray<NSString *> *mimes;
	int actions;
}
@end

/* One window of the Mac: a toplevel's or a popup's */
@interface Win : NSObject <NSWindowDelegate> { @public
	__weak Xdg *xdg;
	NSWindow *window;
	NSView *view;
	CAMetalLayer *layer;
	BOOL dirty, resizing_ourselves, centred;
	NSSize sent, want;	/* toplevel: the size it was told, and is to be told */
	double drawn;
}
- (instancetype)initWith:(Xdg *)x;
- (void)committed;
- (void)retitle;
- (void)gone;
- (BOOL)decorated;
- (void)draw;
- (id<MTLTexture>)paper:(MTLStorageMode)mode;
- (void)render:(id<MTLTexture>)to with:(id<MTLCommandBuffer>)cb;
- (NSPoint)origin;		/* of the geometry: on the screen, y down */
@end

/* server.m */
extern NSMutableArray<Client *> *clients;
extern double now(void);
extern uint32_t next_serial(void);
void frame_in(const struct win_frame *f, const uint8_t *p);
void event(Obj *o, int opcode, const char *fmt, ...);	/* u i f s o a, as in the protocol */
NSArray *objects(Client *c, int kind);
int source_send_op(Source *s);		/* its send event: wl_data_source's or the others' */
void dc_announce(Obj *device);		/* zwlr_data_control: the clipboard to a device, or to all (nil) */
void flush(void);
void fire_frames(Surface *s);
void output_changed(void);
NSRect place_popup(Positioner *p, Xdg *parent);
Obj *offer_for(Obj *device, Source *src, BOOL drag);
void source_gone(Source *s);

/* main.m's end of the channel */
void channel_send(uint32_t type, uint32_t id, uint32_t arg, const void *p, size_t len);
extern int memory_fd;

/* mac.m */
extern NSMutableArray<Win *> *wins;
extern int test_mode, out_scale;
void mac_start(void);
BOOL upload(Surface *s, Buffer *b, NSRect damage);	/* NO: shown without a copy */
void need_tick(void);
void read_source(Source *src, NSString *mime, void (^then)(NSData *));
void toplevel_do(Xdg *x, const char *what);
void popup_grab(Xdg *x);
/* bus.m, menus.m */
@interface Var : NSObject { @public
	NSString *sig;
	id val;
}
+ (Var *)of:(id)val as:(NSString *)sig;
@end
@interface Bar : NSObject { @public	/* a program's menu bar */
	NSString *bus, *path;
	uint32_t number, pid;
	__weak Surface *surface;
	NSArray<NSMenuItem *> *tops;
	NSMutableDictionary<id, LMenu *> *menus;
}
@end
extern BOOL bus_there;
void bus_in(const uint8_t *p, size_t n);
void bus_call(NSString *to, NSString *path, NSString *iface, NSString *member, NSString *sig, NSArray *args, void (^then)(NSArray *));
void bus_signal(NSString *path, NSString *iface, NSString *member, NSString *sig, NSArray *args);
/* notify.m: links and notifications */
void open_link(NSString *s);
void notify_bus(void);
NSArray *notify_message(NSString *path, NSString *iface, NSString *member, NSArray *a, NSString **sig);
NSString *notify_test(NSArray<NSString *> *w);

void menus_start(NSMenu *bar);
void menus_bus(void);
BOOL menus_message(BOOL signal, NSString *from, NSString *path, NSString *iface, NSString *member, NSArray *a);
void menus_gtk(Surface *s, NSString *app, NSString *menubar, NSString *win, NSString *bus);
void menus_window(Surface *s);
void menus_gone(Surface *s);
void menus_focus(Surface *s);
BOOL menus_key(NSEvent *e);
NSString *menus_test(NSString *path);
int key_for(unichar c);			/* the Mac's code, or -1 */
void press(int mac, NSEventModifierFlags f);

extern int had_window;		/* one has been shown */
/* app.m: each program's Mac app. app_info: of the one that we are, or nil */
NSDictionary *app_info(void);
NSString *linoxs_dir(void);
void app_become(const char *p, size_t len, NSData *icon, char **argv);
void app_launch(int fd[3], BOOL opening);
extern char **window_argv;		/* as linoxs gui gave them, for split_start */
BOOL split_start(const char *p, size_t len);	/* W_SPLIT: another program, its own linoxs gui */
/* linoxs apps: make all of LIST, (W_APP's payload, icon) each */
int apps_make(NSArray<NSArray<NSData *> *> *list, NSString *env, NSString *linoxs);
NSString *app_failed(void);
NSMenu *dock_menu(void);
void dock_icon(NSData *file);	/* nil: the program has none */
void surface_gone(Surface *s);
void focus_check(void);
void cursor_surface(Surface *s);
void cursor_shape(uint32_t shape);
void cursor_hidden(void);
void drag_start(Client *c, Source *s, Surface *icon);
void drag_negotiate(Obj *offer);
void drag_finish(Obj *offer);
void set_selection(Source *s);
void send_selection(Client *c);
Obj *server_object(Client *c, int kind, int version);
void set_primary(Source *s);	/* Linux's second clipboard, between its windows only */
void primary_gone(Source *s);
void mac_receive(NSString *mime, uint32_t pipe);
void send_keyboard(Obj *k);
void client_focus(Obj *o);	/* a new pointer or keyboard of a client in focus */
BOOL test_command(NSString *line);
extern NSPasteboard *board;

/* drop.m: files between the Mac and the machine */
NSString *app_env(void);		/* app.m: the environment's directory */
NSString *app_linoxs(void);
extern BOOL program_waits;		/* started to open files: its program waits for them */
extern NSPasteboardType const linoxs_drag_type;
NSString *linux_path_for(NSString *mac);	/* in a shared folder; else nil */
NSString *mac_path_for(NSString *linux);
BOOL copy_out(NSString *linux, NSString *at);
void bring_in(NSArray<NSURL *> *files, void (^done)(NSArray<NSString *> *paths));
void drop_reply(uint32_t ident, const char *p, size_t len);
void open_files(NSArray<NSURL *> *urls);
NSArray<NSString *> *uri_files(NSData *list);
NSArray<NSString *> *drag_types(NSArray<NSString *> *mimes);
NSArray<id<NSPasteboardWriting>> *drag_writers(NSDictionary<NSString *, NSData *> *got, uint32_t actions);
/* A drag from elsewhere, from the Mac or another Linux program */
@interface Incoming : NSObject { @public
	NSPasteboard *pb;
	NSDictionary *linoxs;		/* from a Linux program: what it gave */
	BOOL same, taken, files_pending;	/* same: of this environment */
	NSArray<NSString *> *mimes;
	uint32_t actions;
	NSMutableDictionary<NSString *, NSData *> *data;
	NSMutableArray *waiting;
	NSInteger seq;
}
+ (Incoming *)from:(NSPasteboard *)pb mask:(NSDragOperation)mask;
- (void)take;
- (void)send:(NSString *)mime to:(uint32_t)pipe;
@end

/* keymap.m */
NSData *keymap(void);
int linux_key(int mac);
int is_text_key(int mac);	/* does Option make characters of it? */

/* gpu.m: if this frame is for linoxs-gpu, pass it on and return YES */
BOOL gpu_frame(const struct win_frame *f, const uint8_t *p);
