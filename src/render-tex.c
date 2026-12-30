/* One formula per process: Lasem's itex scanner has global state, including
 * error recovery. Neither it nor its generated XML runs in the editor. */
#include "tex-format.h"

#include <fontconfig/fontconfig.h>
#include <lsmitex.h>
#include <lsmdomparser.h>
#include <lsmmathmldocument.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>

/* itex accepts arbitrary unknown commands as named operators and also
 * supports links, raw SVG and attributes. Only pass math notation through. */
static gboolean append_math(const char *s, GString *out)
{
    static const char commands[] =
        " alpha beta gamma delta epsilon varepsilon zeta eta theta vartheta iota kappa lambda mu nu xi pi "
        "rho sigma tau upsilon phi varphi chi psi omega Gamma Delta Theta Lambda Xi Pi Sigma Upsilon Phi Psi Omega "
        "frac tfrac sqrt binom boxed displaystyle textstyle mathrm mathit mathbf mathcal mathbb mathsf mathtt "
        "left right big Big bigg Bigg langle rangle lceil rceil lfloor rfloor vert Vert "
        "sin cos tan cot sec csc arcsin arccos arctan sinh cosh tanh coth exp log ln lim min max det sup inf "
        "int iint iiint oint sum prod partial nabla infty hbar aleph cdot times otimes div pm mp circ prime dagger "
        "ne neq lt gt le leq ge geq approx sim equiv propto in notin subset subseteq cup cap emptyset forall exists "
        "setminus triangle wedge vee veebar neg Leftrightarrow "
        "to mapsto rightarrow leftarrow Rightarrow Leftarrow iff implies dots ldots cdots vdots ddots "
        "hat widehat bar vec tilde dot ddot overline underline quad qquad thinspace substack limsup liminf ";
    static const char environments[] = " matrix pmatrix bmatrix Bmatrix vmatrix Vmatrix smallmatrix aligned gathered cases split array ";
    struct { const char *name; guint depth, columns, column; } env[16] = {0};
    enum { NONE, NUMERATOR, DENOMINATOR, LOWER, UPPER } argument[33] = {0};
    guint depth = 0, font_depth = 0, separators = 0, level = 0;
    const char *copy = s;
    /* Quoted strings in document-style LaTeX alternatives are not math. */
    if (*s == '\'' && g_str_has_suffix(s, "'"))
        return FALSE;
    while (*s) {
        char ch = *s++;
        if (argument[depth] && ch != '{' && !g_ascii_isspace(ch))
            return FALSE;
        if (ch == '\\') {
            if (!*s)
                return FALSE;
            if (strchr("\\,;:! {}|", *s)) {
                if (*s++ == '\\') {
                    /* itex would print an optional row gap as if it were data. */
                    if (++separators > 128 || s[strspn(s, " \t\r\n")] == '[')
                        return FALSE;
                    if (level && env[level].columns && env[level].depth == depth) {
                        if (env[level].column != env[level].columns)
                            return FALSE;
                        env[level].column = 1;
                    }
                }
                continue;
            }
            const char *start = s;
            while (g_ascii_isalpha(*s))
                s++;
            if (start == s || s - start > 24)
                return FALSE;
            char word[28];
            g_snprintf(word, sizeof word, " %.*s ", (int)(s - start), start);
            if (g_str_equal(word, " text ") || g_str_equal(word, " operatorname ")) {
                /* These commands use a separate scanner mode. Do not pass
                 * embedded TeX, XML special characters or attributes to it. */
                gboolean label = g_str_equal(word, " text ");
                if (*s++ != '{')
                    return FALSE;
                start = s;
                while (*s && (g_ascii_isalnum(*s) || *s == ' ' || (label && strchr(".,:;!?()/+-=", *s))))
                    s++;
                if (s == start || s - start > (label ? 128 : 32) || *s++ != '}')
                    return FALSE;
            } else if (g_str_equal(word, " bmod ")) {
                /* itex spells the binary operator mod and prints bmod literally. */
                g_string_append_len(out, copy, start - 1 - copy);
                g_string_append(out, "\\mod");
                copy = s;
            } else if (g_str_equal(word, " int ") && g_str_has_prefix(s, "\\limits_{")) {
                /* Keep the limits above and below, not as side scripts. Both
                 * braced bounds still pass through the ordinary math gate. */
                g_string_append_len(out, copy, start - 1 - copy);
                g_string_append(out, "\\underoverset");
                argument[depth] = LOWER;
                s += strlen("\\limits_");
                copy = s;
            } else if (g_str_equal(word, " dfrac ")) {
                /* itex prints dfrac as a word. Scope display style to its
                 * two braced arguments, even inside a script or fraction. */
                g_string_append_len(out, copy, start - 1 - copy);
                g_string_append(out, "{\\displaystyle\\frac");
                argument[depth] = NUMERATOR;
                copy = s;
            } else if (g_str_equal(word, " begin ") || g_str_equal(word, " end ")) {
                gboolean begin = g_str_equal(word, " begin ");
                if (*s++ != '{')
                    return FALSE;
                start = s;
                while (g_ascii_isalpha(*s))
                    s++;
                if (*s != '}' || start == s || s - start > 24)
                    return FALSE;
                g_snprintf(word, sizeof word, " %.*s ", (int)(s - start), start);
                const char *name = strstr(environments, word);
                if (!name)
                    return FALSE;
                s++;
                if (begin) {
                    if (++level >= G_N_ELEMENTS(env))
                        return FALSE;
                    env[level].name = name;
                    env[level].depth = depth;
                    env[level].column = 1;
                    env[level].columns = 0;
                    if (g_str_equal(word, " array ")) {
                        if (*s++ != '{')
                            return FALSE;
                        guint n = strspn(s, "lcr");
                        if (!n || n > 16 || s[n] != '}')
                            return FALSE;
                        env[level].columns = n;
                        s += n + 1;
                    }
                } else {
                    if (!level || env[level].name != name || env[level].depth != depth ||
                        (env[level].columns && env[level].column != env[level].columns))
                        return FALSE;
                    level--;
                }
            } else if (!strstr(commands, word)) {
                return FALSE;
            } else if (!font_depth && g_str_has_prefix(word, " math") && s[strspn(s, " \t\r\n")] == '{') {
                font_depth = depth + 1;
            }
        } else if (ch == '{') {
            if (++depth > 32)
                return FALSE;
        } else if (ch == '}') {
            if (!depth)
                return FALSE;
            if (depth == font_depth)
                font_depth = 0;
            depth--;
            if (argument[depth] == NUMERATOR) {
                argument[depth] = DENOMINATOR;
            } else if (argument[depth] == LOWER) {
                if (!g_str_has_prefix(s, "^{"))
                    return FALSE;
                g_string_append_len(out, copy, s - copy);
                copy = ++s;
                argument[depth] = UPPER;
            } else if (argument[depth]) {
                if (argument[depth] == UPPER && strspn(s + strspn(s, " \t\r\n"), "_^'"))
                    return FALSE;
                g_string_append_len(out, copy, s - copy);
                g_string_append(out, argument[depth] == UPPER ? "{\\int}" : "}");
                argument[depth] = NONE;
                copy = s;
            }
        } else if (ch == '&') {
            if (level && env[level].depth == depth)
                env[level].column++;
            if (++separators > 128)
                return FALSE;
        } else if (!font_depth && g_ascii_isalpha(ch) && g_ascii_isalpha(*s)) {
            /* itex treats gt^2 as one upright identifier with a script.
             * Separate TeX variables, but keep explicit font runs intact. */
            g_string_append_len(out, copy, s - copy);
            g_string_append_c(out, ' ');
            copy = s;
        } else if (!g_ascii_isalnum(ch) && !strchr(" \r\n\t+-*/=.,;:!?()[]<>|_^'", ch)) {
            return FALSE;
        }
    }
    g_string_append(out, copy);
    return !depth && !level && !argument[0];
}

