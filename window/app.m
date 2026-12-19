// SPDX-License-Identifier: GPL-2.0
/*
 * A Mac app for each Linux program, so that it has its own name and icon, can
 * stay in the Dock, and starts from there. They are in the environment's
 * directory, envs/NAME/apps/, and go with it. Each has a copy of this program
 * (a clone: it takes no space), which looks in its Info.plist for what to run:
 *
 *   LinoxsCommand   the linoxs that made it
 *   LinoxsOptions   of linoxs gui, before NAME, which is in the app's path
 *   LinoxsProgram   Exec of the program's .desktop file, whose name is LinoxsEntry
 *   LinoxsActions   the names of its actions, for the Dock's menu
 *   LinoxsCategories  is it a terminal?
 *   LinoxsWindow    which linoxs-window it has a copy of; LinoxsIcon: which icon
 */
#import "window.h"
#import <ImageIO/ImageIO.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;

static pid_t child;		/* linoxs gui, if it is we who started it */
static FILE *child_says;

NSDictionary *app_info(void)
{
	NSDictionary *i = NSBundle.mainBundle.infoDictionary;

	return i[@"LinoxsProgram"] ? i : nil;
}

static NSString *stamp(NSString *file)
{
	struct stat s;

	return stat(file.fileSystemRepresentation, &s) ? nil :
		[NSString stringWithFormat:@"%lld %ld.%09ld", s.st_size, s.st_mtimespec.tv_sec, s.st_mtimespec.tv_nsec];
}

static int run_tool(NSArray<NSString *> *argv)
{
	const char *a[16] = { 0 };
	posix_spawn_file_actions_t f;
	pid_t p;
	int st = -1;

	for (NSUInteger i = 0; i < argv.count && i < 15; i++)
		a[i] = argv[i].fileSystemRepresentation;
	posix_spawn_file_actions_init(&f);
	for (int i = 0; i < 3; i++)
		posix_spawn_file_actions_addopen(&f, i, "/dev/null", O_RDWR, 0);
	if (!posix_spawn(&p, a[0], &f, NULL, (char **)a, environ))
		while (waitpid(p, &st, 0) < 0 && errno == EINTR)
			;
	posix_spawn_file_actions_destroy(&f);
	return st;
}

static BOOL write_icns(NSData *picture, NSString *file)
{
	static const int sizes[] = { 16, 32, 128, 256, 512, 1024 };
	NSImage *from = picture.length ? [[NSImage alloc] initWithData:picture] : nil;
	NSSize z = from.size;

	if (!from.isValid || z.width <= 0 || z.height <= 0)
		return NO;
	CGImageDestinationRef d = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:file],
								 CFSTR("com.apple.icns"), 6, NULL);
	if (!d)
		return NO;
	for (int i = 0; i < 6; i++) {
		int n = sizes[i];
		double k = n / MAX(z.width, z.height);
		NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:n pixelsHigh:n
			bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
			colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
		[NSGraphicsContext saveGraphicsState];
		NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:r];
		NSGraphicsContext.currentContext.imageInterpolation = NSImageInterpolationHigh;
		[from drawInRect:NSMakeRect((n - z.width * k) / 2, (n - z.height * k) / 2, z.width * k, z.height * k)];
		[NSGraphicsContext restoreGraphicsState];
		CGImageDestinationAddImage(d, r.CGImage, NULL);
	}
	BOOL ok = CGImageDestinationFinalize(d);
	CFRelease(d);
	return ok;
}

