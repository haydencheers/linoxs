// SPDX-License-Identifier: GPL-2.0
/*
 * JSON as a tree, and the part of Go's templates that --format is used with:
 * fields, variables, index, json, range, if, with, pipes and a few functions.
 * What is missing here is an error, never left out silently.
 *
 * Nothing is freed: these commands end at once.
 */
#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

static struct js *js_new(int t)
{
	struct js *x = calloc(1, sizeof(*x));

	if (!x)
		fail("out of memory");
	x->t = t;
	return x;
}

struct js *js_null(void) { return js_new(JS_NULL); }
struct js *js_arr(void) { return js_new(JS_ARR); }
struct js *js_obj(void) { return js_new(JS_OBJ); }

struct js *js_bool(int on)
{
	struct js *x = js_new(JS_BOOL);

	x->on = !!on;
	return x;
}

struct js *js_num(long long n)
{
	struct js *x = js_new(JS_NUM);

	x->s = xasprintf("%lld", n);
	return x;
}

struct js *js_str(const char *s)
{
	struct js *x = js_new(JS_STR);

	x->s = s ? s : "";
	return x;
}

struct js *js_add(struct js *to, struct js *x)
{
	to->v = realloc(to->v, (size_t)(to->n + 1) * sizeof(*to->v));
	if (!to->v)
		fail("out of memory");
	to->v[to->n++] = x;
	return to;
}

struct js *js_set(struct js *to, const char *key, struct js *x)
{
	if (x->key) {		/* it is in another object too, which keeps its name */
		struct js *y = js_new(x->t);
		*y = *x;
		x = y;
	}
	for (int i = 0; i < to->n; i++)
		if (!strcmp(to->v[i]->key, key)) {
			x->key = key;
			to->v[i] = x;
			return to;
		}
	x->key = key;
	return js_add(to, x);
}

struct js *js_get(const struct js *o, const char *key)
{
	for (int i = 0; o && o->t == JS_OBJ && i < o->n; i++)
		if (!strcmp(o->v[i]->key, key))
			return o->v[i];
	return NULL;
}

struct js *js_list(const struct list *l)
{
	struct js *a = l->n ? js_arr() : js_null();

	for (int i = 0; i < l->n; i++)
		js_add(a, js_str(l->v[i]));
	return a;
}

/* ---- reading ---- */

static const char *space(const char *p)
{
	return p + strspn(p, " \t\r\n");
}

static void utf8(struct buf *b, unsigned c)
{
	char o[4];
	size_t n = 0;

	if (c < 0x80) {
		o[n++] = (char)c;
	} else if (c < 0x800) {
		o[n++] = (char)(0xc0 | c >> 6);
		o[n++] = (char)(0x80 | (c & 63));
	} else if (c < 0x10000) {
		o[n++] = (char)(0xe0 | c >> 12);
		o[n++] = (char)(0x80 | (c >> 6 & 63));
		o[n++] = (char)(0x80 | (c & 63));
	} else {
		o[n++] = (char)(0xf0 | c >> 18);
		o[n++] = (char)(0x80 | (c >> 12 & 63));
		o[n++] = (char)(0x80 | (c >> 6 & 63));
		o[n++] = (char)(0x80 | (c & 63));
	}
	put(b, o, n);
}

/* After the opening quote; NULL: damaged */
static const char *string(const char *p, const char **out)
{
	struct buf b = { 0 };

	puts_(&b, "");
	for (; *p != '"'; p++) {
		if (!*p)
			return NULL;
		if (*p != '\\') {
			put(&b, p, 1);
			continue;
		}
		static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
		const char *k = *++p ? strchr(from, *p) : NULL;
		if (k) {
			put(&b, to + (k - from), 1);
		} else if (*p == 'u') {
			unsigned c, d;
			if (sscanf(p + 1, "%4x", &c) != 1 || strspn(p + 1, "0123456789abcdefABCDEF") < 4)
				return NULL;
			p += 4;
			if (c >> 10 == 0x36 && sscanf(p + 1, "\\u%4x", &d) == 1 && d >> 10 == 0x37) {
				c = 0x10000 + ((c & 0x3ff) << 10) + (d & 0x3ff);
				p += 6;
			}
			utf8(&b, c);
		} else {
			return NULL;
		}
	}
	*out = b.s;
	return p + 1;
}

