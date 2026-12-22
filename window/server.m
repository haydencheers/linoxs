// SPDX-License-Identifier: GPL-2.0
/*
 * The Wayland side of linoxs-window: requests in, events out. The numbers
 * of requests and events are those of the protocols' XML files.
 */
#import "window.h"
#include <stdarg.h>
#include <objc/runtime.h>
#include <sys/mman.h>

NSMutableArray<Client *> *clients;
static NSMapTable<NSNumber *, Memory *> *memories;	/* as long as someone uses one */
static NSMutableDictionary<NSNumber *, void (^)(NSData *)> *pipes;

@implementation Obj @end
@implementation Client @end
@implementation Memory
- (void)dealloc
{
	if (metal)
		return;		/* mac.m: when the GPU has done with it */
	if (at)
		munmap(at, size);
	channel_send(W_CLOSE, mid, 0, NULL, 0);
}
@end
@implementation Buffer @end
@implementation Icon @end

/* The guest answers W_ICON questions in turn: for each, YES if it was asked
 * for an app id. Once a window has given its own icon, those answers are
 * left alone. */
static NSMutableArray<NSNumber *> *icon_asked;
static BOOL own_icon;

static void ask_icon(const char *name, BOOL app_id)
{
	if (!icon_asked)
		icon_asked = [NSMutableArray new];
	[icon_asked addObject:@(app_id)];
	channel_send(W_ICON, 0, 0, name, strlen(name));
}
@implementation Params @end
@implementation Positioner @end
@implementation Source @end
@implementation Region
- (BOOL)has:(NSPoint)p
{
	BOOL in = NO;

	for (NSUInteger i = 0; i < rects.count; i++)
		if (NSPointInRect(p, [rects[i] rectValue]))
			in = signs[i].boolValue;
	return in;
}
@end
@implementation State
- (instancetype)init { self = [super init]; frames = [NSMutableArray new]; return self; }
@end

double now(void) { return CACurrentMediaTime(); }

uint32_t next_serial(void)
{
	static uint32_t n;
	return ++n;
}

/* ---- events ---- */

static NSMapTable<NSNumber *, Client *> *by_id;

static void put32(NSMutableData *d, uint32_t v) { [d appendBytes:&v length:4]; }
static void put_bytes(NSMutableData *d, const void *p, uint32_t n)
{
	put32(d, n);
	[d appendBytes:p length:n];
	[d increaseLengthBy:-n & 3];
}

void event(Obj *o, int opcode, const char *fmt, ...)
{
	Client *c = o ? o->client : nil;
	va_list a;

	if (!c || c->dead || !o->oid)
		return;
	NSMutableData *d = c->out;
	size_t at = d.length;
	put32(d, o->oid);
	put32(d, 0);
	va_start(a, fmt);
	for (; *fmt; fmt++)
		switch (*fmt) {
		case 'u': put32(d, va_arg(a, uint32_t)); break;
		case 'i': put32(d, (uint32_t)va_arg(a, int)); break;
		case 'f': put32(d, (uint32_t)(int32_t)lrint(va_arg(a, double) * 256)); break;
		case 'o': { Obj *x = va_arg(a, Obj *); put32(d, x ? x->oid : 0); break; }
		case 's': {
			NSString *s = va_arg(a, NSString *);
			if (!s) {
				put32(d, 0);
				break;
			}
			const char *u = s.UTF8String;
			put_bytes(d, u, (uint32_t)strlen(u) + 1);
			break;
		}
		case 'a': { NSData *x = va_arg(a, NSData *); put_bytes(d, x.bytes, (uint32_t)x.length); break; }
		}
	va_end(a);
	((uint32_t *)((char *)d.mutableBytes + at))[1] = (uint32_t)(d.length - at) << 16 | (uint32_t)opcode;
}

void flush(void)
{
	for (Client *c in clients)
		if (c->out.length) {
			channel_send(W_DATA, c->cid, 0, c->out.bytes, c->out.length);
			c->out.length = 0;
		}
}

static void refuse(Client *c, uint32_t oid, uint32_t code, NSString *why)
{
	if (c->dead)
		return;
	fprintf(stderr, "linoxs: window protocol error: %s\n", why.UTF8String);
	Obj *d = c->objs[@1];
	Obj *x = [Obj new];
	x->oid = oid;
	event(d, 0, "ous", x, code, why);
	flush();
	c->dead = YES;
	channel_send(W_GONE, c->cid, 0, NULL, 0);
}

NSArray *objects(Client *c, int kind)
{
	NSMutableArray *a = [NSMutableArray new];

	if (c)
		for (Obj *o in c->objs.allValues)
			if (o->kind == kind)
				[a addObject:o];
	return a;
}

/* ---- objects ---- */

static void add(Client *c, Obj *o, uint32_t oid, int kind, int version)
{
	if (!oid || c->objs[@(oid)]) {
		refuse(c, 1, 0, [NSString stringWithFormat:@"object %u is in use", oid]);
		return;
	}
	o->oid = oid;
	o->kind = kind;
	o->version = version;
	o->client = c;
	c->objs[@(oid)] = o;
}

static void role_gone(Xdg *x)
{
	if (!x)
		return;
	if (x->surface)
		menus_gone(x->surface);
	[x->win gone];
	x->win = nil;
	x->role = nil;
	x->configured = NO;
	focus_check();
}

static void leave_parent(Surface *s)
{
	Surface *p = s->parent;

	if (p)
		[p->stack removeObjectIdenticalTo:s];
	s->parent = nil;
}

static void release_buffer(Buffer *b) { event(b, 0, ""); }

/* The program may draw into B again, once the screen has done with it */
static void unshow(Surface *s, Buffer *b)
{
	if (!b)
		return;
	[s->used waitUntilCompleted];	/* well under a frame */
	release_buffer(b);
}

static void gone(Obj *o)
{
	Client *c = o->client;

	if (!c || !o->oid)
		return;
	switch (o->kind) {
	case SURFACE: {
		Surface *s = (Surface *)o;
		menus_gone(s);
		role_gone(s->xdg);
		leave_parent(s);
		for (Surface *k in s->stack)
			if (k != s)
				k->parent = nil;
		[s->stack removeAllObjects];
		surface_gone(s);
		unshow(s, s->shown);
		s->shown = nil;
		break;
	}
	case SUBSURFACE: {
		Surface *s = o->link;
		if (s)
			leave_parent(s);
		break;
	}
	case XDG_SURFACE:
		role_gone((Xdg *)o);
		break;
	case TOPLEVEL:
	case POPUP:
		role_gone(o->link);
		break;
	case SOURCE:
		source_gone((Source *)o);
		break;
	case PS_SOURCE:
		primary_gone((Source *)o);
		break;
	case DC_SOURCE:		/* either */
		source_gone((Source *)o);
		primary_gone((Source *)o);
		break;
	}
	uint32_t oid = o->oid;
	o->oid = 0;
	[c->objs removeObjectForKey:@(oid)];
	if (oid < 0xff000000)
		event(c->objs[@1], 1, "u", oid);
}

/* ---- surfaces ---- */

