#include "ddc-backend.h"
#include "ddc-scalemenuitem.h"
#include "gdk/gdk.h"
#include <gtk/gtk.h>
#include <libxfce4panel/xfce-panel-macros.h>
#include <libxfce4panel/xfce-panel-plugin.h>
#include <libxfce4ui/libxfce4ui.h>

// Delay before a slider change is sent to the monitor (debounce)
#define DEBOUNCE_MS 75
// Scroll wheel step, in percent of each monitor's maximum brightness
#define DEFAULT_SCROLL_STEP 5
#define MIN_SCROLL_STEP 1
#define MAX_SCROLL_STEP 25
// Minimum time between automatic re-detections (avoids retry loops)
#define REDETECT_COOLDOWN_US (30 * G_USEC_PER_SEC)

// Shown in the tooltip, the popup and the properties when no monitor is found
#define NO_MONITORS_TEXT                                                       \
  "No DDC/CI monitors found.\n"                                                \
  "Check that ddcutil works and that your user is in the i2c group "           \
  "(sudo usermod -aG i2c $USER), then log in again."

// Columns of the monitor list in the properties dialog
enum {
  PCOL_NAME,
  PCOL_CONNECTOR,
  PCOL_BUS,
  PCOL_MODEL,
  PCOL_SERIAL,
  PCOL_BRIGHTNESS,
  PCOL_STATUS,
  PCOL_STATUS_TIP, // Full status text, shown as tooltip
  PCOL_SHOW,
  PCOL_SCROLL,
  PCOL_COUNT
};

typedef struct _XfceDdcPlugin XfceDdcPlugin;

// User preferences of one monitor, stored in the rc file by serial (or key)
typedef struct {
  gchar *name;   // Custom name, NULL for the default label
  gboolean show; // Listed in the popup and the tooltip
  gboolean scroll; // Changed by the scroll wheel
} MonitorPrefs;

