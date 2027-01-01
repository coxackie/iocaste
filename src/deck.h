#pragma once

#include "notebook.h"

typedef enum { IOC_DECK_DEFAULT, IOC_DECK_RESULTS_ONLY, IOC_DECK_CODE_AND_RESULTS } IocDeckCode;
typedef enum {
    IOC_DECK_PREVIOUS, IOC_DECK_NEXT, IOC_DECK_HOME, IOC_DECK_END,
    IOC_DECK_LEFT, IOC_DECK_RIGHT, IOC_DECK_UP, IOC_DECK_DOWN
} IocDeckMove;

typedef struct {
    guint cell, step;
    gboolean source, outputs;
} IocDeckItem;

typedef struct {
    guint slide, cell;  /* Physical slide and anchor cell, even for a blank step. */
    guint begin, end;  /* Newly revealed items. Visible prefix starts at slides[slide].begin. */
} IocDeckStep;

typedef struct {
    guint begin, end;  /* All items to lay out, including later reveals. */
    guint begin_step, end_step;
    guint root;  /* Index of the horizontal slide; its subslides follow it. */
} IocDeckSlide;

/* Immutable, zero-based, all ends exclusive. Items occur once in notebook order.
 * cell_step maps every cell, including notes and skips, to its starting state.
 * To regroup, look up the old steps[current].cell in the new cell_step. */
typedef struct {
    gboolean markers, code;  /* Effective grouping and code visibility. */
    guint n_items, n_steps, n_slides;
    IocDeckItem *items;
    IocDeckStep *steps;
    IocDeckSlide *slides;
    guint *cell_step;
} IocDeck;

/* Borrow a frozen book and one heading level per cell (0 or 1–6; NULL for
 * none) for this call only. Auto prefers markers unless force_headings.
 * G_IO_ERROR_INVALID_DATA identifies a bad marker; NOT_FOUND means no material. */
IocDeck *ioc_deck_new(const IocNotebook *book, const guint *levels, guint depth,
                      gboolean force_headings, IocDeckCode code, GError **error);
void ioc_deck_free(IocDeck *deck);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(IocDeck, ioc_deck_free)

/* Previous/next traverse every step. Ctrl+arrows enter the destination at
 * its initial step. A move beyond the deck or stack returns the same step. */
guint ioc_deck_move(const IocDeck *deck, guint step, IocDeckMove move);