/* The app with this Info.plist in DIR, made or renewed if need be; nil: cannot */
static NSString *make_app(NSString *dir, NSMutableDictionary *info, NSString *window, NSData *icon)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSCharacterSet *bad = [NSCharacterSet characterSetWithCharactersInString:@"/:\n"];
	NSString *name = [[info[@"CFBundleName"] componentsSeparatedByCharactersInSet:bad] componentsJoinedByString:@"-"];
	NSDictionary *old = nil;
	NSString *app = nil;

	while ([name hasPrefix:@"."])
		name = [name substringFromIndex:1];
	if (!name.length || name.length > 100)
		return nil;
	/* Two programs may have one name: the second gets its file's name too */
	for (int i = 0; i < 2; i++) {
		app = [NSString stringWithFormat:i ? @"%@/%@ (%@).app" : @"%@/%@.app", dir, name, info[@"LinoxsEntry"]];
		old = [NSDictionary dictionaryWithContentsOfFile:[app stringByAppendingString:@"/Contents/Info.plist"]];
		if (!old || [old[@"LinoxsEntry"] isEqual:info[@"LinoxsEntry"]])
			break;
	}
	NSMutableDictionary *same = [old mutableCopy];
	[same removeObjectForKey:@"CFBundleIconFile"];
	if ([same isEqual:info] && [fm isExecutableFileAtPath:[app stringByAppendingString:@"/Contents/MacOS/linoxs-window"]])
		return app;

	/* Made beside it, then put in its place: never half of one */
	NSString *tmp = [NSString stringWithFormat:@"%@/.new-%d", dir, getpid()];
	NSString *c = [tmp stringByAppendingString:@"/Contents"];
	[fm createDirectoryAtPath:[c stringByAppendingString:@"/MacOS"] withIntermediateDirectories:YES
		attributes:@{ NSFilePosixPermissions: @0700 } error:nil];
	[fm createDirectoryAtPath:[c stringByAppendingString:@"/Resources"] withIntermediateDirectories:YES attributes:nil error:nil];
	if (write_icns(icon, [c stringByAppendingString:@"/Resources/icon.icns"]))
		info[@"CFBundleIconFile"] = @"icon";
	BOOL ok = [fm copyItemAtPath:window toPath:[c stringByAppendingString:@"/MacOS/linoxs-window"] error:nil] &&
		  [info writeToFile:[c stringByAppendingString:@"/Info.plist"] atomically:NO];
	if (ok) {
		run_tool(@[ @"/usr/bin/codesign", @"--force", @"--sign", @"-", tmp ]);
		if (renamex_np(tmp.fileSystemRepresentation, app.fileSystemRepresentation, old ? RENAME_SWAP : RENAME_EXCL))
			ok = NO;
	}
	[fm removeItemAtPath:tmp error:nil];		/* after a swap: the old one */
	if (ok)
		utimes(app.fileSystemRepresentation, NULL);	/* so that the Finder looks at its icon again */
	return ok ? app : nil;
}

/*
 * Become the app of the program in P, W_APP's payload. ARGV, as from linoxs
 * gui: NAME FROM TO MEMORY, the environment's directory, linoxs, its options.
 * Returns if it cannot be: then there is a window without an app.
 */
