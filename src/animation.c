#include "animation.h"
#include "control.h"

typedef struct {
    GArray *frames;
    GtkPicture *picture;
    GtkButton *button;
    GtkRange *scale;
    GtkLabel *counter;
    guint index, timer;
} Player;

static void player_free(gpointer data)
{
    Player *player = data;
    g_clear_handle_id(&player->timer, g_source_remove);
    g_array_unref(player->frames);
    g_free(player);
}

static void display(Player *player, guint index)
{
    /* Set the index before moving the slider: only user seeks should pause. */
    player->index = index;
    IocFrame *frame = &g_array_index(player->frames, IocFrame, index);
    gtk_picture_set_paintable(player->picture, GDK_PAINTABLE(frame->texture));
    char position[32];
    g_snprintf(position, sizeof position, "%u / %u", index + 1, player->frames->len);
    gtk_label_set_text(player->counter, position);
    gtk_range_set_value(player->scale, index + 1);
    g_snprintf(position, sizeof position, "Frame %u of %u", index + 1, player->frames->len);
    gtk_accessible_update_property(GTK_ACCESSIBLE(player->scale), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, position, -1);
}

static void playback_button(GtkButton *button, gboolean playing)
{
    gtk_button_set_label(button, playing ? "Pause" : "Play");
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   playing ? "Pause animation" : "Play animation", -1);
}

static void pause_playback(Player *player)
{
    g_clear_handle_id(&player->timer, g_source_remove);
    playback_button(player->button, FALSE);
}

static void advance(gpointer data);

static void schedule(GtkWidget *content, Player *player)
{
    if (player->index + 1 == player->frames->len || !gtk_widget_get_mapped(content)) {
        pause_playback(player);
        return;
    }
    guint delay = g_array_index(player->frames, IocFrame, player->index).delay_ms;
    player->timer = g_timeout_add_once(delay, advance, content);
}

static void advance(gpointer data)
{
    g_autoptr(GtkWidget) content = g_object_ref(GTK_WIDGET(data));
    Player *player = g_object_get_data(G_OBJECT(content), "ioc-player");
    player->timer = 0;
    display(player, player->index + 1);
    schedule(content, player);
}

static void toggle(GtkButton *button, GtkWidget *content)
{
    Player *player = g_object_get_data(G_OBJECT(content), "ioc-player");
    if (player->timer) {
        pause_playback(player);
    } else if (gtk_widget_get_mapped(content)) {
        if (player->index + 1 == player->frames->len)
            display(player, 0);
        playback_button(button, TRUE);
        schedule(content, player);
    }
}

static void seek(GtkRange *range, GtkWidget *content)
{
    Player *player = g_object_get_data(G_OBJECT(content), "ioc-player");
    guint index = (guint)(gtk_range_get_value(range) + 0.5) - 1;
    if (index != player->index && index < player->frames->len) {
        pause_playback(player);
        display(player, index);
    }
}

static void removed(AdwClamp *slot, GParamSpec *spec, gpointer data)
{
    (void)spec;
    (void)data;
    if (!gtk_widget_get_parent(GTK_WIDGET(slot)))
        adw_clamp_set_child(slot, NULL);
}

void ioc_animation_show(AdwClamp *slot, GtkWidget *picture, guint width, GArray *frames)
{
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *image = adw_clamp_new();
    adw_clamp_set_unit(ADW_CLAMP(image), ADW_LENGTH_UNIT_PX);
    adw_clamp_set_maximum_size(ADW_CLAMP(image), width);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(image), width);
    adw_clamp_set_child(ADW_CLAMP(image), picture);
    gtk_box_append(GTK_BOX(content), image);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *button = gtk_button_new();
    playback_button(GTK_BUTTON(button), FALSE);
    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, frames->len, 1);
    ioc_scale_scroll_by_step(scale);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_scale_set_digits(GTK_SCALE(scale), 0);
    gtk_range_set_round_digits(GTK_RANGE(scale), 0);
    gtk_widget_set_hexpand(scale, TRUE);
    const char *hint = "Use the mouse wheel or arrow keys to change frames and pause playback";
    gtk_widget_set_tooltip_text(scale, hint);
    gtk_accessible_update_property(GTK_ACCESSIBLE(scale), GTK_ACCESSIBLE_PROPERTY_LABEL, "Animation frame",
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, hint, -1);
    GtkWidget *counter = gtk_label_new(NULL);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(row), scale);
    gtk_box_append(GTK_BOX(row), counter);
    gtk_box_append(GTK_BOX(content), row);

    /* Only the output container owns the cache. Controls retained elsewhere
     * cannot call into a freed player, and the timer does not keep it alive. */
    Player *player = g_new0(Player, 1);
    player->frames = g_array_ref(frames);
    player->picture = GTK_PICTURE(picture);
    player->button = GTK_BUTTON(button);
    player->scale = GTK_RANGE(scale);
    player->counter = GTK_LABEL(counter);
    g_object_set_data_full(G_OBJECT(content), "ioc-player", player, player_free);
    display(player, 0);
    g_signal_connect_object(button, "clicked", G_CALLBACK(toggle), content, 0);
    g_signal_connect_object(scale, "value-changed", G_CALLBACK(seek), content, 0);
    g_signal_connect_swapped(content, "unmap", G_CALLBACK(pause_playback), player);
    g_signal_connect(slot, "notify::parent", G_CALLBACK(removed), NULL);
    adw_clamp_set_maximum_size(slot, MAX(width, 320u));
    adw_clamp_set_tightening_threshold(slot, MAX(width, 320u));
    adw_clamp_set_child(slot, content);
}
