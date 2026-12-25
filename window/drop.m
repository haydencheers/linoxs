// SPDX-License-Identifier: GPL-2.0
/*
 * Files between the Mac and the machine, for drags and for files opened from
 * the Dock or the Finder (decision 0013, "Drags and files").
 *
 * A Mac file in a folder that the environment shares (-v) is there already,
 * under another path. For any other, its folder (a folder: itself) is shared
 * with the machine from then on, at the same path, with linoxs share
 * (decision 0023): what a program saves, also as a new file renamed over the
 * old, is in the Mac's file. Only where that would give it too much, the
 * whole disk, home folder or /Users, or if linoxs share cannot, is the file
 * copied into ~/Dropped instead, with linoxs cp: the relay picks names that
 * are free there (W_DROP), as the program's user. The other way, a Linux file that is in no shared folder is a file
 * promise, which the Finder has written by linoxs cp when it is dropped.
 *
 * A Linux drag (mac.m) is the Mac's own drag, so that it can end in any
 * window, also of another Linux program, which has its own linoxs-window.
 * On the pasteboard, under org.linoxs.drag: the environment and what the
 * program gave of each of its types; the Mac's own types too.
 */
#import "window.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

NSPasteboardType const linoxs_drag_type = @"org.linoxs.drag";

/* ---- the environment's shared folders ---- */

/* PATH as realpath(3) gives it, as linoxs does: stringByResolvingSymlinksInPath
 * makes /private/var/x /var/x, which is not where the machine has it */
static NSString *real(NSString *path)
{
	char buf[PATH_MAX];

	if (realpath(path.fileSystemRepresentation, buf))
		return [NSFileManager.defaultManager stringWithFileSystemRepresentation:buf length:strlen(buf)];
	return path.stringByStandardizingPath;
}

/* [Mac's path, Linux's path] of each -v */
static NSArray<NSArray<NSString *> *> *shares(void)
{
	static NSArray *all;
	NSString *env = app_env();

	if (all || !env)
		return all ?: @[];
	NSMutableArray *a = [NSMutableArray new];
	NSString *s = [NSString stringWithContentsOfFile:[env stringByAppendingString:@"/options"]
						encoding:NSUTF8StringEncoding error:nil];
	NSArray<NSString *> *lines = [s componentsSeparatedByString:@"\n"];
	for (NSUInteger i = 0; i + 1 < lines.count; i += 2) {
		NSArray<NSString *> *v = [lines[i + 1] componentsSeparatedByString:@":"];
		if (![lines[i] isEqual:@"-v"] || v.count < 2 || ![v[0] hasPrefix:@"/"] || ![v[1] hasPrefix:@"/"])
			continue;
		[a addObject:@[ real(v[0]), v[1].stringByStandardizingPath ]];
	}
	return all = a;
}

static NSString *under(NSString *path, NSString *from, NSString *to)
{
	if ([path isEqual:from])
		return to;
	if ([from isEqual:@"/"])
		from = @"";
	if (![path hasPrefix:[from stringByAppendingString:@"/"]])
		return nil;
	return [[to isEqual:@"/"] ? @"" : to stringByAppendingString:[path substringFromIndex:from.length]];
}

/* Folders given with linoxs share, at the same path; any thread */
static NSMutableArray<NSString *> *granted;

static NSArray<NSArray<NSString *> *> *all_shares(void)
{
	NSMutableArray *a = [shares() mutableCopy];
	@synchronized(NSApp) {
		for (NSString *g in granted)
			[a addObject:@[ g, g ]];
	}
	return a;
}

/* Where a Mac file is in the machine, if it is in a shared folder */
NSString *linux_path_for(NSString *mac)
{
	mac = real(mac);
	for (NSArray<NSString *> *s in all_shares()) {
		NSString *p = under(mac, s[0], s[1]);
		if (p)
			return p;
	}
	return nil;
}

NSString *mac_path_for(NSString *linux)
{
	for (NSArray<NSString *> *s in all_shares()) {
		NSString *p = under(linux.stringByStandardizingPath, s[1], s[0]);
		if (p)
			return p;
	}
	return nil;
}

/* ---- linoxs cp ---- */