// State of one DDC/CI display
typedef struct {
  XfceDdcPlugin *plugin;
  DdcDisplay *display;       // Bus, model, serial, connector and label
  GCancellable *cancellable; // Cancelled when the monitor is discarded
  gchar *key;                // Settings key: serial, or connector and model
  gchar *name;               // Custom name, NULL for the default label
  gboolean show;             // Listed in the popup and the tooltip
  gboolean scroll;           // Changed by the scroll wheel
  gchar *last_error;         // Last failed read or write, NULL if it worked
  GtkWidget *scale_item;     // Slider in the popup menu (NULL while closed)
  gulong value_changed_id;   // Handler of scale_item
  gint maximum;              // Maximum brightness reported by the monitor
  gboolean link_valid;       // In the brightness link baseline (link_snapshot)
  gint link_base;            // Baseline brightness in percent of maximum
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
  GtkWidget *link_item;      // Link item of the popup, NULL while closed
  DdcMonitor *link_grab;     // Monitor whose slider is being dragged, or NULL
  gboolean link;             // Brightness changes move every visible monitor
  guint menu_idle_id;        // Pending destruction of a closed menu (0 = none)
  GCancellable *cancellable; // Cancels detection requests
  GPtrArray *monitors;       // DdcMonitor *, owned
  gboolean detecting;        // A detect process is running
  gint64 last_detect;        // Monotonic time of the last detect (0 = never)
  gint64 last_detect_wall;   // Wall clock time of the last good detect
  gchar *status;             // Extra tooltip line describing a problem
  gchar *cache_path;         // Plugin rc file: settings, preferences, buses
  gint scroll_step;          // Scroll wheel step in percent
  GHashTable *prefs;         // Settings key -> MonitorPrefs *, owned
  gboolean version_requested; // ddcutil --version has been started
  gchar *ddcutil_version;    // First line of "ddcutil --version", or an error
  // Properties dialog (all NULL while closed)
  GtkWidget *props_window;
  GtkWidget *props_view;
  GtkWidget *props_scroll;
  GtkWidget *props_empty;
  GtkTreeViewColumn *props_status_col;
  GtkWidget *props_version_label;
  GtkWidget *props_detected_label;
  GtkWidget *props_error_label;
  GtkWidget *props_link_check; // "Link brightness changes" on the General tab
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
static void save_rc(XfceDdcPlugin *ddc);
static void update_tooltip(XfceDdcPlugin *ddc);
static void properties_refresh(XfceDdcPlugin *ddc);
static void build_menu(XfceDdcPlugin *ddc);
static void menu_destroy_now(XfceDdcPlugin *ddc);
static void menu_destroy_later(XfceDdcPlugin *ddc);
static void menu_deactivate_cb(GtkWidget *menu, gpointer user_data);
static void monitor_kick(DdcMonitor *m);
static void monitor_request_value(DdcMonitor *m, gint raw);
static void monitor_store_prefs(DdcMonitor *m, const gchar *name,
                                gboolean show, gboolean scroll);
static void link_clear(XfceDdcPlugin *ddc);
static void link_set(XfceDdcPlugin *ddc, gboolean active);
static void link_item_toggled_cb(GtkCheckMenuItem *item, gpointer user_data);
static gboolean link_item_release_cb(GtkWidget *item, GdkEventButton *event,
                                     gpointer user_data);
static void match_activate_cb(GtkMenuItem *item, gpointer user_data);
static void slider_grabbed_cb(GtkWidget *item, gpointer user_data);
static void slider_released_cb(GtkWidget *item, gpointer user_data);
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

static void prefs_free(gpointer data) {
  MonitorPrefs *prefs = data;

  g_free(prefs->name);
  g_free(prefs);
}

static void monitor_free(gpointer data) {
  DdcMonitor *m = data;

  if (m->debounce_id != 0)
    g_source_remove(m->debounce_id);

  // Pending callbacks see the cancellation and do not touch the monitor
  g_cancellable_cancel(m->cancellable);
  g_object_unref(m->cancellable);
  ddc_display_free(m->display);
  g_free(m->key);
  g_free(m->name);
  g_free(m->last_error);
  g_free(m);
}

/* Settings key of a monitor: its serial number, or connector and model when
 * the serial is missing. Brackets and newlines would break the rc file. */
static gchar *monitor_make_key(const DdcDisplay *display) {
  gchar *key = NULL;

  if (display->serial != NULL && *display->serial != '\0') {
    key = g_strdup(display->serial);
  } else {
    key = g_strstrip(g_strdup_printf("%s %s",
                                     display->connector != NULL
                                         ? display->connector
                                         : "",
                                     display->model != NULL ? display->model
                                                            : ""));
    if (*key == '\0') {
      g_free(key);
      key = g_strdup(display->label);
    }
  }

  for (gchar *c = key; *c != '\0'; c++) {
    if (*c == ']' || *c == '\n')
      *c = '_';
  }
  return key;
}

static DdcMonitor *monitor_new(XfceDdcPlugin *ddc, const DdcDisplay *display) {
  DdcMonitor *m = g_new0(DdcMonitor, 1);
  MonitorPrefs *prefs;

  m->plugin = ddc;
  m->display = ddc_display_copy(display);
  m->cancellable = g_cancellable_new();
  m->key = monitor_make_key(display);
  m->show = TRUE;
  m->scroll = TRUE;
  m->maximum = 100;

  prefs = g_hash_table_lookup(ddc->prefs, m->key);
  if (prefs != NULL) {
    m->name = g_strdup(prefs->name);
    m->show = prefs->show;
    m->scroll = prefs->scroll;
  }
  return m;
}

/* The name shown in the popup, the tooltip and the properties. */
static const gchar *monitor_label(const DdcMonitor *m) {
  return m->name != NULL ? m->name : m->display->label;
}

/* Disconnects the slider of a monitor. The slider itself is destroyed with
 * the menu. */
static void monitor_detach_slider(DdcMonitor *m) {
  if (m->scale_item != NULL) {
    g_signal_handler_disconnect(m->scale_item, m->value_changed_id);
    g_signal_handlers_disconnect_by_func(m->scale_item, slider_grabbed_cb, m);
    g_signal_handlers_disconnect_by_func(m->scale_item, slider_released_cb, m);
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
  ddc->link_item = NULL;
  ddc->link_grab = NULL;
  g_signal_handlers_disconnect_by_func(menu, menu_deactivate_cb, ddc);
  for (guint i = 0; i < ddc->monitors->len; i++)
    monitor_detach_slider(g_ptr_array_index(ddc->monitors, i));
  // A drag cannot go on without its slider
  link_clear(ddc);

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

/* Returns TRUE when at least one monitor is listed in the popup. */
static gboolean any_monitor_shown(const XfceDdcPlugin *ddc) {
  for (guint i = 0; i < ddc->monitors->len; i++) {
    const DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    if (m->show)
      return TRUE;
  }
  return FALSE;
}

/* Returns the first monitor listed in the popup, or NULL. */
static DdcMonitor *first_shown(const XfceDdcPlugin *ddc) {
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    if (m->show)
      return m;
  }
  return NULL;
}

/* Returns the number of monitors listed in the popup. */
static guint shown_count(const XfceDdcPlugin *ddc) {
  guint count = 0;

  for (guint i = 0; i < ddc->monitors->len; i++) {
    const DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    if (m->show)
      count++;
  }
  return count;
}

/* Converts a percentage of maximum brightness to the raw value of a monitor. */
static gint monitor_raw(const DdcMonitor *m, gint pct) {
  return (pct * m->maximum + 50) / 100;
}

/* Shows "Brightness" with one line per visible monitor in the panel tooltip. */
static void update_tooltip(XfceDdcPlugin *ddc) {
  GString *text = g_string_new(NULL);

  if (ddc->monitors->len == 0) {
    g_string_append(text, NO_MONITORS_TEXT);
  } else {
    g_string_append(text, "Brightness");
    for (guint i = 0; i < ddc->monitors->len; i++) {
      DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

      if (!m->show)
        continue;
      if (m->has_value)
        g_string_append_printf(text, "\n%s: %d%%", monitor_label(m),
                               monitor_percent(m, m->value));
      else
        g_string_append_printf(text, "\n%s: unknown", monitor_label(m));
    }
    if (!any_monitor_shown(ddc))
      g_string_append(text, "\nAll monitors are hidden (see Properties)");
  }

  if (ddc->status != NULL)
    g_string_append_printf(text, "\n%s", ddc->status);

  gtk_widget_set_tooltip_text(ddc->button, text->str);
  g_string_free(text, TRUE);
}

/* Builds a fresh popup: a label and a slider per visible monitor, or a
 * placeholder. Any previous menu is destroyed first. */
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
  } else if (!any_monitor_shown(ddc)) {
    GtkWidget *item = gtk_menu_item_new_with_label(
        "All monitors are hidden (see Properties)");

    gtk_widget_set_sensitive(item, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
  }

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    GtkWidget *label;

    if (!m->show)
      continue;

    label = gtk_menu_item_new_with_label(monitor_label(m));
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
    g_signal_connect(m->scale_item, "slider-grabbed",
                     G_CALLBACK(slider_grabbed_cb), m);
    g_signal_connect(m->scale_item, "slider-released",
                     G_CALLBACK(slider_released_cb), m);
  }

  // Actions on all visible monitors, only useful with two or more
  if (shown_count(ddc) >= 2) {
    g_autofree gchar *text = g_strdup_printf(
        "Match all to %s", monitor_label(first_shown(ddc)));
    GtkWidget *match = gtk_menu_item_new_with_label(text);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                          gtk_separator_menu_item_new());
    g_signal_connect(match, "activate", G_CALLBACK(match_activate_cb), ddc);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), match);

    // Toggled on button release instead of activation, so the popup stays
    // open (see link_item_release_cb)
    ddc->link_item =
        gtk_check_menu_item_new_with_label("Link brightness changes");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(ddc->link_item),
                                   ddc->link);
    g_signal_connect(ddc->link_item, "toggled",
                     G_CALLBACK(link_item_toggled_cb), ddc);
    g_signal_connect(ddc->link_item, "button-release-event",
                     G_CALLBACK(link_item_release_cb), ddc);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), ddc->link_item);
  }

  gtk_widget_show_all(menu);
}

