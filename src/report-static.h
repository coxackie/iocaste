#pragma once

#include <glib.h>
#include <yyjson.h>

/* Borrowed plain text or NULL. Flags describe the exported image, not MIME
 * availability. Animation attachments may pass NULL for data. */
const char *ioc_report_static_note(yyjson_val *data, gboolean image, gboolean animation);
