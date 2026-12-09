#include "ddc-backend.h"
#include "ddc-scalemenuitem.h"
#include "gdk/gdk.h"
#include <gtk/gtk.h>
#include <libxfce4panel/xfce-panel-macros.h>
#include <libxfce4panel/xfce-panel-plugin.h>

// Delay before a slider change is sent to the monitor (debounce)
#define DEBOUNCE_MS 75
// Scroll wheel step, in percent of each monitor's maximum brightness
#define SCROLL_STEP_PERCENT 5
// Minimum time between automatic re-detections (avoids retry loops)
#define REDETECT_COOLDOWN_US (30 * G_USEC_PER_SEC)

typedef struct _XfceDdcPlugin XfceDdcPlugin;

// State of one DDC/CI display
typedef struct {
  XfceDdcPlugin *plugin;
  DdcDisplay *display;       // Bus, model, serial, connector and label
  GCancellable *cancellable; // Cancelled when the monitor is discarded
  GtkWidget *scale_item;     // Slider in the popup menu (NULL while closed)
  gulong value_changed_id;   // Handler of scale_item
  gint maximum;              // Maximum brightness reported by the monitor
  gint value;                // Last known or requested brightness
  gboolean has_value;        // TRUE once a value was read or requested
  gboolean busy;             // A ddcutil process is running for this monitor
  gboolean read_wanted;      // A refresh read is requested
  gboolean has_pending;      // A write is waiting for the current process
  gint pending_value;        // Latest value to write
  guint debounce_id;         // Timer used to debounce slider changes
} DdcMonitor;

// Main structure to hold the plugin state
struct _XfceDdcPlugin {
  XfcePanelPlugin *plugin;   // Reference to the XFCE panel plugin
  GtkWidget *button;         // Panel toggle button
  GtkWidget *menu;           // Popup menu, built on open, NULL while closed
  guint menu_idle_id;        // Pending destruction of a closed menu (0 = none)
  GCancellable *cancellable; // Cancels detection requests
  GPtrArray *monitors;       // DdcMonitor *, owned
  gboolean detecting;        // A detect process is running
  gint64 last_detect;        // Monotonic time of the last detect (0 = never)
  gchar *status;             // Extra tooltip line describing a problem
  gchar *cache_path;         // Plugin rc file used to remember the buses
};

/*
 * A request sent to ddcutil. It keeps its own reference to the cancellable,
 * so the completion callback can tell whether the plugin or the monitor was
 * already destroyed without touching them.
 */
typedef struct {
  XfceDdcPlugin *plugin;     // Only used when the request is not cancelled
  DdcMonitor *monitor;       // NULL for detect requests
  GCancellable *cancellable; // Referenced
  gint value;                // Value being written
} DdcRequest;

static void start_detect(XfceDdcPlugin *ddc, gboolean force);
static void set_displays(XfceDdcPlugin *ddc, GPtrArray *displays,
                         gboolean save);
static void save_cache(XfceDdcPlugin *ddc);
static void update_tooltip(XfceDdcPlugin *ddc);
static void build_menu(XfceDdcPlugin *ddc);
static void menu_destroy_now(XfceDdcPlugin *ddc);
static void menu_destroy_later(XfceDdcPlugin *ddc);
static void menu_deactivate_cb(GtkWidget *menu, gpointer user_data);
static void monitor_kick(DdcMonitor *m);
static void monitor_request_value(DdcMonitor *m, gint raw);
static void scale_value_changed(GtkWidget *item, gdouble value,
                                gpointer user_data);
static gboolean debounce_timeout(gpointer user_data);
static void read_done(GObject *source, GAsyncResult *result,
                      gpointer user_data);
static void write_done(GObject *source, GAsyncResult *result,
                       gpointer user_data);
static void detect_done(GObject *source, GAsyncResult *result,
                        gpointer user_data);

static DdcRequest *request_new(XfceDdcPlugin *ddc, DdcMonitor *monitor,
                               GCancellable *cancellable, gint value) {
  DdcRequest *req = g_new0(DdcRequest, 1);

  req->plugin = ddc;
  req->monitor = monitor;
  req->cancellable = g_object_ref(cancellable);
  req->value = value;
  return req;
}

static void request_free(DdcRequest *req) {
  g_object_unref(req->cancellable);
  g_free(req);
}