/*
 * Brightness link. A snapshot holds every visible monitor's brightness in
 * percent at the start of a change (the drag start, or just before a single
 * change). A change of one monitor is its difference to its snapshot value,
 * and the other linked monitors move by the same number of points.
 */

/* Takes the baseline: each visible monitor with a known value. */
static void link_snapshot(XfceDdcPlugin *ddc) {
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->link_valid = m->show && m->has_value;
    m->link_base = monitor_percent(m, m->value);
  }
}

/* Forgets the baseline. Nothing moves until the next snapshot. */
static void link_clear(XfceDdcPlugin *ddc) {
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->link_valid = FALSE;
  }
}

/* Moves the other linked monitors by the change of src since the snapshot.
 * A monitor clamped at 0 or 100 keeps its baseline, so it regains its offset
 * when the change is reversed. */
static void link_propagate(DdcMonitor *src) {
  XfceDdcPlugin *ddc = src->plugin;
  gint delta;

  if (!src->link_valid)
    return;

  delta = monitor_percent(src, src->value) - src->link_base;
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    gint raw;

    if (m == src || !m->link_valid)
      continue;

    raw = monitor_raw(m, CLAMP(m->link_base + delta, 0, 100));
    monitor_request_value(m, raw);
    monitor_set_slider(m, raw);
  }
}

/* A slider drag starts: the baseline is taken before the first move. */
static void slider_grabbed_cb(GtkWidget *item, gpointer user_data) {
  DdcMonitor *m = user_data;

  (void)item;
  m->plugin->link_grab = m;
  link_snapshot(m->plugin);
}

/* A slider drag ends: the baseline is dropped. */
static void slider_released_cb(GtkWidget *item, gpointer user_data) {
  DdcMonitor *m = user_data;

  (void)item;
  m->plugin->link_grab = NULL;
  link_clear(m->plugin);
}

/* Applies a slider value from the user. Changes outside a drag (keys, click,
 * scroll on the slider) take their own baseline, just before the change. */
static void scale_value_changed(GtkWidget *item, gdouble value,
                                gpointer user_data) {
  DdcMonitor *m = user_data;
  XfceDdcPlugin *ddc = m->plugin;
  gboolean dragging = ddc->link_grab != NULL;

  (void)item;
  if (!dragging && ddc->link)
    link_snapshot(ddc);
  monitor_request_value(m, (gint)(value + 0.5));
  if (ddc->link)
    link_propagate(m);
  if (!dragging)
    link_clear(ddc);
}

/* Turns the brightness link on or off and saves it. The popup item and the
 * Properties checkbox are kept in step. */
static void link_set(XfceDdcPlugin *ddc, gboolean active) {
  if (ddc->link == active)
    return;

  ddc->link = active;
  save_rc(ddc);
  if (ddc->link_item != NULL &&
      gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(ddc->link_item)) !=
          active)
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(ddc->link_item),
                                   active);
  if (ddc->props_link_check != NULL &&
      gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ddc->props_link_check)) !=
          active)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ddc->props_link_check),
                                 active);
  update_tooltip(ddc);
  properties_refresh(ddc);
}

static void link_item_toggled_cb(GtkCheckMenuItem *item, gpointer user_data) {
  link_set(user_data, gtk_check_menu_item_get_active(item));
}

/* A mouse release toggles the item without the default activation, which
 * would close the popup. Keyboard activation still closes it. */
static gboolean link_item_release_cb(GtkWidget *item, GdkEventButton *event,
                                     gpointer user_data) {
  GtkCheckMenuItem *check = GTK_CHECK_MENU_ITEM(item);

  (void)event;
  (void)user_data;
  gtk_check_menu_item_set_active(check, !gtk_check_menu_item_get_active(check));
  return TRUE;
}

static void props_link_toggled(GtkToggleButton *button, gpointer user_data) {
  link_set(user_data, gtk_toggle_button_get_active(button));
}

/* Sets every other visible monitor to the brightness of the first visible
 * monitor, in percent of each monitor's own maximum. */
static void match_activate_cb(GtkMenuItem *item, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  DdcMonitor *src = first_shown(ddc);
  gint pct;

  (void)item;
  if (src == NULL || !src->has_value)
    return;

  pct = monitor_percent(src, src->value);
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
    gint raw;

    if (m == src || !m->show)
      continue;

    raw = monitor_raw(m, pct);
    monitor_request_value(m, raw);
    monitor_set_slider(m, raw);
  }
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
  properties_refresh(m->plugin);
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
  properties_refresh(m->plugin);
}

