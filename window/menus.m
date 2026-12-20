// SPDX-License-Identifier: GPL-2.0
/*
 * The menu bar (decision 0013): the menus of the Linux program in front, if it
 * shares them, else an Edit menu whose items are keys. Programs share them over
 * D-Bus in two ways:
 *
 * - com.canonical.dbusmenu: Qt, when somebody has the name
 *   com.canonical.AppMenu.Registrar, which is us. It registers each menu bar
 *   with a number of its own for the window.
 * - org.gtk.Menus and org.gtk.Actions: GTK. A window's are named by gtk_shell1
 *   (server.m), or, for menus that the module appmenu-gtk-module finds in the
 *   window, only by their paths.
 *
 * Where no window is named, the menu bars of a process belong to its windows
 * in the order in which both were made, dialogs left out.
 */
#import "window.h"

static NSMenuItem *app_item, *edit_item, *window_item;
static Bar *shown;
static int open_menus;			/* the user has some open */

@interface LMenu : NSMenu <NSMenuDelegate> { @public
	__weak Bar *bar;
	id key;				/* dbusmenu: its item; GTK: group and menu */
}
@end

@interface Bar ()
- (void)start;
- (void)opening:(LMenu *)m;
- (void)closed;
- (void)pick:(NSMenuItem *)i;
@end

@implementation LMenu
- (void)menuWillOpen:(NSMenu *)m { open_menus++; [bar opening:self]; }
- (void)menuDidClose:(NSMenu *)m { open_menus--; Bar *b = bar; dispatch_async(dispatch_get_main_queue(), ^{ [b closed]; }); }
@end

@implementation Bar
- (instancetype)init { self = [super init]; menus = [NSMutableDictionary new]; tops = @[]; return self; }
- (void)start {}
- (void)opening:(LMenu *)m {}
- (void)closed {}
- (void)pick:(NSMenuItem *)i {}
/* The menu for KEY, emptied: one object for as long as the bar is there */
- (LMenu *)menu:(id)key
{
	LMenu *m = menus[key];

	if (!m) {
		m = [[LMenu alloc] initWithTitle:@""];
		m->bar = self;
		m->key = key;
		m.delegate = m;
		m.autoenablesItems = NO;
		menus[key] = m;
	}
	for (NSMenuItem *i in m.itemArray)
		i.submenu = nil;
	[m removeAllItems];
	/* A menu can be in one place only. The root's items are in the menu bar */
	if ([key isEqual:@0] || [key isEqual:@[ @0, @0 ]])
		for (NSMenuItem *i in tops)
			i.submenu = nil;
	for (NSMenuItem *i in m.supermenu.itemArray)
		if (i.submenu == m)
			i.submenu = nil;
	return m;
}
@end

static id val(NSDictionary *d, NSString *k)
{
	Var *v = d[k];
	return [v isKindOfClass:Var.class] ? v->val : nil;
}

static NSString *text(id x) { return [x isKindOfClass:NSString.class] ? x : @""; }

/* "_File": File; "__": _ */
static NSString *label(NSString *s)
{
	NSMutableString *o = [NSMutableString new];

	for (NSUInteger i = 0; i < s.length; i++) {
		unichar c = [s characterAtIndex:i];
		if (c == '_' && ++i >= s.length)
			break;
		[o appendFormat:@"%C", (unichar)(c == '_' ? [s characterAtIndex:i] : c)];
	}
	return o;
}

static NSMenuItem *item(Bar *b, NSString *title)
{
	NSMenuItem *i = [[NSMenuItem alloc] initWithTitle:title action:@selector(pick:) keyEquivalent:@""];

	i.target = b;
	return i;
}

