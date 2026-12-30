/* GTK 4 Broadway input for the first surface on a fresh private display. */
#define _DEFAULT_SOURCE 1
#include <gio/gio.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum { ENTER = 0, MOTION = 2, PRESS = 3, RELEASE = 4, SCROLL = 6, KEY_PRESS = 7, KEY_RELEASE = 8 };
enum { BUTTON1_MASK = 256, VOID_SYMBOL = 0xffffff };

typedef struct {
    GOutputStream *output;
    guint32 timestamp, x, y;
} Driver;

static gboolean upgrade(GIOStream *stream, GError **error)
{
    static const char request[] =
        "GET /socket HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Protocol: broadway\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    GOutputStream *output = g_io_stream_get_output_stream(stream);
    if (!g_output_stream_write_all(output, request, sizeof request - 1, NULL, NULL, error))
        return FALSE;
    g_autoptr(GDataInputStream) response = g_data_input_stream_new(g_io_stream_get_input_stream(stream));
    g_filter_input_stream_set_close_base_stream(G_FILTER_INPUT_STREAM(response), FALSE);
    g_autofree char *line = g_data_input_stream_read_line(response, NULL, NULL, error);
    if (!line && *error)
        return FALSE;
    if (!line || !g_str_has_prefix(line, "HTTP/1.1 101 ")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Broadway WebSocket upgrade failed");
        return FALSE;
    }
    return TRUE;
}

static gboolean send_event(Driver *driver, guint32 op, guint32 a, guint32 b, GError **error)
{
    guint32 x = driver->x, y = driver->y;
    const guint32 pointer[] = { op, 0, driver->timestamp, 1, 1, x, y, x, y, a, b };
    const guint32 key[] = { op, 0, driver->timestamp, a, b };
    gboolean keyboard = op == KEY_PRESS || op == KEY_RELEASE;
    const guint32 *words = keyboard ? key : pointer;
    gsize count = keyboard ? G_N_ELEMENTS(key) : G_N_ELEMENTS(pointer) - (op == MOTION);

    /* One masked binary WebSocket frame. The mask is opaque: XOR it with
     * each word only after converting the payload to network byte order. */
    guint32 mask;
    if (getentropy(&mask, sizeof mask) < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "WebSocket mask: %s", g_strerror(errno));
        return FALSE;
    }
    guint8 frame[6 + sizeof pointer] = { 0x82, 0x80 | (count * 4) };
    memcpy(frame + 2, &mask, 4);
    for (gsize i = 0; i < count; i++) {
        guint32 word = GUINT32_TO_BE(words[i]) ^ mask;
        memcpy(frame + 6 + 4 * i, &word, 4);
    }
    return g_output_stream_write_all(driver->output, frame, 6 + count * 4, NULL, NULL, error);
}

static gboolean number(const char *text, guint32 *value)
{
    if (!text || *text == '-')
        return FALSE;
    char *end;
    guint64 n = g_ascii_strtoull(text, &end, 10);
    if (end == text || *end || n > G_MAXUINT32)
        return FALSE;
    *value = n;
    return TRUE;
}

static gboolean dispatch(Driver *driver, char *line, GError **error)
{
    const char *space = " \t\r\n\v\f";
    char *rest;
    const char *action = strtok_r(line, space, &rest);
    if (!action || !number(strtok_r(NULL, space, &rest), &driver->x) ||
        !number(strtok_r(NULL, space, &rest), &driver->y))
        goto invalid;
    const char *arg = strtok_r(NULL, space, &rest);
    gboolean click = g_str_equal(action, "click");
    gboolean down = g_str_equal(action, "down");
    gboolean scroll = down || g_str_equal(action, "up");
    gboolean key = g_utf8_validate(action, -1, NULL) && !*g_utf8_next_char(action);
    guint32 state = 0;
    if ((click || key || (scroll && arg)) && !number(arg, &state))
        goto invalid;

    if (driver->timestamp == 1000 && !send_event(driver, ENTER, 0, 0, error))
        return FALSE;
    if (key) {
        gunichar code = g_utf8_get_char(action);
        return send_event(driver, KEY_PRESS, code, state, error) && send_event(driver, KEY_RELEASE, code, state, error);
    }
    if ((click || scroll) && !send_event(driver, MOTION, state, 0, error))
        return FALSE;
    if (click) {
        if (!send_event(driver, PRESS, state, 1, error) || !send_event(driver, RELEASE, state | BUTTON1_MASK, 1, error))
            return FALSE;
    } else if (scroll) {
        if (!send_event(driver, SCROLL, state, down, error))
            return FALSE;
    } else if (g_str_equal(action, "move")) {
        if (!send_event(driver, MOTION, BUTTON1_MASK, 0, error))
            return FALSE;
    } else if (g_str_equal(action, "press")) {
        if (!send_event(driver, PRESS, BUTTON1_MASK, 1, error))
            return FALSE;
    } else if (g_str_equal(action, "release")) {
        if (!send_event(driver, RELEASE, 0, 1, error))
            return FALSE;
    } else {
        goto invalid;
    }
    /* Flush compressed motion and acknowledge dispatch with a VoidSymbol key-up. */
    return send_event(driver, KEY_RELEASE, VOID_SYMBOL, 0, error);

invalid:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid Broadway input command");
    return FALSE;
}

static gboolean drive(const char *path, GError **error)
{
    g_autoptr(GSocket) socket = g_socket_new(G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, error);
    if (!socket)
        return FALSE;
    g_socket_set_timeout(socket, 5);
    g_autoptr(GSocketAddress) address = g_unix_socket_address_new(path);
    if (!g_socket_connect(socket, address, NULL, error))
        return FALSE;
    g_autoptr(GSocketConnection) connection = g_socket_connection_factory_create_connection(socket);
    GIOStream *stream = G_IO_STREAM(connection);
    if (!upgrade(stream, error))
        return FALSE;

    Driver driver = { .output = g_io_stream_get_output_stream(stream), .timestamp = 1000 };
    g_autofree char *line = NULL;
    size_t capacity = 0;
    while (getline(&line, &capacity, stdin) >= 0) {
        if (!dispatch(&driver, line, error))
            return FALSE;
        driver.timestamp += 50;
    }
    if (!feof(stdin)) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "Reading commands: %s", g_strerror(errno));
        return FALSE;
    }

    /* Drain only pending drawing commands before disconnecting. */
    char buffer[65536];
    ssize_t n;
    do {
        n = recv(g_socket_get_fd(socket), buffer, sizeof buffer, MSG_DONTWAIT);
    } while (n > 0 || (n < 0 && errno == EINTR));
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "Draining Broadway: %s", g_strerror(errno));
        return FALSE;
    }
    return TRUE;
}

int main(void)
{
    const char *runtime = g_getenv("XDG_RUNTIME_DIR");
    struct stat st;
    if (g_strcmp0(g_getenv("GDK_BACKEND"), "broadway") || g_strcmp0(g_getenv("BROADWAY_DISPLAY"), ":42") ||
        !runtime || !g_path_is_absolute(runtime) || lstat(runtime, &st) < 0 || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0077)) {
        g_printerr("control-pointer requires a private Broadway display\n");
        return 1;
    }
    g_autofree char *path = g_build_filename(runtime, "web.socket", NULL);
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path) || lstat(path, &st) < 0 ||
        !S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) {
        g_printerr("Missing or invalid private Broadway socket\n");
        return 1;
    }
    g_autoptr(GError) error = NULL;
    if (!drive(path, &error)) {
        g_printerr("control-pointer: %s\n", error->message);
        return 1;
    }
    return 0;
}