static void start_write(DdcMonitor *m, gint value) {
  DdcRequest *req = request_new(m->plugin, m, m->cancellable, value);

  m->busy = TRUE;
  ddc_write_async(m->display->bus, value, m->cancellable, write_done, req);
  properties_refresh(m->plugin);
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
  g_free(m->last_error);
  m->last_error = g_strdup(message);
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
  if (ddc_read_finish(result, &current, &maximum, &error) && maximum > 0) {
    g_clear_pointer(&m->last_error, g_free);
    monitor_apply_reading(m, current, maximum);
  } else {
    monitor_failed(m, error);
  }

  update_tooltip(m->plugin);
  properties_refresh(m->plugin);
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
    g_clear_pointer(&m->last_error, g_free);
  } else {
    // The optimistic value is not on the monitor: read the real one back
    m->read_wanted = TRUE;
    monitor_failed(m, error);
  }

  update_tooltip(m->plugin);
  properties_refresh(m->plugin);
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
    save_rc(ddc);

  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->read_wanted = TRUE;
    monitor_kick(m);
  }

  update_tooltip(ddc);
  properties_refresh(ddc);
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
    ddc->last_detect_wall = g_get_real_time();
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
    properties_refresh(ddc);
  }

  request_free(req);
}

/* Result of "ddcutil --version": stores the first line, or the reason why it
 * could not be run. */
static void version_done(GObject *source, GAsyncResult *result,
                         gpointer user_data) {
  DdcRequest *req = user_data;
  XfceDdcPlugin *ddc = req->plugin;
  g_autofree gchar *version = NULL;
  g_autoptr(GError) error = NULL;

  (void)source;
  if (g_cancellable_is_cancelled(req->cancellable)) {
    request_free(req);
    return;
  }

  g_free(ddc->ddcutil_version);
  if (ddc_version_finish(result, &version, &error))
    ddc->ddcutil_version = g_steal_pointer(&version);
  else if (error->domain == G_SPAWN_ERROR)
    ddc->ddcutil_version = g_strdup("not found");
  else
    ddc->ddcutil_version = g_strdup_printf("error: %s", error->message);

  properties_refresh(ddc);
  request_free(req);
}

/* Reads the settings and the monitor preferences from the rc file. Missing
 * keys keep their defaults, so a missing file is not an error. */
static void load_settings(XfceDdcPlugin *ddc) {
  g_autoptr(GKeyFile) keys = g_key_file_new();
  gchar **groups;

  if (ddc->cache_path == NULL ||
      !g_key_file_load_from_file(keys, ddc->cache_path, G_KEY_FILE_NONE, NULL))
    return;

  if (g_key_file_has_key(keys, "settings", "scroll-step", NULL)) {
    gint step = g_key_file_get_integer(keys, "settings", "scroll-step", NULL);

    ddc->scroll_step = CLAMP(step, MIN_SCROLL_STEP, MAX_SCROLL_STEP);
  }
  if (g_key_file_has_key(keys, "settings", "link", NULL))
    ddc->link = g_key_file_get_boolean(keys, "settings", "link", NULL);

  groups = g_key_file_get_groups(keys, NULL);
  for (gchar **group = groups; group != NULL && *group != NULL; group++) {
    MonitorPrefs *prefs;

    if (!g_str_has_prefix(*group, "monitor ") ||
        (*group)[strlen("monitor ")] == '\0')
      continue;

    prefs = g_new0(MonitorPrefs, 1);
    prefs->show = TRUE;
    prefs->scroll = TRUE;
    if (g_key_file_has_key(keys, *group, "name", NULL)) {
      prefs->name = g_key_file_get_string(keys, *group, "name", NULL);
      if (prefs->name != NULL && *prefs->name == '\0')
        g_clear_pointer(&prefs->name, g_free);
    }
    if (g_key_file_has_key(keys, *group, "show", NULL))
      prefs->show = g_key_file_get_boolean(keys, *group, "show", NULL);
    if (g_key_file_has_key(keys, *group, "scroll", NULL))
      prefs->scroll = g_key_file_get_boolean(keys, *group, "scroll", NULL);

    g_hash_table_replace(ddc->prefs,
                         g_strdup(*group + strlen("monitor ")), prefs);
  }
  g_strfreev(groups);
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

/* Writes the whole rc file. The file is loaded first and only the groups this
 * plugin owns are replaced: "display-N" (when monitors are known), "settings"
 * and "monitor KEY". Other groups are kept. */
static void save_rc(XfceDdcPlugin *ddc) {
  g_autoptr(GKeyFile) keys = g_key_file_new();
  g_autoptr(GError) error = NULL;
  gchar **groups;
  GHashTableIter iter;
  gpointer key;
  gpointer value;

  if (ddc->cache_path == NULL)
    return;

  // A missing or broken file just leaves the key file empty
  g_key_file_load_from_file(keys, ddc->cache_path, G_KEY_FILE_NONE, NULL);

  // Without monitors keep the old bus cache, it is still the best guess
  if (ddc->monitors->len > 0) {
    groups = g_key_file_get_groups(keys, NULL);
    for (gchar **group = groups; group != NULL && *group != NULL; group++) {
      if (g_str_has_prefix(*group, "display-"))
        g_key_file_remove_group(keys, *group, NULL);
    }
    g_strfreev(groups);
  }

  g_key_file_set_integer(keys, "settings", "scroll-step", ddc->scroll_step);
  g_key_file_set_boolean(keys, "settings", "link", ddc->link);

  g_hash_table_iter_init(&iter, ddc->prefs);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    const MonitorPrefs *prefs = value;
    g_autofree gchar *group = g_strdup_printf("monitor %s", (gchar *)key);

    if (prefs->name != NULL)
      g_key_file_set_string(keys, group, "name", prefs->name);
    else
      g_key_file_remove_key(keys, group, "name", NULL);
    g_key_file_set_boolean(keys, group, "show", prefs->show);
    g_key_file_set_boolean(keys, group, "scroll", prefs->scroll);
  }

  if (ddc->monitors->len > 0) {
    for (guint i = 0; i < ddc->monitors->len; i++) {
      DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);
      g_autofree gchar *group = g_strdup_printf("display-%u", i);

      g_key_file_set_integer(keys, group, "bus", m->display->bus);
      if (m->display->model != NULL)
        g_key_file_set_string(keys, group, "model", m->display->model);
      if (m->display->serial != NULL)
        g_key_file_set_string(keys, group, "serial", m->display->serial);
      if (m->display->connector != NULL)
        g_key_file_set_string(keys, group, "connector",
                              m->display->connector);
      g_key_file_set_string(keys, group, "label", m->display->label);
    }
  }

  if (!g_key_file_save_to_file(keys, ddc->cache_path, &error))
    g_warning("Unable to save plugin settings: %s", error->message);
}