/* Only to be seen: the keys go to the program, which knows them (mac.m) */
static void shortcut(NSMenuItem *i, NSArray<NSString *> *keys)
{
	static NSDictionary *names;
	NSEventModifierFlags f = 0;
	NSString *k = nil;

	if (!names) {
#define C(x) [NSString stringWithFormat:@"%C", (unichar)(x)]
		NSMutableDictionary *n = [@{ @"return": @"\r", @"enter": @"\r", @"kp_enter": @"\r", @"escape": @"\x1b", @"esc": @"\x1b",
			@"tab": @"\t", @"space": @" ", @"backspace": C(8), @"delete": C(NSDeleteFunctionKey), @"del": C(NSDeleteFunctionKey),
			@"left": C(NSLeftArrowFunctionKey), @"right": C(NSRightArrowFunctionKey), @"up": C(NSUpArrowFunctionKey),
			@"down": C(NSDownArrowFunctionKey), @"home": C(NSHomeFunctionKey), @"end": C(NSEndFunctionKey),
			@"pgup": C(NSPageUpFunctionKey), @"page_up": C(NSPageUpFunctionKey), @"pgdown": C(NSPageDownFunctionKey),
			@"page_down": C(NSPageDownFunctionKey), @"plus": @"+", @"minus": @"-", @"equal": @"=", @"comma": @",",
			@"period": @".", @"slash": @"/", @"question": @"?", @"bracketleft": @"[", @"bracketright": @"]" } mutableCopy];
		for (int j = 1; j <= 12; j++)
			n[[NSString stringWithFormat:@"f%d", j]] = C(NSF1FunctionKey + j - 1);
		names = n;
	}
	for (NSString *x in keys) {
		NSString *l = text(x).lowercaseString;
		if ([l isEqual:@"control"] || [l isEqual:@"primary"] || [l isEqual:@"ctrl"])
			f |= NSEventModifierFlagCommand;
		else if ([l isEqual:@"shift"])
			f |= NSEventModifierFlagShift;
		else if ([l isEqual:@"alt"])
			f |= NSEventModifierFlagOption;
		else if ([l isEqual:@"super"] || [l isEqual:@"meta"])
			f |= NSEventModifierFlagControl;
		else
			k = names[l] ?: l.length == 1 ? (names[l] ?: l) : nil;
	}
	if (!k)
		return;
	i.keyEquivalent = k;
	i.keyEquivalentModifierMask = f;
}

/* "<Primary><Shift>w" */
static NSArray<NSString *> *accel(NSString *s)
{
	return [[s stringByReplacingOccurrencesOfString:@"<" withString:@""] componentsSeparatedByString:@">"];
}

/* No lines at the ends, nor two together */
static void tidy(NSMenu *m)
{
	BOOL line = YES;

	for (NSMenuItem *i in m.itemArray) {
		if (i.separatorItem && line)
			[m removeItem:i];
		line = i.separatorItem || (i.hidden && line);
	}
	if (m.itemArray.lastObject.separatorItem)
		[m removeItem:m.itemArray.lastObject];
}

static void show(Bar *b)
{
	NSMenu *bar = NSApp.mainMenu;
	NSInteger help = -1;

	shown = b;
	for (NSMenuItem *i in bar.itemArray)
		if (i != app_item)
			[bar removeItem:i];
	if (!b || !b->tops.count) {
		[bar addItem:edit_item];
	} else {
		for (NSMenuItem *i in b->tops) {
			[i.menu removeItem:i];
			if ([i.title isEqual:@"Help"])
				help = bar.numberOfItems;
			[bar addItem:i];
		}
	}
	[bar insertItem:window_item atIndex:help >= 0 ? help : bar.numberOfItems];
}

/* ---- dbusmenu ---- */

static NSString *const DBUSMENU = @"com.canonical.dbusmenu";

