#include "notebook.h"

#ifdef IOC_DESKTOP
#include "window.h"
#include "recovery.h"
#include "slide-settings.h"

static void activate(GtkApplication *app)
{
    ioc_window_new(app, NULL);
}

static void open_files(GtkApplication *app, GFile **files, gint count, const char *hint)
{
    (void)hint;
    for (gint i = 0; i < count; i++)
        ioc_window_new(app, files[i]);
}

static int desktop(int argc, char **argv)
{
    g_set_application_name("Iocaste");
    g_autoptr(AdwApplication) app = adw_application_new(IOC_APP_ID, G_APPLICATION_HANDLES_OPEN);
    g_application_set_option_context_parameter_string(G_APPLICATION(app), "[NOTEBOOK…]");
    g_application_set_option_context_summary(G_APPLICATION(app),
        "Open local Jupyter notebooks, or use the offline commands:\n"
        "  iocaste --version\n  iocaste new FILE\n  iocaste inspect FILE\n  iocaste edit FILE INDEX TEXT NEW_FILE");
    g_signal_connect(app, "startup", G_CALLBACK(ioc_window_setup), NULL);
    g_signal_connect(app, "startup", G_CALLBACK(ioc_recovery_start), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(open_files), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    ioc_slide_settings_save();
    return status;
}
#endif

static void inspect(IocNotebook *book)
{
    const char *kernel = ioc_notebook_kernel(book);
    g_autofree char *escaped = kernel ? g_strescape(kernel, NULL) : NULL;
    g_print("nbformat 4.%u | kernel: %s | cells: %u\n", ioc_notebook_minor(book),
            escaped ? escaped : "(none)", ioc_notebook_count(book));
    for (guint i = 0; i < ioc_notebook_count(book); i++) {
        IocCell *cell = ioc_notebook_cell(book, i);
        const char *id = ioc_cell_id(cell);
        const GString *source = ioc_cell_source(cell);
        g_print("%u  %s  %s  outputs: %u\n", i, source ? ioc_cell_kind(cell) : "(opaque)",
                id ? id : "(no id)", ioc_cell_output_count(cell));
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && g_str_equal(argv[1], "--version")) {
        g_print("Iocaste %s\n", IOC_VERSION);
        return 0;
    }
#ifdef IOC_DESKTOP
    if (argc == 1 || !(g_str_equal(argv[1], "new") || g_str_equal(argv[1], "inspect") ||
                       g_str_equal(argv[1], "edit")))
        return desktop(argc, argv);
#endif
    gboolean create = argc == 3 && g_str_equal(argv[1], "new");
    gboolean show = argc == 3 && g_str_equal(argv[1], "inspect");
    gboolean edit = argc == 6 && g_str_equal(argv[1], "edit");
    if (!create && !show && !edit) {
        g_printerr("Usage: iocaste --version\n"
                   "       iocaste new FILE\n"
                   "       iocaste inspect FILE\n"
                   "       iocaste edit FILE ZERO_BASED_INDEX TEXT NEW_FILE\n");
        return 2;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(IocNotebook) book = create ? ioc_notebook_new() : ioc_notebook_open(argv[2], &error);
    if (book && show) {
        inspect(book);
        return 0;
    }
    if (create && ioc_notebook_save_as(book, argv[2], &error))
        return 0;
    if (book && edit) {
        guint64 index;
        if (!g_ascii_string_to_unsigned(argv[3], 10, 0, G_MAXUINT, &index, NULL) ||
            index >= ioc_notebook_count(book)) {
            g_printerr("iocaste: invalid cell index\n");
            return 2;
        }
        if (ioc_cell_set_source(ioc_notebook_cell(book, index), argv[4], -1, &error) &&
            ioc_notebook_save_as(book, argv[5], &error))
            return 0;
    }
    g_printerr("iocaste: %s\n", error->message);
    return 1;
}