/* Stores a monitor's name and flags in the preferences and in the monitor,
 * then writes the rc file. An empty name means the default label. Safe when
 * name points to m->name. */
static void monitor_store_prefs(DdcMonitor *m, const gchar *name,
                                gboolean show, gboolean scroll) {
  XfceDdcPlugin *ddc = m->plugin;
  MonitorPrefs *prefs = g_hash_table_lookup(ddc->prefs, m->key);
  gchar *copy = g_strdup(name);

  if (prefs == NULL) {
    prefs = g_new0(MonitorPrefs, 1);
    g_hash_table_insert(ddc->prefs, g_strdup(m->key), prefs);
  }
  g_free(prefs->name);
  prefs->name = g_strdup(copy);
  prefs->show = show;
  prefs->scroll = scroll;

  g_free(m->name);
  m->name = copy;
  m->show = show;
  m->scroll = scroll;

  save_rc(ddc);
  update_tooltip(ddc);
  properties_refresh(ddc);
}

/* Triggered when the user moves the button's scroll wheel: changes every
 * monitor by the scroll step, as a percent of its own maximum. Monitors with
 * scroll disabled are skipped. Works with the menu closed. */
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

    if (!m->has_value || !m->scroll)
      continue;

    step = (m->maximum * ddc->scroll_step + 50) / 100;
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

/* ---- Properties dialog ---- */

/* Returns the monitor at a tree path given as a string, or NULL. */
static DdcMonitor *props_monitor_at(XfceDdcPlugin *ddc, const gchar *path_str) {
  GtkTreePath *path = gtk_tree_path_new_from_string(path_str);
  DdcMonitor *m = NULL;

  if (path == NULL)
    return NULL;

  if (gtk_tree_path_get_depth(path) == 1) {
    gint index = gtk_tree_path_get_indices(path)[0];

    if (index >= 0 && (guint)index < ddc->monitors->len)
      m = g_ptr_array_index(ddc->monitors, index);
  }
  gtk_tree_path_free(path);
  return m;
}

static const gchar *nonnull(const gchar *text) {
  return text != NULL ? text : "";
}

/* Fills one row of the monitor list from a monitor. */
static void props_fill_row(GtkListStore *store, GtkTreeIter *iter,
                           const DdcMonitor *m) {
  g_autofree gchar *bus = g_strdup_printf("/dev/i2c-%d", m->display->bus);
  g_autofree gchar *brightness =
      m->has_value ? g_strdup_printf("%d / %d", m->value, m->maximum)
                   : g_strdup("unknown");
  const gchar *status = m->busy        ? "busy"
                        : m->last_error ? m->last_error
                                        : "OK";

  gtk_list_store_set(store, iter, PCOL_NAME, monitor_label(m), PCOL_CONNECTOR,
                     nonnull(m->display->connector), PCOL_BUS, bus,
                     PCOL_MODEL, nonnull(m->display->model), PCOL_SERIAL,
                     nonnull(m->display->serial), PCOL_BRIGHTNESS, brightness,
                     PCOL_STATUS, status, PCOL_STATUS_TIP, status, PCOL_SHOW,
                     m->show, PCOL_SCROLL, m->scroll, -1);
}

/* Brings the properties dialog up to date. Does nothing while it is closed.
 * Rows are updated in place when the monitor count is unchanged, so a name
 * being edited is not interrupted by a background reading. */
