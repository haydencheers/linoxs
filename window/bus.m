// SPDX-License-Identifier: GPL-2.0
/*
 * D-Bus, as far as menus.m needs it, over the relay's connection (W_BUS).
 * Values: integers, booleans and doubles are NSNumber; strings, paths and
 * signatures NSString; arrays and structs NSArray; dictionaries NSDictionary;
 * a variant is a Var.
 */
#import "window.h"

@implementation Var
+ (Var *)of:(id)val as:(NSString *)sig
{
	Var *v = [Var new];
	v->val = val;
	v->sig = sig;
	return v;
}
@end

struct rd { const uint8_t *b; size_t at, len; BOOL bad; int deep; };

static size_t align_of(char c)
{
	switch (c) {
	case 'n': case 'q': return 2;
	case 'b': case 'i': case 'u': case 'a': case 's': case 'o': case 'h': return 4;
	case 'x': case 't': case 'd': case '(': case '{': return 8;
	}
	return 1;
}

/* After one complete type */
static const char *after(const char *s)
{
	if (*s == 'a')
		return after(s + 1);
	if (*s == '(' || *s == '{') {
		char end = *s == '(' ? ')' : '}';
		for (s++; *s && *s != end; )
			s = after(s);
	}
	return *s ? s + 1 : s;
}

static const uint8_t *raw(struct rd *r, size_t align, size_t n)
{
	size_t at = (r->at + align - 1) / align * align;

	if (r->bad || at > r->len || n > r->len - at) {
		r->bad = YES;
		return NULL;
	}
	r->at = at + n;
	return r->b + at;
}

static uint32_t rd_u32(struct rd *r)
{
	const uint8_t *p = raw(r, 4, 4);
	uint32_t v = 0;

	if (p)
		memcpy(&v, p, 4);
	return v;
}

static NSString *rd_text(struct rd *r, size_t n)
{
	const uint8_t *p = raw(r, 1, n + 1);

	return (p ? [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding] : nil) ?: @"";
}

static id rd_value(struct rd *r, const char *s)
{
	const uint8_t *p;

	if (r->deep > 60)
		r->bad = YES;
	if (r->bad)
		return NSNull.null;
#define NUMBER(t) ({ t v_ = 0; if ((p = raw(r, sizeof(t), sizeof(t)))) memcpy(&v_, p, sizeof(t)); @(v_); })
	switch (*s) {
	case 'y': return NUMBER(uint8_t);
	case 'n': return NUMBER(int16_t);
	case 'q': return NUMBER(uint16_t);
	case 'i': return NUMBER(int32_t);
	case 'u': case 'h': return NUMBER(uint32_t);
	case 'b': return @((BOOL)!!rd_u32(r));
	case 'x': return NUMBER(int64_t);
	case 't': return NUMBER(uint64_t);
	case 'd': return NUMBER(double);
	case 's': case 'o': return rd_text(r, rd_u32(r));
	case 'g': p = raw(r, 1, 1); return rd_text(r, p ? *p : 0);
	case 'v': {
		p = raw(r, 1, 1);
		NSString *sig = rd_text(r, p ? *p : 0);
		r->deep++;
		Var *v = [Var of:rd_value(r, sig.UTF8String) as:sig];
		r->deep--;
		return v;
	}
	case '(': {
		NSMutableArray *a = [NSMutableArray new];
		raw(r, 8, 0);
		r->deep++;
		for (s++; *s && *s != ')' && !r->bad; s = after(s))
			[a addObject:rd_value(r, s)];
		r->deep--;
		return a;
	}
	case 'a': {
		uint32_t n = rd_u32(r);
		raw(r, align_of(s[1]), 0);
		if (r->bad || n > r->len - r->at) {
			r->bad = YES;
			return NSNull.null;
		}
		size_t end = r->at + n;
		NSMutableArray *a = [NSMutableArray new];
		NSMutableDictionary *d = [NSMutableDictionary new];
		r->deep++;
		while (r->at < end && !r->bad) {
			if (s[1] == '{') {
				raw(r, 8, 0);
				id k = rd_value(r, s + 2);
				d[k] = rd_value(r, after(s + 2));
			} else {
				[a addObject:rd_value(r, s + 1)];
			}
		}
		r->deep--;
		return s[1] == '{' ? d : a;
	}
	}
	r->bad = YES;
	return NSNull.null;
}