static void monitor_free(gpointer data) {
  DdcMonitor *m = data;

  if (m->debounce_id != 0)
    g_source_remove(m->debounce_id);

  // Pending callbacks see the cancellation and do not touch the monitor
  g_cancellable_cancel(m->cancellable);
  g_object_unref(m->cancellable);
  ddc_display_free(m->display);
  g_free(m);
}

static DdcMonitor *monitor_new(XfceDdcPlugin *ddc, const DdcDisplay *display) {
  DdcMonitor *m = g_new0(DdcMonitor, 1);

  m->plugin = ddc;
  m->display = ddc_display_copy(display);
  m->cancellable = g_cancellable_new();
  m->maximum = 100;
  return m;
}

/* Disconnects the slider of a monitor. The slider itself is destroyed with
 * the menu. */
static void monitor_detach_slider(DdcMonitor *m) {
  if (m->scale_item != NULL) {
    g_signal_handler_disconnect(m->scale_item, m->value_changed_id);
    m->scale_item = NULL;
    m->value_changed_id = 0;
  }
}

/* Destroys the popup menu now, if there is one. Callable at any time: the
 * sliders are detached first, so no callback reaches a destroyed widget. */
static void menu_destroy_now(XfceDdcPlugin *ddc) {
  GtkWidget *menu = ddc->menu;

  if (ddc->menu_idle_id != 0) {
    g_source_remove(ddc->menu_idle_id);
    ddc->menu_idle_id = 0;
  }
  if (menu == NULL)
    return;

  ddc->menu = NULL;
  g_signal_handlers_disconnect_by_func(menu, menu_deactivate_cb, ddc);
  for (guint i = 0; i < ddc->monitors->len; i++)
    monitor_detach_slider(g_ptr_array_index(ddc->monitors, i));

  // Destroying an attached menu detaches it from the button
  gtk_widget_destroy(menu);
}

static gboolean menu_destroy_idle(gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;

  ddc->menu_idle_id = 0;
  menu_destroy_now(ddc);
  return G_SOURCE_REMOVE;
}

/* Destroys the menu on idle: GTK may still emit signals while it closes. */
static void menu_destroy_later(XfceDdcPlugin *ddc) {
  if (ddc->menu_idle_id == 0)
    ddc->menu_idle_id = g_idle_add(menu_destroy_idle, ddc);
}

static gint monitor_percent(const DdcMonitor *m, gint raw) {
  if (m->maximum <= 0)
    return 0;
  return (raw * 100 + m->maximum / 2) / m->maximum;
}

/* Moves the slider without triggering a write to the monitor. Does nothing
 * while the menu is closed. */
static void monitor_set_slider(DdcMonitor *m, gint value) {
  if (m->scale_item == NULL)
    return;

  g_signal_handler_block(m->scale_item, m->value_changed_id);
  ddc_scale_menu_item_set_range(DDC_SCALE_MENU_ITEM(m->scale_item), 0,
                                m->maximum);
  ddc_scale_menu_item_set_value(DDC_SCALE_MENU_ITEM(m->scale_item), value);
  g_signal_handler_unblock(m->scale_item, m->value_changed_id);
}

/* Shows "Brightness" with one line per monitor in the panel tooltip. */
static void update_tooltip(XfceDdcPlugin *ddc) {
  GString *text = g_string_new(NULL);

  if (ddc->monitors->len == 0) {
    g_string_append(text, "No DDC/CI monitors found.\n"
                          "Check that ddcutil works and that your user is in "
                          "the i2c group (sudo usermod -aG i2c $USER), then "
                          "log in again.");
  } else {
    g_string_append(text, "Brightness");
    for (guint i = 0; i < ddc->monitors->len; i++) {
      DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

      if (m->has_value)
        g_string_append_printf(text, "\n%s: %d%%", m->display->label,
                               monitor_percent(m, m->value));
      else
        g_string_append_printf(text, "\n%s: unknown", m->display->label);
    }
  }

  if (ddc->status != NULL)
    g_string_append_printf(text, "\n%s", ddc->status);

  gtk_widget_set_tooltip_text(ddc->button, text->str);
  g_string_free(text, TRUE);
}

/* Builds a fresh popup: a label and a slider per monitor, or a placeholder.
 * Any previous menu is destroyed first. */
