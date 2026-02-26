#include "ddc-scalemenuitem.h"
#include "gdk/gdk.h"
#include <gtk/gtk.h>
#include <libxfce4panel/xfce-panel-macros.h>
#include <libxfce4panel/xfce-panel-plugin.h>

// DDC/CI Virtual Control Panel (VCP) code for brightness is 10 (0x10)
#define DDC_VCP_BRIGHTNESS 10

// Main structure to hold the plugin state
typedef struct {
  XfcePanelPlugin *plugin; // Reference to the XFCE panel plugin
  GtkWidget *button;       // Panel toggle button
  GtkWidget *menu;         // Menu containing the slider
  GtkWidget *scale_item;   // The scale menu item itself
  guint timeout_id; // Timer ID used to apply brightness with a delay (debounce)
  gint pending_value; // Brightness value waiting to be applied
} XfceDdcPlugin;

/**
 * Executes a command synchronously in the terminal and captures the output.
 * Returns TRUE if the command was executed successfully (exit code 0).
 */
static gboolean run_command_capture(const gchar *command, gchar **stdout_output,
                                    gchar **stderr_output, GError **error) {
  gint exit_status = 0;

  // Blocks the thread until the command finishes
  if (!g_spawn_command_line_sync(command, stdout_output, stderr_output,
                                 &exit_status, error)) {
    return FALSE;
  }

  return exit_status == 0;
}

/**
 * Sets the monitor brightness using the external ddcutil command.
 */
static gboolean set_brightness(gint value) {
  // Builds the ddcutil command: ddcutil setvcp 10 <value> --brief
  g_autofree gchar *command = g_strdup_printf("ddcutil setvcp %d %d --brief",
                                              DDC_VCP_BRIGHTNESS, value);
  g_autofree gchar *output = NULL;
  g_autofree gchar *errors = NULL;
  g_autoptr(GError) error = NULL;

  // Executes the command and catches any errors
  if (!run_command_capture(command, &output, &errors, &error)) {
    g_warning("Failed to set brightness via ddcutil: %s%s%s",
              error != NULL ? error->message : "",
              (errors != NULL && *errors != '\0') ? " - " : "",
              (errors != NULL) ? errors : "");
    return FALSE;
  }

  return TRUE;
}

/**
 * Parses the text output of the ddcutil getvcp command to extract
 * the current brightness value and the maximum allowed value.
 */
static gboolean parse_ddc_brightness(const gchar *text, gint *current,
                                     gint *maximum) {
  g_autoptr(GRegex) regex = NULL;
  g_autoptr(GMatchInfo) match = NULL;
  g_autoptr(GError) error = NULL;

  // Regular expression to capture values in the format: "current value = X, max
  // value = Y"
  regex = g_regex_new("current value = ([0-9]+), max value = ([0-9]+)", 0, 0,
                      &error);
  if (regex == NULL) {
    g_warning("Failed to build regex for parsing ddcutil output: %s",
              error->message);
    return FALSE;
  }

  // Tries to find a pattern matching the regex in the text output
  if (!g_regex_match(regex, text, 0, &match))
    return FALSE;

  // Extracts the values from the captures (group 1 = current, group 2 = max)
  g_autofree gchar *cur_text = g_match_info_fetch(match, 1);
  g_autofree gchar *max_text = g_match_info_fetch(match, 2);

  if (cur_text == NULL || max_text == NULL)
    return FALSE;

  // Converts the extracted texts to base-10 integers
  *current = (gint)g_ascii_strtoll(cur_text, NULL, 10);
  *maximum = (gint)g_ascii_strtoll(max_text, NULL, 10);
  return TRUE;
}

/**
 * Reads the current and maximum brightness via the ddcutil command.
 */