void app_become(const char *p, size_t len, NSData *icon, char **argv)
{
	NSMutableArray<NSString *> *s = [NSMutableArray new], *options = [NSMutableArray new];
	char self[PATH_MAX];
	uint32_t size = sizeof(self);

	for (size_t at = 0; at < len;) {
		size_t n = strnlen(p + at, len - at);
		NSString *x = [[NSString alloc] initWithBytes:p + at length:n encoding:NSUTF8StringEncoding];
		if (!x)
			return;
		[s addObject:x];
		at += n + 1;
	}
	NSUInteger words = s.count > 4 ? (NSUInteger)MAX(0, s[3].intValue) : 0;
	if (!words || s.count < 4 + words || !argv[5] || !argv[6] || _NSGetExecutablePath(self, &size))
		return;
	for (char **a = argv + 7; *a; a++)
		[options addObject:@(*a) ?: @""];

	uint64_t hash = 0xcbf29ce484222325;		/* FNV-1a: is it the same icon? */
	const uint8_t *b = icon.bytes;
	for (NSUInteger i = 0; i < icon.length; i++)
		hash = (hash ^ b[i]) * 0x100000001b3;
	uint64_t where = 0xcbf29ce484222325;
	for (const char *c = argv[5]; *c; c++)
		where = (where ^ (uint8_t)*c) * 0x100000001b3;

	NSMutableString *ident = [NSMutableString stringWithFormat:@"linoxs.e%016llx.", where];
	for (const char *c = s[0].UTF8String; *c; c++)
		[ident appendFormat:@"%c", isalnum((unsigned char)*c) || *c == '.' ? *c : '-'];
	NSString *window = [@(self) stringByResolvingSymlinksInPath];
	NSMutableDictionary *info = [@{
		@"CFBundleIdentifier": ident,
		@"CFBundleName": s[1],
		@"CFBundleDisplayName": s[1],
		@"CFBundleExecutable": @"linoxs-window",
		@"CFBundlePackageType": @"APPL",
		@"CFBundleInfoDictionaryVersion": @"6.0",
		@"CFBundleVersion": @"1",
		@"CFBundleShortVersionString": @"1",
		@"LSMinimumSystemVersion": @"26.0",
		@"NSHighResolutionCapable": @YES,
		@"NSPrincipalClass": @"NSApplication",
		@"LinoxsCommand": @(argv[6]),
		@"LinoxsOptions": options,
		@"LinoxsProgram": [s subarrayWithRange:NSMakeRange(4, words)],
		@"LinoxsActions": [s subarrayWithRange:NSMakeRange(4 + words, s.count - 4 - words)],
		@"LinoxsEntry": s[0],
		@"LinoxsCategories": s[2],
		@"LinoxsWindow": stamp(window) ?: @"",
		@"LinoxsIcon": [NSString stringWithFormat:@"%lu %016llx", (unsigned long)icon.length, hash],
	} mutableCopy];
	NSString *app = make_app([@(argv[5]) stringByAppendingString:@"/apps"], info, window, icon);
	if (!app)
		return;
	char *exe = strdup([app stringByAppendingString:@"/Contents/MacOS/linoxs-window"].fileSystemRepresentation);
	argv[0] = exe;
	execv(exe, argv);
}

/* Started from the Dock or the Finder: a newer linoxs-window may be there */
static void renew(NSDictionary *info)
{
	NSString *app = NSBundle.mainBundle.bundlePath;
	NSString *window = [[info[@"LinoxsCommand"] stringByDeletingLastPathComponent] stringByAppendingString:@"/linoxs-window"];
	NSString *now = stamp(window), *exe = NSBundle.mainBundle.executablePath;
	NSFileManager *fm = NSFileManager.defaultManager;

	if (!now || [now isEqual:info[@"LinoxsWindow"]] || getenv("LINOXS_APP_RENEWED"))
		return;
	NSString *tmp = [NSString stringWithFormat:@"%@/../.new-%d", app, getpid()];
	NSString *c = [tmp stringByAppendingString:@"/Contents"];
	NSMutableDictionary *i = [NSMutableDictionary dictionaryWithContentsOfFile:[app stringByAppendingString:@"/Contents/Info.plist"]];
	i[@"LinoxsWindow"] = now;
	if (i && [fm copyItemAtPath:app toPath:tmp error:nil] &&
	    [fm removeItemAtPath:[c stringByAppendingString:@"/MacOS/linoxs-window"] error:nil] &&
	    [fm copyItemAtPath:window toPath:[c stringByAppendingString:@"/MacOS/linoxs-window"] error:nil] &&
	    [i writeToFile:[c stringByAppendingString:@"/Info.plist"] atomically:NO]) {
		run_tool(@[ @"/usr/bin/codesign", @"--force", @"--sign", @"-", tmp ]);
		if (!renamex_np(tmp.fileSystemRepresentation, app.fileSystemRepresentation, RENAME_SWAP)) {
			[fm removeItemAtPath:tmp error:nil];
			setenv("LINOXS_APP_RENEWED", "1", 1);
			execl(exe.fileSystemRepresentation, exe.fileSystemRepresentation, (char *)NULL);
		}
	}
	[fm removeItemAtPath:tmp error:nil];
}

