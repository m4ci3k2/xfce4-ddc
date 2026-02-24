#include <gtk/gtk.h>
#include <libxfce4panel/xfce-panel-plugin.h>
#include <libxfce4panel/xfce-panel-macros.h>

#define DDC_VCP_BRIGHTNESS 10

typedef struct
{
    XfcePanelPlugin *plugin;
    GtkWidget *scale;
    guint timeout_id;
    gint pending_value;
} XfceDdcPlugin;

static gboolean
run_command_capture(const gchar *command,
                    gchar **stdout_output,
                    gchar **stderr_output,
                    GError **error)
{
    gint exit_status = 0;

    if (!g_spawn_command_line_sync(command,
                                   stdout_output,
                                   stderr_output,
                                   &exit_status,
                                   error))
    {
        return FALSE;
    }

    return exit_status == 0;
}

static gboolean
set_brightness(gint value)
{
    g_autofree gchar *command = g_strdup_printf("ddcutil setvcp %d %d --brief", DDC_VCP_BRIGHTNESS, value);
    g_autofree gchar *output = NULL;
    g_autofree gchar *errors = NULL;
    g_autoptr(GError) error = NULL;

    if (!run_command_capture(command, &output, &errors, &error))
    {
        g_warning("Falha ao ajustar brilho via ddcutil: %s%s%s",
                  error != NULL ? error->message : "",
                  (errors != NULL && *errors != '\0') ? " - " : "",
                  (errors != NULL) ? errors : "");
        return FALSE;
    }

    return TRUE;
}

static gboolean
parse_ddc_brightness(const gchar *text,
                     gint *current,
                     gint *maximum)
{
    g_autoptr(GRegex) regex = NULL;
    g_autoptr(GMatchInfo) match = NULL;
    g_autoptr(GError) error = NULL;

    regex = g_regex_new("current value = ([0-9]+), max value = ([0-9]+)", 0, 0, &error);
    if (regex == NULL)
    {
        g_warning("Falha ao criar regex para parsear saída do ddcutil: %s", error->message);
        return FALSE;
    }

    if (!g_regex_match(regex, text, 0, &match))
        return FALSE;

    g_autofree gchar *cur_text = g_match_info_fetch(match, 1);
    g_autofree gchar *max_text = g_match_info_fetch(match, 2);

    if (cur_text == NULL || max_text == NULL)
        return FALSE;

    *current = (gint) g_ascii_strtoll(cur_text, NULL, 10);
    *maximum = (gint) g_ascii_strtoll(max_text, NULL, 10);
    return TRUE;
}

static gboolean
read_current_brightness(gint *current,
                        gint *maximum)
{
    g_autofree gchar *output = NULL;
    g_autofree gchar *errors = NULL;
    g_autoptr(GError) error = NULL;

    if (!run_command_capture("ddcutil getvcp 10 --brief", &output, &errors, &error))
    {
        g_warning("Falha ao consultar brilho via ddcutil: %s%s%s",
                  error != NULL ? error->message : "",
                  (errors != NULL && *errors != '\0') ? " - " : "",
                  (errors != NULL) ? errors : "");
        return FALSE;
    }

    return parse_ddc_brightness(output != NULL ? output : "", current, maximum);
}

static gboolean
apply_brightness_timeout(gpointer user_data)
{
    XfceDdcPlugin *ddc = user_data;
    ddc->timeout_id = 0;

    if (!set_brightness(ddc->pending_value))
    {
        gtk_widget_set_tooltip_text(ddc->scale, "Não foi possível definir brilho (verifique permissões do ddcutil).");
    }

    return G_SOURCE_REMOVE;
}

static void
scale_value_changed(GtkRange *range,
                    gpointer user_data)
{
    XfceDdcPlugin *ddc = user_data;

    ddc->pending_value = (gint) gtk_range_get_value(range);

    if (ddc->timeout_id != 0)
        g_source_remove(ddc->timeout_id);

    ddc->timeout_id = g_timeout_add(125, apply_brightness_timeout, ddc);
}

static void
plugin_free_data(gpointer user_data,
                 GObject *where_the_plugin_was)
{
    XfceDdcPlugin *ddc = user_data;
    (void) where_the_plugin_was;

    if (ddc->timeout_id != 0)
        g_source_remove(ddc->timeout_id);

    g_free(ddc);
}

static void
xfce4_ddc_construct(XfcePanelPlugin *plugin)
{
    XfceDdcPlugin *ddc = g_new0(XfceDdcPlugin, 1);
    GtkWidget *box;
    gint current = 50;
    gint maximum = 100;

    ddc->plugin = plugin;

    box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_add(GTK_CONTAINER(plugin), box);

    ddc->scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(ddc->scale), FALSE);
    gtk_widget_set_size_request(ddc->scale, 120, -1);
    gtk_widget_set_tooltip_text(ddc->scale, "Brilho do monitor via ddcutil");

    if (read_current_brightness(&current, &maximum) && maximum > 0)
    {
        gtk_range_set_range(GTK_RANGE(ddc->scale), 0, maximum);
        gtk_range_set_value(GTK_RANGE(ddc->scale), current);
    }
    else
    {
        gtk_widget_set_tooltip_text(ddc->scale, "Não foi possível ler brilho atual via ddcutil.");
    }

    g_signal_connect(ddc->scale, "value-changed", G_CALLBACK(scale_value_changed), ddc);
    gtk_box_pack_start(GTK_BOX(box), ddc->scale, TRUE, TRUE, 0);

    g_object_weak_ref(G_OBJECT(plugin), plugin_free_data, ddc);

    gtk_widget_show_all(GTK_WIDGET(plugin));
}

XFCE_PANEL_PLUGIN_REGISTER(xfce4_ddc_construct)