@interface QtBar : Bar { @public
	NSMutableSet<NSNumber *> *stale;
	BOOL soon;
}
@end
@implementation QtBar
- (void)start { stale = [NSMutableSet new]; [self fetch:@0]; }
- (void)fetch:(NSNumber *)n
{
	__weak QtBar *me = self;

	bus_call(bus, path, DBUSMENU, @"GetLayout", @"iias", @[ n, @-1, @[] ], ^(NSArray *r) {
		NSArray *node = r.count > 1 ? r[1] : nil;
		if (me && node.count == 3)
			[me put:node];
	});
}
- (LMenu *)put:(NSArray *)node
{
	LMenu *m = [self menu:node[0]];

	for (Var *v in node[2]) {
		NSArray *k = v->val;
		NSDictionary *p = k[1];
		NSNumber *visible = val(p, @"visible"), *enabled = val(p, @"enabled"), *on = val(p, @"toggle-state");
		NSMenuItem *i;
		if ([text(val(p, @"type")) isEqual:@"separator"]) {
			i = NSMenuItem.separatorItem;
		} else {
			i = item(self, label(text(val(p, @"label"))));
			i.enabled = !enabled || enabled.boolValue;
			i.state = [text(val(p, @"toggle-type")) length] && on.intValue == 1;
			NSArray *keys = val(p, @"shortcut");
			if ([keys isKindOfClass:NSArray.class] && keys.count)
				shortcut(i, keys[0]);
			if ([text(val(p, @"children-display")) isEqual:@"submenu"]) {
				LMenu *sub = [self put:k];
				sub.title = i.title;
				i.submenu = sub;
			}
		}
		i.representedObject = k[0];
		i.hidden = visible && !visible.boolValue;
		[m addItem:i];
	}
	tidy(m);
	if ([node[0] isEqual:@0]) {
		tops = m.itemArray.copy;
		for (NSMenuItem *i in tops)
			[m removeItem:i];
		if (shown == self)
			show(self);
	}
	return m;
}
- (void)refresh
{
	if (open_menus || !stale.count)
		return;
	NSSet *now = stale.copy;
	[stale removeAllObjects];
	for (NSNumber *n in [now containsObject:@0] ? [NSSet setWithObject:@0] : now)
		[self fetch:n];
}
- (void)changed:(NSNumber *)n
{
	[stale addObject:menus[n] ? n : @0];
	if (soon)
		return;
	soon = YES;
	__weak QtBar *me = self;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
		QtBar *b = me;
		if (b) {
			b->soon = NO;
			[b refresh];
		}
	});
}
- (void)closed { [self refresh]; }
/* Programs fill some menus only now */
- (void)opening:(LMenu *)m
{
	NSNumber *n = m->key;
	__weak QtBar *me = self;

	bus_call(bus, path, DBUSMENU, @"AboutToShow", @"i", @[ n ], ^(NSArray *r) { [me fetch:n]; });
}
- (void)pick:(NSMenuItem *)i
{
	bus_call(bus, path, DBUSMENU, @"Event", @"isvu", @[ i.representedObject, @"clicked", [Var of:@0 as:@"i"], @((uint32_t)now()) ], nil);
}
@end

/* ---- GTK ---- */

static NSString *const GMENUS = @"org.gtk.Menus", *const GACTIONS = @"org.gtk.Actions";