static void wr_pad(NSMutableData *d, size_t n)
{
	while (d.length % n)
		[d appendBytes:"" length:1];
}

static void wr_u32(NSMutableData *d, uint32_t v)
{
	wr_pad(d, 4);
	[d appendBytes:&v length:4];
}

static void wr_value(NSMutableData *d, const char *s, id v)
{
	switch (*s) {
	case 'y': { uint8_t x = [v unsignedCharValue]; [d appendBytes:&x length:1]; return; }
	case 'n': case 'q': { uint16_t x = [v unsignedShortValue]; wr_pad(d, 2); [d appendBytes:&x length:2]; return; }
	case 'i': case 'u': wr_u32(d, (uint32_t)[v longLongValue]); return;
	case 'b': wr_u32(d, [v boolValue]); return;
	case 'x': case 't': { uint64_t x = [v unsignedLongLongValue]; wr_pad(d, 8); [d appendBytes:&x length:8]; return; }
	case 'd': { double x = [v doubleValue]; wr_pad(d, 8); [d appendBytes:&x length:8]; return; }
	case 's': case 'o': {
		const char *t = [v UTF8String];
		wr_u32(d, (uint32_t)strlen(t));
		[d appendBytes:t length:strlen(t) + 1];
		return;
	}
	case 'g': {
		const char *t = [v UTF8String];
		uint8_t n = (uint8_t)strlen(t);
		[d appendBytes:&n length:1];
		[d appendBytes:t length:(size_t)n + 1];
		return;
	}
	case 'v': {
		Var *x = v;
		wr_value(d, "g", x->sig);
		wr_value(d, x->sig.UTF8String, x->val);
		return;
	}
	case '(': {
		NSUInteger i = 0;
		wr_pad(d, 8);
		for (s++; *s && *s != ')'; s = after(s))
			wr_value(d, s, v[i++]);
		return;
	}
	case 'a': {
		wr_u32(d, 0);
		size_t at = d.length - 4;
		wr_pad(d, align_of(s[1]));
		size_t from = d.length;
		if (s[1] == '{') {
			for (id k in v) {
				wr_pad(d, 8);
				wr_value(d, s + 2, k);
				wr_value(d, after(s + 2), v[k]);
			}
		} else {
			for (id x in v)
				wr_value(d, s + 1, x);
		}
		uint32_t n = (uint32_t)(d.length - from);
		[d replaceBytesInRange:NSMakeRange(at, 4) withBytes:&n];
		return;
	}
	}
}

static uint32_t serial = 100;		/* the relay has used the first ones */
static NSMutableDictionary<NSNumber *, void (^)(NSArray *)> *waits;
static NSMutableData *got;
BOOL bus_there;

static uint32_t post(int type, NSDictionary<NSNumber *, Var *> *fields, NSString *sig, NSArray *args)
{
	NSMutableData *body = [NSMutableData new], *d = [NSMutableData new];
	NSMutableDictionary *f = [fields mutableCopy];
	NSMutableArray *a = [NSMutableArray new];
	uint8_t head[4] = { 'l', (uint8_t)type, type == 1 ? 0 : 1, 1 };
	NSUInteger i = 0;

	for (const char *s = sig.UTF8String; s && *s; s = after(s))
		wr_value(body, s, args[i++]);
	if (sig.length)
		f[@8] = [Var of:sig as:@"g"];
	for (NSNumber *k in f)
		[a addObject:@[ k, f[k] ]];
	[d appendBytes:head length:4];
	wr_u32(d, (uint32_t)body.length);
	wr_u32(d, ++serial);
	wr_value(d, "a(yv)", a);
	wr_pad(d, 8);
	[d appendData:body];
	channel_send(W_BUS, 0, 0, d.bytes, d.length);
	return serial;
}