@implementation Surface
- (instancetype)init
{
	self = [super init];
	pending = [State new];
	frames = [NSMutableArray new];
	stack = [NSMutableArray arrayWithObject:self];
	scale = 1;
	return self;
}
- (NSSize)size
{
	if (dest.width > 0)
		return dest;
	if (source.size.width > 0)
		return source.size;
	return NSMakeSize((double)bw / scale, (double)bh / scale);
}
- (Surface *)root { return parent ? parent.root : self; }
- (NSPoint)offset
{
	if (!parent)
		return NSZeroPoint;
	NSPoint p = parent.offset;
	return NSMakePoint(p.x + sub.x, p.y + sub.y);
}
- (Surface *)at:(NSPoint)p
{
	for (Surface *s in stack.reverseObjectEnumerator) {
		if (s != self) {
			Surface *f = [s at:NSMakePoint(p.x - s->sub.x, p.y - s->sub.y)];
			if (f)
				return f;
		} else if (tex && NSPointInRect(p, (NSRect){ NSZeroPoint, self.size }) && (!input || [input has:p])) {
			return self;
		}
	}
	return nil;
}
@end

void fire_frames(Surface *s)
{
	for (Surface *k in s->stack)
		if (k != s)
			fire_frames(k);
	for (Obj *f in s->frames) {
		event(f, 0, "u", (uint32_t)(now() * 1000));
		gone(f);
	}
	[s->frames removeAllObjects];
}

static NSRect join(NSRect a, NSRect b) { return NSIsEmptyRect(a) ? b : NSIsEmptyRect(b) ? a : NSUnionRect(a, b); }

static void merge(State *to, State *from)
{
	if (from->attached) {
		if (to->attached && to->buffer && to->buffer != from->buffer)
			release_buffer(to->buffer);
		to->attached = YES;
		to->buffer = from->buffer;
	}
	to->damage = join(to->damage, from->damage);
	to->bdamage = join(to->bdamage, from->bdamage);
	[to->frames addObjectsFromArray:from->frames];
	if (from->has_scale) { to->has_scale = YES; to->scale = from->scale; }
	if (from->has_input) { to->has_input = YES; to->input = from->input; }
	if (from->has_source) { to->has_source = YES; to->source = from->source; }
	if (from->has_dest) { to->has_dest = YES; to->dest = from->dest; }
}

static void apply(Surface *s, State *t)
{
	Buffer *old = s->shown;

	if (t->has_scale && t->scale != s->scale) {
		s->scale = t->scale;
		t->all = YES;
	}
	if (t->has_input)
		s->input = t->input;
	if (t->has_source)
		s->source = t->source;
	if (t->has_dest)
		s->dest = t->dest;
	if (t->attached && !t->buffer) {
		s->tex = nil;
		s->shown = nil;
		s->bw = s->bh = 0;
		unshow(s, old);
	} else if (t->attached) {
		NSRect d = t->damage, whole = NSMakeRect(0, 0, t->buffer->w, t->buffer->h);
		d = NSMakeRect(d.origin.x * s->scale, d.origin.y * s->scale, d.size.width * s->scale, d.size.height * s->scale);
		if (s->dest.width > 0 || s->source.size.width > 0)
			t->all = t->all || !NSIsEmptyRect(t->damage);
		if (upload(s, t->buffer, t->all ? whole : NSIntersectionRect(join(d, t->bdamage), whole)))
			release_buffer(t->buffer);	/* it has been copied */
		if (old != s->shown)
			unshow(s, old);
	}
	[s->frames addObjectsFromArray:t->frames];
	for (Surface *k in s->stack.copy) {
		if (k == s)
			continue;
		k->sub = k->next_sub;
		if (k->cached) {
			State *c = k->cached;
			k->cached = nil;
			apply(k, c);
		}
	}
}

static BOOL synced(Surface *s) { return s->parent && (s->sync || synced(s->parent)); }

static void commit(Surface *s)
{
	State *t = s->pending;

	s->pending = [State new];
	if (synced(s)) {
		if (!s->cached)
			s->cached = [State new];
		merge(s->cached, t);
		return;
	}
	if (s->cached) {
		merge(s->cached, t);
		t = s->cached;
		s->cached = nil;
	}
	apply(s, t);
	if (s->is_cursor || s->is_icon)
		cursor_surface(s);
	Surface *r = s.root;
	Xdg *x = r->xdg;
	if (x && x->role && !x->configured && !s->tex) {
		x->configured = YES;
		/* Its screen, and so its scale, before it draws: not a first
		 * picture of the wrong size */
		Obj *out = [objects(s->client, OUTPUT) firstObject];
		if (out)
			event(r, 0, "o", out);
		if (x->role->kind == TOPLEVEL) {
			/* Zero: its own choice. A nested compositor (wlroots's)
			 * takes no size before its first picture: once more then */
			[x configure:s->client->want];
			x->want = s->client->want;
			s->client->want = NSZeroSize;	/* only the first */
		}
		else {
			event(x->role, 0, "iiii", (int)x->place.origin.x, (int)x->place.origin.y,
			      (int)x->place.size.width, (int)x->place.size.height);
			event(x, 0, "u", x->serial = next_serial());
		}
	} else if (x && x->role) {
		if (r->tex && !x->win) {
			x->win = [[Win alloc] initWith:x];
			if (x->want.width > 0) {
				NSWindow *w = x->win->window;
				NSRect f = [w contentRectForFrameRect:w.frame];
				if (!NSEqualSizes(f.size, x->want)) {
					f.size = x->want;
					[w setFrame:[w frameRectForContentRect:f] display:NO];
				}
				x->want = NSZeroSize;
			}
		} else if (!r->tex && x->win) {
			[x->win gone];
			x->win = nil;
			x->configured = NO;
			focus_check();
		}
		[x->win committed];
	}
	need_tick();
}

@implementation Xdg
- (NSRect)geo
{
	NSRect all = { NSZeroPoint, surface.size };

	if (!has_geometry)
		return all;
	NSRect g = NSIntersectionRect(geometry, all);
	/* subsurfaces may reach further: believe it then */
	return NSIsEmptyRect(g) || surface->stack.count > 1 ? geometry : g;
}
- (void)configure:(NSSize)s
{
	NSMutableData *st = [NSMutableData new];
	NSWindow *w = win ? win->window : nil;

	if (w.styleMask & NSWindowStyleMaskFullScreen)
		put32(st, 2);
	else if (w && w.isZoomed && !test_mode)
		put32(st, 1);
	if (w.inLiveResize)
		put32(st, 3);
	if (test_mode || w.isKeyWindow || !w)
		put32(st, 4);
	event(role, 0, "iia", (int)s.width, (int)s.height, st);
	event(self, 0, "u", serial = next_serial());
}
- (void)close { event(role, 1, ""); }
@end

/* ---- popups ---- */

/* An anchor's or a gravity's side: -1 near, 0 middle, 1 far */
static int side_x(int a) { return a == 3 || a == 5 || a == 6 ? -1 : a == 4 || a == 7 || a == 8 ? 1 : 0; }
static int side_y(int a) { return a == 1 || a == 5 || a == 7 ? -1 : a == 2 || a == 6 || a == 8 ? 1 : 0; }

static double along(double at, double len, int anchor, int gravity, double off, double size)
{
	return at + len * (anchor + 1) / 2 + off - size * (1 - gravity) / 2;
}

