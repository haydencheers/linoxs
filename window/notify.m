// SPDX-License-Identifier: GPL-2.0
/*
 * What Linux programs expect of a desktop besides windows (plan S.5):
 * - links: W_OPEN is an address that a program wants opened;
 * - notifications: we are org.freedesktop.Notifications on the session's D-Bus
 *   and show them as the Mac's. macOS allows that only to an app, and asks the
 *   user about each app, at its first one.
 */
#import <UserNotifications/UserNotifications.h>
#import "window.h"

#define NOTIFICATIONS @"org.freedesktop.Notifications"

/* ---- links ---- */

static NSMutableArray<NSString *> *opened;	/* test mode: instead of opening it */

void open_link(NSString *s)
{
	static double times[5];		/* no more in 10 s, whatever a program does */
	static int at;
	NSURL *u = s ? [NSURL URLWithString:s] : nil;
	/* No link: the browser itself (open-on-mac with nothing to open) */
	if ([s isEqual:@"about:browser"] && !test_mode) {
		NSURL *app = [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:[NSURL URLWithString:@"https://"]];
		if (app && !(times[at] && now() - times[at] < 10)) {
			times[at] = now();
			at = (at + 1) % 5;
			[NSWorkspace.sharedWorkspace openApplicationAtURL:app configuration:[NSWorkspaceOpenConfiguration configuration]
				completionHandler:nil];
		}
		return;
	}

	/* Nothing that starts a program on the Mac, or opens a file of it */
	if (![@[ @"http", @"https", @"mailto" ] containsObject:u.scheme.lowercaseString ?: @""])
		return;
	if (times[at] && now() - times[at] < 10)
		return;
	times[at] = now();
	at = (at + 1) % 5;
	if (test_mode) {
		opened = opened ?: [NSMutableArray new];
		[opened addObject:u.absoluteString];
	} else {
		[NSWorkspace.sharedWorkspace openURL:u];
	}
}

/* ---- notifications ---- */

@interface Notes : NSObject <UNUserNotificationCenterDelegate> @end

static NSMutableDictionary<NSString *, NSDictionary *> *shown;	/* by number */
static NSMutableDictionary<NSString *, UNNotificationCategory *> *kinds;
static Notes *notes;
static uint32_t last;

static void note_signal(NSString *member, NSString *sig, NSArray *args)
{
	bus_signal(@"/org/freedesktop/Notifications", NOTIFICATIONS, member, sig, args);
}

/* WHY: 1 time, 2 the user, 3 the program, 4 another reason */
static void closed(NSString *n, uint32_t why)
{
	if (!shown[n])
		return;
	[shown removeObjectForKey:n];
	[kinds removeObjectForKey:n];
	note_signal(@"NotificationClosed", @"uu", @[ @((uint32_t)n.intValue), @(why) ]);
}

/* KEY: the action that the user has chosen; nil: none */
static void answered(NSString *n, NSString *key)
{
	if (key && [shown[n][@"actions"] containsObject:key])
		note_signal(@"ActionInvoked", @"us", @[ @((uint32_t)n.intValue), key ]);
	closed(n, 2);
	flush();
}

@implementation Notes
- (void)userNotificationCenter:(UNUserNotificationCenter *)c willPresentNotification:(UNNotification *)n
	 withCompletionHandler:(void (^)(UNNotificationPresentationOptions))then
{
	then(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList | UNNotificationPresentationOptionSound);
}
- (void)userNotificationCenter:(UNUserNotificationCenter *)c didReceiveNotificationResponse:(UNNotificationResponse *)r
	 withCompletionHandler:(void (^)(void))then
{
	NSString *n = r.notification.request.identifier, *a = r.actionIdentifier;

	if ([a isEqual:UNNotificationDefaultActionIdentifier])
		a = @"default";
	else if ([a isEqual:UNNotificationDismissActionIdentifier])
		a = nil;
	dispatch_async(dispatch_get_main_queue(), ^{ answered(n, a); then(); });
}
@end

static void post_note(NSString *n, NSDictionary *d)
{
	UNUserNotificationCenter *c = UNUserNotificationCenter.currentNotificationCenter;
	UNMutableNotificationContent *t = [UNMutableNotificationContent new];
	NSMutableArray *buttons = [NSMutableArray new];
	NSArray *a = d[@"actions"];

	t.title = d[@"title"];
	t.subtitle = d[@"from"];
	t.body = d[@"body"];
	if (d[@"sound"])
		t.sound = UNNotificationSound.defaultSound;
	for (NSUInteger i = 0; i + 1 < a.count; i += 2)
		if (![a[i] isEqual:@"default"])		/* that is a click on it */
			[buttons addObject:[UNNotificationAction actionWithIdentifier:a[i] title:a[i + 1]
									      options:UNNotificationActionOptionForeground]];
	t.categoryIdentifier = n;
	kinds[n] = [UNNotificationCategory categoryWithIdentifier:n actions:buttons intentIdentifiers:@[]
							  options:UNNotificationCategoryOptionCustomDismissAction];
	[c setNotificationCategories:[NSSet setWithArray:kinds.allValues]];
	c.delegate = notes;
	[c requestAuthorizationWithOptions:UNAuthorizationOptionAlert | UNAuthorizationOptionSound
			 completionHandler:^(BOOL ok, NSError *e) {
		if (!ok) {
			dispatch_async(dispatch_get_main_queue(), ^{ closed(n, 4); flush(); });
			return;
		}
		[c addNotificationRequest:[UNNotificationRequest requestWithIdentifier:n content:t trigger:nil]
		    withCompletionHandler:^(NSError *bad) {
			if (bad)
				dispatch_async(dispatch_get_main_queue(), ^{ closed(n, 4); flush(); });
		}];
	}];
}