/* THEN gets the answer's values, or nil if it failed. May be NULL */
void bus_call(NSString *to, NSString *path, NSString *iface, NSString *member, NSString *sig, NSArray *args, void (^then)(NSArray *))
{
	if (!bus_there)
		return;
	uint32_t n = post(1, @{ @1: [Var of:path as:@"o"], @2: [Var of:iface as:@"s"], @3: [Var of:member as:@"s"],
				@6: [Var of:to as:@"s"] }, sig, args);
	if (then)
		waits[@(n)] = then;
}

void bus_signal(NSString *path, NSString *iface, NSString *member, NSString *sig, NSArray *args)
{
	if (bus_there)
		post(4, @{ @1: [Var of:path as:@"o"], @2: [Var of:iface as:@"s"], @3: [Var of:member as:@"s"] }, sig, args);
}

static void message(const uint8_t *b, size_t len, size_t body)
{
	struct rd r = { b, 12, len, NO, 0 };
	NSMutableDictionary<NSNumber *, id> *f = [NSMutableDictionary new];
	uint32_t its;

	memcpy(&its, b + 8, 4);
	for (NSArray *x in rd_value(&r, "a(yv)"))
		if (!r.bad)
			f[x[0]] = ((Var *)x[1])->val;
	if (r.bad)
		return;
	/* Offsets in the body count from its start, a multiple of 8 */
	r = (struct rd){ b + body, 0, len - body, NO, 0 };
	NSMutableArray *args = [NSMutableArray new];
	for (const char *s = [f[@8] UTF8String]; s && *s && !r.bad; s = after(s))
		[args addObject:rd_value(&r, s)];
	if (r.bad)
		return;
	if (b[1] == 2 || b[1] == 3) {
		void (^then)(NSArray *) = waits[f[@5] ?: @0];
		[waits removeObjectForKey:f[@5] ?: @0];
		if (then)
			then(b[1] == 2 ? args : nil);
	} else if (f[@3] && f[@7]) {
		NSString *sig = nil;
		NSArray *out = b[1] == 1 ? notify_message(f[@1] ?: @"", f[@2] ?: @"", f[@3], args, &sig) : nil;
		BOOL known = out || menus_message(b[1] == 4, f[@7], f[@1] ?: @"", f[@2] ?: @"", f[@3], args);
		if (b[1] == 1 && !(b[2] & 1)) {
			NSMutableDictionary *to = [@{ @5: [Var of:@(its) as:@"u"], @6: [Var of:f[@7] as:@"s"] } mutableCopy];
			if (!known)
				to[@4] = [Var of:@"org.freedesktop.DBus.Error.UnknownMethod" as:@"s"];
			post(known ? 2 : 3, to, sig, out);
		}
	}
}

void bus_in(const uint8_t *p, size_t n)
{
	if (!bus_there) {
		bus_there = YES;
		waits = [NSMutableDictionary new];
		got = [NSMutableData new];
		menus_bus();
		notify_bus();
	}
	[got appendBytes:p length:n];
	size_t at = 0;
	while (got.length - at >= 16) {
		const uint8_t *b = (const uint8_t *)got.bytes + at;
		uint32_t body, fields;
		memcpy(&body, b + 4, 4);
		memcpy(&fields, b + 12, 4);
		if (b[0] != 'l' || body > 1 << 27 || fields > 1 << 26) {	/* not D-Bus, or not ours */
			got.length = 0;
			return;
		}
		size_t from = (16 + (size_t)fields + 7) / 8 * 8, all = from + body;
		if (got.length - at < all)
			break;
		NSData *one = [got subdataWithRange:NSMakeRange(at, all)];
		at += all;
		message(one.bytes, all, from);
	}
	[got replaceBytesInRange:NSMakeRange(0, at) withBytes:NULL length:0];
}