/* One direction of the protocol's rules: flip, slide, then make smaller */
static void fit(double *pos, double *size, double at, double len, int anchor, int gravity, double off,
		BOOL flip, BOOL slide, BOOL shrink, double lo, double hi)
{
	double p = along(at, len, anchor, gravity, off, *size);

	if (flip && (p < lo || p + *size > hi)) {
		double q = along(at, len, -anchor, -gravity, -off, *size);
		if (q >= lo && q + *size <= hi)
			p = q;
	}
	if (slide) {
		if (p + *size > hi)
			p = hi - *size;
		if (p < lo)
			p = lo;
	}
	if (shrink) {
		if (p < lo) {
			*size -= lo - p;
			p = lo;
		}
		if (p + *size > hi)
			*size = hi - p;
		if (*size < 1)
			*size = 1;
	}
	*pos = p;
}

NSRect place_popup(Positioner *p, Xdg *parent)
{
	NSRect r = { NSZeroPoint, p->size };
	NSPoint o = parent->win ? parent->win.origin : NSZeroPoint;
	NSScreen *s = (parent->win ? parent->win->window.screen : nil) ?: NSScreen.mainScreen;
	NSRect v = s ? s.visibleFrame : NSMakeRect(0, 0, 1440, 900);
	double top = NSScreen.screens.firstObject.frame.size.height;
	double x0 = v.origin.x - o.x, y0 = top - NSMaxY(v) - o.y;

	fit(&r.origin.x, &r.size.width, p->anchor_rect.origin.x, p->anchor_rect.size.width, side_x(p->anchor),
	    side_x(p->gravity), p->offset.x, p->adjust & 4, p->adjust & 1, p->adjust & 16, x0, x0 + v.size.width);
	fit(&r.origin.y, &r.size.height, p->anchor_rect.origin.y, p->anchor_rect.size.height, side_y(p->anchor),
	    side_y(p->gravity), p->offset.y, p->adjust & 8, p->adjust & 2, p->adjust & 32, y0, y0 + v.size.height);
	return NSMakeRect(round(r.origin.x), round(r.origin.y), round(r.size.width), round(r.size.height));
}

/* ---- requests ---- */

static const struct { const char *name; int kind, version; } globals[] = {
	{ "wl_compositor", COMPOSITOR, 6 }, { "wl_subcompositor", SUBCOMPOSITOR, 1 }, { "wl_shm", SHM, 1 },
	{ "wl_output", OUTPUT, 4 }, { "wl_seat", SEAT, 8 }, { "wl_data_device_manager", DATA_MANAGER, 3 },
	{ "xdg_wm_base", WM_BASE, 5 }, { "zxdg_decoration_manager_v1", DECO_MANAGER, 1 },
	{ "org_kde_kwin_server_decoration_manager", KDE_MANAGER, 1 }, { "wp_viewporter", VIEWPORTER, 1 },
	{ "wp_cursor_shape_manager_v1", SHAPES, 1 }, { "xdg_activation_v1", ACTIVATION, 1 },
	{ "gtk_shell1", GTK_SHELL, 1 }, { "zwp_linux_dmabuf_v1", DMABUF, 4 },
	{ "zwp_primary_selection_device_manager_v1", PS_MANAGER, 1 },
	{ "zwlr_data_control_manager_v1", DC_MANAGER, 2 },	/* clipboard tools: wl-copy, a nested desktop's bridge */
	{ "xdg_toplevel_icon_manager_v1", ICON_MANAGER, 1 },	/* a window's own icon, for the Dock */
};
#define NGLOBALS (sizeof(globals) / sizeof(*globals))

/* The machine's GPU, W_GPU: its device number there. 0: it has none, and then
 * nothing says which device a program could make its buffers with */
static uint64_t gpu_node;

static int version_of(size_t i)
{
	return globals[i].kind == DMABUF && !gpu_node ? 3 : globals[i].version;
}

enum { AR24 = 0x34325241, XR24 = 0x34325258 };	/* DRM's names: BGRA, BGRX */

static void send_output(Obj *o)
{
	NSScreen *s = NSScreen.screens.firstObject;
	NSSize z = s ? s.frame.size : NSMakeSize(1440, 900);

	event(o, 0, "iiiiissi", 0, 0, (int)(z.width * 0.2), (int)(z.height * 0.2), 0, @"Apple", @"Mac", 0);
	event(o, 1, "uiii", 3, (int)(z.width * out_scale), (int)(z.height * out_scale),
	      (int)(s ? s.maximumFramesPerSecond : 60) * 1000);
	if (o->version >= 2)
		event(o, 3, "i", out_scale);
	if (o->version >= 4)
		event(o, 4, "s", @"Mac-1");
	if (o->version >= 2)
		event(o, 2, "");
}

void output_changed(void)
{
	for (Client *c in clients) {
		for (Obj *o in objects(c, OUTPUT))
			send_output(o);
		for (Obj *o in objects(c, SURFACE))
			if (o->version >= 6)
				event(o, 2, "i", out_scale);
	}
}

struct args {
	const uint8_t *p, *end;
	BOOL bad;
};
static uint32_t U(struct args *a)
{
	uint32_t v = 0;

	if (a->end - a->p < 4) {
		a->bad = YES;
		return 0;
	}
	memcpy(&v, a->p, 4);
	a->p += 4;
	return v;
}
static int I(struct args *a) { return (int)U(a); }
static double F(struct args *a) { return (int32_t)U(a) / 256.0; }
static NSString *S(struct args *a)
{
	uint32_t n = U(a);

	if (!n)
		return nil;
	if ((size_t)(a->end - a->p) < n || a->p[n - 1]) {
		a->bad = YES;
		return nil;
	}
	NSString *s = [[NSString alloc] initWithBytes:a->p length:n - 1 encoding:NSUTF8StringEncoding];
	a->p += MIN((size_t)(a->end - a->p), ((size_t)n + 3) & ~(size_t)3);
	return s ?: @"";
}

static id get(Client *c, struct args *a, int kind)
{
	uint32_t v = U(a);
	Obj *o = v ? c->objs[@(v)] : nil;

	if (v && (!o || o->kind != kind))
		a->bad = YES;
	return a->bad ? nil : o;
}

static id take_fd(Client *c)
{
	id x = c->fds.firstObject;

	if (x)
		[c->fds removeObjectAtIndex:0];
	return x;
}

static uint32_t receive_pipe(Client *to, void (^then)(NSData *))
{
	static uint32_t n = 1u << 31;

	pipes[@(++n)] = then;
	channel_send(W_NEW_PIPE, n, to->cid, NULL, 0);
	return n;
}

/* The whole of SRC's data of a kind; on the main thread, when it is there */
void read_source(Source *src, NSString *mime, void (^then)(NSData *))
{
	NSMutableData *all = [NSMutableData new];
	Client *c = src->client;

	if (!c)
		return;
	receive_pipe(c, ^(NSData *d) {
		if (d.length && all.length < (64 << 20))
			[all appendData:d];
		else if (!d.length)
			then(all);
	});
	event(src, source_send_op(src), "s", mime);
}

int source_send_op(Source *s)
{
	return s->kind == SOURCE ? 1 : 0;
}

/* An object that we make, as for an event's new_id */
Obj *server_object(Client *c, int kind, int version)
{
	Obj *o = [Obj new];

	add(c, o, 0xff000000 + c->next_server_id++, kind, version);
	return o;
}