static const char *read_js(const char *p, struct js **out, int deep)
{
	struct js *x;

	p = space(p);
	if (deep > 100)
		return NULL;
	if (*p == '{' || *p == '[') {
		int obj = *p == '{';
		*out = x = obj ? js_obj() : js_arr();
		p = space(p + 1);
		if (*p == (obj ? '}' : ']'))
			return p + 1;
		while (1) {
			const char *key = NULL;
			struct js *v;
			if (obj) {
				p = space(p);
				if (*p != '"' || !(p = string(p + 1, &key)) || *(p = space(p)) != ':')
					return NULL;
				p++;
			}
			if (!(p = read_js(p, &v, deep + 1)))
				return NULL;
			v->key = key;
			js_add(x, v);
			p = space(p);
			if (*p == (obj ? '}' : ']'))
				return p + 1;
			if (*p++ != ',')
				return NULL;
		}
	}
	if (*p == '"') {
		*out = x = js_new(JS_STR);
		return string(p + 1, &x->s);
	}
	if (!strncmp(p, "null", 4))
		return *out = js_null(), p + 4;
	if (!strncmp(p, "true", 4))
		return *out = js_bool(1), p + 4;
	if (!strncmp(p, "false", 5))
		return *out = js_bool(0), p + 5;
	size_t n = strspn(p, "+-0123456789.eE");
	if (!n)
		return NULL;
	*out = x = js_new(JS_NUM);
	x->s = strndup(p, n);
	return p + n;
}

struct js *js_parse(const char *s)
{
	struct js *x;

	s = read_js(s, &x, 0);
	return s && !*space(s) ? x : NULL;
}

/* ---- writing ---- */

static void quoted(struct buf *b, const char *s)
{
	puts_(b, "\"");
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			puts_(b, xasprintf("\\%c", *s));
		else if (*s == '\n' || *s == '\t' || *s == '\r')
			puts_(b, *s == '\n' ? "\\n" : *s == '\t' ? "\\t" : "\\r");
		else if ((unsigned char)*s < 32)
			puts_(b, xasprintf("\\u%04x", *s));
		else
			put(b, s, 1);
	}
	puts_(b, "\"");
}

static void line(struct buf *b, int indent)
{
	if (indent >= 0)
		puts_(b, xasprintf("\n%*s", indent * 4, ""));
}

void js_print(struct buf *b, const struct js *x, int indent)
{
	int obj = x->t == JS_OBJ;

	switch (x->t) {
	case JS_NULL: puts_(b, "null"); return;
	case JS_BOOL: puts_(b, x->on ? "true" : "false"); return;
	case JS_NUM: puts_(b, x->s); return;
	case JS_STR: quoted(b, x->s); return;
	case JS_ARR: case JS_OBJ: break;
	}
	puts_(b, obj ? "{" : "[");
	for (int i = 0, some = 0; i < x->n; i++) {
		if (x->v[i]->unset)
			continue;
		if (some++)
			puts_(b, ",");
		line(b, indent < 0 ? -1 : indent + 1);
		if (obj) {
			quoted(b, x->v[i]->key);
			puts_(b, indent < 0 ? ":" : ": ");
		}
		js_print(b, x->v[i], indent < 0 ? -1 : indent + 1);
	}
	if (x->n)
		line(b, indent);
	puts_(b, obj ? "}" : "]");
}

static int by_key(const void *a, const void *b)
{
	return strcmp((*(struct js *const *)a)->key, (*(struct js *const *)b)->key);
}

