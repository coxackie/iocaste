#pragma once

#include "notebook.h"
#include "output.h"

/* One registry per live session. Cards are weak identities, never cell indices.
 * The caller owns the single active output; dropping it aborts staged updates. */
typedef struct IocDisplays IocDisplays;
typedef void (*IocDisplayChanged)(GObject *card, IocCell *cell, const GArray *ordinals);

IocDisplays *ioc_displays_new(void);
void ioc_displays_free(IocDisplays *displays);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocDisplays, ioc_displays_free)
void ioc_displays_forget(IocDisplays *displays, GObject *card);
IocOutput *ioc_displays_begin(IocDisplays *displays, GPtrArray *rows, GObject *card);
/* Call only after accepting the source cell's execution, on the model owner
 * thread. rows is the current constructed prefix of book, including moves. */
void ioc_displays_commit(IocDisplays *displays, IocNotebook *book, GPtrArray *rows,
                         GObject *card, IocOutput *out, const char *json, IocDisplayChanged changed);