Obj *offer_for(Obj *dev, Source *src, BOOL drag)
{
	Client *c = dev->client;
	Obj *o = [Obj new];

	add(c, o, 0xff000000 + c->next_server_id++, OFFER, dev->version);
	o->link = src;
	event(dev, 0, "o", o);
	if (src)
		for (NSString *m in src->mimes)
			event(o, 0, "s", m);
	if (src && drag && o->version >= 3)
		event(o, 1, "u", src->actions);
	return o;
}

/* What our windows can show and on which GPU it is best made. Rows one after
 * another (modifier 0) is all that we can read. */
static void send_feedback(Obj *o)
{
	static const struct { uint32_t format, pad; uint64_t modifier; } table[] = { { AR24, 0, 0 }, { XR24, 0, 0 } };
	static const uint16_t all[] = { 0, 1 };
	NSData *node = [NSData dataWithBytes:&gpu_node length:sizeof(gpu_node)];

	channel_send(W_FILE, 0, o->client->cid, table, sizeof(table));
	event(o, 1, "u", (uint32_t)sizeof(table));
	event(o, 2, "a", node);
	event(o, 4, "a", node);
	event(o, 5, "a", [NSData dataWithBytes:all length:sizeof(all)]);
	event(o, 6, "u", 0);
	event(o, 3, "");
	event(o, 0, "");
}

static void bind_global(Client *c, struct args *a)
{
	uint32_t name = U(a);
	NSString *iface = S(a);
	int version = I(a);
	uint32_t oid = U(a);

	if (a->bad || name >= NGLOBALS || ![iface isEqual:@(globals[name].name)] || version < 1 || version > version_of(name)) {
		a->bad = YES;
		return;
	}
	Obj *o = [Obj new];
	add(c, o, oid, globals[name].kind, version);
	if (o->kind == SHM) {
		event(o, 0, "u", 0);
		event(o, 0, "u", 1);
	} else if (o->kind == DMABUF && version < 4) {	/* later: send_feedback */
		event(o, 0, "u", AR24);
		event(o, 0, "u", XR24);
		if (version >= 3) {
			event(o, 1, "uuu", AR24, 0, 0);
			event(o, 1, "uuu", XR24, 0, 0);
		}
	} else if (o->kind == SEAT) {
		event(o, 0, "u", 3);
		if (version >= 2)
			event(o, 1, "s", @"mac");
	} else if (o->kind == OUTPUT) {
		send_output(o);
	} else if (o->kind == GTK_SHELL) {
		event(o, 0, "u", bus_there ? 2 : 0);	/* we show menu bars: it need not */
	} else if (o->kind == KDE_MANAGER) {
		event(o, 0, "u", 2);
	} else if (o->kind == ICON_MANAGER) {
		for (int z = 512; z >= 64; z /= 2)	/* the Dock's sizes, in pixels */
			event(o, 0, "i", z);
		event(o, 1, "");
	}
}

/* A wl_shm picture as a PNG: rows of premultiplied BGRA (or BGRX), which
 * is Core Graphics' "premultiplied first, 32-bit little-endian" */
