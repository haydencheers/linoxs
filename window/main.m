// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-window NAME FROM TO MEMORY: descriptors of the channel to the relay
 * in the machine (guest/init/windows.c) and of the machine's memory.
 * Started by `linoxs gui`; ends when the channel does.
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
		dispatch_sync(dispatch_get_main_queue(), ^{ @autoreleasepool { frame_in(&f, b); } });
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

@interface App : NSObject <NSApplicationDelegate> @end
@implementation App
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

int main(int argc, char **argv)
{
	pthread_t t;

	if (argc != 5) {
		fprintf(stderr, "linoxs-window is started by: linoxs gui NAME PROGRAM\n");
		return 2;
	}
	from_fd = atoi(argv[2]);
	to_fd = atoi(argv[3]);
	memory_fd = atoi(argv[4]);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);	/* linoxs passes it to the program */
	char *test = getenv("LINOXS_WINDOW_TEST");
	test_mode = test && !getenv("LINOXS_WINDOW_SHOW");
	sender = dispatch_queue_create("send", DISPATCH_QUEUE_SERIAL);
	@autoreleasepool {
		static App *app;
		NSString *name = @(argv[1]);
		/* The menu bar's name for a program without a bundle */
		NSMutableDictionary *info = (NSMutableDictionary *)NSBundle.mainBundle.infoDictionary;
		if ([info isKindOfClass:NSMutableDictionary.class])
			info[@"CFBundleName"] = name;
		[NSApplication sharedApplication];
		NSApp.activationPolicy = test_mode ? NSApplicationActivationPolicyProhibited : NSApplicationActivationPolicyRegular;
		NSApp.delegate = app = [App new];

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
		NSApp.mainMenu = bar;
		NSApp.windowsMenu = m;
		mac_start();
		pthread_create(&t, NULL, reader, NULL);
		if (test)
			pthread_create(&t, NULL, tester, test);
		if (!test_mode)
			[NSApp activateIgnoringOtherApps:YES];
		[NSApp run];
	}
	return 0;
}