static void build_menu(XfceDdcPlugin *ddc) {
  GtkWidget *menu;

  menu_destroy_now(ddc);

  menu = gtk_menu_new();
  gtk_menu_attach_to_widget(GTK_MENU(menu), ddc->button, NULL);
  g_signal_connect(menu, "deactivate", G_CALLBACK(menu_deactivate_cb), ddc);
  ddc->menu = menu;

  if (ddc->monitors->len == 0) {
    GtkWidget *item = gtk_menu_item_new_with_label("No DDC/CI monitors found");

    gtk_widget_set_sensitive(item, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
  }

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    GtkWidget *label = gtk_menu_item_new_with_label(m->display->label);

    gtk_widget_set_sensitive(label, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), label);

    m->scale_item =
        ddc_scale_menu_item_new_with_range(0.0, m->maximum, 1.0, 0.0);
    // Set the value before connecting: building the menu is not a user change
    ddc_scale_menu_item_set_value(DDC_SCALE_MENU_ITEM(m->scale_item),
                                  m->value);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), m->scale_item);
    m->value_changed_id = g_signal_connect(m->scale_item, "value-changed",
                                           G_CALLBACK(scale_value_changed), m);
  }

  gtk_widget_show_all(menu);
}

/* Applies a slider value from the user. */
static void scale_value_changed(GtkWidget *item, gdouble value,
                                gpointer user_data) {
  (void)item;
  monitor_request_value(user_data, (gint)(value + 0.5));
}

/* Records a requested brightness and queues it for writing after a debounce.
 * Used by the slider and by the scroll wheel. m->value always holds the
 * latest requested value, so repeated requests accumulate. */
static void monitor_request_value(DdcMonitor *m, gint raw) {
  m->value = raw;
  m->has_value = TRUE;
  m->pending_value = raw;

  if (m->debounce_id != 0)
    g_source_remove(m->debounce_id);
  m->debounce_id = g_timeout_add(DEBOUNCE_MS, debounce_timeout, m);

  update_tooltip(m->plugin);
}

static gboolean debounce_timeout(gpointer user_data) {
  DdcMonitor *m = user_data;

  m->debounce_id = 0;
  m->has_pending = TRUE;
  monitor_kick(m);
  return G_SOURCE_REMOVE;
}

static void start_read(DdcMonitor *m) {
  DdcRequest *req = request_new(m->plugin, m, m->cancellable, 0);

  m->busy = TRUE;
  ddc_read_async(m->display->bus, m->cancellable, read_done, req);
}

static void start_write(DdcMonitor *m, gint value) {
  DdcRequest *req = request_new(m->plugin, m, m->cancellable, value);

  m->busy = TRUE;
  ddc_write_async(m->display->bus, value, m->cancellable, write_done, req);
}

/* Starts the next ddcutil process for this monitor, if none is running.
 * A pending write has priority over a refresh read. */
static void monitor_kick(DdcMonitor *m) {
  if (m->busy)
    return;

  if (m->has_pending) {
    m->has_pending = FALSE;
    start_write(m, m->pending_value);
  } else if (m->read_wanted) {
    m->read_wanted = FALSE;
    start_read(m);
  }
}

/* A read or write failed: the bus number may be stale, so re-detect. */
static void monitor_failed(DdcMonitor *m, const GError *error) {
  const gchar *message = error != NULL ? error->message : "unknown error";

  g_warning("ddcutil failed on bus %d: %s", m->display->bus, message);
  g_free(m->plugin->status);
  m->plugin->status =
      g_strdup_printf("Last ddcutil error (bus %d): %s", m->display->bus,
                      message);
  start_detect(m->plugin, FALSE);
}

static void monitor_apply_reading(DdcMonitor *m, gint current, gint maximum) {
  m->maximum = maximum;

  if (m->has_pending || m->debounce_id != 0) {
    // The user is changing the value: keep it
    monitor_set_slider(m, m->value);
  } else {
    m->value = current;
    m->has_value = TRUE;
    monitor_set_slider(m, current);
  }
}