static void remove_note(NSString *n)
{
	if (!shown[n])
		return;
	if (!test_mode)
		[UNUserNotificationCenter.currentNotificationCenter removeDeliveredNotificationsWithIdentifiers:@[ n ]];
	closed(n, 3);
}

/* The bus is there: be the one who shows them, unless one in Linux is already.
 * Several of us can share a bus: the next one follows when the first ends. */
void notify_bus(void)
{
	if (!app_info())
		return;
	shown = [NSMutableDictionary new];
	kinds = [NSMutableDictionary new];
	notes = [Notes new];
	bus_call(@"org.freedesktop.DBus", @"/org/freedesktop/DBus", @"org.freedesktop.DBus", @"RequestName", @"su",
		 @[ NOTIFICATIONS, @0 ], nil);
}

static NSString *str(id x)
{
	return [x isKindOfClass:NSString.class] ? x : @"";
}

/* dbus-python, gdbus and others ask what arguments there are */
static NSString *const about =
	@"<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\""
	" \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
	"<node><interface name=\"org.freedesktop.Notifications\">"
	"<method name=\"GetCapabilities\"><arg type=\"as\" direction=\"out\"/></method>"
	"<method name=\"GetServerInformation\"><arg type=\"s\" name=\"name\" direction=\"out\"/>"
	"<arg type=\"s\" name=\"vendor\" direction=\"out\"/><arg type=\"s\" name=\"version\" direction=\"out\"/>"
	"<arg type=\"s\" name=\"spec_version\" direction=\"out\"/></method>"
	"<method name=\"Notify\"><arg type=\"s\" name=\"app_name\" direction=\"in\"/>"
	"<arg type=\"u\" name=\"replaces_id\" direction=\"in\"/><arg type=\"s\" name=\"app_icon\" direction=\"in\"/>"
	"<arg type=\"s\" name=\"summary\" direction=\"in\"/><arg type=\"s\" name=\"body\" direction=\"in\"/>"
	"<arg type=\"as\" name=\"actions\" direction=\"in\"/><arg type=\"a{sv}\" name=\"hints\" direction=\"in\"/>"
	"<arg type=\"i\" name=\"expire_timeout\" direction=\"in\"/><arg type=\"u\" name=\"id\" direction=\"out\"/></method>"
	"<method name=\"CloseNotification\"><arg type=\"u\" name=\"id\" direction=\"in\"/></method>"
	"<signal name=\"NotificationClosed\"><arg type=\"u\" name=\"id\"/><arg type=\"u\" name=\"reason\"/></signal>"
	"<signal name=\"ActionInvoked\"><arg type=\"u\" name=\"id\"/><arg type=\"s\" name=\"action_key\"/></signal>"
	"</interface></node>\n";

/* A call for us. Returns the answer's values, their types in SIG; nil: unknown */
NSArray *notify_message(NSString *path, NSString *iface, NSString *member, NSArray *a, NSString **sig)
{
	if (shown && [member isEqual:@"Introspect"] && [path isEqual:@"/org/freedesktop/Notifications"]) {
		*sig = @"s";
		return @[ about ];
	}
	if (!shown || ![iface isEqual:NOTIFICATIONS])
		return nil;
	if ([member isEqual:@"GetCapabilities"]) {
		*sig = @"as";
		return @[ @[ @"body", @"actions", @"persistence" ] ];
	}
	if ([member isEqual:@"GetServerInformation"]) {
		*sig = @"ssss";
		return @[ @"linoxs", @"linoxs", @"1", @"1.2" ];
	}
	if ([member isEqual:@"CloseNotification"] && a.count == 1 && [a[0] isKindOfClass:NSNumber.class]) {
		remove_note([a[0] stringValue]);
		return @[];
	}
	if (![member isEqual:@"Notify"] || a.count != 8 || ![a[1] isKindOfClass:NSNumber.class] ||
	    ![a[5] isKindOfClass:NSArray.class] || ![a[6] isKindOfClass:NSDictionary.class])
		return nil;
	uint32_t n = [a[1] unsignedIntValue];
	if (!n)
		n = ++last;
	NSMutableDictionary *d = [@{ @"title": str(a[3]), @"body": str(a[4]), @"actions": a[5], @"from": @"" } mutableCopy];
	/* Another program's, or of a window of another linoxs-window */
	if ([str(a[0]) length] && [a[0] caseInsensitiveCompare:app_info()[@"CFBundleName"]] != NSOrderedSame)
		d[@"from"] = a[0];
	if (a[6][@"sound-name"] || a[6][@"sound-file"])
		d[@"sound"] = @YES;
	NSString *key = @(n).stringValue;
	shown[key] = d;
	if (!test_mode)
		post_note(key, d);
	*sig = @"u";
	return @[ @(n) ];
}

/* LINOXS_WINDOW_TEST: "opened"; "notes"; "note N [ACTION]" */
NSString *notify_test(NSArray<NSString *> *w)
{
	if ([w[0] isEqual:@"opened"])
		return [opened componentsJoinedByString:@" "] ?: @"";
	if ([w[0] isEqual:@"note"] && w.count > 1) {
		answered(w[1], w.count > 2 ? w[2] : nil);
		return @"ok";
	}
	NSMutableArray *all = [NSMutableArray new];
	for (NSString *n in [shown.allKeys sortedArrayUsingSelector:@selector(localizedStandardCompare:)]) {
		NSDictionary *d = shown[n];
		[all addObject:[NSString stringWithFormat:@"%@ [%@] %@: %@ (%@)", n, d[@"from"], d[@"title"], d[@"body"],
			[d[@"actions"] componentsJoinedByString:@","]]];
	}
	return [all componentsJoinedByString:@"; "];
}