/* Runs linoxs with ARGS and EXTRA in its environment; its status. Not on the
 * main thread: it may take a while. */
static int run_linoxs(NSArray<NSString *> *args, NSString *extra)
{
	NSString *env = app_env(), *linoxs = app_linoxs();
	const char *argv[16] = { 0 }, *envp[1024] = { 0 };
	int n = 0, k = 0, st = -1;
	posix_spawn_file_actions_t f;
	pid_t pid;

	if (!env || !linoxs)
		return -1;
	argv[n++] = linoxs.fileSystemRepresentation;
	/* cp and share of an environment are env's (decision 0028); a
	 * container, which has an ID, takes them bare */
	if (![NSFileManager.defaultManager fileExistsAtPath:[env stringByAppendingPathComponent:@"id"]])
		argv[n++] = "environment";
	for (NSString *a in args)
		if (n < 15)
			argv[n++] = a.fileSystemRepresentation;
	NSString *home = [@"LINOXS_HOME=" stringByAppendingString:env.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent];
	for (char **v = environ; *v && k < 1000; v++)
		if (strncmp(*v, "LINOXS_HOME=", 12) && strncmp(*v, "LINOXS_WINDOW_TEST=", 19) && strncmp(*v, "LINOXS_GUI_FDS=", 15))
			envp[k++] = *v;
	envp[k++] = home.UTF8String;
	if (extra)
		envp[k++] = extra.UTF8String;
	posix_spawn_file_actions_init(&f);
	posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_addopen(&f, 1, "/dev/null", O_WRONLY, 0);
	if (!posix_spawn(&pid, argv[0], &f, NULL, (char **)argv, (char **)envp))
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	posix_spawn_file_actions_destroy(&f);
	return st;
}

static NSString *env_name(void)
{
	return app_env().lastPathComponent;
}

/* A Linux file or folder to the Mac, as AT, which is not there yet */
BOOL copy_out(NSString *linux, NSString *at)
{
	return run_linoxs(@[ @"cp", [NSString stringWithFormat:@"%@:%@", env_name(), linux], at ], nil) == 0;
}

/* ---- Mac files into the machine ---- */

static NSMutableDictionary<NSNumber *, void (^)(NSArray<NSString *> *)> *asked;

/* W_DROP from the machine: "UID:GID", then a path for each */
void drop_reply(uint32_t ident, const char *p, size_t len)
{
	NSMutableArray<NSString *> *a = [NSMutableArray new];

	for (size_t at = 0; at < len;) {
		size_t n = strnlen(p + at, len - at);
		[a addObject:[[NSString alloc] initWithBytes:p + at length:n encoding:NSUTF8StringEncoding] ?: @""];
		at += n + 1;
	}
	void (^then)(NSArray<NSString *> *) = asked[@(ident)];
	[asked removeObjectForKey:@(ident)];
	if (then)
		then(a);
}

static void copy_in(NSArray<NSURL *> *files, void (^done)(NSArray<NSString *> *));
static void bring_in_how(NSArray<NSURL *> *files, BOOL share, void (^done)(NSArray<NSString *> *));

/* The folder to share for a Mac file, if that is not too much */
static NSString *folder_for(NSURL *u)
{
	NSNumber *dir = nil;
	NSString *p = real(u.path);
	NSString *home = real(NSHomeDirectory());

	[u getResourceValue:&dir forKey:NSURLIsDirectoryKey error:nil];
	if (!dir.boolValue)
		p = p.stringByDeletingLastPathComponent;
	if (p.pathComponents.count < 3 || [p isEqual:home] || [p isEqual:home.stringByDeletingLastPathComponent] ||
	    [p.stringByDeletingLastPathComponent isEqual:@"/Volumes"] ||
	    [p isEqual:@"/private/tmp"] || [p isEqual:@"/private/var"])
		return nil;	/* "/", "/Users", "/Volumes/X" and the like */
	return p;
}

/*
 * Where the Mac's FILES are in the machine: in a shared folder, one shared
 * now, or copied into ~/Dropped. DONE has the paths of those that are, on
 * the main thread.
 */
void bring_in(NSArray<NSURL *> *files, void (^done)(NSArray<NSString *> *))
{
	bring_in_how(files, YES, done);
}