static void properties_refresh(XfceDdcPlugin *ddc) {
  GtkTreeModel *model;
  GtkListStore *store;
  GtkTreeIter iter;
  guint count = ddc->monitors->len;
  g_autofree gchar *detected = NULL;

  if (ddc->props_window == NULL)
    return;

  model = gtk_tree_view_get_model(GTK_TREE_VIEW(ddc->props_view));
  store = GTK_LIST_STORE(model);
  if (gtk_tree_model_iter_n_children(model, NULL) == (gint)count) {
    for (guint i = 0; i < count; i++) {
      gtk_tree_model_iter_nth_child(model, &iter, NULL, i);
      props_fill_row(store, &iter, g_ptr_array_index(ddc->monitors, i));
    }
  } else {
    gtk_list_store_clear(store);
    for (guint i = 0; i < count; i++) {
      gtk_list_store_append(store, &iter);
      props_fill_row(store, &iter, g_ptr_array_index(ddc->monitors, i));
    }
  }

  gtk_widget_set_visible(ddc->props_scroll, count > 0);
  gtk_widget_set_visible(ddc->props_empty, count == 0);

  if (ddc->last_detect_wall == 0) {
    detected = g_strdup("never");
  } else {
    g_autoptr(GDateTime) when =
        g_date_time_new_from_unix_local(ddc->last_detect_wall /
                                        G_USEC_PER_SEC);
    detected = g_date_time_format(when, "%H:%M:%S");
  }
  gtk_label_set_text(GTK_LABEL(ddc->props_detected_label), detected);
  gtk_label_set_text(GTK_LABEL(ddc->props_version_label),
                     ddc->ddcutil_version != NULL ? ddc->ddcutil_version
                                                  : "checking...");
  gtk_label_set_text(GTK_LABEL(ddc->props_error_label),
                     ddc->status != NULL ? ddc->status : "none");
}

/* Shows the full status text of a monitor as tooltip: the column is cut. */
static gboolean props_query_tooltip_cb(GtkWidget *view, gint x, gint y,
                                       gboolean keyboard, GtkTooltip *tooltip,
                                       gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(view));
  GtkTreePath *path = NULL;
  GtkTreeViewColumn *column = NULL;
  GtkTreeIter iter;
  g_autofree gchar *text = NULL;
  gint bin_x, bin_y;

  if (keyboard)
    return FALSE;

  gtk_tree_view_convert_widget_to_bin_window_coords(GTK_TREE_VIEW(view), x, y,
                                                    &bin_x, &bin_y);
  if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(view), bin_x, bin_y, &path,
                                     &column, NULL, NULL))
    return FALSE;

  if (column != ddc->props_status_col || path == NULL ||
      !gtk_tree_model_get_iter(model, &iter, path)) {
    if (path != NULL)
      gtk_tree_path_free(path);
    return FALSE;
  }
  gtk_tree_path_free(path);

  gtk_tree_model_get(model, &iter, PCOL_STATUS_TIP, &text, -1);
  gtk_tooltip_set_text(tooltip, text);
  return TRUE;
}

static GtkTreeViewColumn *props_add_text_column(GtkTreeView *view,
                                                const gchar *title, gint index,
                                                gint max_chars) {
  GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
  GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
      title, renderer, "text", index, NULL);

  // Texts wider than max_chars are cut with an ellipsis. Without a cap the
  // column takes the natural width of its text.
  if (max_chars > 0)
    g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END,
                 "max-width-chars", max_chars, NULL);
  gtk_tree_view_append_column(view, column);
  return column;
}

static void props_name_edited(GtkCellRendererText *renderer,
                              gchar *path_str, gchar *new_text,
                              gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  DdcMonitor *m = props_monitor_at(ddc, path_str);
  g_autofree gchar *name = NULL;

  (void)renderer;
  if (m == NULL)
    return;

  name = g_strstrip(g_strdup(new_text));
  // An empty name means the default label
  monitor_store_prefs(m, *name != '\0' ? name : NULL, m->show, m->scroll);
}

static void props_show_toggled(GtkCellRendererToggle *renderer,
                               gchar *path_str, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  DdcMonitor *m = props_monitor_at(ddc, path_str);

  (void)renderer;
  if (m != NULL)
    monitor_store_prefs(m, m->name, !m->show, m->scroll);
}

static void props_scroll_toggled(GtkCellRendererToggle *renderer,
                                 gchar *path_str, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  DdcMonitor *m = props_monitor_at(ddc, path_str);

  (void)renderer;
  if (m != NULL)
    monitor_store_prefs(m, m->name, m->show, !m->scroll);
}

static void props_scroll_step_changed(GtkSpinButton *spin, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  gint step = gtk_spin_button_get_value_as_int(spin);

  if (step != ddc->scroll_step) {
    ddc->scroll_step = step;
    save_rc(ddc);
  }
}

static void props_refresh_clicked(GtkButton *button, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;

  (void)button;
  if (ddc->monitors->len == 0) {
    start_detect(ddc, FALSE);
    return;
  }
  for (guint i = 0; i < ddc->monitors->len; i++) {
    DdcMonitor *m = g_ptr_array_index(ddc->monitors, i);

    m->read_wanted = TRUE;
    monitor_kick(m);
  }
  properties_refresh(ddc);
}

static void props_redetect_clicked(GtkButton *button, gpointer user_data) {
  (void)button;
  start_detect(user_data, TRUE);
}

static void props_response_cb(GtkDialog *dialog, gint response_id,
                              gpointer user_data) {
  (void)response_id;
  (void)user_data;
  gtk_widget_destroy(GTK_WIDGET(dialog));
}

/* The dialog is gone: forget its widgets and let the panel show its menu. */
static void props_destroy_cb(GtkWidget *dialog, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;

  (void)dialog;
  ddc->props_window = NULL;
  ddc->props_view = NULL;
  ddc->props_scroll = NULL;
  ddc->props_empty = NULL;
  ddc->props_status_col = NULL;
  ddc->props_version_label = NULL;
  ddc->props_detected_label = NULL;
  ddc->props_error_label = NULL;
  ddc->props_link_check = NULL;
  xfce_panel_plugin_unblock_menu(ddc->plugin);
}

