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
 *   LinoxsHome, LinoxsKey  only of those that linoxs apps puts where Spotlight
 *                   looks: the store, and what names the environment there
 *                   (its file mac-apps, cli/apps.c)
 *   LinoxsWindow    which linoxs-window it has a copy of; LinoxsIcon: which icon
 *   LinoxsOpen      Exec with its %f, %F, %u or %U, for files that it is to
 *                   open; their types (MimeType) are in CFBundleDocumentTypes,
 *                   so that the Dock and the Finder's Open With offer it
 */
#import "window.h"
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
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

/* Where linoxs and its other programs are */
NSString *linoxs_dir(void)
{
	char self[PATH_MAX];
	uint32_t size = sizeof(self);
	NSString *cmd = app_info()[@"LinoxsCommand"];

	if (!cmd && !_NSGetExecutablePath(self, &size))
		cmd = @(self);
	return cmd.stringByDeletingLastPathComponent;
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

static NSDictionary *info_in(NSString *app)
{
	return [NSDictionary dictionaryWithContentsOfFile:[app stringByAppendingString:@"/Contents/Info.plist"]];
}

/* A file name for the program, or nil */
static NSString *file_name(NSDictionary *info)
{
	NSCharacterSet *bad = [NSCharacterSet characterSetWithCharactersInString:@"/:\n"];
	NSString *name = [[info[@"CFBundleName"] componentsSeparatedByCharactersInSet:bad] componentsJoinedByString:@"-"];

	while ([name hasPrefix:@"."])
		name = [name substringFromIndex:1];
	return name.length && name.length <= 100 ? name : nil;
}

/* Where linoxs apps has put ENV's: key, dir, options (an array). nil: nowhere,
 * or the folder has been deleted. */
static NSDictionary *published(NSString *env)
{
	NSString *all = [NSString stringWithContentsOfFile:[env stringByAppendingString:@"/mac-apps"]
						  encoding:NSUTF8StringEncoding error:nil];
	NSMutableDictionary *d = [@{ @"option": [NSMutableArray new] } mutableCopy];

	for (NSString *line in [all componentsSeparatedByString:@"\n"]) {
		NSRange at = [line rangeOfString:@" "];
		if (!at.length)
			continue;
		NSString *k = [line substringToIndex:at.location], *v = [line substringFromIndex:at.location + 1];
		if ([k isEqual:@"option"])
			[d[k] addObject:v];
		else
			d[k] = v;
	}
	return d[@"key"] && d[@"dir"] && [NSFileManager.defaultManager fileExistsAtPath:d[@"dir"]] ? d : nil;
}

/* The apps in DIR with this key: their paths, by LinoxsEntry */
static NSMutableDictionary<NSString *, NSString *> *those_in(NSString *dir, NSString *key)
{
	NSMutableDictionary *d = [NSMutableDictionary new];

	for (NSString *f in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil]) {
		NSString *app = [NSString stringWithFormat:@"%@/%@", dir, f];
		NSDictionary *i = [f hasSuffix:@".app"] ? info_in(app) : nil;
		if ([i[@"LinoxsKey"] isEqual:key] && i[@"LinoxsEntry"])
			d[i[@"LinoxsEntry"]] = app;
	}
	return d;
}

/* Where the program's app belongs, in ENV's own directory */
static NSString *hidden_place(NSString *env, NSDictionary *info)
{
	NSString *name = file_name(info), *app = nil;

	/* Two programs may have one name: the second gets its file's name too */
	for (int i = 0; i < 2 && name; i++) {
		app = [NSString stringWithFormat:i ? @"%@/apps/%@ (%@).app" : @"%@/apps/%@.app", env, name, info[@"LinoxsEntry"]];
		NSDictionary *old = info_in(app);
		if (!old || [old[@"LinoxsEntry"] isEqual:info[@"LinoxsEntry"]])
			break;
	}
	return app;
}

/* And in the folder of linoxs apps. Spotlight shows no folder: with a program
 * of another environment that has the same name, ENV's name is added. OLD: where
 * it is now, or nil; TAKEN: paths that others are about to get. */