/* SHARE: NO for files that are only for now (another program's promise) */
static void bring_in_how(NSArray<NSURL *> *files, BOOL share, void (^done)(NSArray<NSString *> *))
{
	NSMutableOrderedSet<NSString *> *want = [NSMutableOrderedSet new];

	for (NSURL *u in files) {
		NSString *f = share && u.isFileURL && !linux_path_for(u.path) ? folder_for(u) : nil;
		if (f)
			[want addObject:f];
	}
	if (!want.count) {
		copy_in(files, done);
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		for (NSString *f in want)
			if (!run_linoxs(@[ @"share", env_name(), f ], nil))
				@synchronized(NSApp) {
					if (!granted)
						granted = [NSMutableArray new];
					[granted addObject:f];
				}
		dispatch_async(dispatch_get_main_queue(), ^{ copy_in(files, done); });
	});
}

/* The rest: copied */
static void copy_in(NSArray<NSURL *> *files, void (^done)(NSArray<NSString *> *))
{
	static uint32_t next;
	NSMutableArray *paths = [NSMutableArray new];
	NSMutableArray<NSNumber *> *copies = [NSMutableArray new];
	NSMutableData *names = [NSMutableData new];

	for (NSURL *u in files) {
		NSString *p = u.isFileURL ? linux_path_for(u.path) : nil;
		[paths addObject:p ?: NSNull.null];
		if (p || !u.isFileURL || !u.path.lastPathComponent.length)
			continue;
		NSNumber *dir = nil;
		[u getResourceValue:&dir forKey:NSURLIsDirectoryKey error:nil];
		const char *name = u.path.lastPathComponent.fileSystemRepresentation;
		[names appendBytes:dir.boolValue ? "d" : "f" length:1];
		[names appendBytes:name length:strlen(name) + 1];
		[copies addObject:@(paths.count - 1)];
	}
	void (^finish)(void) = ^{
		NSMutableArray *got = [NSMutableArray new];
		for (id p in paths)
			if (p != NSNull.null)
				[got addObject:p];
		done(got);
	};
	if (!copies.count) {
		finish();
		return;
	}
	if (!asked)
		asked = [NSMutableDictionary new];
	uint32_t ident = ++next;
	__block BOOL answered = NO;
	asked[@(ident)] = ^(NSArray<NSString *> *reply) {
		answered = YES;
		if (reply.count != copies.count + 1) {
			finish();
			return;
		}
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			NSString *owner = [@"LINOXS_CP_OWNER=" stringByAppendingString:reply[0]];
			for (NSUInteger i = 0; i < copies.count; i++) {
				NSUInteger at = copies[i].unsignedIntegerValue;
				NSString *to = reply[i + 1], *from = ((NSURL *)files[at]).path;
				NSNumber *dir = nil;
				[files[at] getResourceValue:&dir forKey:NSURLIsDirectoryKey error:nil];
				if (!to.length)
					continue;
				if (dir.boolValue)
					from = [from stringByAppendingString:@"/."];	/* what is in it */
				if (!run_linoxs(@[ @"cp", from, [NSString stringWithFormat:@"%@:%@", env_name(), to] ], owner))
					paths[at] = to;
			}
			dispatch_async(dispatch_get_main_queue(), finish);
		});
	};
	channel_send(W_DROP, ident, 0, names.bytes, names.length);
	/* An older relay does not answer */
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
		if (!answered)
			drop_reply(ident, NULL, 0);
	});
}

static NSString *uri_of(NSString *path)
{
	return [NSURL fileURLWithPath:path].absoluteString;
}

/* ---- files opened from the Dock or the Finder ---- */

BOOL program_waits;		/* main.m: started to open files, the program waits for them */

/* The words to run for PATHS, from Exec, each word with its 0; one W_RUN each,
 * as %f and %u take one file */