/*
 * Start `linoxs gui` for the program, which is otherwise the one to start us.
 * It sends us the memory's descriptor. FD: from it, to it, memory (-1: it has
 * failed, see app_failed).
 */
void app_launch(int fd[3])
{
	NSDictionary *info = app_info();
	/* HOME/envs/NAME/apps/X.app: the environment may have another name now */
	NSString *env = NSBundle.mainBundle.bundlePath.stringByResolvingSymlinksInPath
		.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	NSString *home = env.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	NSMutableArray<NSString *> *a = [@[ info[@"LinoxsCommand"], @"gui" ] mutableCopy];
	const char *argv[256] = { 0 };
	int in[2], out[2], s[2], n = 0;
	posix_spawn_file_actions_t f;
	posix_spawnattr_t at;
	char fds[64];

	renew(info);
	[a addObjectsFromArray:info[@"LinoxsOptions"]];
	[a addObject:env.lastPathComponent];
	[a addObjectsFromArray:info[@"LinoxsProgram"]];
	for (NSString *x in a)
		if (n < 255)
			argv[n++] = x.UTF8String;
	fd[0] = fd[1] = fd[2] = -1;
	child_says = tmpfile();
	if (!child_says || pipe(in) || pipe(out) || socketpair(AF_UNIX, SOCK_STREAM, 0, s))
		return;
	setenv("LINOXS_HOME", home.fileSystemRepresentation, 1);
	snprintf(fds, sizeof(fds), "%d %d %d", in[1], out[0], s[1]);
	setenv("LINOXS_GUI_FDS", fds, 1);
	posix_spawn_file_actions_init(&f);
	posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDWR, 0);
	posix_spawn_file_actions_adddup2(&f, fileno(child_says), 1);
	posix_spawn_file_actions_adddup2(&f, fileno(child_says), 2);
	posix_spawn_file_actions_addinherit_np(&f, in[1]);
	posix_spawn_file_actions_addinherit_np(&f, out[0]);
	posix_spawn_file_actions_addinherit_np(&f, s[1]);
	posix_spawnattr_init(&at);
	posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
	int e = posix_spawn(&child, argv[0], &f, &at, (char **)argv, environ);
	unsetenv("LINOXS_GUI_FDS");
	close(in[1]);
	close(out[0]);
	close(s[1]);
	if (e) {
		child = 0;
		fprintf(child_says, "%s: %s\n", argv[0], strerror(e));
		return;
	}
	fd[0] = in[0];
	fd[1] = out[1];

	union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c;
	char one;
	struct iovec v = { &one, 1 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
	ssize_t r;
	while ((r = recvmsg(s[0], &m, 0)) < 0 && errno == EINTR)
		;
	if (r == 1 && CMSG_FIRSTHDR(&m) && c.h.cmsg_type == SCM_RIGHTS)
		memcpy(&fd[2], CMSG_DATA(&c.h), sizeof(int));
	close(s[0]);
}

/* The channel has ended. What is there to tell, if we started linoxs and its
 * program failed? nil: nothing, or it goes to the terminal. */
NSString *app_failed(void)
{
	char b[2048];
	int st = 0;

	if (!child_says)
		return nil;
	if (child)
		while (waitpid(child, &st, 0) < 0 && errno == EINTR)
			;
	fflush(child_says);
	if (child && WIFEXITED(st) && !WEXITSTATUS(st))
		return nil;
	ssize_t n = pread(fileno(child_says), b, sizeof(b), 0);
	NSString *s = n > 0 ? [[NSString alloc] initWithBytes:b length:(NSUInteger)n encoding:NSUTF8StringEncoding] : nil;
	return s.length ? s : @"The program ended with an error.";
}
