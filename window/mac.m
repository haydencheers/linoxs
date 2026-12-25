// SPDX-License-Identifier: GPL-2.0
/*
 * The Mac's side of linoxs-window: a window for each of Linux's, drawn by
 * Metal; mouse, keyboard, clipboard, and drags between Linux windows.
 */
#import "window.h"
#import <Carbon/Carbon.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <objc/runtime.h>
#include <sys/mman.h>

NSMutableArray<Win *> *wins;
int test_mode, had_window, out_scale = 1;
NSPasteboard *board;

static id<MTLDevice> gpu;
static id<MTLCommandQueue> queue;
static id<MTLRenderPipelineState> pipeline;
static CADisplayLink *link_;
static struct { long uploads, draws; double bytes, seconds; } stats;

/* ---- pictures ---- */

/* A texture on the program's own memory, or nil if the GPU cannot read that */
static id<MTLTexture> texture_on(Buffer *b)
{
	Memory *m = b->mem;
	NSUInteger align = [gpu minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatBGRA8Unorm];

	if (b->tex || b->offset % align || (NSUInteger)b->stride % align)
		return b->tex;
	if (!m->metal) {
		uint32_t mid = m->mid;
		/* Metal takes only memory that can be written */
		if (mprotect(m->at, m->size, PROT_READ | PROT_WRITE))
			return nil;
		m->metal = [gpu newBufferWithBytesNoCopy:m->at length:m->size options:MTLResourceStorageModeShared
			deallocator:^(void *p, NSUInteger n) {
				munmap(p, n);
				dispatch_async(dispatch_get_main_queue(), ^{ channel_send(W_CLOSE, mid, 0, NULL, 0); });
			}];
		if (!m->metal)
			return nil;
	}
	MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
		width:(NSUInteger)b->w height:(NSUInteger)b->h mipmapped:NO];
	t.storageMode = MTLStorageModeShared;
	t.usage = MTLTextureUsageShaderRead;
	b->tex = [m->metal newTextureWithDescriptor:t offset:b->offset bytesPerRow:(NSUInteger)b->stride];
	return b->tex;
}

BOOL upload(Surface *s, Buffer *b, NSRect d)
{
	id<MTLTexture> direct = b->drawn ? texture_on(b) : nil;

	if (direct) {
		s->tex = direct;
		s->shown = b;
		s->bw = b->w;
		s->bh = b->h;
		s->opaque = b->opaque;
		stats.uploads++;
		return NO;
	}
	if (!s->tex || s->shown || s->bw != b->w || s->bh != b->h) {
		MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
			width:(NSUInteger)b->w height:(NSUInteger)b->h mipmapped:NO];
		t.storageMode = MTLStorageModeShared;
		t.usage = MTLTextureUsageShaderRead;
		s->tex = [gpu newTextureWithDescriptor:t];
		s->bw = b->w;
		s->bh = b->h;
		d = NSMakeRect(0, 0, b->w, b->h);
		if (!s->shown)
			s->used = nil;	/* else unshow() waits for it */
		s->shown = nil;
	}
	s->opaque = b->opaque;
	d = NSIntersectionRect(NSIntegralRect(d), NSMakeRect(0, 0, b->w, b->h));
	if (NSIsEmptyRect(d))
		return YES;
	[s->used waitUntilCompleted];	/* well under a frame */
	s->used = nil;
	double t = now();
	size_t x = (size_t)d.origin.x, y = (size_t)d.origin.y, stride = (size_t)b->stride;
	[s->tex replaceRegion:MTLRegionMake2D(x, y, (NSUInteger)d.size.width, (NSUInteger)d.size.height) mipmapLevel:0
		withBytes:b->mem->at + b->offset + y * stride + x * 4 bytesPerRow:stride];
	stats.seconds += now() - t;
	stats.bytes += d.size.width * d.size.height * 4;
	stats.uploads++;
	return YES;
}

static NSString *const shader = @"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct piece { float4 to, from; float opaque; };\n"
	"struct v { float4 at [[position]]; float2 uv; };\n"
	"vertex v corner(uint i [[vertex_id]], constant piece &q [[buffer(0)]]) {\n"
	"	float2 c = float2(i & 1, i >> 1);\n"
	"	return { float4(q.to.xy + c * q.to.zw, 0, 1), q.from.xy + c * q.from.zw };\n"
	"}\n"
	"fragment float4 pixel(v p [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],\n"
	"		constant piece &q [[buffer(0)]]) {\n"
	"	float4 c = t.sample(s, p.uv);\n"
	"	return float4(c.rgb, max(c.a, q.opaque));\n"
	"}\n";

struct quad { float to[4], from[4], opaque, pad[3]; };

static id<MTLSamplerState> sampler(BOOL exact)
{
	static id<MTLSamplerState> s[2];

	if (!s[exact]) {
		MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
		d.minFilter = d.magFilter = exact ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
		s[exact] = [gpu newSamplerStateWithDescriptor:d];
	}
	return s[exact];
}