static NSData *png_of(Buffer *b)
{
	Memory *m = b->mem;

	if (!m || !m->at || b->drawn || b->w <= 0 || b->h <= 0 || b->w > 1024 || b->h > 1024 || b->stride < b->w * 4 ||
	    b->offset + (size_t)b->stride * (size_t)b->h > m->size)
		return nil;
	CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef g = CGBitmapContextCreate(NULL, (size_t)b->w, (size_t)b->h, 8, (size_t)b->w * 4, rgb,
		(b->opaque ? kCGImageAlphaNoneSkipFirst : kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
	CGColorSpaceRelease(rgb);
	if (!g)
		return nil;
	uint8_t *to = CGBitmapContextGetData(g);
	for (int y = 0; y < b->h; y++)
		memcpy(to + (size_t)y * (size_t)b->w * 4, m->at + b->offset + (size_t)y * (size_t)b->stride, (size_t)b->w * 4);
	CGImageRef pic = CGBitmapContextCreateImage(g);
	CGContextRelease(g);
	if (!pic)
		return nil;
	NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithCGImage:pic];
	CGImageRelease(pic);
	return [r representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

static NSRect rect(struct args *a)
{
	double x = I(a), y = I(a), w = I(a), h = I(a);	/* in this order */
	return NSMakeRect(x, y, MAX(0, w), MAX(0, h));
}

/* A "dma-buf" here is the machine's memory like any other: linoxs-gpu has
 * drawn into it, and its program has waited for that (decision 0014). */
static void picture_of(Client *c, Params *p, Buffer *b, int w, int h, uint32_t format, uint32_t flags, BOOL now)
{
	BOOL ok = p->mem && !p->bad && !p->used && !flags && (format == AR24 || format == XR24) && w > 0 && h > 0 &&
		  w <= 16384 && h <= 16384 && p->stride >= (uint32_t)w * 4 &&
		  (size_t)p->offset + (size_t)p->stride * (size_t)h <= p->mem->size;

	p->used = YES;
	if (!ok) {
		if (now)
			refuse(c, p->oid, 7, @"a picture that cannot be shown");
		else
			event(p, 1, "");
		return;
	}
	b->mem = p->mem;
	b->offset = p->offset;
	b->stride = (int)p->stride;
	b->w = w;
	b->h = h;
	b->opaque = format == XR24;
	b->drawn = YES;
	if (!now) {
		add(c, b, 0xff000000 + c->next_server_id++, BUFFER, 1);
		event(p, 0, "o", b);
	}
}

static void request(Client *c, Obj *o, int op, struct args *a)
{
#define NEW(cls, k) ({ cls *n_ = [cls new]; uint32_t i_ = U(a); if (!a->bad) add(c, n_, i_, k, o->version); n_; })
#define ON(k, n) ((k) << 8 | (n))
	switch (ON(o->kind, op)) {
	case ON(DISPLAY, 0): {
		Obj *n = NEW(Obj, CALLBACK);
		event(n, 0, "u", next_serial());
		gone(n);
		return;
	}
	case ON(DISPLAY, 1): {
		Obj *n = NEW(Obj, REGISTRY);
		for (uint32_t i = 0; i < NGLOBALS; i++)
			event(n, 0, "usu", i, @(globals[i].name), version_of(i));
		return;
	}
	case ON(REGISTRY, 0): bind_global(c, a); return;

	case ON(COMPOSITOR, 0): {
		Surface *s = NEW(Surface, SURFACE);
		if (s->version >= 6)
			event(s, 2, "i", out_scale);
		return;
	}
	case ON(COMPOSITOR, 1): {
		Region *r = NEW(Region, REGION);
		r->rects = [NSMutableArray new];
		r->signs = [NSMutableArray new];
		return;
	}
	case ON(REGION, 1):
	case ON(REGION, 2): {
		Region *r = (Region *)o;
		[r->rects addObject:[NSValue valueWithRect:rect(a)]];
		[r->signs addObject:@(op == 1)];
		return;
	}

	case ON(SHM, 0): {
		Obj *p = NEW(Obj, POOL);
		Memory *m = take_fd(c);
		int size = I(a);
		if (![m isKindOfClass:Memory.class] || size <= 0) {
			refuse(c, o->oid, 2, @"no memory came with a pool");
			return;
		}
		p->link = m;
		objc_setAssociatedObject(p, "m", m, OBJC_ASSOCIATION_RETAIN);
		if (m->size < (size_t)size) {
			uint64_t z = (uint64_t)size;
			c->waits = m;
			channel_send(W_AGAIN, m->mid, 0, &z, 8);
		}
		return;
	}
	case ON(POOL, 0): {
		Buffer *b = NEW(Buffer, BUFFER);
		b->mem = o->link;
		int off = I(a);
		b->w = I(a);
		b->h = I(a);
		b->stride = I(a);
		uint32_t f = U(a);
		b->offset = (size_t)off;
		b->opaque = f == 1;
		if (f > 1)
			refuse(c, o->oid, 0, @"unknown picture format");
		else if (off < 0 || b->w < 1 || b->h < 1 || b->w > 16384 || b->h > 16384 || b->stride < b->w * 4 ||
			 (size_t)off + (size_t)b->stride * (size_t)b->h > b->mem->size)
			refuse(c, o->oid, 1, @"a picture outside its memory");
		return;
	}
	case ON(POOL, 2): {
		Memory *m = o->link;
		int size = I(a);
		if (size > 0 && m->size < (size_t)size) {
			uint64_t z = (uint64_t)size;
			c->waits = m;		/* nothing more from it until this is there */
			channel_send(W_AGAIN, m->mid, 0, &z, 8);
		}
		return;
	}

	case ON(DMABUF, 1): NEW(Params, PARAMS); return;
	case ON(DMABUF, 2): case ON(DMABUF, 3): {	/* for all, or one surface */
		Obj *n = NEW(Obj, FEEDBACK);
		if (!a->bad && o->version >= 4)
			send_feedback(n);
		return;
	}
	case ON(PARAMS, 1): {
		Params *p = (Params *)o;
		Memory *m = take_fd(c);
		uint32_t plane = U(a);
		p->offset = U(a);
		p->stride = U(a);
		uint32_t hi = U(a), lo = U(a);
		p->bad |= plane || p->mem || hi || lo || ![m isKindOfClass:Memory.class];
		if (!p->bad)
			p->mem = m;
		return;
	}
	case ON(PARAMS, 2): {
		int w = I(a), h = I(a);
		uint32_t f = U(a), flags = U(a);
		picture_of(c, (Params *)o, [Buffer new], w, h, f, flags, NO);
		return;
	}
	case ON(PARAMS, 3): {
		Buffer *b = NEW(Buffer, BUFFER);
		int w = I(a), h = I(a);
		uint32_t f = U(a), flags = U(a);
		picture_of(c, (Params *)o, b, w, h, f, flags, YES);
		return;
	}

	case ON(SURFACE, 1): {
		State *t = ((Surface *)o)->pending;
		t->buffer = get(c, a, BUFFER);
		t->attached = YES;
		return;
	}
	case ON(SURFACE, 2): { State *t = ((Surface *)o)->pending; t->damage = join(t->damage, rect(a)); return; }
	case ON(SURFACE, 9): { State *t = ((Surface *)o)->pending; t->bdamage = join(t->bdamage, rect(a)); return; }
	case ON(SURFACE, 3): {
		uint32_t i = U(a);
		Obj *f = [Obj new];
		if (a->bad)
			return;
		add(c, f, i, CALLBACK, 1);
		[((Surface *)o)->pending->frames addObject:f];
		return;
	}
	case ON(SURFACE, 4): case ON(SURFACE, 7): case ON(SURFACE, 10): return;
	case ON(SURFACE, 5): {
		State *t = ((Surface *)o)->pending;
		Region *r = get(c, a, REGION);
		t->has_input = YES;
		t->input = nil;
		if (r) {		/* as it is now */
			t->input = [Region new];
			t->input->rects = r->rects.mutableCopy;
			t->input->signs = r->signs.mutableCopy;
		}
		return;
	}
	case ON(SURFACE, 6): commit((Surface *)o); return;
	case ON(SURFACE, 8): {
		State *t = ((Surface *)o)->pending;
		t->has_scale = YES;
		t->scale = I(a);
		a->bad |= t->scale < 1;
		return;
	}

	case ON(SUBCOMPOSITOR, 1): {
		Obj *n = NEW(Obj, SUBSURFACE);
		Surface *s = get(c, a, SURFACE), *p = get(c, a, SURFACE);
		if (!s || !p || s->parent || s == p.root || s->xdg) {
			a->bad = YES;
			return;
		}
		n->link = s;
		s->parent = p;
		s->sync = YES;
		[p->stack addObject:s];
		return;
	}
	case ON(SUBSURFACE, 1): {
		Surface *s = o->link;
		double x = I(a), y = I(a);
		if (s)
			s->next_sub = NSMakePoint(x, y);
		return;
	}
	case ON(SUBSURFACE, 2):
	case ON(SUBSURFACE, 3): {
		Surface *s = o->link, *to = get(c, a, SURFACE), *p = s ? s->parent : nil;
		if (!p || !to || to == s || ![p->stack containsObject:to])
			return;
		[p->stack removeObjectIdenticalTo:s];
		[p->stack insertObject:s atIndex:[p->stack indexOfObjectIdenticalTo:to] + (op == 2)];
		return;
	}
	case ON(SUBSURFACE, 4): { Surface *s = o->link; if (s) s->sync = YES; return; }
	case ON(SUBSURFACE, 5): {
		Surface *s = o->link;
		if (!s)
			return;
		s->sync = NO;
		if (s->cached && !synced(s)) {
			State *t = s->cached;
			s->cached = nil;
			apply(s, t);
		}
		return;
	}

	case ON(VIEWPORTER, 1): {
		Obj *n = NEW(Obj, VIEWPORT);
		n->link = get(c, a, SURFACE);
		return;
	}
	case ON(VIEWPORT, 0): {
		Surface *s = o->link;
		if (s) {
			s->pending->has_source = s->pending->has_dest = YES;
			s->pending->source = NSZeroRect;
			s->pending->dest = NSZeroSize;
		}
		break;
	}
	case ON(VIEWPORT, 1): {
		Surface *s = o->link;
		double x = F(a), y = F(a), w = F(a), h = F(a);
		if (s) {
			s->pending->has_source = YES;
			s->pending->source = w > 0 ? NSMakeRect(x, y, w, h) : NSZeroRect;
		}
		return;
	}
	case ON(VIEWPORT, 2): {
		Surface *s = o->link;
		double w = I(a), h = I(a);
		if (s) {
			s->pending->has_dest = YES;
			s->pending->dest = w > 0 ? NSMakeSize(w, h) : NSZeroSize;
		}
		return;
	}

	case ON(SEAT, 0): client_focus(NEW(Obj, POINTER)); return;
	case ON(SEAT, 1): {
		Obj *k = NEW(Obj, KEYBOARD);
		send_keyboard(k);
		client_focus(k);
		return;
	}
	case ON(SEAT, 2): NEW(Obj, TOUCH); return;
	case ON(POINTER, 0): {
		U(a);
		Surface *s = get(c, a, SURFACE);
		double x = I(a), y = I(a);
		if (!s) {
			cursor_hidden();
			return;
		}
		s->is_cursor = YES;
		s->hot = NSMakePoint(x, y);
		cursor_surface(s);
		return;
	}
	case ON(SHAPES, 1): NEW(Obj, SHAPE_DEVICE); return;

	case ON(ICON_MANAGER, 1): NEW(Icon, TOPLEVEL_ICON); return;
	case ON(ICON_MANAGER, 2): {
		/* The Dock has one icon for us all: the last that a window asked for,
		 * unless the Mac app that started us has its own */
		Obj *t = get(c, a, TOPLEVEL);
		Icon *i = get(c, a, TOPLEVEL_ICON);
		if (a->bad || !t || !i || app_info())
			return;
		own_icon = YES;
		if (i->png)
			dock_icon(i->png);
		else if (i->name.length)
			ask_icon(i->name.UTF8String, NO);
		return;
	}
	case ON(TOPLEVEL_ICON, 1): { Icon *i = (Icon *)o; NSString *n = S(a); if (!a->bad) i->name = n; return; }
	case ON(TOPLEVEL_ICON, 2): {
		Icon *i = (Icon *)o;
		Buffer *b = get(c, a, BUFFER);
		int scale = I(a);
		if (a->bad || !b || b->w != b->h || scale < 1)
			return;
		if (b->w > i->size) {
			NSData *png = png_of(b);
			if (png) {
				i->png = png;
				i->size = b->w;
			}
		}
		return;
	}
	case ON(SHAPE_DEVICE, 1): U(a); cursor_shape(U(a)); return;

	case ON(DATA_MANAGER, 0): {
		Source *s = NEW(Source, SOURCE);
		s->mimes = [NSMutableArray new];
		return;
	}
	case ON(DATA_MANAGER, 1): NEW(Obj, DEVICE); return;

	/* zwp_primary_selection_v1: select, then the middle button */
	case ON(PS_MANAGER, 0): {
		Source *s = NEW(Source, PS_SOURCE);
		s->mimes = [NSMutableArray new];
		return;
	}
	case ON(PS_MANAGER, 1): NEW(Obj, PS_DEVICE); get(c, a, SEAT); return;
	case ON(PS_SOURCE, 0): { NSString *m = S(a); if (m) [((Source *)o)->mimes addObject:m]; return; }
	case ON(PS_DEVICE, 0): { Source *s = get(c, a, PS_SOURCE); U(a); if (!a->bad) set_primary(s); return; }
	case ON(PS_OFFER, 0): {
		NSString *m = S(a);
		NSNumber *pipe = take_fd(c);
		Source *s = o->link;
		if (![pipe isKindOfClass:NSNumber.class]) {
			a->bad = YES;
		} else if (s && s->client) {
			channel_send(W_PASS, pipe.unsignedIntValue, s->client->cid, NULL, 0);
			event(s, source_send_op(s), "s", m);
		} else {
			channel_send(W_CLOSE, pipe.unsignedIntValue, 0, NULL, 0);
		}
		return;
	}
	/* zwlr_data_control_v1: the clipboard without a window */
	case ON(DC_MANAGER, 0): {
		Source *s = NEW(Source, DC_SOURCE);
		s->mimes = [NSMutableArray new];
		return;
	}
	case ON(DC_MANAGER, 1): { Obj *d = NEW(Obj, DC_DEVICE); get(c, a, SEAT); if (!a->bad) dc_announce(d); return; }
	case ON(DC_SOURCE, 0): { NSString *m = S(a); if (m) [((Source *)o)->mimes addObject:m]; return; }
	case ON(DC_DEVICE, 0): { Source *s = get(c, a, DC_SOURCE); if (!a->bad) set_selection(s); return; }
	case ON(DC_DEVICE, 2): { Source *s = get(c, a, DC_SOURCE); if (!a->bad) set_primary(s); return; }
	case ON(DC_OFFER, 0): {
		NSString *m = S(a);
		NSNumber *pipe = take_fd(c);
		Source *s = o->link;
		if (![pipe isKindOfClass:NSNumber.class]) {
			a->bad = YES;
		} else if (objc_getAssociatedObject(o, "mac")) {
			mac_receive(m, pipe.unsignedIntValue);
		} else if (s && s->client) {
			channel_send(W_PASS, pipe.unsignedIntValue, s->client->cid, NULL, 0);
			event(s, source_send_op(s), "s", m);
		} else {
			channel_send(W_CLOSE, pipe.unsignedIntValue, 0, NULL, 0);
		}
		return;
	}
	case ON(SOURCE, 0): { NSString *m = S(a); if (m) [((Source *)o)->mimes addObject:m]; return; }
	case ON(SOURCE, 2): ((Source *)o)->actions = I(a); return;
	case ON(DEVICE, 0): {
		Source *s = get(c, a, SOURCE);
		get(c, a, SURFACE);
		Surface *icon = get(c, a, SURFACE);
		if (!a->bad)
			drag_start(c, s, icon);
		return;
	}
	case ON(DEVICE, 1): { Source *s = get(c, a, SOURCE); if (!a->bad) set_selection(s); return; }
	case ON(OFFER, 0): {
		U(a);
		NSString *m = S(a);
		Source *s = o->link;
		objc_setAssociatedObject(o, "ok", m, OBJC_ASSOCIATION_RETAIN);
		if (s)
			event(s, 0, "s", m);
		drag_negotiate(o);
		return;
	}
	case ON(OFFER, 1): {
		NSString *m = S(a);
		NSNumber *pipe = take_fd(c);
		Source *s = o->link;
		Incoming *in = objc_getAssociatedObject(o, "in");
		if (![pipe isKindOfClass:NSNumber.class]) {
			a->bad = YES;
		} else if (in) {
			[in send:m to:pipe.unsignedIntValue];
		} else if (objc_getAssociatedObject(o, "mac")) {
			mac_receive(m, pipe.unsignedIntValue);
		} else if (s && s->client) {
			channel_send(W_PASS, pipe.unsignedIntValue, s->client->cid, NULL, 0);
			event(s, source_send_op(s), "s", m);
		} else {
			channel_send(W_CLOSE, pipe.unsignedIntValue, 0, NULL, 0);
		}
		return;
	}
	case ON(OFFER, 3): drag_finish(o); return;
	case ON(OFFER, 4): {
		uint32_t all = U(a), best = U(a);
		objc_setAssociatedObject(o, "actions", @[ @(all), @(best) ], OBJC_ASSOCIATION_RETAIN);
		drag_negotiate(o);
		return;
	}

	case ON(WM_BASE, 1): NEW(Positioner, POSITIONER); return;
	case ON(WM_BASE, 2): {
		Xdg *x = NEW(Xdg, XDG_SURFACE);
		Surface *s = get(c, a, SURFACE);
		if (!s || s->xdg || s->parent) {
			a->bad = YES;
			return;
		}
		x->surface = s;
		s->xdg = x;
		return;
	}
	case ON(WM_BASE, 3): return;
	case ON(POSITIONER, 1): { double w = I(a), h = I(a); ((Positioner *)o)->size = NSMakeSize(w, h); return; }
	case ON(POSITIONER, 2): ((Positioner *)o)->anchor_rect = rect(a); return;
	case ON(POSITIONER, 3): ((Positioner *)o)->anchor = I(a); return;
	case ON(POSITIONER, 4): ((Positioner *)o)->gravity = I(a); return;
	case ON(POSITIONER, 5): ((Positioner *)o)->adjust = I(a); return;
	case ON(POSITIONER, 6): { double x = I(a), y = I(a); ((Positioner *)o)->offset = NSMakePoint(x, y); return; }
	case ON(POSITIONER, 7): case ON(POSITIONER, 8): case ON(POSITIONER, 9): return;

	case ON(XDG_SURFACE, 1): {
		Xdg *x = (Xdg *)o;
		x->role = NEW(Obj, TOPLEVEL);
		x->role->link = x;
		if (o->version >= 5) {
			uint32_t can[] = { 2, 3, 4 };
			event(x->role, 3, "a", [NSData dataWithBytes:can length:sizeof(can)]);
		}
		return;
	}
	case ON(XDG_SURFACE, 2): {
		Xdg *x = (Xdg *)o;
		Obj *r = NEW(Obj, POPUP);
		Xdg *p = get(c, a, XDG_SURFACE);
		Positioner *pos = get(c, a, POSITIONER);
		if (!p || !pos) {
			a->bad = YES;
			return;
		}
		x->role = r;
		r->link = x;
		x->parent = p;
		x->place = place_popup(pos, p);
		return;
	}
	case ON(XDG_SURFACE, 3): {
		Xdg *x = (Xdg *)o;
		x->geometry = rect(a);
		x->has_geometry = !NSIsEmptyRect(x->geometry);
		return;
	}
	case ON(XDG_SURFACE, 4): ((Xdg *)o)->acked = U(a); return;

	case ON(POPUP, 1): popup_grab(o->link); return;
	case ON(POPUP, 2): {
		Xdg *x = o->link;
		Positioner *pos = get(c, a, POSITIONER);
		uint32_t token = U(a);
		if (!x || !pos || !x->parent)
			return;
		x->place = place_popup(pos, x->parent);
		event(o, 2, "u", token);
		event(o, 0, "iiii", (int)x->place.origin.x, (int)x->place.origin.y, (int)x->place.size.width, (int)x->place.size.height);
		event(x, 0, "u", x->serial = next_serial());
		[x->win committed];
		return;
	}

	case ON(TOPLEVEL, 1): { Obj *p = get(c, a, TOPLEVEL); Xdg *x = o->link; if (x) x->parent = p ? p->link : nil; return; }
	case ON(TOPLEVEL, 2): { Xdg *x = o->link; NSString *t = S(a); if (x) { x->title = t; [x->win retitle]; } return; }
	case ON(TOPLEVEL, 3): {
		/* The Dock has one icon for us all: the first window's */
		static BOOL asked;
		const char *app = S(a).UTF8String;
		if (app && *app && !asked && !app_info()) {
			asked = YES;
			ask_icon(app, YES);
		}
		return;
	}
	case ON(TOPLEVEL, 4): case ON(TOPLEVEL, 6): return;
	case ON(TOPLEVEL, 5): toplevel_do(o->link, "move"); return;
	case ON(TOPLEVEL, 7): { double w = I(a), h = I(a); Xdg *x = o->link; if (x) x->max = NSMakeSize(w, h); return; }
	case ON(TOPLEVEL, 8): { double w = I(a), h = I(a); Xdg *x = o->link; if (x) x->min = NSMakeSize(w, h); return; }
	case ON(TOPLEVEL, 9): toplevel_do(o->link, "maximize"); return;
	case ON(TOPLEVEL, 10): toplevel_do(o->link, "unmaximize"); return;
	case ON(TOPLEVEL, 11): toplevel_do(o->link, "fullscreen"); return;
	case ON(TOPLEVEL, 12): toplevel_do(o->link, "unfullscreen"); return;
	case ON(TOPLEVEL, 13): toplevel_do(o->link, "minimize"); return;

	case ON(DECO_MANAGER, 1): {
		Obj *n = NEW(Obj, DECO);
		Obj *t = get(c, a, TOPLEVEL);
		Xdg *x = t ? t->link : nil;
		n->link = x;
		if (x)
			x->server_deco = YES;
		event(n, 0, "u", 2);
		return;
	}
	case ON(DECO, 1):
	case ON(DECO, 2): {
		Xdg *x = o->link;
		uint32_t m = op == 1 ? U(a) : 2;
		if (x)
			x->server_deco = m == 2;
		event(o, 0, "u", m);
		if (x && x->configured)
			event(x, 0, "u", x->serial = next_serial());
		if (x)
			[x->win committed];
		return;
	}
	case ON(KDE_MANAGER, 0): {
		Obj *n = NEW(Obj, KDE_DECO);
		Surface *s = get(c, a, SURFACE);
		n->link = s;
		if (s)
			objc_setAssociatedObject(s, "kde", @2, OBJC_ASSOCIATION_RETAIN);
		event(n, 0, "u", 2);
		return;
	}
	case ON(KDE_DECO, 1): {
		Surface *s = o->link;
		uint32_t m = U(a);
		if (s)
			objc_setAssociatedObject(s, "kde", @(m), OBJC_ASSOCIATION_RETAIN);
		event(o, 0, "u", m);
		if (s && s->xdg)
			[s->xdg->win committed];
		return;
	}

	case ON(GTK_SHELL, 0): {
		Obj *g = NEW(Obj, GTK_SURFACE);
		g->link = get(c, a, SURFACE);
		return;
	}
	case ON(GTK_SHELL, 1): S(a); return;		/* a startup id */
	case ON(GTK_SHELL, 2): U(a); NSBeep(); return;
	case ON(GTK_SURFACE, 1): case ON(GTK_SURFACE, 2): return;	/* modal, or not */
	case ON(GTK_SURFACE, 3): {
		Surface *s = o->link;
		U(a);
		if (s && s->xdg)
			toplevel_do(s->xdg, "activate");
		return;
	}
	case ON(GTK_SURFACE, 0): {
		NSString *s[6];
		for (int i = 0; i < 6; i++)
			s[i] = S(a);
		if (o->link)
			menus_gtk(o->link, s[4], s[2], s[3], s[5]);
		return;
	}
	case ON(ACTIVATION, 1): NEW(Obj, TOKEN); return;
	case ON(ACTIVATION, 2): {
		S(a);
		Surface *s = get(c, a, SURFACE);
		if (s && s->xdg)
			toplevel_do(s->xdg, "activate");
		return;
	}
	case ON(TOKEN, 0): case ON(TOKEN, 1): case ON(TOKEN, 2): return;
	case ON(TOKEN, 3): event(o, 0, "s", @"linoxs"); return;
	case ON(TOKEN, 4): break;

	/* The rest are destructors */
	case ON(SURFACE, 0): case ON(REGION, 0): case ON(SUBCOMPOSITOR, 0): case ON(SUBSURFACE, 0): case ON(BUFFER, 0):
	case ON(POOL, 1): case ON(VIEWPORTER, 0): case ON(SEAT, 3): case ON(POINTER, 1): case ON(KEYBOARD, 0):
	case ON(TOUCH, 0): case ON(OUTPUT, 0): case ON(SHAPES, 0): case ON(SHAPE_DEVICE, 0): case ON(SOURCE, 1):
	case ON(DEVICE, 2): case ON(OFFER, 2): case ON(WM_BASE, 0): case ON(POSITIONER, 0): case ON(XDG_SURFACE, 0):
	case ON(TOPLEVEL, 0): case ON(POPUP, 0): case ON(DECO_MANAGER, 0): case ON(DECO, 0): case ON(KDE_DECO, 0):
	case ON(ACTIVATION, 0): case ON(DMABUF, 0): case ON(PARAMS, 0): case ON(FEEDBACK, 0):
	case ON(PS_MANAGER, 2): case ON(PS_SOURCE, 1): case ON(PS_OFFER, 1): case ON(PS_DEVICE, 1):
	case ON(DC_MANAGER, 2): case ON(DC_SOURCE, 1): case ON(DC_OFFER, 1): case ON(DC_DEVICE, 1):
	case ON(ICON_MANAGER, 0): case ON(TOPLEVEL_ICON, 0):
		break;
	default:
		a->bad = YES;
		return;
	}
	gone(o);
}

static void run(Client *c)
{
	size_t at = 0;

	while (!c->dead && !c->waits && c->in.length - at >= 8) {
		const uint8_t *p = (const uint8_t *)c->in.bytes + at;
		uint32_t h[2];
		memcpy(h, p, 8);
		uint32_t len = h[1] >> 16, op = h[1] & 0xffff;
		if (len < 8 || (len & 3)) {
			refuse(c, 1, 1, @"a message without sense");
			break;
		}
		if (c->in.length - at < len)
			break;
		Obj *o = c->objs[@(h[0])];
		struct args a = { p + 8, p + len, NO };
		if (o)
			request(c, o, (int)op, &a);
		else if (h[0] < 0xff000000)	/* an offer may have crossed its end */
			a.bad = YES;
		if (a.bad)
			refuse(c, h[0], 1, [NSString stringWithFormat:@"request %u of object %u (kind %d) is wrong",
				op, h[0], o ? o->kind : 0]);
		at += len;
	}
	[c->in replaceBytesInRange:NSMakeRange(0, at) withBytes:NULL length:0];
}

static void client_gone(Client *c)
{
	c->dead = YES;
	for (int k = 0; k < 2; k++)		/* popups and other small things first */
		for (Obj *o in c->objs.allValues)
			if (k || o->kind == POPUP || o->kind == SUBSURFACE)
				gone(o);
	[c->objs removeAllObjects];
	[clients removeObjectIdenticalTo:c];
	focus_check();
	need_tick();
}

/* ---- from the relay ---- */

static void memory(uint32_t mid, uint32_t cid, const uint8_t *p, uint32_t len)
{
	size_t page = (size_t)getpagesize(), size;
	uint64_t z;
	const uint32_t *n = (const uint32_t *)(const void *)(p + 8);
	Memory *m = [memories objectForKey:@(mid)];

	memcpy(&z, p, 8);
	size = (size_t)z;
	if (!m) {
		m = [Memory new];
		m->mid = mid;
		[memories setObject:m forKey:@(mid)];
		Client *c = [by_id objectForKey:@(cid)];
		if (c)
			[c->fds addObject:m];
	}
	size_t pages = (size + page - 1) / page;
	if (size && pages == (len - 8) / 4) {
		uint8_t *at = mmap(NULL, pages * page, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
		BOOL ok = at != MAP_FAILED;
		for (size_t i = 0, k; ok && i < pages; i = k) {
			for (k = i + 1; k < pages && n[k] == n[k - 1] + 1; k++)
				;
			ok = mmap(at + i * page, (k - i) * page, PROT_READ, MAP_SHARED | MAP_FIXED, memory_fd,
				  (off_t)(n[i] * page)) != MAP_FAILED;
		}
		if (ok) {
			if (m->at)
				munmap(m->at, (m->size + page - 1) / page * page);
			m->at = at;
			m->size = size;
		} else {
			fprintf(stderr, "linoxs: cannot map a window's memory: %s\n", strerror(errno));
		}
	}
	for (Client *c in clients.copy)
		if (c->waits == m) {
			c->waits = nil;
			run(c);
		}
}

void frame_in(const struct win_frame *f, const uint8_t *p)
{
	if (!clients) {
		clients = [NSMutableArray new];
		pipes = [NSMutableDictionary new];
		memories = [NSMapTable strongToWeakObjectsMapTable];
		by_id = [NSMapTable strongToWeakObjectsMapTable];
	}
	Client *c = [by_id objectForKey:@(f->type == W_MEMORY || f->type == W_PIPE ? f->arg : f->id)];
	switch (f->type) {
	case W_CLIENT: {
		c = [Client new];
		c->cid = f->id;
		c->pid = f->arg;
		unsigned ww, wh;
		NSString *said = f->len ? [[NSString alloc] initWithBytes:p length:f->len encoding:NSUTF8StringEncoding] : nil;
		NSArray<NSString *> *lines = [said componentsSeparatedByString:@"\n"];
		if (lines.count && sscanf(lines[0].UTF8String, "%ux%u", &ww, &wh) == 2)
			c->want = NSMakeSize(ww, wh);
		if (lines.count > 1 && lines[1].length)
			c->title = lines[1];
		c->objs = [NSMutableDictionary new];
		c->in = [NSMutableData new];
		c->out = [NSMutableData new];
		c->fds = [NSMutableArray new];
		[clients addObject:c];
		[by_id setObject:c forKey:@(f->id)];
		add(c, [Obj new], 1, DISPLAY, 1);
		break;
	}
	case W_GPU:
		if (f->len == sizeof(gpu_node))
			memcpy(&gpu_node, p, sizeof(gpu_node));
		break;
	case W_DATA:
		if (c && !c->dead) {
			[c->in appendBytes:p length:f->len];
			run(c);
		}
		break;
	case W_GONE:
		if (c)
			client_gone(c);
		break;
	case W_MEMORY:
		if (f->len >= 8)
			memory(f->id, f->arg, p, f->len);
		break;
	case W_DROP:
		drop_reply(f->id, (const char *)p, f->len);
		break;
	case W_OPEN:
		open_link([[NSString alloc] initWithBytes:p length:f->len encoding:NSUTF8StringEncoding]);
		break;
	case W_SPLIT:
		if (!split_start((const char *)p, f->len))
			channel_send(W_SPLIT, f->id, 0, NULL, 0);	/* keep it there */
		break;
	case W_BUS:
		bus_in(p, f->len);
		break;
	case W_X11: {
		NSData *d = [NSData dataWithContentsOfFile:[linoxs_dir() stringByAppendingString:@"/../guest/x11.tar"]];
		for (NSUInteger at = 0, n; at < d.length; at += n) {
			n = MIN(d.length - at, (NSUInteger)1 << 20);
			channel_send(W_X11, 0, 0, (const char *)d.bytes + at, n);
		}
		channel_send(W_X11, 0, 0, NULL, 0);
		break;
	}
	case W_ICON: {
		BOOL for_app_id = icon_asked.count ? icon_asked.firstObject.boolValue : YES;
		if (icon_asked.count)
			[icon_asked removeObjectAtIndex:0];
		if (!app_info() && !(for_app_id && own_icon))	/* the Mac app's, or the window's own */
			dock_icon(f->len ? [NSData dataWithBytes:p length:f->len] : nil);
		break;
	}
	case W_PIPE:
		if (c)
			[c->fds addObject:@(f->id)];
		break;
	case W_READ: {
		void (^then)(NSData *) = pipes[@(f->id)];
		if (!f->len)
			[pipes removeObjectForKey:@(f->id)];
		if (then)
			then([NSData dataWithBytes:p length:f->len]);
		break;
	}
	}
	for (Client *d in clients.copy)
		if (d->dead)
			client_gone(d);
	flush();
}