@interface GtkBar : Bar { @public
	NSString *win, *app;		/* where the actions are */
	NSMutableDictionary<NSArray *, NSMutableArray<NSDictionary *> *> *parts;
	NSMutableSet<NSNumber *> *asked;
	NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSMutableArray *> *> *actions;
	BOOL soon, stale;
}
@end
@implementation GtkBar
- (void)start
{
	parts = [NSMutableDictionary new];
	asked = [NSMutableSet new];
	actions = [NSMutableDictionary new];
	[self ask:@0];
	for (NSString *at in [NSSet setWithArray:@[ win ?: path, app ?: path, path ]]) {
		__weak GtkBar *me = self;
		bus_call(bus, at, GACTIONS, @"DescribeAll", nil, nil, ^(NSArray *r) {
			GtkBar *b = me;
			if (!b || ![r.firstObject isKindOfClass:NSDictionary.class])
				return;
			b->actions[at] = [NSMutableDictionary new];
			[b actions:at add:r[0]];
			[b changed];
		});
	}
}
- (void)actions:(NSString *)at add:(NSDictionary *)d
{
	for (NSString *k in d)
		actions[at][k] = [d[k] mutableCopy];
}
- (void)ask:(NSNumber *)group
{
	__weak GtkBar *me = self;

	if ([asked containsObject:group])
		return;
	[asked addObject:group];
	bus_call(bus, path, GMENUS, @"Start", @"au", @[ @[ group ] ], ^(NSArray *r) {
		GtkBar *b = me;
		if (!b || !r.count)
			return;
		for (NSArray *m in r[0]) {
			b->parts[@[ m[0], m[1] ]] = [m[2] mutableCopy];
			for (NSDictionary *i in m[2])
				[b links:i];
		}
		[b changed];
	});
}
- (void)links:(NSDictionary *)i
{
	for (NSString *k in @[ @":section", @":submenu" ])
		if ([val(i, k) isKindOfClass:NSArray.class])
			[self ask:val(i, k)[0]];
}
/* "win.save": the action there, and where that is */
- (NSMutableArray *)action:(NSString *)name at:(NSString **)at as:(NSString **)bare
{
	NSRange dot = [name rangeOfString:@"."];
	NSString *pre = dot.length ? [name substringToIndex:dot.location] : @"";

	*at = [pre isEqual:@"app"] ? app : [pre isEqual:@"win"] ? win : path;
	*bare = dot.length ? [name substringFromIndex:NSMaxRange(dot)] : name;
	return *at ? actions[*at][*bare] : nil;
}
- (void)state:(NSMenuItem *)i
{
	NSDictionary *d = i.representedObject;
	NSString *at, *name, *s = val(d, @"action");

	if (!s)
		return;
	NSArray *a = [self action:s at:&at as:&name];
	Var *target = d[@"target"], *state = a.count > 2 ? [a[2] firstObject] : nil;
	i.enabled = [a.firstObject boolValue];
	i.state = !state ? NO : target ? [state->val isEqual:target->val] : [state->sig isEqual:@"b"] && [state->val boolValue];
}
- (void)fill:(LMenu *)m from:(NSArray *)key deep:(int)deep
{
	for (NSDictionary *d in parts[key].copy) {
		NSArray *section = val(d, @":section"), *sub = val(d, @":submenu");
		NSString *t = label(text(val(d, @"label")));
		if (deep > 12)
			return;
		if (section) {
			[m addItem:NSMenuItem.separatorItem];
			if (t.length)
				[m addItem:[NSMenuItem sectionHeaderWithTitle:t]];
			[self fill:m from:section deep:deep + 1];
			[m addItem:NSMenuItem.separatorItem];
			continue;
		}
		if (!t.length)
			continue;
		NSMenuItem *i = item(self, t);
		i.representedObject = d;
		if (sub) {
			LMenu *s = [self menu:sub];
			[self fill:s from:sub deep:deep + 1];
			tidy(s);
			s.title = t;
			i.submenu = s;
		} else {
			[self state:i];
			NSString *k = text(val(d, @"accel"));
			if (k.length)
				shortcut(i, accel(k));
			if (!i.enabled && [text(val(d, @"hidden-when")) length])
				i.hidden = YES;
		}
		[m addItem:i];
	}
}
- (void)changed
{
	stale = YES;
	if (soon)
		return;
	soon = YES;
	__weak GtkBar *me = self;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
		GtkBar *b = me;
		if (b) {
			b->soon = NO;
			[b closed];
		}
	});
}
- (void)closed
{
	if (open_menus || !stale)
		return;
	stale = NO;
	LMenu *m = [self menu:@[ @0, @0 ]];
	[self fill:m from:@[ @0, @0 ] deep:0];
	NSMutableArray *a = [NSMutableArray new];
	for (NSMenuItem *i in m.itemArray) {
		[m removeItem:i];
		/* The module adds its copy to the menus that a program shares itself */
		if (i.submenu && ![[a valueForKey:@"title"] containsObject:i.title])
			[a addObject:i];
	}
	tops = a;
	if (shown == self)
		show(self);
}
- (void)opening:(LMenu *)m
{
	for (NSMenuItem *i in m.itemArray)
		if (!i.submenu)
			[self state:i];
}
- (void)pick:(NSMenuItem *)i
{
	NSDictionary *d = i.representedObject;
	NSString *at, *name;
	Var *target = d[@"target"];

	if ([self action:text(val(d, @"action")) at:&at as:&name])
		bus_call(bus, at, GACTIONS, @"Activate", @"sava{sv}", @[ name, target ? @[ target ] : @[], @{} ], nil);
}
- (void)signal:(NSString *)member of:(NSString *)iface at:(NSString *)at with:(NSArray *)a
{
	if ([iface isEqual:GMENUS] && [at isEqual:path] && a.count) {
		for (NSArray *c in a[0]) {
			NSMutableArray *p = parts[@[ c[0], c[1] ]];
			NSUInteger from = [c[2] unsignedIntegerValue], n = [c[3] unsignedIntegerValue];
			if (!p)
				p = parts[@[ c[0], c[1] ]] = [NSMutableArray new];
			if (from > p.count || n > p.count - from)
				continue;
			[p replaceObjectsInRange:NSMakeRange(from, n) withObjectsFromArray:c[4]];
			for (NSDictionary *i in c[4])
				[self links:i];
		}
		[self changed];
	} else if ([iface isEqual:GACTIONS] && actions[at] && a.count == 4) {
		[actions[at] removeObjectsForKeys:a[0]];
		for (NSString *k in a[1])
			if (actions[at][k])
				actions[at][k][0] = a[1][k];
		for (NSString *k in a[2])
			if (actions[at][k])
				actions[at][k][2] = @[ a[2][k] ];
		[self actions:at add:a[3]];
		[self changed];
	}
}
@end

