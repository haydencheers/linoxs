/* SPDX-License-Identifier: GPL-2.0 */
/* json.c: JSON as a tree, and docker's --format templates over it */
#ifndef LINOXS_JSON_H
#define LINOXS_JSON_H

#include "cli.h"

struct js {
	enum { JS_NULL, JS_BOOL, JS_NUM, JS_STR, JS_ARR, JS_OBJ } t;
	const char *key;	/* its name, in an object */
	const char *s;		/* JS_STR, JS_NUM */
	int on;			/* JS_BOOL */
	struct js **v;		/* JS_ARR, JS_OBJ */
	int n;
	int unset;		/* null to a template, but not printed: Go's omitempty */
};

struct js *js_null(void);
struct js *js_bool(int on);
struct js *js_num(long long n);
struct js *js_str(const char *s);
struct js *js_arr(void);
struct js *js_obj(void);
struct js *js_list(const struct list *l);	/* of strings; null if empty */
struct js *js_add(struct js *to, struct js *x);	/* to an array */
struct js *js_set(struct js *to, const char *key, struct js *x);
struct js *js_get(const struct js *o, const char *key);		/* or NULL */
struct js *js_parse(const char *s);		/* or NULL */
void js_print(struct buf *b, const struct js *x, int indent);	/* -1: on one line */

/* FORMAT with X as its dot, or NULL and why in ERR. SYNTAX: no X would do */
char *js_format(const char *format, struct js *x, char **err, int *syntax);

#endif