static void draw_tree(Surface *s, NSPoint at, NSSize view, double px, id<MTLRenderCommandEncoder> e, id<MTLCommandBuffer> cb)
{
	for (Surface *k in s->stack) {
		if (k != s) {
			draw_tree(k, NSMakePoint(at.x + k->sub.x, at.y + k->sub.y), view, px, e, cb);
			continue;
		}
		if (!s->tex)
			continue;
		NSSize z = s.size;
		struct quad q = { .opaque = s->opaque };
		q.to[0] = (float)(at.x / view.width * 2 - 1);
		q.to[1] = (float)(1 - at.y / view.height * 2);
		q.to[2] = (float)(z.width / view.width * 2);
		q.to[3] = (float)(-z.height / view.height * 2);
		q.from[2] = q.from[3] = 1;
		if (s->source.size.width > 0) {
			q.from[0] = (float)(s->source.origin.x * s->scale / s->bw);
			q.from[1] = (float)(s->source.origin.y * s->scale / s->bh);
			q.from[2] = (float)(s->source.size.width * s->scale / s->bw);
			q.from[3] = (float)(s->source.size.height * s->scale / s->bh);
		}
		BOOL exact = fabs(z.width * px - s->bw) < 0.01 && fabs(z.height * px - s->bh) < 0.01;
		[e setVertexBytes:&q length:sizeof(q) atIndex:0];
		[e setFragmentBytes:&q length:sizeof(q) atIndex:0];
		[e setFragmentTexture:s->tex atIndex:0];
		[e setFragmentSamplerState:sampler(exact) atIndex:0];
		[e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
		s->used = cb;
	}
}

static NSImage *picture(Surface *s)
{
	if (!s->tex)
		return nil;
	size_t w = (size_t)s->bw, h = (size_t)s->bh;
	NSMutableData *d = [NSMutableData dataWithLength:w * h * 4];
	[s->tex getBytes:d.mutableBytes bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
	CGDataProviderRef p = CGDataProviderCreateWithCFData((__bridge CFDataRef)d);
	CGColorSpaceRef c = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGImageRef i = CGImageCreate(w, h, 8, 32, w * 4, c, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little,
				     p, NULL, NO, kCGRenderingIntentDefault);
	NSImage *n = [[NSImage alloc] initWithCGImage:i size:s.size];
	CGImageRelease(i);
	CGColorSpaceRelease(c);
	CGDataProviderRelease(p);
	return n;
}

/* ---- the seat: one mouse, one keyboard ---- */

static __weak Surface *pointer, *focus;	/* which surface has them */
static int buttons;
static __weak Source *chosen;		/* the clipboard, if a Linux program has it */
static NSInteger chosen_at;
static NSEvent *last_mouse;
static uint32_t mods_down, mods_locked;
static BOOL held[256];
static NSCursor *cursor;

static struct {
	BOOL on;
	__weak Source *source;
	__weak Client *from;
	__weak Surface *over, *icon;
	__weak Obj *offer, *device;
	uint32_t action;
	NSWindow *picture;
	BOOL mac, here;		/* the Mac's drag now; dropped on a window of ours */
	NSDictionary *got;	/* what the source gave, for the Mac's */
	Incoming *in;		/* a drag from elsewhere */
} drag;

/* The Mac's y goes up from the first screen's bottom */
static double flip(double y) { return NSScreen.screens.firstObject.frame.size.height - y; }

static uint32_t ms(void) { return (uint32_t)(now() * 1000); }

static void pointer_to(Surface *s, NSPoint p)
{
	Surface *old = pointer;

	if (old == s)
		return;
	if (old)
		for (Obj *o in objects(old->client, POINTER)) {
			event(o, 1, "uo", next_serial(), old);
			if (o->version >= 5)
				event(o, 5, "");
		}
	pointer = s;
	if (s)
		for (Obj *o in objects(s->client, POINTER)) {
			event(o, 0, "uoff", next_serial(), s, p.x, p.y);
			if (o->version >= 5)
				event(o, 5, "");
		}
}

static void send_mods(Obj *k)
{
	event(k, 4, "uuuuu", next_serial(), mods_down, 0, mods_locked, 0);
}

static void focus_to(Surface *s)
{
	Surface *old = focus;

	if (old == s)
		return;
	if (old)
		for (Obj *k in objects(old->client, KEYBOARD))
			event(k, 2, "uo", next_serial(), old);
	memset(held, 0, sizeof(held));
	focus = s;
	if (!s)
		return;
	for (Obj *k in objects(s->client, KEYBOARD)) {
		event(k, 1, "uoa", next_serial(), s, [NSData data]);
		send_mods(k);
	}
	send_selection(s->client);
}

/* The keyboard belongs to the window in front, or a menu that it opened */
void focus_check(void)
{
	Win *front = nil;

	for (Win *w in wins) {
		Xdg *x = w->xdg;
		if (x && x->role->kind == TOPLEVEL && (test_mode || w->window.isKeyWindow))
			front = w;
	}
	if (!front) {
		focus_to(nil);
		return;
	}
	for (Win *w in wins) {
		Xdg *x = w->xdg, *p = x;
		if (!x || !x->grab)
			continue;
		while (p && p->role->kind == POPUP)
			p = p->parent;
		if (p == front->xdg)
			front = w;
	}
	focus_to(front->xdg->surface);
	Xdg *t = front->xdg;
	while (t && t->role->kind == POPUP)
		t = t->parent;
	if (t)
		menus_focus(t->surface);
}

void send_keyboard(Obj *k)
{
	NSData *m = keymap();

	channel_send(W_FILE, 0, k->client->cid, m.bytes, m.length);
	event(k, 0, "uu", 1, (uint32_t)m.length);
	if (k->version >= 4) {
		double every = NSEvent.keyRepeatInterval, wait = NSEvent.keyRepeatDelay;
		event(k, 5, "ii", every > 0 ? MAX(1, (int)lrint(1 / every)) : 0, (int)(wait * 1000));
	}
}

void client_focus(Obj *o)
{
	Surface *s = focus;

	if (o->kind == KEYBOARD && s && s->client == o->client) {
		event(o, 1, "uoa", next_serial(), s, [NSData data]);
		send_mods(o);
	}
	/* a pointer gets its enter with the next movement */
	s = pointer;
	if (o->kind == POINTER && s && s->client == o->client)
		pointer_to(nil, NSZeroPoint);
}

void popup_grab(Xdg *x)
{
	if (!x)
		return;
	x->grab = YES;
	focus_check();
}

static void key_event(int key, BOOL down)
{
	Surface *s = focus;

	if (!key || held[key] == down || !s)
		return;
	held[key] = down;
	for (Obj *k in objects(s->client, KEYBOARD))
		event(k, 3, "uuuu", next_serial(), ms(), key, (uint32_t)down);
}

static void set_mods(uint32_t down, uint32_t locked)
{
	if (down == mods_down && locked == mods_locked)
		return;
	mods_down = down;
	mods_locked = locked;
	Surface *s = focus;
	if (s)
		for (Obj *k in objects(s->client, KEYBOARD))
			send_mods(k);
}

/* Cmd is Control for Linux, so that the shortcuts are the Mac's. Option is
 * Alt, but for keys that make characters with it. */
static void modifiers(NSEventModifierFlags f, BOOL text)
{
	BOOL shift = !!(f & NSEventModifierFlagShift), alt = !!(f & NSEventModifierFlagOption);
	BOOL ctrl = f & (NSEventModifierFlagControl | NSEventModifierFlagCommand);

	key_event(42, shift);
	key_event(29, ctrl);
	key_event(56, alt);
	set_mods((shift ? 1 : 0) | (ctrl ? 4 : 0) | (alt ? text && !ctrl ? 0x80 : 8 : 0),
		 f & NSEventModifierFlagCapsLock ? 2 : 0);
}

static BOOL terminal;

static void key(int mac, BOOL down, NSEventModifierFlags f)
{
	/* Control-C means something else in a terminal, which has Copy and
	 * Paste on Control-Shift-C and -V */
	if (down && terminal && (f & NSEventModifierFlagCommand) && !(f & (NSEventModifierFlagControl | NSEventModifierFlagShift)) &&
	    (mac == key_for('c') || mac == key_for('v')))
		modifiers(f | NSEventModifierFlagShift, NO);
	else if (down)
		modifiers(f, is_text_key(mac));
	key_event(linux_key(mac), down);
	if (!down || is_text_key(mac))
		modifiers(f, NO);
}

/* As if typed */
void press(int mac, NSEventModifierFlags f)
{
	if (mac < 0)
		return;
	key(mac, YES, f);
	key(mac, NO, f);
	modifiers(NSEvent.modifierFlags, NO);
	flush();
}

static void drag_motion(Win *w, NSPoint p);
static void drag_drop(void);

/* P: in the window's view, from its top left */
static NSPoint in_root(Win *w, NSPoint p)
{
	Xdg *x = w->xdg;
	NSPoint g = x && x->role->kind == TOPLEVEL ? x.geo.origin : NSZeroPoint;

	return NSMakePoint(p.x + g.x, p.y + g.y);
}

static void motion(Win *w, NSPoint p)
{
	Surface *root = w && w->xdg ? w->xdg->surface : nil, *s = pointer;

	if (drag.on && w) {
		drag_motion(w, p);
		return;
	}
	if (!root)
		return;
	p = in_root(w, p);
	if (!buttons || !s)
		s = [root at:p];
	if (!s) {
		pointer_to(nil, p);
		[NSCursor.arrowCursor set];
		return;
	}
	NSPoint o = s.offset;
	p = NSMakePoint(p.x - o.x, p.y - o.y);
	if (pointer != s) {
		pointer_to(s, p);
		return;
	}
	for (Obj *m in objects(s->client, POINTER)) {
		event(m, 2, "uff", ms(), p.x, p.y);
		if (m->version >= 5)
			event(m, 5, "");
	}
}

/* A click anywhere but in the program that has a menu open closes it */
static void dismiss(Client *but)
{
	for (Win *w in wins.reverseObjectEnumerator.allObjects) {
		Xdg *x = w->xdg;
		if (x && x->grab && x->client != but)
			event(x->role, 1, "");
	}
}

static void button(int code, BOOL down)
{
	Surface *s = pointer;

	if (down)
		dismiss(s ? s->client : nil);
	buttons = down ? buttons + 1 : MAX(0, buttons - 1);
	if (drag.on) {
		if (!buttons)
			drag_drop();
		return;
	}
	if (s)
		for (Obj *m in objects(s->client, POINTER)) {
			event(m, 3, "uuuu", next_serial(), ms(), code, (uint32_t)down);
			if (m->version >= 5)
				event(m, 5, "");
		}
}

static void scroll(double dx, double dy, BOOL precise)
{
	Surface *s = pointer;
	double d[2] = { dy, dx };

	if (!s || (!dx && !dy))
		return;
	for (Obj *m in objects(s->client, POINTER)) {
		/* not "finger": then GTK would add a glide to macOS's own */
		if (m->version >= 5)
			event(m, 6, "u", precise ? 2 : 0);
		for (uint32_t a = 0; a < 2; a++) {
			if (!d[a])
				continue;
			if (!precise && m->version >= 8)
				event(m, 9, "ui", a, (int)lrint(d[a] * 120));
			else if (!precise && m->version >= 5)
				event(m, 8, "ui", a, d[a] > 0 ? MAX(1, (int)d[a]) : MIN(-1, (int)d[a]));
			event(m, 4, "uuf", ms(), a, precise ? d[a] : d[a] * 15);
		}
		if (m->version >= 5)
			event(m, 5, "");
	}
}

void surface_gone(Surface *s)
{
	if (pointer == s)
		pointer = nil;
	if (focus == s)
		focus = nil;
	if (drag.over == s)
		drag.over = nil;
}

/* ---- the pointer's picture ---- */

static void show_cursor(NSCursor *c)
{
	cursor = c;
	if (!test_mode && pointer)
		[c set];
}

void cursor_hidden(void)
{
	show_cursor([[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(1, 1)] hotSpot:NSZeroPoint]);
}

void cursor_surface(Surface *s)
{
	NSImage *i = picture(s);

	if (s->is_icon) {
		if (i && drag.picture) {
			((NSImageView *)drag.picture.contentView).image = i;
			[drag.picture setContentSize:i.size];
		}
		return;
	}
	if (i)
		show_cursor([[NSCursor alloc] initWithImage:i hotSpot:s->hot]);
}

void cursor_shape(uint32_t n)
{
	NSCursor *c = NSCursor.arrowCursor;

	switch (n) {
	case 2: c = NSCursor.contextualMenuCursor; break;
	case 4: c = NSCursor.pointingHandCursor; break;
	case 7: case 8: c = NSCursor.crosshairCursor; break;
	case 9: c = NSCursor.IBeamCursor; break;
	case 10: c = NSCursor.IBeamCursorForVerticalLayout; break;
	case 11: c = NSCursor.dragLinkCursor; break;
	case 12: c = NSCursor.dragCopyCursor; break;
	case 14: case 15: c = NSCursor.operationNotAllowedCursor; break;
	case 16: c = NSCursor.openHandCursor; break;
	case 13: case 17: case 32: c = NSCursor.closedHandCursor; break;
	case 18: case 25: case 26: case 30: c = NSCursor.columnResizeCursor; break;
	case 19: case 22: case 27: case 31: c = NSCursor.rowResizeCursor; break;
	case 20: case 24: case 28:
		c = [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionTopRight
					       inDirections:NSCursorFrameResizeDirectionsAll]; break;
	case 21: case 23: case 29:
		c = [NSCursor frameResizeCursorFromPosition:NSCursorFrameResizePositionTopLeft
					       inDirections:NSCursorFrameResizeDirectionsAll]; break;
	case 33: c = NSCursor.zoomInCursor; break;
	case 34: c = NSCursor.zoomOutCursor; break;
	}
	show_cursor(c);
}

/* ---- the clipboard ---- */

static NSString *text_kind(NSArray<NSString *> *mimes)
{
	for (NSString *m in @[ @"text/plain;charset=utf-8", @"UTF8_STRING", @"text/plain" ])
		if ([mimes containsObject:m])
			return m;
	return nil;
}

void set_selection(Source *s)
{
	if (!s) {
		if (chosen)
			chosen = nil;
		return;
	}
	Source *old = chosen;
	if (old && old != s)
		event(old, old->kind == SOURCE ? 2 : 1, "");	/* cancelled */
	chosen = s;
	[board clearContents];
	chosen_at = board.changeCount;
	/* The Mac gets text and pictures now: the program may be gone later */
	NSString *text = text_kind(s->mimes);
	void (^give)(NSData *, NSPasteboardType) = ^(NSData *d, NSPasteboardType t) {
		if (board.changeCount == chosen_at && d.length)
			[board setData:d forType:t];
	};
	NSInteger mine = chosen_at;
	if (text)
		read_source(s, text, ^(NSData *d) { if (mine == chosen_at) give(d, NSPasteboardTypeString); });
	if ([s->mimes containsObject:@"image/png"])
		read_source(s, @"image/png", ^(NSData *d) { if (mine == chosen_at) give(d, NSPasteboardTypePNG); });
	Surface *f = focus;
	if (f)
		send_selection(f->client);
	dc_announce(nil);
}

void source_gone(Source *s)
{
	if (chosen == s) {
		chosen = nil;
		/* What the Mac has of it stays */
		Surface *f = focus;
		if (f)
			send_selection(f->client);
		dc_announce(nil);
	}
	if (drag.source == s && drag.on)
		drag.source = nil;
}

static Source *primary;

static void send_primary(Client *c)
{
	for (Obj *d in objects(c, PS_DEVICE)) {
		Obj *o = nil;
		Source *s = primary;
		if (s && s->client) {
			o = server_object(c, PS_OFFER, d->version);
			o->link = s;
			event(d, 0, "o", o);
			for (NSString *m in s->mimes)
				event(o, 0, "s", m);
		}
		event(d, 1, "o", o);
	}
}

void set_primary(Source *s)
{
	if (primary && primary != s)
		event(primary, 1, "");		/* cancelled */
	primary = s;
	Surface *f = focus;
	if (f)
		send_primary(f->client);
	dc_announce(nil);
}

void primary_gone(Source *s)
{
	if (primary != s)
		return;
	primary = nil;
	Surface *f = focus;
	if (f)
		send_primary(f->client);
	dc_announce(nil);
}

void send_selection(Client *c)
{
	send_primary(c);
	for (Obj *d in objects(c, DEVICE)) {
		Source *s = board.changeCount == chosen_at ? chosen : nil;
		Obj *o = nil;
		if (s) {
			o = offer_for(d, s, NO);
		} else {
			BOOL text = !![board availableTypeFromArray:@[ NSPasteboardTypeString ]];
			BOOL image = !![board availableTypeFromArray:@[ NSPasteboardTypePNG, NSPasteboardTypeTIFF ]];
			if (text || image) {
				o = offer_for(d, nil, NO);
				objc_setAssociatedObject(o, "mac", @1, OBJC_ASSOCIATION_RETAIN);
			}
			if (text)
				for (NSString *m in @[ @"text/plain;charset=utf-8", @"text/plain", @"UTF8_STRING", @"STRING", @"TEXT" ])
					event(o, 0, "s", m);
			if (image)
				event(o, 0, "s", @"image/png");
		}
		event(d, 5, "o", o);
	}
}

/* An offer of S, or of what the Mac has (S nil), for a data control device */
static Obj *dc_offer(Obj *d, Source *s, BOOL mac)
{
	Obj *o = nil;

	if (s && s->client) {
		o = server_object(d->client, DC_OFFER, d->version);
		o->link = s;
		event(d, 0, "o", o);
		for (NSString *m in s->mimes)
			event(o, 0, "s", m);
	} else if (mac) {
		BOOL text = !![board availableTypeFromArray:@[ NSPasteboardTypeString ]];
		BOOL image = !![board availableTypeFromArray:@[ NSPasteboardTypePNG, NSPasteboardTypeTIFF ]];
		if (!text && !image)
			return nil;
		o = server_object(d->client, DC_OFFER, d->version);
		objc_setAssociatedObject(o, "mac", @1, OBJC_ASSOCIATION_RETAIN);
		event(d, 0, "o", o);
		if (text)
			for (NSString *m in @[ @"text/plain;charset=utf-8", @"text/plain", @"UTF8_STRING", @"STRING", @"TEXT" ])
				event(o, 0, "s", m);
		if (image)
			event(o, 0, "s", @"image/png");
	}
	return o;
}

/* The clipboard (and the selection) to clipboard tools: when it changes, or
 * when they ask first. Changes on the Mac are seen when a window of ours
 * becomes active, as for the windows themselves. */
static NSInteger dc_told = -1;		/* the Mac's clipboard as last announced */

void dc_announce(Obj *device)
{
	NSArray *all = device ? @[ device ] : nil;

	if (!all) {
		NSMutableArray *m = [NSMutableArray new];
		for (Client *c in clients)
			[m addObjectsFromArray:objects(c, DC_DEVICE)];
		all = m;
	}
	for (Obj *d in all) {
		Source *s = board.changeCount == chosen_at ? chosen : nil;
		event(d, 1, "o", dc_offer(d, s, !s));
		if (d->version >= 2)
			event(d, 3, "o", dc_offer(d, primary, NO));
	}
	if (!device)
		dc_told = board.changeCount;
}

void mac_receive(NSString *mime, uint32_t pipe)
{
	NSData *d = nil;

	if ([mime isEqual:@"image/png"]) {
		d = [board dataForType:NSPasteboardTypePNG];
		NSData *t = d ? nil : [board dataForType:NSPasteboardTypeTIFF];
		if (t)
			d = [[NSBitmapImageRep imageRepWithData:t] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
	} else {
		d = [[board stringForType:NSPasteboardTypeString] dataUsingEncoding:NSUTF8StringEncoding];
	}
	for (size_t at = 0, n; at < d.length; at += n) {
		n = MIN(d.length - at, (size_t)1 << 20);
		channel_send(W_WRITE, pipe, 0, (const char *)d.bytes + at, n);
	}
	channel_send(W_WRITE, pipe, 0, NULL, 0);
}

/* ---- drags from one Linux window to another, or within one ---- */

/* What the source gives of the types that the Mac's drag carries, into
 * drag.got; THEN when all are in, or after half a second */
static void drag_read(Source *s, void (^then)(void))
{
	NSArray<NSString *> *want = drag_types(s->mimes);
	NSMutableDictionary *got = [NSMutableDictionary new];
	__block NSUInteger left = want.count;
	__block BOOL done = NO;
	void (^end)(void) = ^{
		if (done)
			return;
		done = YES;
		drag.got = got;
		then();
	};

	drag.got = nil;
	for (NSString *m in want)
		read_source(s, m, ^(NSData *d) {
			if (d.length)
				got[m] = d;
			if (!--left)
				end();
		});
	flush();
	if (!want.count)
		end();
	else
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), end);
}

static uint32_t actions_of(NSDragOperation op)
{
	return (op & NSDragOperationMove ? 2 : op & (NSDragOperationCopy | NSDragOperationGeneric) ? 1 : 0);
}

static NSDragOperation op_of(uint32_t a)
{
	return (a & 1 ? NSDragOperationCopy : 0) | (a & 2 ? NSDragOperationMove : 0) | (a & 4 ? NSDragOperationGeneric : 0);
}

static void drag_native_end(NSDragOperation op);
static void drag_leave(void);

@interface DragOut : NSObject <NSDraggingSource> @end
@implementation DragOut
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c
{
	Source *src = drag.source;
	NSDragOperation op = src ? op_of((uint32_t)src->actions) : 0;
	return op ?: NSDragOperationCopy;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op
{
	drag_native_end(op);
}
@end
static DragOut *drag_out;

/* The Linux drag becomes the Mac's, which can end in any window */
static void drag_native(void)
{
	NSView *v = last_mouse.window.contentView;
	Source *s = drag.source;
	NSImage *img = [drag.picture.contentView isKindOfClass:NSImageView.class] ? ((NSImageView *)drag.picture.contentView).image : nil;

	if (!v || !s)
		return;
	NSArray<id<NSPasteboardWriting>> *w = drag_writers(drag.got ?: @{}, (uint32_t)s->actions);
	NSMutableArray<NSDraggingItem *> *items = [NSMutableArray new];
	NSPoint at = [v convertPoint:last_mouse.locationInWindow fromView:nil];
	NSArray<NSString *> *files = drag.got[@"text/uri-list"] ? uri_files(drag.got[@"text/uri-list"]) : @[];
	for (NSUInteger i = 0; i < w.count; i++) {
		NSDraggingItem *d = [[NSDraggingItem alloc] initWithPasteboardWriter:w[i]];
		NSImage *one = img.isValid && img.size.width > 1 ? img : nil;
		if (!one && i < files.count)
			one = [NSWorkspace.sharedWorkspace iconForContentType:
				[UTType typeWithFilenameExtension:files[i].pathExtension] ?: UTTypeData];
		if (!one)
			one = [NSImage imageWithSystemSymbolName:@"doc.plaintext" accessibilityDescription:nil];
		NSSize z = img == one ? one.size : NSMakeSize(32, 32);
		[d setDraggingFrame:NSMakeRect(at.x - z.width / 2 + 6 * i, at.y - z.height / 2 + 6 * i, z.width, z.height) contents:one];
		[items addObject:d];
	}
	if (!drag_out)
		drag_out = [DragOut new];
	drag_leave();
	[drag.picture orderOut:nil];
	drag.mac = YES;
	drag.here = NO;
	NSDraggingSession *ds = [v beginDraggingSessionWithItems:items event:last_mouse source:drag_out];
	ds.animatesToStartingPositionsOnCancelOrFail = YES;
	flush();
}

/* Dropped, or not. On a window of ours the drop has been made already. */
static void drag_native_end(NSDragOperation op)
{
	Source *s = drag.source;

	drag.on = drag.mac = NO;
	buttons = 0;
	[drag.picture orderOut:nil];
	drag.picture = nil;
	if (s && !drag.here) {
		if (op == NSDragOperationNone) {
			event(s, 2, "");
		} else if (s->version >= 3) {
			event(s, 5, "u", actions_of(op) & (uint32_t)s->actions ?: 1);
			event(s, 3, "");
			event(s, 4, "");
		}
	}
	drag.here = NO;
	drag.over = nil;
	drag.offer = nil;
	flush();
}

void drag_start(Client *c, Source *s, Surface *icon)
{
	if (!buttons || drag.on) {
		event(s, 2, "");
		return;
	}
	pointer_to(nil, NSZeroPoint);
	drag.on = YES;
	drag.source = s;
	drag.from = c;
	drag.over = nil;
	drag.offer = nil;
	drag.action = 0;
	if (icon && !test_mode) {
		NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1, 1) styleMask:NSWindowStyleMaskBorderless
			backing:NSBackingStoreBuffered defer:NO];
		w.releasedWhenClosed = NO;
		w.opaque = NO;
		w.backgroundColor = NSColor.clearColor;
		w.ignoresMouseEvents = YES;
		w.level = NSPopUpMenuWindowLevel;
		w.alphaValue = 0.85;
		w.contentView = [NSImageView new];
		drag.picture = w;
		icon->is_icon = YES;
		drag.icon = icon;
		cursor_surface(icon);
		NSPoint m = NSEvent.mouseLocation;
		[w setFrameTopLeftPoint:NSMakePoint(m.x + 4, m.y - 4)];
		[w orderFront:nil];
	}
	if (s && !test_mode)
		drag_read(s, ^{
			if (drag.on && drag.source == s && buttons && !drag.mac)
				drag_native();
		});
}

