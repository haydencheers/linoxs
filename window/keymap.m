// SPDX-License-Identifier: GPL-2.0
/*
 * The Mac's keyboard layout, as the XKB text that Wayland programs read: so
 * every key types what is printed on it, with Option's characters and dead
 * keys too.
 */
#import "window.h"
#import <Carbon/Carbon.h>

/* macOS's key numbers to Linux's (linux/input-event-codes.h); 0: none */
static const unsigned char keys[128] = {
	[0] = 30, 31, 32, 33, 35, 34, 44, 45, 46, 47, 86, 48, 16, 17, 18, 19, 21, 20, 2, 3, 4, 5, 7, 6, 13, 10, 8, 12,
	9, 11, 27, 24, 22, 26, 23, 25, 28, 38, 36, 40, 37, 39, 43, 51, 53, 49, 50, 52, 15, 57, 41, 14,
	[53] = 1, [54] = 97, [55] = 29, [56] = 42, [57] = 58, [58] = 56, [59] = 29, [60] = 54, [61] = 100, [62] = 97,
	[65] = 83, [67] = 55, [69] = 78, [71] = 69, [75] = 98, [76] = 96, [78] = 74, [81] = 117,
	[82] = 82, 79, 80, 81, 75, 76, 77, 71, [91] = 72, 73, [93] = 124, 89,
	[96] = 63, 64, 65, 61, 66, 67, [103] = 87, [109] = 68, [111] = 88,
	[114] = 110, 102, 104, 111, 62, 107, 60, 109, 59, 105, 106, 108, 103,
};

int linux_key(int mac) { return mac >= 0 && mac < 128 ? keys[mac] : 0; }

/* Keys with the same meaning in every layout, by Linux's numbers */
static const struct { int key; const char *sym; } fixed[] = {
	{ 1, "Escape" }, { 14, "BackSpace" }, { 15, "Tab, ISO_Left_Tab" }, { 28, "Return" }, { 57, "space" },
	{ 29, "Control_L" }, { 97, "Control_R" }, { 42, "Shift_L" }, { 54, "Shift_R" }, { 56, "Alt_L" },
	{ 100, "Alt_R" }, { 58, "Caps_Lock" }, { 125, "Super_L" },
	{ 59, "F1" }, { 60, "F2" }, { 61, "F3" }, { 62, "F4" }, { 63, "F5" }, { 64, "F6" }, { 65, "F7" },
	{ 66, "F8" }, { 67, "F9" }, { 68, "F10" }, { 87, "F11" }, { 88, "F12" },
	{ 102, "Home" }, { 103, "Up" }, { 104, "Prior" }, { 105, "Left" }, { 106, "Right" }, { 107, "End" },
	{ 108, "Down" }, { 109, "Next" }, { 110, "Insert" }, { 111, "Delete" },
	{ 69, "Clear" }, { 96, "KP_Enter" }, { 98, "KP_Divide" }, { 55, "KP_Multiply" }, { 74, "KP_Subtract" },
	{ 78, "KP_Add" }, { 83, "KP_Decimal" }, { 117, "KP_Equal" }, { 82, "KP_0" }, { 79, "KP_1" }, { 80, "KP_2" },
	{ 81, "KP_3" }, { 75, "KP_4" }, { 76, "KP_5" }, { 77, "KP_6" }, { 71, "KP_7" }, { 72, "KP_8" }, { 73, "KP_9" },
};
#define NFIXED (sizeof(fixed) / sizeof(*fixed))

static BOOL is_fixed(int key)
{
	for (size_t i = 0; i < NFIXED; i++)
		if (fixed[i].key == key)
			return YES;
	return NO;
}

int is_text_key(int mac) { return linux_key(mac) && (mac == 49 || !is_fixed(linux_key(mac))); }

static NSString *sym(const UCKeyboardLayout *l, int mac, UInt32 mods)
{
	static const struct { unichar c; const char *name; } dead[] = {
		{ '`', "dead_grave" }, { 0xb4, "dead_acute" }, { '\'', "dead_acute" }, { '^', "dead_circumflex" },
		{ 0x2c6, "dead_circumflex" }, { '~', "dead_tilde" }, { 0x2dc, "dead_tilde" }, { 0xa8, "dead_diaeresis" },
		{ '"', "dead_diaeresis" }, { 0xb8, "dead_cedilla" }, { 0x2c7, "dead_caron" }, { 0x2d8, "dead_breve" },
		{ 0x2d9, "dead_abovedot" }, { 0x2da, "dead_abovering" }, { 0x2db, "dead_ogonek" }, { 0xaf, "dead_macron" },
	};
	UInt32 state = 0;
	UniChar c[8];
	UniCharCount n = 0;

	if (UCKeyTranslate(l, (UInt16)mac, kUCKeyActionDown, mods, LMGetKbdType(), 0, &state, 8, &n, c))
		return @"NoSymbol";
	if (!n && state) {
		UCKeyTranslate(l, 49, kUCKeyActionDown, 0, LMGetKbdType(), 0, &state, 8, &n, c);
		for (size_t i = 0; n && i < sizeof(dead) / sizeof(*dead); i++)
			if (dead[i].c == c[0])
				return @(dead[i].name);
	}
	if (!n || c[0] < 0x20 || c[0] == 0x7f || (c[0] >= 0xe000 && c[0] < 0xf900))
		return @"NoSymbol";
	uint32_t u = c[0];
	if (n > 1 && CFStringIsSurrogateHighCharacter(c[0]))
		u = CFStringGetLongCharacterForSurrogatePair(c[0], c[1]);
	return [NSString stringWithFormat:@"U%04X", u];
}