static NSString *open_place(NSString *dir, NSString *env, NSDictionary *info, NSString *old, NSMutableSet *taken)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSString *name = file_name(info), *up = dir.stringByDeletingLastPathComponent;
	BOOL twice = NO;

	if (!name || (old && [info_in(old)[@"CFBundleName"] isEqual:info[@"CFBundleName"]]))
		return name ? old : nil;
	for (NSString *d in [fm contentsOfDirectoryAtPath:up error:nil])
		twice |= ![d isEqual:dir.lastPathComponent] &&
			 [fm fileExistsAtPath:[NSString stringWithFormat:@"%@/%@/%@.app", up, d, name]];
	for (int i = twice; i < 3; i++) {
		NSString *app = i == 0 ? [NSString stringWithFormat:@"%@/%@.app", dir, name] :
			[NSString stringWithFormat:@"%@/%@ (%@).app", dir, name, i == 1 ? env.lastPathComponent : info[@"LinoxsEntry"]];
		if ([fm fileExistsAtPath:app] || [taken containsObject:app.lowercaseString])
			continue;
		[taken addObject:app.lowercaseString];
		return app;
	}
	return nil;
}

/* The app at this place with this Info.plist, made or renewed if need be */
static BOOL make_app(NSString *app, NSMutableDictionary *info, NSString *window, NSData *icon)
{
	static _Atomic int count;
	NSFileManager *fm = NSFileManager.defaultManager;
	NSDictionary *old = info_in(app);
	NSString *dir = app.stringByDeletingLastPathComponent;

	if (!app)
		return NO;
	NSMutableDictionary *same = [old mutableCopy];
	[same removeObjectForKey:@"CFBundleIconFile"];
	if ([same isEqual:info] && [fm isExecutableFileAtPath:[app stringByAppendingString:@"/Contents/MacOS/linoxs-window"]])
		return YES;

	/* Made beside it, then put in its place: never half of one */
	NSString *tmp = [NSString stringWithFormat:@"%@/.new-%d-%d", dir, getpid(), count++];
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
	return ok;
}

static uint64_t hash(const void *p, NSUInteger n)	/* FNV-1a */
{
	uint64_t h = 0xcbf29ce484222325;

	for (const uint8_t *b = p; n--; b++)
		h = (h ^ *b) * 0x100000001b3;
	return h;
}

/* The Mac's types for a .desktop file's MimeType: those that it knows */
static NSArray<NSString *> *types_of(NSString *mime)
{
	NSMutableOrderedSet *t = [NSMutableOrderedSet new];

	for (NSString *m in [mime componentsSeparatedByString:@";"]) {
		if ([m isEqual:@"inode/directory"]) {
			[t addObject:UTTypeFolder.identifier];
			continue;
		}
		if (!m.length || [m hasPrefix:@"x-scheme-handler/"])
			continue;
		UTType *u = [UTType typeWithMIMEType:m];
		if (u && !u.dynamic)
			[t addObject:u.identifier];
	}
	return t.array;
}