/* Adds a row "Name: value" to the General grid and returns the value label. */
static GtkWidget *props_info_row(GtkWidget *grid, gint row, const gchar *name) {
  GtkWidget *name_label = gtk_label_new(name);
  GtkWidget *value = gtk_label_new(NULL);

  gtk_label_set_xalign(GTK_LABEL(name_label), 1.0);
  gtk_label_set_xalign(GTK_LABEL(value), 0.0);
  gtk_label_set_line_wrap(GTK_LABEL(value), TRUE);
  gtk_label_set_line_wrap_mode(GTK_LABEL(value), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars(GTK_LABEL(value), 48);
  gtk_label_set_selectable(GTK_LABEL(value), TRUE);
  gtk_widget_set_valign(name_label, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), name_label, 0, row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), value, 1, row, 1, 1);
  return value;
}

/* Opens the properties dialog, or presents it when it is already open. The
 * panel menu is blocked while the dialog is up. */
static void properties_open(XfceDdcPlugin *ddc) {
  GtkWidget *dialog, *content, *notebook, *page, *scroll, *view, *empty;
  GtkWidget *buttons, *button, *grid, *spin, *unit, *separator, *config;
  GtkWidget *monitors_tab, *general_tab, *step_box, *step_label, *link_check;
  GtkListStore *store;
  GtkCellRenderer *renderer;
  GtkTreeViewColumn *column;

  if (ddc->props_window != NULL) {
    gtk_window_present(GTK_WINDOW(ddc->props_window));
    return;
  }

  // Not modal and without parent: the panel may be busy, the dialog stays up
  dialog = xfce_titled_dialog_new_with_mixed_buttons(
      "DDC Brightness", NULL, 0, "window-close", "Close", GTK_RESPONSE_CLOSE,
      NULL);
  gtk_window_set_icon_name(GTK_WINDOW(dialog), "display-brightness-symbolic");
  gtk_window_set_default_size(GTK_WINDOW(dialog), 820, -1);
  gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER);
  content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));

  notebook = gtk_notebook_new();
  gtk_container_set_border_width(GTK_CONTAINER(notebook), 4);
  gtk_box_pack_start(GTK_BOX(content), notebook, TRUE, TRUE, 0);

  // "Monitors" tab: one row per monitor, plus the buttons below
  monitors_tab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(monitors_tab), 8);

  scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 180);
  gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll),
                                      GTK_SHADOW_IN);
  gtk_box_pack_start(GTK_BOX(monitors_tab), scroll, TRUE, TRUE, 0);

  store = gtk_list_store_new(PCOL_COUNT, G_TYPE_STRING, G_TYPE_STRING,
                             G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                             G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                             G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
  view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
  g_object_unref(store);
  gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(view), TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), view);

  // Name is the only editable column
  renderer = gtk_cell_renderer_text_new();
  g_object_set(renderer, "editable", TRUE, NULL);
  g_signal_connect(renderer, "edited", G_CALLBACK(props_name_edited), ddc);
  column = gtk_tree_view_column_new_with_attributes("Name", renderer, "text",
                                                    PCOL_NAME, NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);

  props_add_text_column(GTK_TREE_VIEW(view), "Connector", PCOL_CONNECTOR, 0);
  props_add_text_column(GTK_TREE_VIEW(view), "Bus", PCOL_BUS, 0);
  props_add_text_column(GTK_TREE_VIEW(view), "Model", PCOL_MODEL, 0);
  props_add_text_column(GTK_TREE_VIEW(view), "Serial", PCOL_SERIAL, 0);
  props_add_text_column(GTK_TREE_VIEW(view), "Brightness", PCOL_BRIGHTNESS, 0);
  ddc->props_status_col =
      props_add_text_column(GTK_TREE_VIEW(view), "Status", PCOL_STATUS, 14);

  renderer = gtk_cell_renderer_toggle_new();
  g_signal_connect(renderer, "toggled", G_CALLBACK(props_show_toggled), ddc);
  column = gtk_tree_view_column_new_with_attributes("Show", renderer, "active",
                                                    PCOL_SHOW, NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);

  renderer = gtk_cell_renderer_toggle_new();
  g_signal_connect(renderer, "toggled", G_CALLBACK(props_scroll_toggled), ddc);
  column = gtk_tree_view_column_new_with_attributes("Scroll", renderer,
                                                    "active", PCOL_SCROLL,
                                                    NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);

  g_object_set(view, "has-tooltip", TRUE, NULL);
  g_signal_connect(view, "query-tooltip", G_CALLBACK(props_query_tooltip_cb),
                   ddc);

  // Shown instead of the list when no monitor is known
  empty = gtk_label_new(NO_MONITORS_TEXT);
  gtk_label_set_line_wrap(GTK_LABEL(empty), TRUE);
  gtk_label_set_xalign(GTK_LABEL(empty), 0.0);
  gtk_label_set_selectable(GTK_LABEL(empty), TRUE);
  gtk_widget_set_no_show_all(empty, TRUE);
  gtk_box_pack_start(GTK_BOX(monitors_tab), empty, FALSE, FALSE, 0);

  buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  button = gtk_button_new_with_label("Re-detect monitors");
  g_signal_connect(button, "clicked", G_CALLBACK(props_redetect_clicked), ddc);
  gtk_box_pack_end(GTK_BOX(buttons), button, FALSE, FALSE, 0);
  button = gtk_button_new_with_label("Refresh");
  g_signal_connect(button, "clicked", G_CALLBACK(props_refresh_clicked), ddc);
  gtk_box_pack_end(GTK_BOX(buttons), button, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(monitors_tab), buttons, FALSE, FALSE, 0);

  // "General" tab: scroll step and read-only information
  general_tab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(general_tab), 12);

  grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);

  step_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  spin = gtk_spin_button_new_with_range(MIN_SCROLL_STEP, MAX_SCROLL_STEP, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), ddc->scroll_step);
  g_signal_connect(spin, "value-changed",
                   G_CALLBACK(props_scroll_step_changed), ddc);
  unit = gtk_label_new("%");
  gtk_box_pack_start(GTK_BOX(step_box), spin, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(step_box), unit, FALSE, FALSE, 0);
  step_label = gtk_label_new("Scroll step:");
  gtk_label_set_xalign(GTK_LABEL(step_label), 1.0);
  gtk_grid_attach(GTK_GRID(grid), step_label, 0, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), step_box, 1, 0, 1, 1);

  // Same setting as the popup item, kept in step by link_set
  link_check = gtk_check_button_new_with_label(
      "Link brightness changes between monitors");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(link_check), ddc->link);
  g_signal_connect(link_check, "toggled", G_CALLBACK(props_link_toggled), ddc);
  gtk_grid_attach(GTK_GRID(grid), link_check, 1, 1, 1, 1);

  separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_grid_attach(GTK_GRID(grid), separator, 0, 2, 2, 1);

  ddc->props_version_label = props_info_row(grid, 3, "ddcutil version:");
  config = props_info_row(grid, 4, "Configuration file:");
  gtk_label_set_text(GTK_LABEL(config),
                     ddc->cache_path != NULL ? ddc->cache_path
                                             : "not available");
  ddc->props_detected_label = props_info_row(grid, 5, "Last detection:");
  ddc->props_error_label = props_info_row(grid, 6, "Last error:");

  gtk_box_pack_start(GTK_BOX(general_tab), grid, FALSE, FALSE, 0);

  page = gtk_label_new("Monitors");
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), monitors_tab, page);
  page = gtk_label_new("General");
  gtk_notebook_append_page(GTK_NOTEBOOK(notebook), general_tab, page);

  ddc->props_window = dialog;
  ddc->props_view = view;
  ddc->props_scroll = scroll;
  ddc->props_empty = empty;
  ddc->props_link_check = link_check;
  g_signal_connect(dialog, "destroy", G_CALLBACK(props_destroy_cb), ddc);
  g_signal_connect(dialog, "response", G_CALLBACK(props_response_cb), ddc);

  xfce_panel_plugin_block_menu(ddc->plugin);

  // ddcutil --version runs once, the first time the dialog is opened
  if (!ddc->version_requested) {
    ddc->version_requested = TRUE;
    ddc_version_async(ddc->cancellable, version_done,
                      request_new(ddc, NULL, ddc->cancellable, 0));
  }

  gtk_widget_show_all(dialog);
  properties_refresh(ddc);
  gtk_window_present(GTK_WINDOW(dialog));
}