NSData *keymap(void)
{
	TISInputSourceRef src = TISCopyCurrentKeyboardLayoutInputSource();
	CFDataRef data = src ? TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData) : NULL;
	const UCKeyboardLayout *l = data ? (const void *)CFDataGetBytePtr(data) : NULL;
	NSMutableString *codes = [NSMutableString new], *syms = [NSMutableString new];
	BOOL seen[256] = { 0 };

	for (size_t i = 0; i < NFIXED; i++) {
		seen[fixed[i].key] = YES;
		[codes appendFormat:@"<K%d> = %d;\n", fixed[i].key, fixed[i].key + 8];
		[syms appendFormat:@"key <K%d> { [ %s ] };\n", fixed[i].key, fixed[i].sym];
	}
	for (int m = 0; l && m < 128; m++) {
		int k = keys[m];
		if (!k || seen[k])
			continue;
		seen[k] = YES;
		NSString *a = sym(l, m, 0), *b = sym(l, m, shiftKey >> 8);
		BOOL letter = [sym(l, m, alphaLock >> 8) isEqual:b] && ![a isEqual:b];
		[codes appendFormat:@"<K%d> = %d;\n", k, k + 8];
		[syms appendFormat:@"key <K%d> { type = \"%s\", [ %@, %@, %@, %@ ] };\n", k, letter ? "MAC_LETTER" : "MAC_KEY",
			a, b, sym(l, m, optionKey >> 8), sym(l, m, (optionKey | shiftKey) >> 8)];
	}
	if (src)
		CFRelease(src);
	NSString *t = [NSString stringWithFormat:@"xkb_keymap {\n"
		"xkb_keycodes \"mac\" {\nminimum = 8;\nmaximum = 255;\n%@};\n"
		"xkb_types \"mac\" {\n"
		"virtual_modifiers Alt, Super, LevelThree;\n"
		"type \"ONE_LEVEL\" { modifiers = none; level_name[Level1] = \"Any\"; };\n"
		"type \"TWO_LEVEL\" { modifiers = Shift; map[Shift] = Level2; level_name[Level1] = \"Base\"; level_name[Level2] = \"Shift\"; };\n"
		"type \"ALPHABETIC\" { modifiers = Shift+Lock; map[Shift] = Level2; map[Lock] = Level2; level_name[Level1] = \"Base\"; level_name[Level2] = \"Caps\"; };\n"
		"type \"KEYPAD\" { modifiers = Shift; map[Shift] = Level2; level_name[Level1] = \"Base\"; level_name[Level2] = \"Shift\"; };\n"
		"type \"MAC_KEY\" { modifiers = Shift+Mod5; map[Shift] = Level2; map[Mod5] = Level3; map[Shift+Mod5] = Level4;\n"
		"level_name[Level1] = \"Base\"; level_name[Level2] = \"Shift\"; level_name[Level3] = \"Option\"; level_name[Level4] = \"Shift Option\"; };\n"
		"type \"MAC_LETTER\" { modifiers = Shift+Lock+Mod5; map[Shift] = Level2; map[Lock] = Level2; map[Shift+Lock] = Level2;\n"
		"map[Mod5] = Level3; map[Lock+Mod5] = Level3; map[Shift+Mod5] = Level4; map[Shift+Lock+Mod5] = Level4;\n"
		"level_name[Level1] = \"Base\"; level_name[Level2] = \"Shift\"; level_name[Level3] = \"Option\"; level_name[Level4] = \"Shift Option\"; };\n"
		"};\n"
		"xkb_compatibility \"mac\" {\nvirtual_modifiers Alt, Super, LevelThree;\n"
		"interpret Alt_L+AnyOf(all) { virtualModifier = Alt; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
		"interpret Super_L+AnyOf(all) { virtualModifier = Super; action = SetMods(modifiers=modMapMods,clearLocks); };\n"
		"interpret Caps_Lock+AnyOf(all) { action = LockMods(modifiers=Lock); };\n"
		"interpret Any+AnyOf(all) { action = SetMods(modifiers=modMapMods,clearLocks); };\n};\n"
		"xkb_symbols \"mac\" {\nname[group1] = \"Mac\";\n%@"
		"modifier_map Shift { <K42>, <K54> };\nmodifier_map Lock { <K58> };\nmodifier_map Control { <K29>, <K97> };\n"
		"modifier_map Mod1 { <K56>, <K100> };\nmodifier_map Mod4 { <K125> };\n};\n};\n", codes, syms];
	NSMutableData *d = [t dataUsingEncoding:NSUTF8StringEncoding].mutableCopy;
	[d increaseLengthBy:1];
	return d;
}

int key_for(unichar want)
{
	TISInputSourceRef in = TISCopyCurrentKeyboardLayoutInputSource();
	CFDataRef d = in ? TISGetInputSourceProperty(in, kTISPropertyUnicodeKeyLayoutData) : NULL;
	int found = -1;

	for (int i = 0; d && i < 50 && found < 0; i++) {
		UInt32 state = 0;
		UniChar c[8];
		UniCharCount n = 0;
		/* with Cmd, as layouts for other scripts have Latin letters then */
		if (!UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(d), (UInt16)i, kUCKeyActionDown, cmdKey >> 8,
				    LMGetKbdType(), 0, &state, 8, &n, c) && n && c[0] == want)
			found = i;
	}
	if (in)
		CFRelease(in);
	return found;
}