static char *expression(char *source)
{
    static const char *const pairs[][2] = { {"$$", "$$"}, {"$", "$"}, {"\\[", "\\]"}, {"\\(", "\\)"} };
    char *tex = g_strstrip(source);
    for (guint i = 0; i < G_N_ELEMENTS(pairs); i++) {
        gsize n = strlen(pairs[i][0]);
        if (!g_str_has_prefix(tex, pairs[i][0]))
            continue;
        if (strlen(tex) <= 2 * n || !g_str_has_suffix(tex, pairs[i][1]))
            return NULL;
        tex[strlen(tex) - n] = 0;
        tex += n;
        g_strstrip(tex);
        break;
    }
    return *tex ? tex : NULL;
}

static gboolean render(const char *tex, gboolean display, int em, gsize print_pixels)
{
    const char *mark = display ? "$$" : "$";
    /* itex requires named relations for both XML angle brackets. */
    g_autoptr(GString) itex = g_string_new(mark);
    if (!append_math(tex, itex))
        return FALSE;
    g_string_append(itex, mark);
    g_string_replace(itex, "<", "\\lt ", 0);
    g_string_replace(itex, ">", "\\gt ", 0);
    char *xml = lsm_itex_to_mathml(itex->str, itex->len);
    if (!xml)
        return FALSE;
    LsmDomDocument *doc = NULL;
    if (!strstr(xml, "<merror") && strlen(xml) <= 256 * 1024)
        doc = lsm_dom_document_new_from_memory(xml, -1, NULL);
    lsm_itex_free_mathml_buffer(xml);
    if (!doc || !LSM_IS_MATHML_DOCUMENT(doc)) {
        g_clear_object(&doc);
        return FALSE;
    }
    LsmDomView *view = lsm_dom_document_create_view(doc);
    g_object_unref(doc);
    if (!view)
        return FALSE;
    double w = 0, h = 0, baseline = 0;
    lsm_dom_view_set_resolution(view, 72);
    lsm_dom_view_get_size(view, &w, &h, &baseline);
    double zoom = em / 12.0;
    w *= zoom;
    h *= zoom;
    baseline *= zoom;
    /* A lone relational sign or infinity can sit entirely above the
     * baseline. Keep the depth down to that baseline as transparent space. */
    if (!(w > 0 && w <= 4092 && h > 0 && h <= 1020 && baseline >= 0 && baseline <= 1020)) {
        g_object_unref(view);
        return FALSE;
    }
    IocTexSize size = { ceil(w) + 4, ceil(MAX(h, baseline)) + 4, round(baseline) + 2 };
    guint scale = ioc_tex_scale(size, print_pixels);
    if (!scale) {
        g_object_unref(view);
        return FALSE;
    }
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
        size.width * scale, size.height * scale);
    cairo_t *cr = cairo_create(surface);
    cairo_scale(cr, scale, scale);
    cairo_translate(cr, 2, 2);
    cairo_scale(cr, zoom, zoom);
    lsm_dom_view_render(view, cr, 0, 0);
    g_object_unref(view);
    gboolean ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    gsize bytes = (gsize)cairo_image_surface_get_stride(surface) * size.height * scale;
    ok = ok && cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS &&
         fwrite(&size, sizeof size, 1, stdout) == 1 &&
         fwrite(cairo_image_surface_get_data(surface), 1, bytes, stdout) == bytes;
    cairo_surface_destroy(surface);
    return ok;
}