/* As Go prints a value */
static void go_print(struct buf *b, const struct js *x)
{
	switch (x->t) {
	case JS_NULL: puts_(b, "<no value>"); return;
	case JS_BOOL: case JS_NUM: js_print(b, x, -1); return;
	case JS_STR: puts_(b, x->s); return;
	case JS_ARR: case JS_OBJ: break;
	}
	struct js **v = malloc((size_t)(x->n + 1) * sizeof(*v));
	if (!v)
		fail("out of memory");
	if (x->n)
		memcpy(v, x->v, (size_t)x->n * sizeof(*v));
	if (x->t == JS_OBJ)
		qsort(v, (size_t)x->n, sizeof(*v), by_key);
	puts_(b, x->t == JS_OBJ ? "map[" : "[");
	for (int i = 0; i < x->n; i++) {
		puts_(b, i ? " " : "");
		if (x->t == JS_OBJ)
			puts_(b, xasprintf("%s:", v[i]->key));
		if (v[i]->t == JS_NULL)
			puts_(b, "<nil>");
		else
			go_print(b, v[i]);
	}
	puts_(b, "]");
}

/* ---- templates ---- */

struct var { const char *name; struct js *x; struct var *up; };

struct tmpl {
	jmp_buf out;
	char *err;
	struct js *root;
	struct buf b;
	const char *p;		/* in the text between {{ and }} */
	int syntax;		/* ERR is about the template, not about X */
};

