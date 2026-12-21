// SPDX-License-Identifier: GPL-2.0
/* The Mac's own browser, for a link-less "open the browser" from Linux. Apart
 * from env.c, as CoreServices' names clash with ours. */
#include <CoreServices/CoreServices.h>
#include "env.h"

int default_browser(char *path, size_t n)
{
	CFURLRef web = CFURLCreateWithBytes(NULL, (const UInt8 *)"https://", 8, kCFStringEncodingUTF8, NULL);
	CFURLRef app = web ? LSCopyDefaultApplicationURLForURL(web, kLSRolesViewer, NULL) : NULL;
	int ok = app && CFURLGetFileSystemRepresentation(app, true, (UInt8 *)path, (CFIndex)n);

	if (app)
		CFRelease(app);
	if (web)
		CFRelease(web);
	return ok ? 0 : -1;
}