static void read_done(GObject *source, GAsyncResult *result,
                      gpointer user_data) {
  DdcRequest *req = user_data;
  DdcMonitor *m;
  gint current = 0, maximum = 0;
  g_autoptr(GError) error = NULL;

  (void)source;
  if (g_cancellable_is_cancelled(req->cancellable)) {
    request_free(req);
    return;
  }

  m = req->monitor;
  m->busy = FALSE;
  if (ddc_read_finish(result, &current, &maximum, &error) && maximum > 0)
    monitor_apply_reading(m, current, maximum);
  else
    monitor_failed(m, error);

  update_tooltip(m->plugin);
  request_free(req);
  monitor_kick(m);
}

static void write_done(GObject *source, GAsyncResult *result,
                       gpointer user_data) {
  DdcRequest *req = user_data;
  DdcMonitor *m;
  g_autoptr(GError) error = NULL;

  (void)source;
  if (g_cancellable_is_cancelled(req->cancellable)) {
    request_free(req);
    return;
  }

  m = req->monitor;
  m->busy = FALSE;
  if (ddc_write_finish(result, &error)) {
    // Keep a newer value the user set while this write was running
    if (!m->has_pending && m->debounce_id == 0)
      m->value = req->value;
    m->has_value = TRUE;
  } else {
    // The optimistic value is not on the monitor: read the real one back
    m->read_wanted = TRUE;
    monitor_failed(m, error);
  }

  update_tooltip(m->plugin);
  request_free(req);
  monitor_kick(m);
}

/* Returns TRUE when the new display list is the same as the current one. */
static gboolean displays_match(XfceDdcPlugin *ddc, const GPtrArray *displays) {
  if (displays->len != ddc->monitors->len)
    return FALSE;

  for (guint i = 0; i < displays->len; i++) {
    const DdcDisplay *a = g_ptr_array_index(displays, i);
    const DdcDisplay *b = ((DdcMonitor *)g_ptr_array_index(ddc->monitors, i))
                              ->display;

    if (a->bus != b->bus || g_strcmp0(a->model, b->model) != 0 ||
        g_strcmp0(a->serial, b->serial) != 0 ||
        g_strcmp0(a->connector, b->connector) != 0 ||
        g_strcmp0(a->label, b->label) != 0)
      return FALSE;
  }

  return TRUE;
}

/* Takes ownership of displays. Rebuilds the monitors only when they changed. */
static void set_displays(XfceDdcPlugin *ddc, GPtrArray *displays,
                         gboolean save) {
  if (displays_match(ddc, displays)) {
    g_ptr_array_unref(displays);
    return;
  }

  // An open menu cannot show the new monitors: close it, the next click
  // builds a new one
  if (ddc->menu != NULL) {
    gtk_menu_popdown(GTK_MENU(ddc->menu));
    menu_destroy_now(ddc);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ddc->button), FALSE);
  }

  g_ptr_array_set_size(ddc->monitors, 0); // Frees the old monitors
  for (guint i = 0; i < displays->len; i++)
    g_ptr_array_add(ddc->monitors,
                    monitor_new(ddc, g_ptr_array_index(displays, i)));
  g_ptr_array_unref(displays);

  if (save)
    save_cache(ddc);

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->read_wanted = TRUE;
    monitor_kick(m);
  }

  update_tooltip(ddc);
}

static void start_detect(XfceDdcPlugin *ddc, gboolean force) {
  gint64 now = g_get_monotonic_time();

  if (ddc->detecting)
    return;
  if (!force && ddc->last_detect != 0 &&
      now - ddc->last_detect < REDETECT_COOLDOWN_US)
    return;

  ddc->detecting = TRUE;
  ddc->last_detect = now;
  ddc_detect_async(ddc->cancellable, detect_done,
                   request_new(ddc, NULL, ddc->cancellable, 0));
}

static void detect_done(GObject *source, GAsyncResult *result,
                        gpointer user_data) {
  DdcRequest *req = user_data;
  XfceDdcPlugin *ddc = req->plugin;
  GPtrArray *displays = NULL;
  g_autoptr(GError) error = NULL;

  (void)source;
  if (g_cancellable_is_cancelled(req->cancellable)) {
    request_free(req);
    return;
  }

  ddc->detecting = FALSE;
  if (ddc_detect_finish(result, &displays, &error)) {
    g_free(ddc->status);
    ddc->status = NULL;
    set_displays(ddc, displays, TRUE);
  } else {
    g_free(ddc->status);
    if (error->domain == G_SPAWN_ERROR)
      ddc->status = g_strdup_printf(
          "Could not start ddcutil (%s). Install the ddcutil package.",
          error->message);
    else
      ddc->status = g_strdup_printf("ddcutil detect failed: %s",
                                    error->message);
    g_warning("%s", ddc->status);
    update_tooltip(ddc);
  }

  request_free(req);
}