static void wrong(struct tmpl *t, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void wrong(struct tmpl *t, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	if (vasprintf(&t->err, fmt, ap) < 0)
		t->err = NULL;
	va_end(ap);
	longjmp(t->out, 1);
}

#define bad_syntax(t, ...) do { (t)->syntax = 1; wrong(t, __VA_ARGS__); } while (0)

static size_t word(const char *p)
{
	size_t n = 0;

	while (isalnum((unsigned char)p[n]) || p[n] == '_')
		n++;
	return n;
}

static int truth(const struct js *x)
{
	switch (x->t) {
	case JS_NULL: return 0;
	case JS_BOOL: return x->on;
	case JS_NUM: return strtod(x->s, NULL) != 0;
	case JS_STR: return *x->s != 0;
	case JS_ARR: case JS_OBJ: break;
	}
	return x->n > 0;
}

static struct js *pipeline(struct tmpl *t, struct js *dot, struct var *vars);

static struct js *fields(struct tmpl *t, struct js *x)
{
	while (*t->p == '.') {
		size_t n = word(t->p + 1);
		char *key = strndup(t->p + 1, n);
		if (!n)
			bad_syntax(t, "a field's name is missing: %s", t->p);
		t->p += n + 1;
		struct js *y = js_get(x, key);
		if (!y)
			wrong(t, "there is no %s", key);
		x = y;
	}
	return x;
}

/* One value, or NULL if none follows */
static struct js *operand(struct tmpl *t, struct js *dot, struct var *vars)
{
	t->p = space(t->p);
	const char *p = t->p;

	if (*p == '.') {
		if (word(p + 1))
			return fields(t, dot);
		t->p++;
		return dot;
	}
	if (*p == '$') {
		size_t n = word(p + 1);
		t->p += n + 1;
		if (!n)
			return fields(t, t->root);
		for (struct var *v = vars; v; v = v->up)
			if (strlen(v->name) == n && !strncmp(v->name, p + 1, n))
				return fields(t, v->x);
		bad_syntax(t, "there is no variable $%.*s", (int)n, p + 1);
	}
	if (*p == '(') {
		t->p++;
		struct js *x = pipeline(t, dot, vars);
		t->p = space(t->p);
		if (*t->p++ != ')')
			bad_syntax(t, "a ) is missing");
		return fields(t, x);
	}
	if (*p == '"') {
		const char *s;
		if (!(t->p = string(p + 1, &s)))
			bad_syntax(t, "a \" is missing");
		return js_str(s);
	}
	if (*p == '`') {
		const char *e = strchr(p + 1, '`');
		if (!e)
			bad_syntax(t, "a ` is missing");
		t->p = e + 1;
		return js_str(strndup(p + 1, (size_t)(e - p - 1)));
	}
	if (isdigit((unsigned char)*p) || (*p == '-' && isdigit((unsigned char)p[1]))) {
		char *e;
		long long v = strtoll(p, &e, 10);
		t->p = e;
		return js_num(v);
	}
	size_t n = word(p);
	if ((n == 4 && !strncmp(p, "true", 4)) || (n == 5 && !strncmp(p, "false", 5))) {
		t->p += n;
		return js_bool(*p == 't');
	}
	if (n == 3 && !strncmp(p, "nil", 3)) {
		t->p += n;
		return js_null();
	}
	return NULL;
}

static const char *text_of(struct js *x)
{
	struct buf b = { 0 };

	puts_(&b, "");
	go_print(&b, x);
	return b.s;
}

static int compare(struct tmpl *t, struct js *a, struct js *b)
{
	if (a->t == JS_NUM && b->t == JS_NUM) {
		double x = strtod(a->s, NULL), y = strtod(b->s, NULL);
		return x < y ? -1 : x > y;
	}
	if (a->t == JS_STR && b->t == JS_STR)
		return strcmp(a->s, b->s);
	if (a->t == JS_BOOL && b->t == JS_BOOL)
		return a->on - b->on;
	wrong(t, "these cannot be compared");
}

static struct js *format_text(struct tmpl *t, struct js **a, int n)
{
	struct buf b = { 0 };
	int k = 1;

	puts_(&b, "");
	for (const char *f = a[0]->s; *f; f++) {
		if (*f != '%' || f[1] == '%') {
			f += *f == '%';
			put(&b, f, 1);
			continue;
		}
		f++;
		if (*f && k >= n)
			puts_(&b, xasprintf("%%!%c(MISSING)", *f));	/* as Go */
		else if (*f == 'q')
			quoted(&b, text_of(a[k++]));
		else if (*f == 's' || *f == 'v' || *f == 'd')
			puts_(&b, text_of(a[k++]));
		else
			wrong(t, "printf: only %%s, %%d, %%v and %%q here");
	}
	return js_str(b.s);
}

static struct js *call(struct tmpl *t, const char *f, struct js **a, int n)
{
	struct buf b = { 0 };
	int c;

#define IS(name, least, most) (!strcmp(f, name) && (n >= (least) && n <= (most) ? 1 : \
	(wrong(t, "%s: wrong number of values", f), 0)))
	if (IS("json", 1, 1)) {
		js_print(&b, a[0], -1);
		return js_str(b.s);
	}
	if (IS("index", 1, 99)) {
		struct js *x = a[0];
		for (int i = 1; i < n; i++) {
			if (x->t == JS_ARR && a[i]->t == JS_NUM) {
				long k = strtol(a[i]->s, NULL, 10);
				if (k < 0 || k >= x->n)
					wrong(t, "index out of range: %ld", k);
				x = x->v[k];
			} else if ((x->t == JS_OBJ || x->t == JS_NULL) && a[i]->t == JS_STR) {
				x = js_get(x, a[i]->s);
				if (!x)		/* in docker, the kind's zero: mostly strings */
					return js_str("");
			} else {
				wrong(t, "index: no such thing in this");
			}
		}
		return x;
	}
	if (IS("len", 1, 1)) {
		if (a[0]->t == JS_BOOL || a[0]->t == JS_NUM)
			wrong(t, "len: this has no length");
		return js_num(a[0]->t == JS_STR ? (long long)strlen(a[0]->s) : a[0]->n);
	}
	if (IS("join", 2, 2)) {
		puts_(&b, "");
		for (int i = 0; i < a[0]->n; i++) {
			puts_(&b, i ? text_of(a[1]) : "");
			puts_(&b, text_of(a[0]->v[i]));
		}
		return js_str(b.s);
	}
	if (IS("split", 2, 2)) {
		struct js *x = js_arr();
		const char *s = text_of(a[0]), *by = text_of(a[1]), *e;
		while (*by && (e = strstr(s, by))) {
			js_add(x, js_str(strndup(s, (size_t)(e - s))));
			s = e + strlen(by);
		}
		return js_add(x, js_str(s));
	}
	if (IS("upper", 1, 1) || IS("lower", 1, 1)) {
		char *s = strdup(text_of(a[0]));
		for (char *q = s; *q; q++)
			*q = (char)(*f == 'u' ? toupper((unsigned char)*q) : tolower((unsigned char)*q));
		return js_str(s);
	}
	if (!strcmp(f, "println") || !strcmp(f, "print")) {
		puts_(&b, "");
		for (int i = 0; i < n; i++) {
			puts_(&b, i ? " " : "");
			puts_(&b, text_of(a[i]));
		}
		puts_(&b, f[5] ? "\n" : "");
		return js_str(b.s);
	}
	if (IS("printf", 1, 99))
		return format_text(t, a, n);
	if (IS("not", 1, 1))
		return js_bool(!truth(a[0]));
	if (IS("and", 1, 99) || IS("or", 1, 99)) {
		for (int i = 0; i < n - 1; i++)
			if (truth(a[i]) == (*f == 'o'))
				return a[i];
		return a[n - 1];
	}
	if (IS("eq", 2, 99)) {
		for (int i = 1; i < n; i++)
			if (!compare(t, a[0], a[i]))
				return js_bool(1);
		return js_bool(0);
	}
	if (IS("ne", 2, 2) || IS("lt", 2, 2) || IS("le", 2, 2) || IS("gt", 2, 2) || IS("ge", 2, 2)) {
		c = compare(t, a[0], a[1]);
		return js_bool(!strcmp(f, "ne") ? c != 0 : !strcmp(f, "lt") ? c < 0 : !strcmp(f, "le") ? c <= 0 :
			       !strcmp(f, "gt") ? c > 0 : c >= 0);
	}