static gboolean read_current_brightness(gint *current, gint *maximum) {
  g_autofree gchar *output = NULL;
  g_autofree gchar *errors = NULL;
  g_autoptr(GError) error = NULL;

  // Executes "ddcutil getvcp 10 --brief" to read feature 10 (brightness)
  if (!run_command_capture("ddcutil getvcp 10 --brief", &output, &errors,
                           &error)) {
    g_warning("Failed to read brightness via ddcutil: %s%s%s",
              error != NULL ? error->message : "",
              (errors != NULL && *errors != '\0') ? " - " : "",
              (errors != NULL) ? errors : "");
    return FALSE;
  }

  // Passes the terminal output to the function that extracts the numbers
  return parse_ddc_brightness(output != NULL ? output : "", current, maximum);
}

/**
 * Callback function executed after a short delay (timeout) when the
 * slider value is changed. Prevents calling ddcutil excessively.
 */
static gboolean apply_brightness_timeout(gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  ddc->timeout_id = 0; // Resets the timeout ID since it has executed

  // Tries to set the new pending brightness value
  if (!set_brightness(ddc->pending_value)) {
    // If it fails, shows a visual warning in the tooltip
    gtk_widget_set_tooltip_text(
        ddc->button, "Unable to set brightness (check ddcutil permissions).");
  } else {
    // Update tooltip with current brightness
    g_autofree gchar *tip =
        g_strdup_printf("Brightness: %d%%", ddc->pending_value);
    gtk_widget_set_tooltip_text(ddc->button, tip);
  }

  return G_SOURCE_REMOVE; // Returns false to avoid re-triggering the timer
}

/**
 * Triggered whenever the user moves the brightness slider or scrolls the mouse
 * wheel over the panel button.
 */
static void scale_value_changed(GtkWidget *widget, gdouble value,
                                gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  (void)widget;

  // Gets the new value where the user released/moved the slider
  ddc->pending_value = (gint)value;

  // If there was already a scheduled timer, cancels it (debounce)
  if (ddc->timeout_id != 0)
    g_source_remove(ddc->timeout_id);

  // Creates a new 75 millisecond timer. If the user stops moving
  // the slider for 75ms, apply_brightness_timeout will be called.
  ddc->timeout_id = g_timeout_add(75, apply_brightness_timeout, ddc);
}

/**
 * Triggered when the user scrolls the mouse wheel over the panel button.
 */
static gboolean button_scroll_cb(GtkWidget *widget, GdkEventScroll *event,
                                 gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  (void)widget;
  gdouble step = 5.0; // Change brightness by 5% per scroll tick
  gdouble current =
      ddc_scale_menu_item_get_value(DDC_SCALE_MENU_ITEM(ddc->scale_item));

  if (event->direction == GDK_SCROLL_UP) {
    current += step;
  } else if (event->direction == GDK_SCROLL_DOWN) {
    current -= step;
  } else {
    return FALSE; // Unhandled direction
  }

  if (current > 100.0)
    current = 100.0;
  if (current < 0.0)
    current = 0.0;

  // Update the scale item's value
  ddc_scale_menu_item_set_value(DDC_SCALE_MENU_ITEM(ddc->scale_item), current);

  // Manually trigger the value update as if the scale was changed,
  // in case the signal is not emitted when the menu is hidden.
  scale_value_changed(NULL, current, ddc);

  return TRUE;
}

/**
 * Triggered when the toggle button on the panel is clicked.
 */
static void button_toggled_cb(GtkToggleButton *button, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;

  if (gtk_toggle_button_get_active(button)) {
    // Refresh the current brightness when opening the popup
    gint current = 50, maximum = 100;
    if (read_current_brightness(&current, &maximum) && maximum > 0) {
      ddc_scale_menu_item_set_range(DDC_SCALE_MENU_ITEM(ddc->scale_item), 0,
                                    maximum);
      ddc_scale_menu_item_set_value(DDC_SCALE_MENU_ITEM(ddc->scale_item),
                                    current);
      g_autofree gchar *tip = g_strdup_printf("Brightness: %d%%", current);
      gtk_widget_set_tooltip_text(ddc->button, tip);
    }

    xfce_panel_plugin_popup_menu(XFCE_PANEL_PLUGIN(ddc->plugin),
                                 GTK_MENU(ddc->menu), GTK_WIDGET(button), NULL);
  }
}

/**
 * Triggered when the menu is deactivated (e.g., clicking outside).
 */
