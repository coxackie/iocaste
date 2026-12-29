#include "report-static.h"
#include "mesh.h"

#define VIEW_MIME "application/vnd.jupyter.widget-view+json"
#define SAVED_IMAGE "saved static image only."
#define NO_FIGURE "no saved figure available for this report."
#define FIRST_FRAME "first decoded frame of the saved animation only."

const char *ioc_report_static_note(yyjson_val *data, gboolean image, gboolean animation)
{
    /* A bundle can advertise both. Neither model IDs nor trace types matter. */
    gboolean widget = yyjson_is_obj(yyjson_obj_get(data, VIEW_MIME));
    gboolean plotly = yyjson_is_obj(yyjson_obj_get(data, IOC_MESH_MIME));

    if (plotly) {
        if (animation)
            return widget ? "Widget and Plotly: " FIRST_FRAME : "Plotly: " FIRST_FRAME;
        if (image)
            return widget ? "Widget and Plotly: " SAVED_IMAGE : "Plotly: " SAVED_IMAGE;
        return widget ? "Widget and Plotly: " NO_FIGURE : "Plotly: " NO_FIGURE;
    }
    if (animation)
        return widget ? "Widget: " FIRST_FRAME : "Animation: first decoded frame only.";
    if (widget)
        return image ? "Widget: " SAVED_IMAGE : "Widget: saved output only, not live state.";
    return NULL;
}