static void drag_leave(void)
{
	if (drag.over)
		event(drag.device, 2, "");
	drag.over = nil;
	drag.offer = nil;
}

static void drag_motion(Win *w, NSPoint p)
{
	/* The window that was clicked gets all events: which is it over? */
	NSPoint at = w.origin, g, here = NSZeroPoint;
	Surface *over = nil;

	if (w->xdg && w->xdg->role->kind == POPUP)
		g = w->xdg.geo.origin;		/* where its view begins */
	else
		g = NSZeroPoint;
	at = NSMakePoint(at.x - g.x + p.x, at.y - g.y + p.y);
	if (drag.picture)
		[drag.picture setFrameTopLeftPoint:NSMakePoint(at.x + 4, flip(at.y + 4))];
	NSInteger top = test_mode ? 0 : [NSWindow windowNumberAtPoint:NSMakePoint(at.x, flip(at.y)) belowWindowWithWindowNumber:0];
	for (Win *k in wins.reverseObjectEnumerator) {
		if (!k->xdg || (!test_mode && k->window.windowNumber != top))
			continue;
		NSRect r = [k->window contentRectForFrameRect:k->window.frame];
		here = in_root(k, NSMakePoint(at.x - r.origin.x, at.y - flip(NSMaxY(r))));
		if ((over = [k->xdg->surface at:here]))
			break;
	}
	if (over && !drag.source && over->client != drag.from)
		over = nil;			/* a drag without data is its program's own */
	NSPoint o = over ? over.offset : NSZeroPoint;
	here = NSMakePoint(here.x - o.x, here.y - o.y);
	if (over != drag.over) {
		drag_leave();
		Obj *dev = over ? objects(over->client, DEVICE).firstObject : nil;
		if (!dev)
			return;
		drag.over = over;
		drag.device = dev;
		drag.action = 0;
		drag.offer = drag.source ? offer_for(dev, drag.source, YES) : nil;
		event(dev, 1, "uoffo", next_serial(), over, here.x, here.y, drag.offer);
	} else if (over) {
		event(drag.device, 3, "uff", ms(), here.x, here.y);
	}
}