static NSArray<NSData *> *commands(NSArray<NSString *> *exec, NSArray<NSString *> *paths)
{
	BOOL all = NO, one = NO;

	for (NSString *w in exec) {
		all |= [w isEqual:@"%F"] || [w isEqual:@"%U"];
		one |= [w containsString:@"%f"] || [w containsString:@"%u"];
	}
	NSMutableArray<NSData *> *out = [NSMutableArray new];
	NSArray *groups = !all && one ? paths : @[ paths ];
	for (id g in groups) {
		NSArray<NSString *> *these = [g isKindOfClass:NSArray.class] ? g : @[ g ];
		NSMutableData *d = [NSMutableData new];
		void (^add)(NSString *) = ^(NSString *w) { [d appendBytes:w.UTF8String length:strlen(w.UTF8String) + 1]; };
		BOOL used = NO;
		for (NSString *w in exec) {
			if ([w isEqual:@"%F"] || [w isEqual:@"%U"]) {
				for (NSString *p in these)
					add([w isEqual:@"%F"] ? p : uri_of(p));
				used = YES;
			} else if ([w containsString:@"%f"] || [w containsString:@"%u"]) {
				NSString *p = these.firstObject;
				add([[w stringByReplacingOccurrencesOfString:@"%f" withString:p]
					stringByReplacingOccurrencesOfString:@"%u" withString:uri_of(p)]);
				used = YES;
			} else {
				add(w);
			}
		}
		if (!used)		/* Exec takes no files: most programs do anyway */
			for (NSString *p in these)
				add(p);
		[out addObject:d];
	}
	return out;
}

void open_files(NSArray<NSURL *> *urls)
{
	NSArray<NSString *> *exec = app_info()[@"LinoxsOpen"] ?: app_info()[@"LinoxsProgram"];

	bring_in(urls, ^(NSArray<NSString *> *paths) {
		if (paths.count && exec.count)
			for (NSData *d in commands(exec, paths))
				channel_send(W_RUN, 0, 0, d.bytes, d.length);
		else if (program_waits)
			channel_send(W_RUN, 0, 0, NULL, 0);	/* then its own */
		program_waits = NO;
	});
}

/* ---- a Linux drag, on the Mac's pasteboard ---- */