int main(int argc, char **argv)
{
    if ((argc != 3 && argc != 4) || setrlimit(RLIMIT_CPU, &(struct rlimit){ 2, 2 }))
        return 1;
#ifndef __SANITIZE_ADDRESS__
    if (setrlimit(RLIMIT_AS, &(struct rlimit){ 512 * 1024 * 1024, 512 * 1024 * 1024 }))
        return 1;
#endif
    char source[IOC_TEX_LIMIT + 1];
    size_t len = fread(source, 1, sizeof source, stdin);
    if (!len || len > IOC_TEX_LIMIT || ferror(stdin) || memchr(source, 0, len))
        return 1;
    source[len] = 0;
    char *tex = expression(source);
    if (!tex)
        return 1;
    /* Lasem uses legacy Computer Modern encodings for large operators.
     * Font substitution can silently turn an integral into a letter. */
    const char *fonts[] = { "cmr10", "cmmi10", "cmex10", "cmsy10" };
    for (guint i = 0; i < G_N_ELEMENTS(fonts); i++) {
        g_autofree char *path = g_strdup_printf("/app/fonts/%s.ttf", fonts[i]);
        if (!FcConfigAppFontAddFile(FcConfigGetCurrent(), (const FcChar8 *)path))
            return 1;
    }
    guint64 em, print_pixels = 0;
    if (!g_ascii_string_to_unsigned(argv[2], 10, 10, 64, &em, NULL) ||
        (argc == 4 && (em != IOC_TEX_PRINT_EM ||
                       !g_ascii_string_to_unsigned(argv[3], 10, 1, G_MAXSIZE, &print_pixels, NULL))))
        return 1;
    return !render(tex, g_str_equal(argv[1], "display"), em, print_pixels);
}