void drag_negotiate(Obj *offer)
{
	Source *s = offer->link;
	Incoming *in = objc_getAssociatedObject(offer, "in");
	NSArray<NSNumber *> *a = objc_getAssociatedObject(offer, "actions");

	if ((!s && !in) || offer != drag.offer || offer->version < 3)
		return;
	uint32_t have = s ? (uint32_t)s->actions : in->actions;
	uint32_t both = have & a[0].unsignedIntValue, best = a[1].unsignedIntValue, act = 0;
	if (NSEvent.modifierFlags & NSEventModifierFlagOption && both & 1)
		act = 1;		/* as in the Finder */
	else if (both & best)
		act = best;
	else
		act = both & (~both + 1);
	if (act == drag.action && a)
		return;
	drag.action = act;
	event(offer, 2, "u", act);
	if (s && s->version >= 3)
		event(s, 5, "u", act);
}

static void drag_drop(void)
{
	Obj *o = drag.offer;
	Source *s = drag.source;

	drag.on = NO;
	[drag.picture orderOut:nil];
	drag.picture = nil;
	if (drag.over && (!o || (objc_getAssociatedObject(o, "ok") && (o->version < 3 || drag.action)))) {
		event(drag.device, 4, "");
		if (s && s->version >= 3)
			event(s, 3, "");
	} else {
		drag_leave();
		event(s, 2, "");
	}
	drag.over = nil;
	drag.offer = nil;
}

void drag_finish(Obj *offer)
{
	Source *s = offer->link;

	if (s && s->version >= 3)
		event(s, 4, "");
}

/* ---- drags from elsewhere: the Mac's own, or a Linux drag (ours too) ---- */