/* The files of a text/uri-list, as paths */
NSArray<NSString *> *uri_files(NSData *list)
{
	NSMutableArray *a = [NSMutableArray new];
	NSString *s = [[NSString alloc] initWithData:list encoding:NSUTF8StringEncoding];

	for (NSString *line in [s componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
		NSURL *u = [line hasPrefix:@"#"] ? nil : [NSURL URLWithString:line];
		if (u.isFileURL && u.path.length)
			[a addObject:u.path];
	}
	return a;
}

static NSArray<NSString *> *uri_others(NSData *list)
{
	NSMutableArray *a = [NSMutableArray new];
	NSString *s = [[NSString alloc] initWithData:list encoding:NSUTF8StringEncoding];

	for (NSString *line in [s componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
		NSURL *u = [line hasPrefix:@"#"] || !line.length ? nil : [NSURL URLWithString:line];
		if (u.scheme && !u.isFileURL)
			[a addObject:line];
	}
	return a;
}

/* Text, a file in a shared folder, or more types for the first item */
@interface Item : NSObject <NSPasteboardWriting> { @public
	NSURL *url;
	NSDictionary<NSString *, id> *extra;
}
@end
@implementation Item
- (NSArray<NSPasteboardType> *)writableTypesForPasteboard:(NSPasteboard *)pb
{
	NSMutableArray *t = [extra.allKeys mutableCopy] ?: [NSMutableArray new];
	if (url)
		[t insertObject:NSPasteboardTypeFileURL atIndex:0];
	return t;
}
- (id)pasteboardPropertyListForType:(NSPasteboardType)t
{
	if ([t isEqual:NSPasteboardTypeFileURL])
		return url.absoluteString;
	return extra[t];
}
@end

/* A Linux file, for the Finder: copied out when it is dropped */
@interface Promise : NSFilePromiseProvider { @public
	NSString *linux;
	NSDictionary<NSString *, id> *extra;
}
@end
@implementation Promise
- (NSArray<NSPasteboardType> *)writableTypesForPasteboard:(NSPasteboard *)pb
{
	return [[super writableTypesForPasteboard:pb] arrayByAddingObjectsFromArray:extra.allKeys ?: @[]];
}
- (id)pasteboardPropertyListForType:(NSPasteboardType)t
{
	return extra[t] ?: [super pasteboardPropertyListForType:t];
}
@end

@interface Promiser : NSObject <NSFilePromiseProviderDelegate> @end
@implementation Promiser
- (NSString *)filePromiseProvider:(NSFilePromiseProvider *)p fileNameForType:(NSString *)type
{
	return ((Promise *)p)->linux.lastPathComponent;
}
- (void)filePromiseProvider:(NSFilePromiseProvider *)p writePromiseToURL:(NSURL *)url completionHandler:(void (^)(NSError *))done
{
	BOOL ok = copy_out(((Promise *)p)->linux, url.path);
	done(ok ? nil : [NSError errorWithDomain:NSPOSIXErrorDomain code:EIO userInfo:nil]);
}
- (NSOperationQueue *)operationQueueForFilePromiseProvider:(NSFilePromiseProvider *)p
{
	static NSOperationQueue *q;
	if (!q) {
		q = [NSOperationQueue new];
		q.qualityOfService = NSQualityOfServiceUserInitiated;
	}
	return q;
}
@end

/*
 * What a Linux drag puts on the pasteboard: GOT has what its program gave of
 * each type that we asked for (drag_types), ACTIONS what it allows.
 */
NSArray<id<NSPasteboardWriting>> *drag_writers(NSDictionary<NSString *, NSData *> *got, uint32_t actions)
{
	static Promiser *promiser;
	NSMutableDictionary *extra = [NSMutableDictionary new];
	NSArray<NSString *> *files = got[@"text/uri-list"] ? uri_files(got[@"text/uri-list"]) : @[];
	NSArray<NSString *> *links = got[@"text/uri-list"] ? uri_others(got[@"text/uri-list"]) : @[];

	extra[linoxs_drag_type] = @{ @"env": app_env() ?: @"", @"mimes": got, @"actions": @(actions) };
	if (!files.count) {
		NSData *t = nil;
		for (NSString *m in @[ @"text/plain;charset=utf-8", @"UTF8_STRING", @"text/plain" ])
			t = t ?: got[m];
		NSString *s = t ? [[NSString alloc] initWithData:t encoding:NSUTF8StringEncoding] : nil;
		if (!s && links.count)
			s = [links componentsJoinedByString:@"\n"];
		if (s)
			extra[NSPasteboardTypeString] = s;
		if (links.count)
			extra[NSPasteboardTypeURL] = links[0];
		if (got[@"text/html"])
			extra[NSPasteboardTypeHTML] = got[@"text/html"];
		if (got[@"image/png"])
			extra[NSPasteboardTypePNG] = got[@"image/png"];
	}
	NSMutableArray *out = [NSMutableArray new];
	for (NSString *f in files) {
		NSString *mac = mac_path_for(f);
		NSDictionary *more = out.count ? nil : extra;
		if (mac) {
			Item *i = [Item new];
			i->url = [NSURL fileURLWithPath:mac];
			i->extra = more;
			[out addObject:i];
			continue;
		}
		if (!promiser)
			promiser = [Promiser new];
		UTType *t = [UTType typeWithFilenameExtension:f.pathExtension] ?: UTTypeData;
		Promise *p = [[Promise alloc] initWithFileType:(t.dynamic ? UTTypeData : t).identifier delegate:promiser];
		p->linux = f;
		p->extra = more;
		[out addObject:p];
	}
	if (!out.count) {
		Item *i = [Item new];
		i->extra = extra;
		[out addObject:i];
	}
	return out;
}

/* The types that a drag's program is asked for at once, of those it has */
NSArray<NSString *> *drag_types(NSArray<NSString *> *mimes)
{
	NSMutableArray *a = [NSMutableArray new];

	for (NSString *m in @[ @"text/uri-list", @"text/plain;charset=utf-8", @"UTF8_STRING", @"text/plain",
			       @"text/html", @"image/png", @"text/x-moz-url" ])
		if ([mimes containsObject:m])
			[a addObject:m];
	return a;
}

/* ---- a drag from elsewhere, onto a Linux window ---- */

@implementation Incoming
static NSArray *text_mimes(void)
{
	return @[ @"text/plain;charset=utf-8", @"text/plain", @"UTF8_STRING", @"STRING", @"TEXT" ];
}

+ (Incoming *)from:(NSPasteboard *)pb mask:(NSDragOperation)mask
{
	Incoming *in = [Incoming new];
	NSDictionary *fileOnly = @{ NSPasteboardURLReadingFileURLsOnlyKey: @YES };
	NSMutableOrderedSet *m = [NSMutableOrderedSet new];

	in->pb = pb;
	in->data = [NSMutableDictionary new];
	in->waiting = [NSMutableArray new];
	in->linoxs = [pb propertyListForType:linoxs_drag_type];
	if (![in->linoxs isKindOfClass:NSDictionary.class] || ![in->linoxs[@"mimes"] isKindOfClass:NSDictionary.class])
		in->linoxs = nil;
	in->same = in->linoxs && [in->linoxs[@"env"] isEqual:app_env()];
	BOOL files = [pb canReadObjectForClasses:@[ NSURL.class ] options:fileOnly] ||
		     [pb canReadObjectForClasses:@[ NSFilePromiseReceiver.class ] options:nil];
	if (in->linoxs) {
		[m addObjectsFromArray:[in->linoxs[@"mimes"] allKeys]];
		if (!in->same && !files)
			[m removeObject:@"text/uri-list"];
		in->actions = in->same ? [in->linoxs[@"actions"] unsignedIntValue] : 1;
	} else {
		in->actions = 1;	/* a copy: the Mac keeps its own */
		if (files) {
			[m addObject:@"text/uri-list"];
		} else {
			if ([pb availableTypeFromArray:@[ NSPasteboardTypeURL ]])
				[m addObjectsFromArray:@[ @"text/uri-list", @"text/x-moz-url" ]];
			if ([pb availableTypeFromArray:@[ NSPasteboardTypeString ]])
				[m addObjectsFromArray:text_mimes()];
			if ([pb availableTypeFromArray:@[ NSPasteboardTypeHTML ]])
				[m addObject:@"text/html"];
			if ([pb availableTypeFromArray:@[ NSPasteboardTypePNG, NSPasteboardTypeTIFF ]])
				[m addObject:@"image/png"];
		}
	}
	if (!(mask & NSDragOperationMove))
		in->actions &= ~2u;
	if (!(mask & (NSDragOperationCopy | NSDragOperationGeneric)))
		in->actions &= ~1u;
	in->mimes = m.array;
	return in;
}

static void write_pipe(NSData *d, uint32_t pipe)
{
	for (size_t at = 0, n; at < d.length; at += n) {
		n = MIN(d.length - at, (size_t)1 << 20);
		channel_send(W_WRITE, pipe, 0, (const char *)d.bytes + at, n);
	}
	channel_send(W_WRITE, pipe, 0, NULL, 0);
}

- (void)filesAre:(NSArray<NSString *> *)paths
{
	NSMutableString *s = [NSMutableString new];
	for (NSString *p in paths)
		[s appendFormat:@"%@\r\n", uri_of(p)];
	data[@"text/uri-list"] = [s dataUsingEncoding:NSUTF8StringEncoding];
	files_pending = NO;
	for (NSArray *w in waiting)
		[self send:w[0] to:[w[1] unsignedIntValue]];
	[waiting removeAllObjects];
	if (ready)
		ready();
	ready = nil;
}

/* Dropped: what it has is read now, while the drag's source is there */
- (void)take
{
	NSDictionary *fileOnly = @{ NSPasteboardURLReadingFileURLsOnlyKey: @YES };

	if (taken)
		return;
	taken = YES;
	if (linoxs) {
		[data addEntriesFromDictionary:linoxs[@"mimes"]];
		if (same)
			return;
		[data removeObjectForKey:@"text/uri-list"];
	} else {
		NSString *s = [pb stringForType:NSPasteboardTypeString];
		NSString *url = [pb stringForType:NSPasteboardTypeURL];
		if (url && ![NSURL URLWithString:url].isFileURL) {
			data[@"text/uri-list"] = [[url stringByAppendingString:@"\r\n"] dataUsingEncoding:NSUTF8StringEncoding];
			data[@"text/x-moz-url"] = [[NSString stringWithFormat:@"%@\n%@", url, s ?: url] dataUsingEncoding:NSUTF16LittleEndianStringEncoding];
			s = s ?: url;
		}
		for (NSString *m in s ? text_mimes() : @[])
			data[m] = [s dataUsingEncoding:NSUTF8StringEncoding];
		NSData *html = [pb dataForType:NSPasteboardTypeHTML];
		if (html)
			data[@"text/html"] = html;
		NSData *png = [pb dataForType:NSPasteboardTypePNG], *tiff = png ? nil : [pb dataForType:NSPasteboardTypeTIFF];
		if (tiff)
			png = [[NSBitmapImageRep imageRepWithData:tiff] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
		if (png)
			data[@"image/png"] = png;
	}
	if (![mimes containsObject:@"text/uri-list"] || data[@"text/uri-list"])
		return;
	/* Files: those of the Mac, or promised by another program */
	files_pending = YES;
	NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[ NSURL.class ] options:fileOnly];
	if (urls.count) {
		bring_in(urls, ^(NSArray<NSString *> *paths) { [self filesAre:paths]; });
		return;
	}
	NSArray<NSFilePromiseReceiver *> *promises = [pb readObjectsForClasses:@[ NSFilePromiseReceiver.class ] options:nil];
	NSString *tmp = [NSString stringWithFormat:@"%@linoxs-drop-%d-%u", NSTemporaryDirectory(), getpid(), arc4random()];
	NSMutableArray<NSURL *> *got = [NSMutableArray new];
	__block NSInteger left = 0;
	for (NSFilePromiseReceiver *r in promises)
		left += (NSInteger)MAX((NSUInteger)1, r.fileNames.count);
	if (!left || ![NSFileManager.defaultManager createDirectoryAtPath:tmp withIntermediateDirectories:YES attributes:nil error:nil]) {
		[self filesAre:@[]];
		return;
	}
	static NSOperationQueue *q;
	if (!q)
		q = [NSOperationQueue new];
	__block BOOL ended = NO;
	void (^end)(void) = ^{
		if (ended)
			return;
		ended = YES;
		bring_in_how(got, NO, ^(NSArray<NSString *> *paths) {
			[self filesAre:paths];
			[NSFileManager.defaultManager removeItemAtPath:tmp error:nil];
		});
	};
	for (NSFilePromiseReceiver *r in promises)
		[r receivePromisedFilesAtDestination:[NSURL fileURLWithPath:tmp] options:@{} operationQueue:q
					      reader:^(NSURL *file, NSError *e) {
			dispatch_async(dispatch_get_main_queue(), ^{
				if (!e && file)
					[got addObject:file];
				if (--left <= 0)
					end();
			});
		}];
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_SEC), dispatch_get_main_queue(), end);
}

