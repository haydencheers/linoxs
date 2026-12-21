// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-window NAME FROM TO MEMORY: descriptors of the channel to the relay
 * in the machine (guest/init/windows.c) and of the machine's memory.
 * Started by `linoxs gui`, with more for app.m; ends when the channel does.
 * Without arguments, as a program's Mac app: starts `linoxs gui` itself.
 *
 * LINOXS_WINDOW_TEST=FILE: show nothing, and take commands from FILE, a fifo
 * (test_command in mac.m). With LINOXS_WINDOW_SHOW=1 too: do show.
 */
#import "window.h"
#import <Carbon/Carbon.h>
#include <pthread.h>

int memory_fd;
static int from_fd, to_fd;
static dispatch_queue_t sender;

void channel_send(uint32_t type, uint32_t ident, uint32_t arg, const void *p, size_t len)
{
	struct win_frame f = { type, ident, arg, (uint32_t)len };
	NSMutableData *d = [NSMutableData dataWithBytes:&f length:sizeof(f)];

	if (len)
		[d appendBytes:p length:len];
	dispatch_async(sender, ^{
		const char *b = d.bytes;
		for (size_t at = 0; at < d.length;) {
			ssize_t n = write(to_fd, b + at, d.length - at);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0)
				return;		/* the reader sees the end */
			at += (size_t)n;
		}
	});
}

static int take(void *to, size_t n)
{
	for (size_t at = 0; at < n;) {
		ssize_t r = read(from_fd, (char *)to + at, n - at);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		at += (size_t)r;
	}
	return 0;
}

static void *reader(void *unused)
{
	static uint8_t b[WIN_MAX] __attribute__((aligned(16)));
	struct win_frame f;

	while (!take(&f, sizeof(f)) && f.len <= WIN_MAX && !take(b, f.len))
		if (!gpu_frame(&f, b))
			dispatch_sync(dispatch_get_main_queue(), ^{ @autoreleasepool { frame_in(&f, b); } });
	@autoreleasepool {
		NSString *why = app_failed();
		if (why && test_mode)
			fprintf(stderr, "%s", why.UTF8String);
		else if (why && !had_window)
			dispatch_sync(dispatch_get_main_queue(), ^{
				NSAlert *a = [NSAlert new];
				a.messageText = [NSString stringWithFormat:@"%@ did not start", app_info()[@"CFBundleName"]];
				a.informativeText = why;
				[NSApp activate];
				[a runModal];
			});
	}
	exit(0);
}

static void *tester(void *path)
{
	FILE *f = fopen(path, "r");
	char line[4096];

	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		NSString *s = @(line);
		dispatch_sync(dispatch_get_main_queue(), ^{ @autoreleasepool { test_command(s); } });
	}
	return NULL;
}

/* The first two frames tell which program it is. An older relay sends others:
 * then there is no app, and they are for later. */
static void first_frames(char **argv)
{
	struct win_frame f, g;
	NSMutableData *p, *icon;

	if (take(&f, sizeof(f)) || f.len > WIN_MAX)
		exit(0);
	p = [NSMutableData dataWithLength:f.len];
	if (f.len && take(p.mutableBytes, f.len))
		exit(0);
	if (f.type != W_APP) {
		dispatch_async(dispatch_get_main_queue(), ^{ frame_in(&f, p.bytes); });
		return;
	}
	if (take(&g, sizeof(g)) || g.len > WIN_MAX)
		exit(0);
	icon = [NSMutableData dataWithLength:g.len];
	if (g.len && take(icon.mutableBytes, g.len))
		exit(0);
	app_become(p.bytes, p.length, icon, argv);
}

/* linoxs-window --apps ENVIRONMENT LINOXS, with the relay's list as its input */
static int all_apps(char **argv)
{
	NSMutableArray *list = [NSMutableArray new];
	struct win_frame f;

	from_fd = 0;
	for (;;) {
		NSMutableArray *one = [NSMutableArray new];
		for (uint32_t type = W_APP; type; type = type == W_APP ? W_ICON : 0) {
			if (take(&f, sizeof(f)) || f.len > WIN_MAX || f.type != type)
				return 1;	/* linoxs has said why */
			if (type == W_APP && !f.len)
				return apps_make(list, @(argv[2]), @(argv[3]));
			NSMutableData *d = [NSMutableData dataWithLength:f.len];
			if (f.len && take(d.mutableBytes, f.len))
				return 1;
			[one addObject:d];
		}
		[list addObject:one];
	}
}

/* Over the list of windows, which macOS adds */
static NSString *const new_window = @"New Window";
NSMenu *dock_menu(void)
{
	NSArray<NSString *> *actions = app_info()[@"LinoxsActions"];
	NSMenu *m = [NSMenu new];
	BOOL has = !app_info();

	for (NSString *a in actions)
		has |= [a caseInsensitiveCompare:new_window] == NSOrderedSame;
	if (!has)
		[m addItemWithTitle:new_window action:@selector(act:) keyEquivalent:@""].tag = 0;
	for (NSUInteger i = 0; i < actions.count; i++)
		[m addItemWithTitle:actions[i] action:@selector(act:) keyEquivalent:@""].tag = (NSInteger)i + 1;
	for (NSMenuItem *i in m.itemArray)
		i.target = NSApp.delegate;
	return m;
}