/* Loads the buses remembered from the last detection, or NULL. */
static GPtrArray *load_cache(XfceDdcPlugin *ddc) {
  g_autoptr(GKeyFile) keys = g_key_file_new();
  GPtrArray *displays;

  if (ddc->cache_path == NULL ||
      !g_key_file_load_from_file(keys, ddc->cache_path, G_KEY_FILE_NONE, NULL))
    return NULL;

  displays = g_ptr_array_new_with_free_func(ddc_display_free);
  for (guint i = 0;; i++) {
    g_autofree gchar *group = g_strdup_printf("display-%u", i);
    DdcDisplay *d;

    if (!g_key_file_has_group(keys, group))
      break;

    d = g_new0(DdcDisplay, 1);
    d->bus = g_key_file_get_integer(keys, group, "bus", NULL);
    d->model = g_key_file_get_string(keys, group, "model", NULL);
    d->serial = g_key_file_get_string(keys, group, "serial", NULL);
    d->connector = g_key_file_get_string(keys, group, "connector", NULL);
    d->label = g_key_file_get_string(keys, group, "label", NULL);
    if (d->label == NULL)
      d->label = g_strdup_printf("Display %u", i + 1);

    if (d->bus > 0)
      g_ptr_array_add(displays, d);
    else
      ddc_display_free(d);
  }

  if (displays->len == 0) {
    g_ptr_array_unref(displays);
    return NULL;
  }
  return displays;
}

static void save_cache(XfceDdcPlugin *ddc) {
  g_autoptr(GKeyFile) keys = g_key_file_new();
  g_autoptr(GError) error = NULL;

  if (ddc->cache_path == NULL || ddc->monitors->len == 0)
    return;

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    g_autofree gchar *group = g_strdup_printf("display-%u", i);

    g_key_file_set_integer(keys, group, "bus", m->display->bus);
    if (m->display->model != NULL)
      g_key_file_set_string(keys, group, "model", m->display->model);
    if (m->display->serial != NULL)
      g_key_file_set_string(keys, group, "serial", m->display->serial);
    if (m->display->connector != NULL)
      g_key_file_set_string(keys, group, "connector", m->display->connector);
    g_key_file_set_string(keys, group, "label", m->display->label);
  }

  if (!g_key_file_save_to_file(keys, ddc->cache_path, &error))
    g_warning("Unable to save monitor cache: %s", error->message);
}

/* Triggered when the user moves the button's scroll wheel: changes every
 * monitor by 5% of its own maximum. Works with the menu closed. */
static gboolean button_scroll_cb(GtkWidget *widget, GdkEventScroll *event,
                                 gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  gint direction;

  (void)widget;
  if (event->direction == GDK_SCROLL_UP)
    direction = 1;
  else if (event->direction == GDK_SCROLL_DOWN)
    direction = -1;
  else
    return FALSE;

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    gint step, raw;

    if (!m->has_value)
      continue;

    step = (m->maximum * SCROLL_STEP_PERCENT + 50) / 100;
    if (step < 1)
      step = 1;

    // m->value already includes any write still queued
    raw = m->value + direction * step;
    if (raw < 0)
      raw = 0;
    if (raw > m->maximum)
      raw = m->maximum;

    monitor_request_value(m, raw);
    monitor_set_slider(m, raw);
  }

  return TRUE;
}

/* Triggered when the toggle button on the panel is clicked. The popup is
 * built and shown at once with the last known values; fresh reads update the
 * sliders. */
static void button_toggled_cb(GtkToggleButton *button, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;

  if (!gtk_toggle_button_get_active(button))
    return;

  build_menu(ddc);

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->read_wanted = TRUE;
    monitor_kick(m);
  }
  if (ddc->monitors->len == 0)
    start_detect(ddc, FALSE);

  xfce_panel_plugin_popup_menu(XFCE_PANEL_PLUGIN(ddc->plugin),
                               GTK_MENU(ddc->menu), GTK_WIDGET(button), NULL);
}