/* Panel right-click item "Properties". */
static void configure_plugin_cb(XfcePanelPlugin *plugin, gpointer user_data) {
  (void)plugin;
  properties_open(user_data);
}

/* Panel right-click item "About". */
static void about_cb(XfcePanelPlugin *plugin, gpointer user_data) {
  (void)plugin;
  (void)user_data;
  gtk_show_about_dialog(NULL, "program-name", "DDC Brightness", "comment",
                        "Adjust monitor brightness over DDC/CI using ddcutil",
                        "version", PACKAGE_VERSION, "logo-icon-name",
                        "display-brightness-symbolic", "license-type",
                        GTK_LICENSE_MIT_X11, "website",
                        "https://github.com/m4ci3k2/xfce4-ddc", NULL);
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

  // Closes the dialog without touching the plugin, which is going away
  if (ddc->props_window != NULL) {
    g_signal_handlers_disconnect_by_func(ddc->props_window, props_destroy_cb,
                                         ddc);
    gtk_widget_destroy(ddc->props_window);
    ddc->props_window = NULL;
  }

  g_ptr_array_unref(ddc->monitors); // Cancels and frees every monitor
  g_hash_table_destroy(ddc->prefs);
  g_object_unref(ddc->cancellable);
  g_free(ddc->status);
  g_free(ddc->ddcutil_version);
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
  ddc->scroll_step = DEFAULT_SCROLL_STEP;
  ddc->prefs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                     prefs_free);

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

  // Right-click menu items: Re-detect, then the standard Properties and About
  redetect = gtk_menu_item_new_with_label("Re-detect monitors");
  g_signal_connect(redetect, "activate", G_CALLBACK(redetect_activate_cb), ddc);
  xfce_panel_plugin_menu_insert_item(plugin, GTK_MENU_ITEM(redetect));
  gtk_widget_show(redetect);

  g_signal_connect(plugin, "configure-plugin", G_CALLBACK(configure_plugin_cb),
                   ddc);
  g_signal_connect(plugin, "about", G_CALLBACK(about_cb), ddc);
  xfce_panel_plugin_menu_show_configure(plugin);
  xfce_panel_plugin_menu_show_about(plugin);

  // Ensures that when the base plugin is destroyed, plugin_free_data is called
  g_object_weak_ref(G_OBJECT(plugin), plugin_free_data, ddc);

  // Settings and monitor preferences come first: detected monitors use them
  load_settings(ddc);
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