#undef IS
	bad_syntax(t, "linoxs does not know the function %s", f);
}

static struct js *pipeline(struct tmpl *t, struct js *dot, struct var *vars)
{
	struct js *last = NULL;

	while (1) {
		struct js *a[100], *x;
		int n = 0;
		char *f = NULL;

		t->p = space(t->p);
		size_t w = isalpha((unsigned char)*t->p) ? word(t->p) : 0;
		if (w && !(w == 4 && !strncmp(t->p, "true", 4)) && !(w == 5 && !strncmp(t->p, "false", 5)) &&
		    !(w == 3 && !strncmp(t->p, "nil", 3))) {
			f = strndup(t->p, w);
			t->p += w;
		}
		while (n < 98 && (x = operand(t, dot, vars)))
			a[n++] = x;
		if (!f && (n != 1 || last))
			bad_syntax(t, n ? "a value is not a function" : "a value is missing");
		if (last)
			a[n++] = last;
		last = f ? call(t, f, a, n) : a[0];
		t->p = space(t->p);
		if (*t->p != '|')
			return last;
		t->p++;
	}
}

static int begins(const char **p, const char *w)
{
	size_t n = strlen(w);

	if (strncmp(*p, w, n) || word(*p) != n)
		return 0;
	*p = space(*p + n);
	return 1;
}

static void at_end(struct tmpl *t)
{
	if (*space(t->p))
		bad_syntax(t, "not understood: %s", t->p);
}

/*
 * Write S until its {{end}} or {{else}}, or if not ON, only find that. Returns
 * where that begins, and in *TAG and *AFTER what it says and what follows.
 */