/* ---- which window has which ---- */

static NSMutableArray<Bar *> *bars;

static void pair(void)
{
	for (Bar *b in bars) {
		if (b->surface || !b->pid)
			continue;
		for (Win *w in wins) {
			Surface *s = w->xdg->surface;
			if (w->xdg->role->kind == TOPLEVEL && !w->xdg->parent && !s->bar && s->client->pid == b->pid) {
				s->bar = b;
				b->surface = s;
				break;
			}
		}
	}
	menus_focus(nil);
}

static Bar *add_bar(Bar *b, NSString *bus, NSString *path, uint32_t number)
{
	b->bus = bus;
	b->path = path;
	b->number = number;
	[bars addObject:b];
	[bars sortUsingComparator:^NSComparisonResult(Bar *x, Bar *y) {
		return x->number < y->number ? NSOrderedAscending : x->number > y->number; }];
	[b start];
	return b;
}

static void drop_bar(Bar *b)
{
	Surface *s = b->surface;

	if (s)
		s->bar = nil;
	[bars removeObjectIdenticalTo:b];
	if (shown == b)
		show(nil);
}

static void with_pid(NSString *bus, void (^then)(uint32_t pid))
{
	bus_call(@"org.freedesktop.DBus", @"/org/freedesktop/DBus", @"org.freedesktop.DBus", @"GetConnectionUnixProcessID", @"s", @[ bus ],
		 ^(NSArray *r) { if (r.count) then([r[0] unsignedIntValue]); });
}

/* gtk_shell1: this window's. Without a menu bar: perhaps the module has one */
void menus_gtk(Surface *s, NSString *app, NSString *menubar, NSString *win, NSString *bus)
{
	if (!bus.length || !menubar.length || s->bar)
		return;
	GtkBar *b = [GtkBar new];
	b->win = win;
	b->app = app;
	b->surface = s;
	s->bar = b;
	add_bar(b, bus, menubar, 0);
	menus_focus(nil);
}

/* What the module has made: BASE/menus/menubar/N, for a program with an object
 * of its own there, else under /org/appmenu/gtk/window */
static void look_in(NSString *bus, uint32_t pid, NSString *at, int deep)
{
	bus_call(bus, at, @"org.freedesktop.DBus.Introspectable", @"Introspect", nil, nil, ^(NSArray *r) {
		NSString *xml = text(r.firstObject);
		static NSRegularExpression *node;
		if (!node)
			node = [NSRegularExpression regularExpressionWithPattern:@"<node name=['\"]([^'\"]+)['\"]" options:0 error:nil];
		for (NSTextCheckingResult *m in [node matchesInString:xml options:0 range:NSMakeRange(0, xml.length)]) {
			NSString *name = [xml substringWithRange:[m rangeAtIndex:1]];
			NSString *p = [at isEqual:@"/"] ? [at stringByAppendingString:name] : [NSString stringWithFormat:@"%@/%@", at, name];
			if (![at hasSuffix:@"/menus/menubar"]) {
				if (deep < 8)
					look_in(bus, pid, p, deep + 1);
				continue;
			}
			BOOL have = NO;
			for (Bar *b in bars)
				have |= [b->bus isEqual:bus] && [b->path isEqual:p];
			if (have)
				continue;
			GtkBar *b = [GtkBar new];
			b->pid = pid;
			add_bar(b, bus, p, (uint32_t)name.intValue);
			pair();
		}
	});
}

static void look_for(uint32_t pid)
{
	bus_call(@"org.freedesktop.DBus", @"/org/freedesktop/DBus", @"org.freedesktop.DBus", @"ListNames", nil, nil, ^(NSArray *r) {
		for (NSString *n in r.firstObject)
			if ([n hasPrefix:@":"])
				with_pid(n, ^(uint32_t p) {
					if (p == pid)
						look_in(n, p, @"/", 0);
				});
	});
}