/* An offer of what a drag from elsewhere has */
static Obj *in_offer(Obj *dev, Incoming *in)
{
	Obj *o = server_object(dev->client, OFFER, dev->version);

	objc_setAssociatedObject(o, "in", in, OBJC_ASSOCIATION_RETAIN);
	event(dev, 0, "o", o);
	for (NSString *m in in->mimes)
		event(o, 0, "s", m);
	if (o->version >= 3)
		event(o, 1, "u", in->actions);
	return o;
}

/* Over window W, at P in its view: which surface, and what would happen */
static NSDragOperation drop_over(Win *w, NSPoint p, NSPasteboard *pb, NSDragOperation mask, id from, NSInteger seq)
{
	BOOL own = from && from == drag_out && drag.mac && drag.source;
	Surface *over = w->xdg ? [w->xdg->surface at:in_root(w, p)] : nil;

	if (!own && (!drag.in || drag.in->seq != seq || drag.in->pb != pb)) {
		drag.in = [Incoming from:pb mask:mask];
		drag.in->seq = seq;
	}
	if (!own && !drag.in->mimes.count)
		over = nil;
	NSPoint here = in_root(w, p), o = over ? over.offset : NSZeroPoint;
	here = NSMakePoint(here.x - o.x, here.y - o.y);
	if (over != drag.over) {
		drag_leave();
		Obj *dev = over ? objects(over->client, DEVICE).firstObject : nil;
		if (dev) {
			drag.over = over;
			drag.device = dev;
			drag.action = 0;
			drag.offer = own ? offer_for(dev, drag.source, YES) : in_offer(dev, drag.in);
			event(dev, 1, "uoffo", next_serial(), over, here.x, here.y, drag.offer);
		}
	} else if (over) {
		event(drag.device, 3, "uff", ms(), here.x, here.y);
	}
	flush();
	Obj *offer = drag.offer;
	if (!drag.over || !offer || !objc_getAssociatedObject(offer, "ok"))
		return NSDragOperationNone;
	return offer->version < 3 ? NSDragOperationCopy : op_of(drag.action) & mask;
}

static void drop_away(void)
{
	drag_leave();
	flush();
}

static BOOL drop_here(Win *w, NSPoint p, NSPasteboard *pb, NSDragOperation mask, id from, NSInteger seq)
{
	BOOL own = from && from == drag_out && drag.mac && drag.source;
	NSDragOperation op = drop_over(w, p, pb, mask, from, seq);
	Source *s = own ? drag.source : nil;
	Incoming *in = own ? nil : drag.in;

	if (!op) {
		drop_away();
		return NO;
	}
	Obj *dev = drag.device;
	if (s && s->version >= 3)
		event(s, 3, "");
	drag.here = own;
	drag.over = nil;
	drag.offer = nil;
	drag.in = nil;		/* its offer keeps it */
	[in take];
	/* The program may copy the files at once: after they are there */
	if (in && in->files_pending)
		in->ready = ^{
			event(dev, 4, "");
			flush();
		};
	else
		event(dev, 4, "");
	flush();
	return YES;
}

/* ---- windows ---- */

@interface View : NSView { @public __weak Win *win; }
@end
@interface TopWindow : NSWindow @end
@implementation TopWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end
@interface MenuWindow : NSPanel @end
@implementation MenuWindow
- (BOOL)canBecomeKeyWindow { return NO; }
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen *)s { return r; }
@end

@implementation View
- (CALayer *)makeBackingLayer { return win->layer; }
- (BOOL)wantsUpdateLayer { return YES; }
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)updateTrackingAreas
{
	[super updateTrackingAreas];
	for (NSTrackingArea *a in self.trackingAreas)
		[self removeTrackingArea:a];
	[self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved |
		NSTrackingMouseEnteredAndExited | NSTrackingCursorUpdate | NSTrackingActiveInActiveApp | NSTrackingInVisibleRect
		owner:self userInfo:nil]];
}
- (void)point:(NSEvent *)e
{
	last_mouse = e;
	motion(win, [self convertPoint:e.locationInWindow fromView:nil]);
}
- (void)press:(int)code down:(BOOL)down event:(NSEvent *)e
{
	[self point:e];
	modifiers(e.modifierFlags, NO);
	button(code, down);
	flush();
}
- (void)mouseMoved:(NSEvent *)e { [self point:e]; [cursor ?: NSCursor.arrowCursor set]; flush(); }
- (void)mouseEntered:(NSEvent *)e { [self mouseMoved:e]; }
- (void)cursorUpdate:(NSEvent *)e { [cursor ?: NSCursor.arrowCursor set]; }
- (void)mouseExited:(NSEvent *)e { if (!buttons) { pointer_to(nil, NSZeroPoint); flush(); } }
- (void)mouseDragged:(NSEvent *)e { [self point:e]; flush(); }
- (void)rightMouseDragged:(NSEvent *)e { [self mouseDragged:e]; }
- (void)otherMouseDragged:(NSEvent *)e { [self mouseDragged:e]; }
- (void)mouseDown:(NSEvent *)e { [self press:0x110 down:YES event:e]; }
- (void)mouseUp:(NSEvent *)e { [self press:0x110 down:NO event:e]; }
- (void)rightMouseDown:(NSEvent *)e { [self press:0x111 down:YES event:e]; }
- (void)rightMouseUp:(NSEvent *)e { [self press:0x111 down:NO event:e]; }
static int other(NSEvent *e) { return e.buttonNumber == 2 ? 0x112 : 0x110 + (int)MIN(e.buttonNumber, 7); }
- (void)otherMouseDown:(NSEvent *)e { [self press:other(e) down:YES event:e]; }
- (void)otherMouseUp:(NSEvent *)e { [self press:other(e) down:NO event:e]; }
- (void)scrollWheel:(NSEvent *)e
{
	if (!buttons)
		[self point:e];
	modifiers(e.modifierFlags, NO);
	scroll(-e.scrollingDeltaX, -e.scrollingDeltaY, e.hasPreciseScrollingDeltas);
	flush();
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)d { return [self draggingUpdated:d]; }
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)d
{
	return drop_over(win, [self convertPoint:d.draggingLocation fromView:nil], d.draggingPasteboard,
			 d.draggingSourceOperationMask, d.draggingSource, d.draggingSequenceNumber);
}
- (void)draggingExited:(id<NSDraggingInfo>)d { drop_away(); }
- (BOOL)wantsPeriodicDraggingUpdates { return YES; }
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)d { return YES; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)d
{
	return drop_here(win, [self convertPoint:d.draggingLocation fromView:nil], d.draggingPasteboard,
			 d.draggingSourceOperationMask, d.draggingSource, d.draggingSequenceNumber);
}

- (void)keyDown:(NSEvent *)e
{
	[NSCursor setHiddenUntilMouseMoves:YES];
	if (!e.isARepeat)		/* Linux programs repeat by themselves */
		key(e.keyCode, YES, e.modifierFlags);
	flush();
}
- (void)keyUp:(NSEvent *)e { key(e.keyCode, NO, e.modifierFlags); flush(); }
- (void)flagsChanged:(NSEvent *)e { modifiers(e.modifierFlags, NO); flush(); }
- (BOOL)performKeyEquivalent:(NSEvent *)e
{
	if (!(e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)))
		return NO;		/* comes as keyDown */
	if (!menus_key(e))
		[self keyDown:e];
	return YES;
}
@end

@implementation Win
/* Does it have the Mac's title bar, or draw its own? */
- (BOOL)decorated
{
	Surface *s = xdg->surface;
	NSNumber *kde = objc_getAssociatedObject(s, "kde");

	return xdg->server_deco || kde.intValue == 2;
}

- (NSWindowStyleMask)style
{
	NSWindowStyleMask m = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;

	if (!(xdg->min.width > 0 && NSEqualSizes(xdg->min, xdg->max)))
		m |= NSWindowStyleMaskResizable;
	if (![self decorated])
		m |= NSWindowStyleMaskFullSizeContentView;
	return m | (window.styleMask & NSWindowStyleMaskFullScreen);
}

/* A program that draws its own title bar gets the Mac's shape, shadow and
 * edges, but not a second title bar. */
- (void)dress
{
	BOOL d = [self decorated];

	if (window.styleMask != [self style]) {
		NSRect c = [window contentRectForFrameRect:window.frame];
		resizing_ourselves = YES;
		window.styleMask = [self style];
		[window setFrame:[window frameRectForContentRect:c] display:NO];
		resizing_ourselves = NO;
		[window makeFirstResponder:view];
	}
	window.titlebarAppearsTransparent = !d;
	window.titleVisibility = d ? NSWindowTitleVisible : NSWindowTitleHidden;
	window.titlebarSeparatorStyle = d ? NSTitlebarSeparatorStyleAutomatic : NSTitlebarSeparatorStyleNone;
	[window standardWindowButton:NSWindowCloseButton].superview.superview.hidden = !d;
	window.opaque = d;
	window.backgroundColor = d ? NSColor.windowBackgroundColor : NSColor.clearColor;
	layer.opaque = d;
	window.contentMinSize = NSMakeSize(MAX(xdg->min.width, 60), MAX(xdg->min.height, 40));
	window.contentMaxSize = NSMakeSize(xdg->max.width > 0 ? xdg->max.width : 100000, xdg->max.height > 0 ? xdg->max.height : 100000);
}