static void menu_deactivate_cb(GtkWidget *menu, gpointer user_data) {
  XfceDdcPlugin *ddc = user_data;
  (void)menu;
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ddc->button), FALSE);
}

/**
 * Cleanup callback, called when the plugin is being destroyed or removed
 * from the panel.
 */
static void plugin_free_data(gpointer user_data,
                             GObject *where_the_plugin_was) {
  XfceDdcPlugin *ddc = user_data;
  (void)where_the_plugin_was;

  // Cancels any pending timer so it doesn't execute after memory is freed
  if (ddc->timeout_id != 0)
    g_source_remove(ddc->timeout_id);

  // Frees the allocated data structure
  g_free(ddc);
}

/**
 * Main function for constructing the plugin. Called by the XFCE panel
 * when starting it.
 */
static void xfce4_ddc_construct(XfcePanelPlugin *plugin) {
  // Allocates the plugin structure
  XfceDdcPlugin *ddc = g_new0(XfceDdcPlugin, 1);
  gint current = 50;  // Default fallback brightness value
  gint maximum = 100; // Default max value

  ddc->plugin = plugin;

  // Create the toggle button for the panel
  ddc->button = gtk_toggle_button_new();
  gtk_button_set_relief(GTK_BUTTON(ddc->button), GTK_RELIEF_NONE);
  gtk_widget_set_focus_on_click(ddc->button, FALSE);

  // Add a brightness icon to the button
  GtkWidget *icon = gtk_image_new_from_icon_name("display-brightness-symbolic",
                                                 GTK_ICON_SIZE_BUTTON);
  gtk_container_add(GTK_CONTAINER(ddc->button), icon);
  gtk_container_add(GTK_CONTAINER(plugin), ddc->button);

  // Create the menu that will contain the slider
  ddc->menu = gtk_menu_new();
  g_signal_connect(ddc->menu, "deactivate", G_CALLBACK(menu_deactivate_cb),
                   ddc);

  // Creates the scale menu item
  ddc->scale_item = ddc_scale_menu_item_new_with_range(0.0, 100.0, 1.0, 0.0);
  gtk_menu_shell_append(GTK_MENU_SHELL(ddc->menu), ddc->scale_item);

  // Tries to read the monitor's actual physical brightness on initialization
  if (read_current_brightness(&current, &maximum) && maximum > 0) {
    // If successfully read, adjusts slider limits and current pointer position
    ddc_scale_menu_item_set_range(DDC_SCALE_MENU_ITEM(ddc->scale_item), 0,
                                  maximum);
    ddc_scale_menu_item_set_value(DDC_SCALE_MENU_ITEM(ddc->scale_item),
                                  current);

    g_autofree gchar *tip = g_strdup_printf("Brightness: %d%%", current);
    gtk_widget_set_tooltip_text(ddc->button, tip);
  } else {
    // Falls back to notifying the user via tooltip if it fails
    gtk_widget_set_tooltip_text(
        ddc->button,
        "Monitor brightness via ddcutil\n(Unable to read current)");
  }

  // Connects the slider movement event to the `value-changed` signal of the new
  // item
  g_signal_connect(ddc->scale_item, "value-changed",
                   G_CALLBACK(scale_value_changed), ddc);

  // Enable scrolling on the panel button and connect the event
  gtk_widget_add_events(ddc->button, GDK_SCROLL_MASK);
  g_signal_connect(ddc->button, "scroll-event", G_CALLBACK(button_scroll_cb),
                   ddc);

  // Connect toggling the button to show/hide the menu
  g_signal_connect(ddc->button, "toggled", G_CALLBACK(button_toggled_cb), ddc);

  // Ensures that when the base plugin is destroyed, plugin_free_data is called
  g_object_weak_ref(G_OBJECT(plugin), plugin_free_data, ddc);

  // Displays all interface widgets on screen
  gtk_widget_show_all(GTK_WIDGET(plugin));
  gtk_widget_show_all(ddc->menu);
}

// Registers `xfce4_ddc_construct` as the main entry point (constructor) of the
// panel plugin
XFCE_PANEL_PLUGIN_REGISTER(xfce4_ddc_construct)