static const char *run(struct tmpl *t, const char *s, int on, int deep, struct js *dot, struct var *vars,
		       const char **tag, const char **after)
{
	while (1) {
		const char *o = strstr(s, "{{"), *e, *from = s;
		size_t n = o ? (size_t)(o - s) : strlen(s);

		if (o && o[2] == '-' && isspace((unsigned char)o[3]))
			while (n && isspace((unsigned char)s[n - 1]))
				n--;
		if (on)
			put(&t->b, from, n);
		if (!o) {
			if (deep)
				bad_syntax(t, "an {{end}} is missing");
			return NULL;
		}
		o += 2;
		for (e = o; *e && strncmp(e, "}}", 2); e++)	/* not within quotes */
			if (*e == '"' || *e == '`') {
				char q = *e;
				while (*++e && *e != q)
					e += q == '"' && *e == '\\' && e[1];
				if (!*e)
					break;
			}
		if (!*e)
			bad_syntax(t, "a }} is missing");
		char *in = strndup(o, (size_t)(e - o));
		s = e + 2;
		if (*in == '-' && isspace((unsigned char)in[1]))
			in++;
		n = strlen(in);
		if (n > 1 && in[n - 1] == '-' && isspace((unsigned char)in[n - 2])) {
			in[n - 1] = 0;
			s = space(s);
		}
		const char *p = space(in);
		if (!strncmp(p, "/*", 2))
			continue;
		if (word(p) == 3 && !strncmp(p, "end", 3)) {
			if (!deep)
				bad_syntax(t, "an {{end}} too many");
			*tag = p;
			*after = s;
			return o;
		}
		if (word(p) == 4 && !strncmp(p, "else", 4)) {
			if (!deep)
				bad_syntax(t, "an {{else}} too many");
			*tag = p;
			*after = s;
			return o;
		}

		int range = begins(&p, "range"), cond = !range && begins(&p, "if");
		int with = !range && !cond && begins(&p, "with");
		const char *names[2] = { NULL, NULL };
		int nn = 0;
		const char *q = p;
		while (nn < 2 && *q == '$' && word(q + 1)) {	/* $k, $v := */
			names[nn++] = strndup(q + 1, word(q + 1));
			q = space(q + 1 + word(q + 1));
			if (*q != ',')
				break;
			q = space(q + 1);
		}
		if (nn && !strncmp(q, ":=", 2))
			p = q + 2;
		else if (nn && *q == '=' && q[1] != '=')
			bad_syntax(t, "linoxs does not know {{$x = ...}}");
		else
			nn = 0;

		if (!range && !cond && !with) {
			if (!on)
				continue;
			t->p = p;
			struct js *x = pipeline(t, dot, vars);
			at_end(t);
			if (nn) {
				struct var *v = malloc(sizeof(*v));
				if (!v)
					fail("out of memory");
				*v = (struct var){ names[0], x, vars };
				vars = v;
			} else {
				go_print(&t->b, x);
			}
			continue;
		}

		/* A block, with as many {{else if}} as there are */
		int done = !on;
		while (1) {
			struct js *x = NULL;
			const char *what = NULL, *next = s;
			if (!done) {
				t->p = p;
				x = pipeline(t, dot, vars);
				at_end(t);
			}
			int yes = !done && truth(x);
			if (yes && range) {
				if (x->t != JS_ARR && x->t != JS_OBJ)
					wrong(t, "range: this is not a list");
				struct js **all = malloc((size_t)x->n * sizeof(*all));
				if (!all)
					fail("out of memory");
				memcpy(all, x->v, (size_t)x->n * sizeof(*all));
				if (x->t == JS_OBJ)
					qsort(all, (size_t)x->n, sizeof(*all), by_key);
				for (int i = 0; i < x->n; i++) {
					struct var k = { names[0], x->t == JS_OBJ ? js_str(all[i]->key) : js_num(i), vars };
					struct var v = { nn == 2 ? names[1] : names[0], all[i], nn == 2 ? &k : vars };
					run(t, s, 1, 1, all[i], nn ? &v : vars, &what, &next);
				}
			} else {
				struct var v = { names[0], x, vars };
				run(t, s, yes, 1, yes && with ? x : dot, nn && x ? &v : vars, &what, &next);
			}
			done |= yes;
			s = next;
			if (*what != 'e' || what[1] == 'n')		/* end */
				break;
			what = space(what + 4);
			if (begins(&what, "if")) {
				p = what;
				range = with = 0;
				nn = 0;
				continue;
			}
			run(t, s, !done, 1, dot, vars, &what, &next);
			if (what[1] != 'n')
				bad_syntax(t, "two {{else}}");
			s = next;
			break;
		}
	}
}

char *js_format(const char *format, struct js *x, char **err, int *syntax)
{
	struct tmpl t = { .root = x };
	const char *tag, *after;

	*err = NULL;
	if (setjmp(t.out)) {
		*err = t.err;
		*syntax = t.syntax;
		return NULL;
	}
	puts_(&t.b, "");
	run(&t, format, 1, 0, x, NULL, &tag, &after);
	return t.b.s;
}