/* A new window has been shown */
void menus_window(Surface *s)
{
	__weak Surface *w = s;

	if (!bus_there || s->xdg->parent)
		return;
	pair();
	if (s->bar || !objects(s->client, GTK_SHELL).count)
		return;
	for (int i = 0; i < 3; i++)		/* the module does it a moment later */
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t[]){ 100, 600, 2500 }[i] * (int64_t)NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
			Surface *t = w;
			if (t && t->client && !t->bar)
				look_for(t->client->pid);
		});
}

void menus_gone(Surface *s)
{
	if (s->bar)
		drop_bar(s->bar);
}

/* The window in front is now S's; nil: look again */
void menus_focus(Surface *s)
{
	static __weak Surface *front;

	if (s)
		front = s;
	Surface *f = front;
	while (f && f->xdg->parent && !f->bar)		/* a dialog has its window's */
		f = f->xdg->parent->surface;
	if ((f ? f->bar : nil) != shown)
		show(f ? f->bar : nil);
}

BOOL menus_message(BOOL signal, NSString *from, NSString *path, NSString *iface, NSString *member, NSArray *a)
{
	static BOOL registrar;		/* programs ask us, not another linoxs-window */

	if (!signal) {
		if (![iface isEqual:@"com.canonical.AppMenu.Registrar"])
			return NO;
		BOOL new = [member isEqual:@"RegisterWindow"] && a.count == 2;
		if (!new && !([member isEqual:@"UnregisterWindow"] && a.count == 1))
			return NO;
		registrar = YES;
		for (Bar *b in bars.copy)
			if ([b->bus isEqual:from] && b->number == [a[0] unsignedIntValue])
				drop_bar(b);
		if (new) {
			Bar *b = add_bar([QtBar new], from, a[1], [a[0] unsignedIntValue]);
			with_pid(from, ^(uint32_t pid) { b->pid = pid; pair(); });
			/* It may be another linoxs-window's, on the same bus. */
			bus_signal(@"/com/canonical/AppMenu/Registrar", @"com.canonical.AppMenu.Registrar",
				   @"WindowRegistered", @"uso", @[ a[0], from, a[1] ]);
		}
		return YES;
	}
	if ([iface isEqual:@"com.canonical.AppMenu.Registrar"]) {
		if (registrar || ![member isEqual:@"WindowRegistered"] || a.count != 3)
			return YES;
		for (Bar *b in bars.copy)	/* kate does it twice, with another path */
			if ([b->bus isEqual:a[1]] && b->number == [a[0] unsignedIntValue])
				drop_bar(b);
		Bar *b = add_bar([QtBar new], a[1], a[2], [a[0] unsignedIntValue]);
		with_pid(a[1], ^(uint32_t pid) {
			b->pid = pid;
			pair();
		});
		return YES;
	}
	for (Bar *b in bars.copy) {
		if ([iface isEqual:@"org.freedesktop.DBus"] && [member isEqual:@"NameOwnerChanged"] && a.count == 3 &&
		    [a[0] isEqual:b->bus] && ![a[2] length])
			drop_bar(b);
		if (![b->bus isEqual:from])
			continue;
		if ([b isKindOfClass:GtkBar.class])
			[(GtkBar *)b signal:member of:iface at:path with:a];
		else if ([iface isEqual:DBUSMENU] && [path isEqual:b->path])
			[(QtBar *)b changed:[member isEqual:@"LayoutUpdated"] && a.count == 2 ? a[1] : @0];
	}
	return YES;
}

void menus_bus(void)
{
	for (NSString *m in @[ @"interface='com.canonical.AppMenu.Registrar'", @"interface='com.canonical.dbusmenu'", @"interface='org.gtk.Menus'", @"interface='org.gtk.Actions'",
			       @"sender='org.freedesktop.DBus',member='NameOwnerChanged'" ])
		bus_call(@"org.freedesktop.DBus", @"/org/freedesktop/DBus", @"org.freedesktop.DBus", @"AddMatch", @"s",
			 @[ [@"type='signal'," stringByAppendingString:m] ], nil);
}

/* ---- our own ---- */