- (instancetype)initWith:(Xdg *)x
{
	BOOL top = x->role->kind == TOPLEVEL;
	NSSize z = top ? x.geo.size : x->surface.size;
	View *v = [View new];

	self = [super init];
	xdg = x;
	layer = [CAMetalLayer layer];
	layer.device = gpu;
	layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	layer.framebufferOnly = YES;
	layer.contentsGravity = kCAGravityTopLeft;
	CGColorSpaceRef c = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	layer.colorspace = c;
	CGColorSpaceRelease(c);
	v->win = self;
	view = v;
	if (top) {
		window = [[TopWindow alloc] initWithContentRect:(NSRect){ NSZeroPoint, z } styleMask:[self style]
			backing:NSBackingStoreBuffered defer:NO];
		window.tabbingMode = NSWindowTabbingModeDisallowed;
		window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
		window.delegate = self;
	} else {
		window = [[MenuWindow alloc] initWithContentRect:(NSRect){ NSZeroPoint, z }
			styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
			backing:NSBackingStoreBuffered defer:NO];
		window.opaque = NO;
		window.backgroundColor = NSColor.clearColor;
		window.hasShadow = NO;		/* it has its own */
		window.level = NSPopUpMenuWindowLevel;
		layer.opaque = NO;
	}
	window.animationBehavior = top ? NSWindowAnimationBehaviorDocumentWindow : NSWindowAnimationBehaviorNone;
	window.releasedWhenClosed = NO;
	window.acceptsMouseMovedEvents = YES;
	view.wantsLayer = YES;
	view.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
	window.contentView = view;
	[window makeFirstResponder:view];
	if (top)
		[view registerForDraggedTypes:[@[ linoxs_drag_type, NSPasteboardTypeFileURL, NSPasteboardTypeURL,
			NSPasteboardTypeString, NSPasteboardTypeHTML, NSPasteboardTypePNG, NSPasteboardTypeTIFF ]
			arrayByAddingObjectsFromArray:NSFilePromiseReceiver.readableDraggedTypes]];
	sent = want = z;
	[wins addObject:self];

	Win *pw = x->parent ? x->parent->win : nil;
	if (top) {
		[self dress];
		[self retitle];
		NSRect f = window.frame, r = pw ? pw->window.frame : NSScreen.mainScreen.visibleFrame;
		static int n;
		double step = pw ? 0 : 24 * (n++ % 8);
		[window setFrameOrigin:NSMakePoint(round(NSMidX(r) - f.size.width / 2 + step),
			round(MAX(r.origin.y, NSMidY(r) - f.size.height / 2) - step))];
	}
	[self place];
	had_window = 1;
	if (top)
		menus_window(xdg->surface);
	[self draw];			/* before it is seen */
	if (!test_mode) {
		if (pw)
			[pw->window addChildWindow:window ordered:NSWindowAbove];
		if (top) {
			static BOOL before;	/* the first one comes to the front, as any program's */
			if (!before)
				[NSApp activateIgnoringOtherApps:YES];
			before = YES;
			[window makeKeyAndOrderFront:nil];
		} else {
			[window orderFront:nil];
		}
	}
	focus_check();
	return self;
}

- (void)retitle
{
	Client *c = xdg->client;
	window.title = (c ? c->title : nil) ?: xdg->title ?: @"";
}

- (NSPoint)origin
{
	NSRect r = [window contentRectForFrameRect:window.frame];
	NSPoint g = xdg && xdg->role->kind == POPUP ? xdg.geo.origin : NSZeroPoint;

	return NSMakePoint(r.origin.x + g.x, flip(NSMaxY(r)) + g.y);
}

- (void)place
{
	Xdg *p = xdg->parent;

	if (xdg->role->kind != POPUP || !p || !p->win)
		return;
	NSPoint o = p->win.origin, g = xdg.geo.origin;
	NSSize z = xdg->surface.size;
	double x = o.x + xdg->place.origin.x - g.x, y = o.y + xdg->place.origin.y - g.y;
	NSRect f = NSMakeRect(x, flip(y + z.height), z.width, z.height);
	if (!NSEqualRects(f, window.frame))
		[window setFrame:f display:NO];
}

- (void)committed
{
	dirty = YES;
	if (xdg->role->kind == POPUP) {
		[self place];
		return;
	}
	[self dress];
	if (xdg->size_serial && xdg->acked < xdg->size_serial)
		return;			/* it has not drawn the size that it was told */
	if (!NSEqualSizes(want, sent)) {
		[self tell];
		return;
	}
	NSSize z = xdg.geo.size, is = view.bounds.size;
	if (!window.inLiveResize && !(window.styleMask & NSWindowStyleMaskFullScreen) && !NSEqualSizes(z, is)) {
		NSRect c = [window contentRectForFrameRect:window.frame];
		c.origin.y += c.size.height - z.height;
		c.size = z;
		resizing_ourselves = YES;
		[window setFrame:[window frameRectForContentRect:c] display:NO];
		resizing_ourselves = NO;
		sent = want = z;
	}
}

- (void)tell
{
	sent = want;
	[xdg configure:want];
	xdg->size_serial = xdg->serial;
}

- (void)render:(id<MTLTexture>)to with:(id<MTLCommandBuffer>)cb
{
	MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor new];
	NSSize v = view.bounds.size;
	BOOL top = xdg->role->kind == TOPLEVEL;
	NSPoint g = top ? xdg.geo.origin : NSZeroPoint;

	d.colorAttachments[0].texture = to;
	d.colorAttachments[0].loadAction = MTLLoadActionClear;
	d.colorAttachments[0].storeAction = MTLStoreActionStore;
	d.colorAttachments[0].clearColor = top && (layer.opaque || window.inLiveResize) ?
		MTLClearColorMake(0.5, 0.5, 0.5, 1) : MTLClearColorMake(0, 0, 0, 0);
	id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:d];
	[e setRenderPipelineState:pipeline];
	draw_tree(xdg->surface, NSMakePoint(-g.x, -g.y), v, to.width / v.width, e, cb);
	[e endEncoding];
}

- (void)draw
{
	double px = test_mode ? out_scale : window.backingScaleFactor;
	NSSize z = view.bounds.size;

	dirty = NO;
	drawn = now();
	stats.draws++;
	if (!xdg || !xdg->surface->tex || z.width < 1 || z.height < 1)
		return;
	@autoreleasepool {
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		if (test_mode) {
			[self render:[self paper:MTLStorageModePrivate] with:cb];
			[cb commit];
			return;
		}
		CGSize want_px = CGSizeMake(z.width * px, z.height * px);
		layer.contentsScale = px;
		if (!CGSizeEqualToSize(layer.drawableSize, want_px))
			layer.drawableSize = want_px;
		/* together with the window's new size, while that changes */
		BOOL together = window.inLiveResize || !window.isVisible;
		layer.presentsWithTransaction = together;
		id<CAMetalDrawable> d = [layer nextDrawable];
		if (!d) {
			dirty = YES;
			return;
		}
		[self render:d.texture with:cb];
		if (together) {
			[cb commit];
			[cb waitUntilScheduled];
			[d present];
		} else {
			[cb presentDrawable:d];
			[cb commit];
		}
	}
}

- (id<MTLTexture>)paper:(MTLStorageMode)mode
{
	NSSize z = view.bounds.size;
	MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
		width:(NSUInteger)(z.width * out_scale) height:(NSUInteger)(z.height * out_scale) mipmapped:NO];

	t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	t.storageMode = mode;
	return [gpu newTextureWithDescriptor:t];
}

- (void)gone
{
	NSWindow *w = window;

	[wins removeObjectIdenticalTo:self];
	[w.parentWindow removeChildWindow:w];
	for (NSWindow *k in w.childWindows.copy)
		[w removeChildWindow:k];
	w.delegate = nil;
	[w orderOut:nil];
	xdg = nil;
	if (!test_mode && !NSApp.keyWindow)
		for (Win *o in wins.reverseObjectEnumerator)
			if (o->xdg && o->xdg->role->kind == TOPLEVEL) {
				[o->window makeKeyAndOrderFront:nil];
				break;
			}
	if (!wins.count) {
		/* Some programs stay on for nothing: not here */
		static int round;
		int mine = ++round;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
			if (mine == round && !wins.count)
				channel_send(W_END, 0, 0, NULL, 0);
		});
	}
}