static BOOL launched, channel_up;
static NSMutableArray<NSURL *> *to_open;
static void start_channel(void);

@interface App : NSObject <NSApplicationDelegate> @end
@implementation App
/* Files dropped on the Dock's icon, or opened with the Finder's Open With */
- (void)application:(NSApplication *)a openURLs:(NSArray<NSURL *> *)urls
{
	if (!channel_up) {		/* they started us: the program waits for them */
		[to_open addObjectsFromArray:urls];
		return;
	}
	open_files(urls);
}
- (void)applicationDidFinishLaunching:(NSNotification *)n
{
	if (!channel_up)
		start_channel();
}
- (void)act:(NSMenuItem *)i { channel_send(W_RUN, (uint32_t)i.tag, 0, NULL, 0); }
- (NSMenu *)applicationDockMenu:(NSApplication *)a { return dock_menu(); }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a
{
	static double asked;

	/* As if each window were closed: a program may want to save. Again
	 * within five seconds: at once. */
	if (!wins.count || now() - asked < 5)
		return NSTerminateNow;
	asked = now();
	for (Win *w in wins)
		if (w->xdg && w->xdg->role->kind == TOPLEVEL)
			[w->xdg close];
	flush();
	return NSTerminateCancel;
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)a hasVisibleWindows:(BOOL)v
{
	if (!v)
		for (Win *w in wins)
			[w->window deminiaturize:nil];
	return YES;
}
@end

static NSMenu *menu(NSMenu *bar, NSString *title)
{
	NSMenuItem *i = [bar addItemWithTitle:title action:nil keyEquivalent:@""];

	return i.submenu = [[NSMenu alloc] initWithTitle:title];
}

char **window_argv;
static char *test;

static void start_channel(void)
{
	pthread_t t;

	channel_up = YES;
	if (launched) {
		int fd[3];
		program_waits = to_open.count > 0;
		app_launch(fd, program_waits);
		from_fd = fd[0];
		to_fd = fd[1];
		memory_fd = fd[2];
	}
	pthread_create(&t, NULL, reader, NULL);
	if (to_open.count)
		open_files(to_open);
	to_open = nil;
}

int main(int argc, char **argv)
{
	pthread_t t;

	window_argv = argv;
	if (argc == 4 && !strcmp(argv[1], "--apps"))
		@autoreleasepool { return all_apps(argv); }
	BOOL app = app_info() != nil;
	launched = app && argc < 5;
	to_open = [NSMutableArray new];
	if (argc < 5 && !app) {
		fprintf(stderr, "linoxs-window is started by: linoxs gui NAME PROGRAM\n");
		return 2;
	}
	signal(SIGPIPE, SIG_IGN);
	if (!launched) {
		from_fd = atoi(argv[2]);
		to_fd = atoi(argv[3]);
		memory_fd = atoi(argv[4]);
	}
	signal(SIGINT, SIG_IGN);	/* linoxs passes it to the program */
	test = getenv("LINOXS_WINDOW_TEST");
	test_mode = test && !getenv("LINOXS_WINDOW_SHOW");
	sender = dispatch_queue_create("send", DISPATCH_QUEUE_SERIAL);
	@autoreleasepool {
		static App *delegate;
		if (!app)
			first_frames(argv);
		NSString *name = app ? app_info()[@"CFBundleName"] : @(argv[1]);
		/* The menu bar's name for a program without a bundle */
		NSMutableDictionary *info = (NSMutableDictionary *)NSBundle.mainBundle.infoDictionary;
		if ([info isKindOfClass:NSMutableDictionary.class])
			info[@"CFBundleName"] = name;
		[NSApplication sharedApplication];
		NSApp.activationPolicy = test_mode ? NSApplicationActivationPolicyProhibited : NSApplicationActivationPolicyRegular;
		NSApp.delegate = delegate = [App new];
		if (app && !app_info()[@"CFBundleIconFile"])
			dock_icon(nil);

		NSMenu *bar = [NSMenu new], *m = menu(bar, name);
		[m addItemWithTitle:[@"Hide " stringByAppendingString:name] action:@selector(hide:) keyEquivalent:@"h"];
		[m addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"]
			.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
		[m addItem:NSMenuItem.separatorItem];
		[m addItemWithTitle:[@"Quit " stringByAppendingString:name] action:@selector(terminate:) keyEquivalent:@"q"];
		m = menu(bar, @"Window");
		[m addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
		[m addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
		[m addItemWithTitle:@"Enter Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"]
			.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
		menus_start(bar);
		NSApp.windowsMenu = m;
		mac_start();
		if (!launched)		/* else when files to open have come, if any */
			start_channel();
		if (test)
			pthread_create(&t, NULL, tester, test);
		[NSApp run];
	}
	return 0;
}
