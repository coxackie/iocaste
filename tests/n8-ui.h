#pragma once

#include <atspi/atspi.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

typedef AtspiAccessible Node;
typedef AtspiRect Rect;

G_NORETURN void fail(const char *format, ...) G_GNUC_PRINTF(1, 2);
#define CHECK(test) G_STMT_START { if (!(test)) fail("%s:%d: %s", __FILE__, __LINE__, #test); } G_STMT_END

void desktop_start(void);
void desktop_stop(void);
void open_book(const char *name, const char *json, const char *theme);
void close_book(void);
void expect_action(const char *name);
void resize(int width, int height);
void shot(const char *name);
XImage *capture(const char *name);
void pointer_at(int x, int y, unsigned button, unsigned mask);
void pointer(Node *target, unsigned button, unsigned mask);
void key(const char *chord);
void type_word(const char *word);

/* A snapshot owns its nodes, including find() results. NULL starts at the app.
 * Polling helpers instead keep their matches alive until close_book(). */
GPtrArray *tree(Node *root);
Node *find(GPtrArray *nodes, const char *name, const char *role);
Node *expect(const char *name, const char *role);
void wait_gone(const char *name, const char *role);
Node *focused(const char *name, const char *role, const char *description);
Node *press(const char *chord, const char *name, const char *role, const char *description);
char *name_of(Node *node);
gboolean role_is(Node *node, const char *role);
gboolean state(Node *node, AtspiStateType flag);
Rect bounds(Node *node);
gboolean fits(Rect r, Rect viewport);