- (BOOL)windowShouldClose:(NSWindow *)w
{
	[xdg close];
	flush();
	return NO;
}
- (void)windowDidResize:(NSNotification *)n
{
	if (resizing_ourselves || !xdg)
		return;
	want = view.bounds.size;
	if (!(xdg->size_serial && xdg->acked < xdg->size_serial) && !NSEqualSizes(want, sent))
		[self tell];
	[self draw];
	flush();
}
- (void)windowDidEndLiveResize:(NSNotification *)n { [self again]; }
/* The same size, another state: in front, zoomed, full screen */
- (void)again
{
	if (!xdg)
		return;
	want = view.bounds.size;
	[self tell];
	need_tick();
	flush();
}
- (void)windowDidBecomeKey:(NSNotification *)n { focus_check(); [self again]; }
- (void)windowDidResignKey:(NSNotification *)n
{
	dismiss(nil);
	modifiers(0, NO);
	focus_check();
	[self again];
}
- (void)windowDidEnterFullScreen:(NSNotification *)n { [self again]; }
- (void)windowDidExitFullScreen:(NSNotification *)n { [self dress]; [self again]; }
- (void)windowDidChangeOcclusionState:(NSNotification *)n { need_tick(); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n { dirty = YES; need_tick(); }
@end

void toplevel_do(Xdg *x, const char *what)
{
	NSWindow *w = x && x->win ? x->win->window : nil;
	BOOL full = !!(w.styleMask & NSWindowStyleMaskFullScreen);

	if (!w || test_mode)
		return;
	if (!strcmp(what, "move") && last_mouse && buttons) {
		pointer_to(nil, NSZeroPoint);
		buttons = 0;
		[w performWindowDragWithEvent:last_mouse];
	} else if (!strcmp(what, "maximize") || !strcmp(what, "unmaximize")) {
		if (w.isZoomed != (*what == 'm'))
			[w zoom:nil];
	} else if (!strcmp(what, "fullscreen") || !strcmp(what, "unfullscreen")) {
		if (full != (*what == 'f'))
			[w toggleFullScreen:nil];
	} else if (!strcmp(what, "minimize")) {
		[w miniaturize:nil];
	} else if (!strcmp(what, "activate")) {
		[w makeKeyAndOrderFront:nil];
	}
}

/* A PNG or an SVG, which AppKit draws too */
void dock_icon(NSData *file)
{
	NSImage *from = file ? [[NSImage alloc] initWithData:file] : nil;

	if (!from.isValid || from.size.width <= 0 || from.size.height <= 0) {
		/* Any window, rather than the picture of a command in a terminal */
		NSImageSymbolConfiguration *c = [NSImageSymbolConfiguration configurationWithPointSize:360 weight:NSFontWeightRegular];
		from = [[NSImage imageWithSystemSymbolName:@"macwindow" accessibilityDescription:nil] imageWithSymbolConfiguration:c];
	}
	NSSize z = from.size;
	double k = 512 / MAX(z.width, z.height);
	NSRect r = NSMakeRect(256 - z.width * k / 2, 256 - z.height * k / 2, z.width * k, z.height * k);
	NSApp.applicationIconImage = [NSImage imageWithSize:NSMakeSize(512, 512) flipped:NO drawingHandler:^(NSRect all) {
		[from drawInRect:r];
		return YES;
	}];
}

/* ---- frames ---- */

@interface Ticker : NSObject @end
/* For the next linoxs gui (cli/env.c), which tells Java */
static void scale_file(void)
{
	const char *home = getenv("LINOXS_HOME");

	if (home && !test_mode)
		[[NSString stringWithFormat:@"%d\n", out_scale] writeToFile:[@(home) stringByAppendingString:@"/scale"]
			atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

@implementation Ticker
- (void)tick:(id)sender
{
	BOOL busy = NO;

	for (Win *w in wins.copy) {
		BOOL seen = test_mode || w->window.occlusionState & NSWindowOcclusionStateVisible;
		Surface *s = w->xdg ? w->xdg->surface : nil;
		if (!s)
			continue;
		if (w->dirty && (seen || now() - w->drawn > 1)) {
			if (seen)
				[w draw];
			else
				w->drawn = now();
			busy = YES;
			fire_frames(s);
		} else if (w->dirty) {
			busy = YES;		/* hidden: one frame a second is enough */
		} else {
			fire_frames(s);
		}
	}
	for (Client *c in clients)
		for (Surface *s in objects(c, SURFACE))
			if (!s->parent && !(s->xdg && s->xdg->win))
				fire_frames(s);
	flush();
	if (!busy)
		link_.paused = YES;
}
- (void)layout:(NSNotification *)n
{
	for (Client *c in clients)
		for (Obj *k in objects(c, KEYBOARD))
			send_keyboard(k);
	flush();
}
- (void)screens:(NSNotification *)n
{
	int s = 1;
	for (NSScreen *k in NSScreen.screens)
		s = MAX(s, (int)ceil(k.backingScaleFactor));
	if (s != out_scale) {
		out_scale = s;
		scale_file();
		output_changed();
		flush();
	}
}
- (void)active:(NSNotification *)n
{
	Surface *s = focus;
	if (s && board.changeCount != chosen_at)
		send_selection(s->client);
	if (board.changeCount != dc_told)
		dc_announce(nil);
	flush();
}
@end

static Ticker *ticker;

void need_tick(void) { link_.paused = NO; }

void mac_start(void)
{
	NSError *err;

	terminal = [app_info()[@"LinoxsCategories"] containsString:@"TerminalEmulator"];
	wins = [NSMutableArray new];
	gpu = MTLCreateSystemDefaultDevice();
	queue = [gpu newCommandQueue];
	id<MTLLibrary> l = [gpu newLibraryWithSource:shader options:nil error:&err];
	MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
	MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[0];
	d.vertexFunction = [l newFunctionWithName:@"corner"];
	d.fragmentFunction = [l newFunctionWithName:@"pixel"];
	a.pixelFormat = MTLPixelFormatBGRA8Unorm;
	a.blendingEnabled = YES;		/* colours come multiplied by alpha */
	a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorOne;
	a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
	pipeline = l ? [gpu newRenderPipelineStateWithDescriptor:d error:&err] : nil;
	if (!pipeline) {
		fprintf(stderr, "linoxs: Metal: %s\n", err.localizedDescription.UTF8String ?: "no device");
		exit(125);
	}
	ticker = [Ticker new];
	board = test_mode ? [NSPasteboard pasteboardWithUniqueName] : NSPasteboard.generalPasteboard;
	chosen_at = -1;
	[ticker screens:nil];
	if (test_mode && getenv("LINOXS_WINDOW_SCALE"))
		out_scale = atoi(getenv("LINOXS_WINDOW_SCALE"));
	/* (it does not tick for a program that shows nothing) */
	link_ = test_mode ? nil : [NSScreen.mainScreen displayLinkWithTarget:ticker selector:@selector(tick:)];
	if (link_)
		[link_ addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
	else
		[NSRunLoop.mainRunLoop addTimer:[NSTimer timerWithTimeInterval:1.0 / 60 target:ticker
			selector:@selector(tick:) userInfo:nil repeats:YES] forMode:NSRunLoopCommonModes];
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc addObserver:ticker selector:@selector(screens:) name:NSApplicationDidChangeScreenParametersNotification object:nil];
	[nc addObserver:ticker selector:@selector(active:) name:NSApplicationDidBecomeActiveNotification object:nil];
	[NSDistributedNotificationCenter.defaultCenter addObserver:ticker selector:@selector(layout:)
		name:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged object:nil
		suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
	/* macOS gives nobody the end of a key that was pressed with Cmd */
	[NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyUp handler:^(NSEvent *e) {
		if (e.modifierFlags & NSEventModifierFlagCommand) {
			key(e.keyCode, NO, e.modifierFlags);
			flush();
			return (NSEvent *)nil;
		}
		return e;
	}];
}

/* ---- tests ---- */

/* Without showing anything: the same functions as the Mac's events use.
 *   windows | shot N FILE | move N X Y | down [right] | up [right] |
 *   key MACKEY [shift] [cmd] [alt] | text: what the clipboard has |
 *   copy TEXT: put it there | scroll DY | size N W H | close N |
 *   icon FILE: the Dock's | app: the Mac app, its name | dock [N]: its menu; take item N | menu [PATH]: the menu bar | front: are we the active program, and has a window the keyboard? |
 *   number N: the Mac's, for screencapture |
 *   stats: pictures copied, MB, ms for that, windows drawn; since the last
 * Windows count from 0, the oldest. Each answers with a line. */
static NSString *drag_test;

BOOL test_command(NSString *line)
{
	NSArray<NSString *> *w = [line componentsSeparatedByString:@" "];
	NSUInteger n = w.count > 1 ? (NSUInteger)w[1].integerValue : 0;
	double x = w.count > 2 ? w[2].doubleValue : 0, y = w.count > 3 ? w[3].doubleValue : 0;
	NSString *c = w[0];
	Win *win = n < wins.count ? wins[n] : nil;

	if ([c isEqual:@"windows"]) {
		NSMutableArray *a = [NSMutableArray new];
		for (Win *k in wins) {
			NSSize z = k->view.bounds.size;
			[a addObject:[NSString stringWithFormat:@"%s %dx%d %s%@", k->xdg->role->kind == POPUP ? "popup" : "window",
				(int)z.width, (int)z.height, k->xdg->role->kind == TOPLEVEL && [k decorated] ? "bar " : "", k->window.title]];
		}
		printf("%s\n", [a componentsJoinedByString:@"; "].UTF8String);
	} else if ([c isEqual:@"shot"] && win) {
		id<MTLTexture> t = [win paper:MTLStorageModeShared];
		id<MTLCommandBuffer> cb = [queue commandBuffer];
		[win render:t with:cb];
		[cb commit];
		[cb waitUntilCompleted];
		NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:(NSInteger)t.width
			pixelsHigh:(NSInteger)t.height bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
			colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:(NSInteger)t.width * 4 bitsPerPixel:32];
		[t getBytes:r.bitmapData bytesPerRow:t.width * 4 fromRegion:MTLRegionMake2D(0, 0, t.width, t.height) mipmapLevel:0];
		for (uint8_t *p = r.bitmapData, *e = p + t.width * t.height * 4; p < e; p += 4) {
			uint8_t b = p[0];
			p[0] = p[2];
			p[2] = b;
		}
		[[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:w[2] atomically:YES];
		printf("%dx%d\n", (int)t.width, (int)t.height);
	} else if ([c isEqual:@"move"] && win) {
		motion(win, NSMakePoint(x, y));
		printf("ok\n");
	} else if ([c isEqual:@"down"] || [c isEqual:@"up"]) {
		button([w.lastObject isEqual:@"right"] ? 0x111 : 0x110, [c isEqual:@"down"]);
		printf("ok\n");
	} else if ([c isEqual:@"key"]) {
		NSEventModifierFlags f = ([w containsObject:@"shift"] ? NSEventModifierFlagShift : 0) |
			([w containsObject:@"cmd"] ? NSEventModifierFlagCommand : 0) |
			([w containsObject:@"alt"] ? NSEventModifierFlagOption : 0);
		key((int)n, YES, f);
		key((int)n, NO, f);
		modifiers(0, NO);
		printf("ok\n");
	} else if ([c isEqual:@"scroll"]) {
		scroll(0, w[1].doubleValue, YES);
		printf("ok\n");
	} else if ([c isEqual:@"size"] && win) {
		NSRect r = [win->window contentRectForFrameRect:win->window.frame];
		r.size = NSMakeSize(x, y);
		[win->window setFrame:[win->window frameRectForContentRect:r] display:NO];
		printf("ok\n");
	} else if ([c isEqual:@"close"] && win) {
		[win->xdg close];
		printf("ok\n");
	} else if ([c isEqual:@"copy"]) {
		[board clearContents];
		[board setString:[line substringFromIndex:5] forType:NSPasteboardTypeString];
		if (focus)
			send_selection(focus->client);
		dc_announce(nil);
		printf("ok\n");
	} else if ([c isEqual:@"icon"]) {
		NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithData:NSApp.applicationIconImage.TIFFRepresentation];
		[[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:w[1] atomically:YES];
		printf("%dx%d\n", (int)r.pixelsWide, (int)r.pixelsHigh);
	} else if ([c isEqual:@"app"]) {
		printf("%s; %s\n", NSBundle.mainBundle.bundlePath.UTF8String, NSRunningApplication.currentApplication.localizedName.UTF8String);
	} else if ([c isEqual:@"dock"]) {
		NSMenu *m = dock_menu();
		if (w.count > 1)
			[m performActionForItemAtIndex:w[1].intValue];
		printf("%s\n", [[m.itemArray valueForKey:@"title"] componentsJoinedByString:@"; "].UTF8String);
	} else if ([c isEqual:@"menu"]) {
		printf("%s\n", menus_test([line substringFromIndex:MIN(line.length, 5)]).UTF8String);
	} else if ([@[ @"opened", @"notes", @"note" ] containsObject:c]) {
		printf("%s\n", notify_test(w).UTF8String);
	} else if ([c isEqual:@"front"]) {
		printf("%d %d\n", NSApp.isActive, focus != nil);
	} else if ([c isEqual:@"number"] && win) {
		printf("%ld\n", (long)win->window.windowNumber);
	} else if ([c isEqual:@"stats"]) {
		printf("%ld %.1f %.2f %ld\n", stats.uploads, stats.bytes / 1e6, stats.seconds * 1e3, stats.draws);
		memset(&stats, 0, sizeof(stats));
	} else if ([c isEqual:@"dragout"] && w.count > 1 && drag.on && drag.source) {
		/* As if the drag went to another program: what the Mac's drag
		 * would have, onto pasteboard W[1]; "dragged" tells */
		NSString *name = w[1];
		drag_test = nil;
		drag_read(drag.source, ^{
			NSPasteboard *pb = [NSPasteboard pasteboardWithName:name];
			[pb clearContents];
			NSArray *wr = drag_writers(drag.got ?: @{}, (uint32_t)drag.source->actions);
			[pb writeObjects:wr];
			NSMutableArray *a = [NSMutableArray new];
			for (id x in wr)
				[a addObject:[x isKindOfClass:NSClassFromString(@"Promise")] ? @"promise" : @"item"];
			drag.mac = YES;
			drag_native_end(NSDragOperationCopy);
			drag_test = [NSString stringWithFormat:@"%@ %@", [a componentsJoinedByString:@","],
				[[pb.pasteboardItems.firstObject types] componentsJoinedByString:@","]];
		});
		printf("ok\n");
	} else if ([c isEqual:@"dragged"]) {
		printf("%s\n", drag_test.UTF8String ?: "");
	} else if (([c isEqual:@"dragover"] || [c isEqual:@"dragdrop"]) && win && w.count > 4) {
		/* A drag from pasteboard W[4] over window N at X Y, or dropped there */
		NSPasteboard *pb = [NSPasteboard pasteboardWithName:w[4]];
		NSDragOperation all = NSDragOperationCopy | NSDragOperationMove | NSDragOperationGeneric;
		if ([c isEqual:@"dragover"])
			printf("%lu\n", (unsigned long)drop_over(win, NSMakePoint(x, y), pb, all, nil, pb.changeCount));
		else
			printf("%d\n", drop_here(win, NSMakePoint(x, y), pb, all, nil, pb.changeCount));
	} else if ([c isEqual:@"files"] && w.count > 2) {
		/* Mac files onto pasteboard W[1], as the Finder drags them */
		NSPasteboard *pb = [NSPasteboard pasteboardWithName:w[1]];
		NSMutableArray *u = [NSMutableArray new];
		for (NSString *f in [w subarrayWithRange:NSMakeRange(2, w.count - 2)])
			[u addObject:[NSURL fileURLWithPath:f]];
		[pb clearContents];
		printf("%d\n", [pb writeObjects:u]);
	} else if ([c isEqual:@"open"] && w.count > 1) {	/* as from the Dock or Open With */
		NSMutableArray *u = [NSMutableArray new];
		for (NSString *f in [w subarrayWithRange:NSMakeRange(1, w.count - 1)])
			[u addObject:[NSURL fileURLWithPath:f]];
		open_files(u);
		printf("ok\n");
	} else if ([c isEqual:@"copyout"] && w.count > 2) {	/* a promise kept */
		printf("%d\n", copy_out(w[1], w[2]));
	} else if ([c isEqual:@"text"]) {
		printf("%s\n", [board stringForType:NSPasteboardTypeString].UTF8String ?: "");
	} else if ([c isEqual:@"copyimage"] && w.count > 1) {	/* a PNG file on the clipboard */
		NSData *d = [NSData dataWithContentsOfFile:w[1]];
		[board clearContents];
		[board setData:d forType:NSPasteboardTypePNG];
		if (focus)
			send_selection(focus->client);
		printf("%s\n", d ? "ok" : "error");
	} else if ([c isEqual:@"image"] && w.count > 1) {	/* the clipboard's PNG to a file */
		NSData *d = [board dataForType:NSPasteboardTypePNG];
		printf("%ld\n", d && [d writeToFile:w[1] atomically:YES] ? (long)d.length : -1L);
	} else {
		printf("error\n");
	}
	fflush(stdout);
	flush();
	return YES;
}