/* The Info.plist for W_APP's payload P, or nil. PUB: published(ENV) */
static NSMutableDictionary *info_for(NSData *p, NSData *icon, NSString *env, NSString *linoxs,
				     NSArray *options, NSDictionary *pub, NSString *window)
{
	NSMutableArray<NSString *> *s = [NSMutableArray new];
	const char *b = p.bytes;

	for (size_t at = 0; at < p.length;) {
		size_t n = strnlen(b + at, p.length - at);
		NSString *x = [[NSString alloc] initWithBytes:b + at length:n encoding:NSUTF8StringEncoding];
		if (!x)
			return nil;
		[s addObject:x];
		at += n + 1;
	}
	/* After "\001", from a newer relay: MimeType and Exec with files */
	NSUInteger mark = [s indexOfObject:@"\001"];
	NSArray<NSString *> *more = mark == NSNotFound ? @[] : [s subarrayWithRange:NSMakeRange(mark + 1, s.count - mark - 1)];
	if (mark != NSNotFound)
		s = [[s subarrayWithRange:NSMakeRange(0, mark)] mutableCopy];
	NSUInteger words = s.count > 4 ? (NSUInteger)MAX(0, s[3].intValue) : 0;
	if (!words || s.count < 4 + words)
		return nil;
	NSUInteger opens = more.count > 1 ? (NSUInteger)MAX(0, more[1].intValue) : 0;
	NSArray<NSString *> *open = more.count >= 2 + opens && opens ? [more subarrayWithRange:NSMakeRange(2, opens)] : nil;

	const char *e = env.UTF8String;
	NSMutableString *ident = pub ? [NSMutableString stringWithFormat:@"linoxs.k%@.", pub[@"key"]] :
		[NSMutableString stringWithFormat:@"linoxs.e%016llx.", hash(e, strlen(e))];
	for (const char *c = s[0].UTF8String; *c; c++)
		[ident appendFormat:@"%c", isalnum((unsigned char)*c) || *c == '.' ? *c : '-'];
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
		@"LinoxsCommand": linoxs,
		@"LinoxsOptions": pub ? pub[@"option"] : options,
		@"LinoxsProgram": [s subarrayWithRange:NSMakeRange(4, words)],
		@"LinoxsActions": [s subarrayWithRange:NSMakeRange(4 + words, s.count - 4 - words)],
		@"LinoxsEntry": s[0],
		@"LinoxsCategories": s[2],
		@"LinoxsWindow": stamp(window) ?: @"",
		@"LinoxsIcon": [NSString stringWithFormat:@"%lu %016llx", (unsigned long)icon.length, hash(icon.bytes, icon.length)],
	} mutableCopy];
	NSArray *types = more.count ? types_of(more[0]) : nil;
	if (open && types.count) {
		info[@"LinoxsOpen"] = open;
		info[@"CFBundleDocumentTypes"] = @[ @{
			@"CFBundleTypeName": @"Linux files",
			@"CFBundleTypeRole": @"Editor",
			@"LSHandlerRank": @"Alternate",	/* never the Mac's choice by itself */
			@"LSItemContentTypes": types,
		} ];
	}
	if (pub) {
		info[@"LinoxsKey"] = pub[@"key"];
		info[@"LinoxsHome"] = env.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	}
	return info;
}

static NSString *our_file(void)
{
	char self[PATH_MAX];
	uint32_t size = sizeof(self);

	return _NSGetExecutablePath(self, &size) ? nil : [@(self) stringByResolvingSymlinksInPath];
}

/*
 * Become the app of the program in P, W_APP's payload. ARGV, as from linoxs
 * gui: NAME FROM TO MEMORY, the environment's directory, linoxs, its options.
 * Returns if it cannot be: then there is a window without an app.
 */
void app_become(const char *p, size_t len, NSData *icon, char **argv)
{
	NSMutableArray<NSString *> *options = [NSMutableArray new];
	NSString *window = our_file();

	if (!window || !argv[5] || !argv[6])
		return;
	for (char **a = argv + 7; *a; a++)
		[options addObject:@(*a) ?: @""];
	NSString *env = @(argv[5]);
	NSDictionary *pub = published(env);
	NSMutableDictionary *info = info_for([NSData dataWithBytes:p length:len], icon, env, @(argv[6]), options, pub, window);
	if (!info)
		return;
	NSString *app = !pub ? hidden_place(env, info) :
		open_place(pub[@"dir"], env, info, those_in(pub[@"dir"], pub[@"key"])[info[@"LinoxsEntry"]], [NSMutableSet new]);
	if (!make_app(app, info, window, icon))
		return;
	char *exe = strdup([app stringByAppendingString:@"/Contents/MacOS/linoxs-window"].fileSystemRepresentation);
	argv[0] = exe;
	execv(exe, argv);
}