/* What is asked for while the drag only hovers: file managers read the files
 * then, to say whether they take them, and keep the answer for the drop.
 * Nothing is shared or copied yet: these are the paths the files will have.
 * A file that will be copied into ~/Dropped instead has none to tell, so file
 * managers do not take it */
- (NSData *)hovering:(NSString *)mime
{
	if (same)
		return linoxs[@"mimes"][mime];
	if (![mime isEqual:@"text/uri-list"] || ![mimes containsObject:mime])
		return nil;
	NSMutableString *s = [NSMutableString new];
	for (NSURL *u in [pb readObjectsForClasses:@[ NSURL.class ]
					   options:@{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }]) {
		NSString *p = linux_path_for(u.path) ?: folder_for(u) ? real(u.path) : nil;
		if (!p)
			return nil;
		[s appendFormat:@"%@\r\n", uri_of(p)];
	}
	return s.length ? [s dataUsingEncoding:NSUTF8StringEncoding] : nil;
}

- (void)send:(NSString *)mime to:(uint32_t)pipe
{
	NSData *d = taken ? data[mime] : [self hovering:mime];

	if (!d && [mime isEqual:@"text/uri-list"] && files_pending) {
		[waiting addObject:@[ mime, @(pipe) ]];
		return;
	}
	if (!d && [text_mimes() containsObject:mime])
		for (NSString *m in text_mimes())
			d = d ?: data[m];
	write_pipe(d, pipe);
}
@end