@interface Edit : NSObject <NSMenuDelegate> @end
@implementation Edit
/* macOS adds what works only in its own text fields (Writing Tools, AutoFill) */
- (void)menuNeedsUpdate:(NSMenu *)m
{
	for (NSMenuItem *i in m.itemArray)
		if (i.target != self && i.tag != 1)
			[m removeItem:i];
}
- (void)key:(NSMenuItem *)i
{
	NSEvent *e = NSApp.currentEvent;
	int k = key_for([i.keyEquivalent characterAtIndex:0]);

	if (e.type == NSEventTypeKeyDown)
		k = e.keyCode;
	press(k, NSEventModifierFlagCommand | i.keyEquivalentModifierMask);
}
@end

/* BAR has the program's menu and Window */
void menus_start(NSMenu *bar)
{
	static Edit *edit;
	static const struct { NSString *__unsafe_unretained title, *__unsafe_unretained key; BOOL shift; } items[] = {
		{ @"Undo", @"z", NO }, { @"Redo", @"z", YES }, { nil, nil, NO }, { @"Cut", @"x", NO }, { @"Copy", @"c", NO },
		{ @"Paste", @"v", NO }, { @"Select All", @"a", NO } };
	NSMenu *m = [[NSMenu alloc] initWithTitle:@"Edit"];

	bars = [NSMutableArray new];
	edit = [Edit new];
	/* macOS would add them to a menu of this name; they need its own text fields */
	[NSUserDefaults.standardUserDefaults registerDefaults:@{ @"NSDisabledDictationMenuItem": @YES, @"NSDisabledCharacterPaletteMenuItem": @YES }];
	for (size_t i = 0; i < sizeof(items) / sizeof(*items); i++) {
		if (!items[i].title) {
			[m addItem:NSMenuItem.separatorItem];
			m.itemArray.lastObject.tag = 1;
			continue;
		}
		NSMenuItem *x = [m addItemWithTitle:items[i].title action:@selector(key:) keyEquivalent:items[i].key];
		x.target = edit;
		if (items[i].shift)
			x.keyEquivalentModifierMask |= NSEventModifierFlagShift;
	}
	m.delegate = edit;
	app_item = bar.itemArray[0];
	window_item = bar.itemArray[1];
	edit_item = [[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""];
	edit_item.submenu = m;
	NSApp.mainMenu = bar;
	show(nil);
}

/* Keys that are ours and not the program's */
BOOL menus_key(NSEvent *e)
{
	return [app_item.submenu performKeyEquivalent:e] || [window_item.submenu performKeyEquivalent:e] ||
	       (edit_item.menu && [edit_item.submenu performKeyEquivalent:e]);
}

/* For the tests: PATH, "File/New Window", is chosen; "File/": what is in it */
NSString *menus_test(NSString *path)
{
	NSMenu *m = NSApp.mainMenu;
	NSMenuItem *i = nil;

	if (!path.length)
		return [[m.itemArray valueForKey:@"title"] componentsJoinedByString:@"; "];
	for (NSString *p in [path componentsSeparatedByString:@"/"]) {
		if (i) {
			m = i.submenu;
			if ([m isKindOfClass:LMenu.class])
				[((LMenu *)m)->bar opening:(LMenu *)m];
			else if ([m.delegate respondsToSelector:@selector(menuNeedsUpdate:)])
				[m.delegate menuNeedsUpdate:m];
		}
		if (!p.length)
			break;
		i = [m itemWithTitle:p];
		if (!i)
			return @"none";
	}
	if ([path hasSuffix:@"/"]) {
		NSMutableArray *a = [NSMutableArray new];
		for (NSMenuItem *x in m.itemArray)
			if (!x.hidden)
				[a addObject:x.separatorItem ? @"-" : [NSString stringWithFormat:@"%@%@%@%@", x.state ? @"*" : @"", x.title,
					x.enabled ? @"" : @" (off)", x.keyEquivalent.length ? [@" " stringByAppendingString:[x.keyEquivalent isEqual:@"\r"] ? @"Return" : x.keyEquivalent] : @""]];
		return [a componentsJoinedByString:@"; "];
	}
	if (!i.enabled)
		return @"off";
	[m performActionForItemAtIndex:[m indexOfItem:i]];
	return @"ok";
}