int apps_make(NSArray<NSArray<NSData *> *> *list, NSString *env, NSString *linoxs)
{
	NSDictionary *pub = published(env);
	NSString *window = our_file(), *dir = pub[@"dir"];
	NSMutableDictionary<NSString *, NSString *> *old = those_in(dir, pub[@"key"]);
	NSMutableSet *taken = [NSMutableSet new];
	NSMutableArray *infos = [NSMutableArray new], *places = [NSMutableArray new], *icons = [NSMutableArray new];
	__block _Atomic int bad = 0;
	int fresh = 0, gone = 0;

	if (!pub || !window)
		return 1;
	/* The same names each time, whatever the order in Linux */
	NSArray *sorted = [list sortedArrayUsingComparator:^(NSArray<NSData *> *a, NSArray<NSData *> *b) {
		return (NSComparisonResult)MAX(-1, MIN(1, strcmp(a[0].bytes, b[0].bytes)));
	}];
	for (NSArray<NSData *> *one in sorted) {
		NSMutableDictionary *info = info_for(one[0], one[1], env, linoxs, nil, pub, window);
		if (!info)
			continue;
		NSString *was = old[info[@"LinoxsEntry"]], *app = open_place(dir, env, info, was, taken);
		if (!app)
			continue;
		if ([was isEqual:app])
			[old removeObjectForKey:info[@"LinoxsEntry"]];
		fresh += !was;
		[infos addObject:info];
		[places addObject:app];
		[icons addObject:one[1]];
	}
	dispatch_apply(infos.count, DISPATCH_APPLY_AUTO, ^(size_t i) {
		@autoreleasepool { bad += !make_app(places[i], infos[i], window, icons[i]); }
	});
	for (NSString *entry in old) {
		gone += ![[infos valueForKey:@"LinoxsEntry"] containsObject:entry];
		[NSFileManager.defaultManager removeItemAtPath:old[entry] error:nil];
	}
	fprintf(stderr, "linoxs: %lu programs of %s are in %s (%d new, %d gone)\n", (unsigned long)infos.count,
		env.lastPathComponent.UTF8String, dir.stringByAbbreviatingWithTildeInPath.UTF8String, fresh, gone);
	if (bad)
		fprintf(stderr, "linoxs: %d of them could not be made\n", bad);
	return !!bad;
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

/* Where is the environment of the app that we are? It may have another name
 * now. nil: it has gone. */
static NSString *my_env(NSDictionary *info)
{
	NSString *envs = [info[@"LinoxsHome"] stringByAppendingString:@"/envs"];

	if (!info[@"LinoxsKey"])	/* HOME/envs/NAME/apps/X.app */
		return NSBundle.mainBundle.bundlePath.stringByResolvingSymlinksInPath
			.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	for (NSString *e in [NSFileManager.defaultManager contentsOfDirectoryAtPath:envs error:nil]) {
		NSString *env = [NSString stringWithFormat:@"%@/%@", envs, e];
		NSString *all = [e hasPrefix:@"."] ? nil :
			[NSString stringWithContentsOfFile:[env stringByAppendingString:@"/mac-apps"] encoding:NSUTF8StringEncoding error:nil];
		if ([all hasPrefix:[NSString stringWithFormat:@"key %@\n", info[@"LinoxsKey"]]])
			return env;
	}
	return nil;
}

/* The environment's directory, and linoxs, whether linoxs gui started us or
 * the Dock did */
NSString *app_env(void)
{
	char **a = window_argv;

	if (a && a[1] && a[2] && a[3] && a[4] && a[5] && a[6])
		return @(a[5]);
	return app_info() ? my_env(app_info()) : nil;
}

NSString *app_linoxs(void)
{
	char **a = window_argv;

	if (a && a[1] && a[2] && a[3] && a[4] && a[5] && a[6])
		return @(a[6]);
	return app_info()[@"LinoxsCommand"];
}

/*
 * Start `linoxs gui` for the program, which is otherwise the one to start us.
 * OPENING: we were started to open files: the program waits for them (W_RUN).
 * It sends us the memory's descriptor. FD: from it, to it, memory (-1: it has
 * failed, see app_failed).
 */
void app_launch(int fd[3], BOOL opening)
{
	NSDictionary *info = app_info();
	NSString *env = my_env(info);
	NSString *home = env.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	NSMutableArray<NSString *> *a = [@[ info[@"LinoxsCommand"], @"gui" ] mutableCopy];
	const char *argv[256] = { 0 };
	int in[2], out[2], s[2], n = 0;
	posix_spawn_file_actions_t f;
	posix_spawnattr_t at;
	char fds[64];

	child_says = tmpfile();
	fd[0] = fd[1] = fd[2] = -1;
	if (!child_says)
		return;
	if (!env) {
		fprintf(child_says, "Its Linux environment is not there any more.\n");
		return;
	}
	renew(info);
	[a addObjectsFromArray:info[@"LinoxsOptions"]];
	if (opening)
		[a addObjectsFromArray:@[ @"-e", @"LINOXS_OPEN_WAIT=1" ]];
	[a addObject:env.lastPathComponent];
	[a addObjectsFromArray:info[@"LinoxsProgram"]];
	for (NSString *x in a)
		if (n < 255)
			argv[n++] = x.UTF8String;
	if (pipe(in) || pipe(out) || socketpair(AF_UNIX, SOCK_STREAM, 0, s))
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

/*
 * W_SPLIT: a program that another started has connected, one with its own
 * entry; the machine holds it. Start `linoxs gui -e LINOXS_ADOPT=PATH NAME
 * WORDS...` for it, as for this one, whose relay takes it: it is then its
 * own Mac app, with its own name and icon in the Dock. P: PATH, then the
 * words, each with its 0. NO: it stays with us.
 */
BOOL split_start(const char *p, size_t len)
{
	NSMutableArray<NSString *> *w = [NSMutableArray new];
	for (size_t at = 0; at < len;) {
		size_t n = strnlen(p + at, len - at);
		NSString *x = [[NSString alloc] initWithBytes:p + at length:n encoding:NSUTF8StringEncoding];
		if (!x)
			return NO;
		[w addObject:x];
		at += n + 1;
	}
	if (w.count < 2 || ![w[0] hasPrefix:@"/tmp/.linoxs-split-"])
		return NO;
	NSString *linoxs = nil, *env = nil;
	NSMutableArray<NSString *> *options = [NSMutableArray new];
	char **a = window_argv;
	if (a && a[1] && a[2] && a[3] && a[4] && a[5] && a[6]) {	/* from linoxs gui */
		linoxs = @(a[6]);
		env = @(a[5]);
		for (char **o = a + 7; *o; o++)
			[options addObject:@(*o) ?: @""];
	} else if (app_info()) {					/* from the Dock */
		linoxs = app_info()[@"LinoxsCommand"];
		env = my_env(app_info());
		[options addObjectsFromArray:app_info()[@"LinoxsOptions"] ?: @[]];
	}
	if (!linoxs || !env)
		return NO;
	/* Tests: the new one's commands from LINOXS_SPLIT_TEST, or none at all */
	const char *test = getenv("LINOXS_WINDOW_TEST"), *split_test = getenv("LINOXS_SPLIT_TEST");
	if (test && !split_test)
		return NO;
	NSMutableArray<NSString *> *args = [@[ linoxs, @"gui" ] mutableCopy];
	[args addObjectsFromArray:options];
	[args addObjectsFromArray:@[ @"-e", [@"LINOXS_ADOPT=" stringByAppendingString:w[0]], env.lastPathComponent ]];
	[args addObjectsFromArray:[w subarrayWithRange:NSMakeRange(1, w.count - 1)]];

	const char *argv[300] = { 0 };
	for (NSUInteger i = 0; i < args.count && i < 299; i++)
		argv[i] = args[i].fileSystemRepresentation;
	NSString *home = env.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
	NSMutableArray<NSString *> *e = [NSMutableArray new];
	for (char **v = environ; *v; v++)
		if (strncmp(*v, "LINOXS_WINDOW_TEST=", 19) && strncmp(*v, "LINOXS_HOME=", 12) && strncmp(*v, "LINOXS_GUI_FDS=", 15))
			[e addObject:@(*v)];
	[e addObject:[@"LINOXS_HOME=" stringByAppendingString:home]];
	if (split_test)
		[e addObject:[@"LINOXS_WINDOW_TEST=" stringByAppendingString:@(split_test)]];
	const char *envp[512] = { 0 };
	for (NSUInteger i = 0; i < e.count && i < 511; i++)
		envp[i] = e[i].UTF8String;

	posix_spawn_file_actions_t f;
	posix_spawnattr_t at;
	pid_t pid;
	posix_spawn_file_actions_init(&f);
	for (int i = 0; i < 3; i++)
		posix_spawn_file_actions_addopen(&f, i, "/dev/null", O_RDWR, 0);
	if (split_test)		/* its answers, for the test */
		posix_spawn_file_actions_addopen(&f, 1, [@(split_test) stringByAppendingString:@".out"].fileSystemRepresentation,
						 O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (split_test)
		posix_spawn_file_actions_addopen(&f, 2, [@(split_test) stringByAppendingString:@".err"].fileSystemRepresentation,
						 O_WRONLY | O_CREAT | O_APPEND, 0600);
	posix_spawnattr_init(&at);
	posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSID);
	int r = posix_spawn(&pid, argv[0], &f, &at, (char **)argv, (char **)envp);
	posix_spawn_file_actions_destroy(&f);
	posix_spawnattr_destroy(&at);
	if (r)
		return NO;
	/* nobody else waits for it */
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
		int st;
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	});
	return YES;
}