/* Triggered when the menu is deactivated (e.g., clicking outside). */
static void menu_deactivate_cb(GtkWidget *menu, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  (void)menu;
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ddc->button), FALSE);
  menu_destroy_later(ddc);
}

/* The menu is attached to the button: destroy it before the button goes. */
static void button_destroy_cb(GtkWidget *button, gpointer user_data) {
  (void)button;
  menu_destroy_now(user_data);
}

/* Panel right-click item: forces a new detection. */
static void redetect_activate_cb(GtkMenuItem *item, gpointer user_data) {
  (void)item;
  start_detect(user_data, TRUE);
}

/**
 * Cleanup callback, called when the plugin is being destroyed or removed
 * from the panel. Cancels every request so that no callback touches the
 * freed state afterwards.
 */
static void plugin_free_data(gpointer user_data,
                             GObject *where_the_plugin_was) {
  XfceDdcPlugin *ddc = user_data;
  (void)where_the_plugin_was;

  g_cancellable_cancel(ddc->cancellable);

  // Removes the idle source and the menu, if any. The button is not touched
  // here: it may already be finalized (see button_destroy_cb).
  menu_destroy_now(ddc);

  g_ptr_array_unref(ddc->monitors); // Cancels and frees every monitor
  g_object_unref(ddc->cancellable);
  g_free(ddc->status);
  g_free(ddc->cache_path);
  g_free(ddc);
}

/**
 * Main function for constructing the plugin. Called by the XFCE panel
 * when starting it.
 */
static void xfce4_ddc_construct(XfcePanelPlugin *plugin) {
  XfceDdcPlugin *ddc = g_new0(XfceDdcPlugin, 1);
  GtkWidget *icon;
  GtkWidget *redetect;
  GPtrArray *cached;

  ddc->plugin = plugin;
  ddc->cancellable = g_cancellable_new();
  ddc->monitors = g_ptr_array_new_with_free_func(monitor_free);
  ddc->cache_path = xfce_panel_plugin_save_location(plugin, TRUE);

  // Create the toggle button for the panel
  ddc->button = gtk_toggle_button_new();
  gtk_button_set_relief(GTK_BUTTON(ddc->button), GTK_RELIEF_NONE);
  gtk_widget_set_focus_on_click(ddc->button, FALSE);

  // Add a brightness icon to the button
  icon = gtk_image_new_from_icon_name("display-brightness-symbolic",
                                      GTK_ICON_SIZE_BUTTON);
  gtk_container_add(GTK_CONTAINER(ddc->button), icon);
  gtk_container_add(GTK_CONTAINER(plugin), ddc->button);

  // Enable scrolling on the panel button and connect the event
  gtk_widget_add_events(ddc->button, GDK_SCROLL_MASK);
  g_signal_connect(ddc->button, "scroll-event", G_CALLBACK(button_scroll_cb),
                   ddc);

  // Connect toggling the button to show/hide the menu
  g_signal_connect(ddc->button, "toggled", G_CALLBACK(button_toggled_cb), ddc);
  g_signal_connect(ddc->button, "destroy", G_CALLBACK(button_destroy_cb), ddc);

  // Right-click menu item to force a new detection of the monitors
  redetect = gtk_menu_item_new_with_label("Re-detect monitors");
  g_signal_connect(redetect, "activate", G_CALLBACK(redetect_activate_cb), ddc);
  xfce_panel_plugin_menu_insert_item(plugin, GTK_MENU_ITEM(redetect));
  gtk_widget_show(redetect);

  // Ensures that when the base plugin is destroyed, plugin_free_data is called
  g_object_weak_ref(G_OBJECT(plugin), plugin_free_data, ddc);

  update_tooltip(ddc);

  // Use the cached buses when available, otherwise detect the monitors
  cached = load_cache(ddc);
  if (cached != NULL)
    set_displays(ddc, cached, FALSE);
  else
    start_detect(ddc, TRUE);

  // Displays all interface widgets on screen
  gtk_widget_show_all(GTK_WIDGET(plugin));
}

// Registers `xfce4_ddc_construct` as the main entry point (constructor) of the
// panel plugin
XFCE_PANEL_PLUGIN_REGISTER(xfce4_ddc_construct)
