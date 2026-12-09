/* ddc-backend.c - ddcutil wrapper with GTK-free parsing and async helpers.
 *
 * Licensed under the GNU General Public License Version 2 (or later).
 */

#include "ddc-backend.h"

#include <string.h>

// DDC/CI Virtual Control Panel (VCP) code for brightness is 10 (0x10)
#define DDC_VCP_BRIGHTNESS "10"

/* Result of a finished ddcutil process. */
typedef struct {
  gchar *stdout_text;
  gchar *stderr_text;
  gint exit_status; // -1 when the process did not exit normally
} DdcRunResult;

void ddc_display_free(gpointer data) {
  DdcDisplay *display = data;

  if (display == NULL)
    return;

  g_free(display->model);
  g_free(display->serial);
  g_free(display->connector);
  g_free(display->label);
  g_free(display);
}

DdcDisplay *ddc_display_copy(const DdcDisplay *display) {
  DdcDisplay *copy = g_new0(DdcDisplay, 1);

  copy->bus = display->bus;
  copy->model = g_strdup(display->model);
  copy->serial = g_strdup(display->serial);
  copy->connector = g_strdup(display->connector);
  copy->label = g_strdup(display->label);
  return copy;
}

/* Builds the menu label: "MODEL (DP-3)", falling back to "Display N" parts
 * so that two monitors of the same model always get distinct labels. */
static gchar *make_label(const gchar *model, const gchar *connector,
                         gint number) {
  if (model != NULL && connector != NULL)
    return g_strdup_printf("%s (%s)", model, connector);
  if (model != NULL)
    return g_strdup_printf("%s (Display %d)", model, number);
  if (connector != NULL)
    return g_strdup_printf("Display %d (%s)", number, connector);
  return g_strdup_printf("Display %d", number);
}

/* Adds the block being read to the array if it is a usable display. */
static void finish_block(GPtrArray *displays, DdcDisplay **block,
                         gint number) {
  if (*block == NULL)
    return;

  if ((*block)->bus > 0) {
    (*block)->label = make_label((*block)->model, (*block)->connector, number);
    g_ptr_array_add(displays, *block);
  } else {
    ddc_display_free(*block);
  }

  *block = NULL;
}

static const gchar *strv_at(GStrv values, gint index) {
  return g_strv_length(values) > (guint)index ? values[index] : NULL;
}

GPtrArray *ddc_parse_detect(const gchar *terse_output) {
  GPtrArray *displays = g_ptr_array_new_with_free_func(ddc_display_free);
  g_auto(GStrv) lines = NULL;
  DdcDisplay *block = NULL; // NULL while skipping "Invalid display" blocks
  gint block_number = 0;

  if (terse_output == NULL)
    return displays;

  lines = g_strsplit(terse_output, "\n", -1);
  for (gchar **raw = lines; *raw != NULL; raw++) {
    gboolean indented = g_ascii_isspace((*raw)[0]);
    g_autofree gchar *text = g_strstrip(g_strdup(*raw));
    gchar *colon;
    g_autofree gchar *key = NULL;
    g_autofree gchar *value = NULL;
    g_auto(GStrv) parts = NULL;

    // A blank line ends the current block
    if (text[0] == '\0') {
      finish_block(displays, &block, block_number);
      continue;
    }

    // Header lines are not indented: "Display N", "Invalid display", ...
    if (!indented) {
      finish_block(displays, &block, block_number);
      if (g_str_has_prefix(text, "Display ")) {
        block = g_new0(DdcDisplay, 1);
        block->bus = -1;
        block_number =
            (gint)g_ascii_strtoll(text + strlen("Display "), NULL, 10);
      }
      continue;
    }

    if (block == NULL)
      continue;

    // Indented lines look like "Key:    value"
    colon = strchr(text, ':');
    if (colon == NULL)
      continue;

    key = g_strstrip(g_strndup(text, colon - text));
    value = g_strstrip(g_strdup(colon + 1));

    if (g_strcmp0(key, "I2C bus") == 0) {
      // "/dev/i2c-16"
      const gchar *dev = strstr(value, "i2c-");
      if (dev != NULL)
        block->bus = (gint)g_ascii_strtoll(dev + strlen("i2c-"), NULL, 10);
    } else if (g_strcmp0(key, "DRM connector") == 0) {
      // "card1-DP-3" -> "DP-3"
      if (*value != '\0') {
        const gchar *dash =
            g_str_has_prefix(value, "card") ? strchr(value, '-') : NULL;
        block->connector = g_strdup(dash != NULL ? dash + 1 : value);
      }
    } else if (g_strcmp0(key, "Monitor") == 0) {
      // "DEL:DELL P2417H:CW6Y781R6RYB" (manufacturer, model, serial)
      parts = g_strsplit(value, ":", 3);
      if (strv_at(parts, 1) != NULL && *strv_at(parts, 1) != '\0')
        block->model = g_strdup(strv_at(parts, 1));
      if (strv_at(parts, 2) != NULL && *strv_at(parts, 2) != '\0')
        block->serial = g_strdup(strv_at(parts, 2));
    }
  }

  finish_block(displays, &block, block_number);
  return displays;
}

gboolean ddc_parse_vcp(const gchar *output, gint *current, gint *maximum) {
  static const gchar *const patterns[] = {
      // Brief: "VCP 10 C 6 100"
      "VCP\\s+10\\s+C\\s+(\\d+)\\s+(\\d+)",
      // Long: "VCP code 0x10 (Brightness   ): current value =     6, max value = 100"
      "current value\\s*=\\s*(\\d+),\\s*max value\\s*=\\s*(\\d+)",
  };

  if (output == NULL)
    return FALSE;

  for (guint i = 0; i < G_N_ELEMENTS(patterns); i++) {
    g_autoptr(GRegex) regex = g_regex_new(patterns[i], 0, 0, NULL);
    g_autoptr(GMatchInfo) match = NULL;
    g_autofree gchar *cur_text = NULL;
    g_autofree gchar *max_text = NULL;
    gint64 cur, max;

    if (regex == NULL || !g_regex_match(regex, output, 0, &match))
      continue;

    cur_text = g_match_info_fetch(match, 1);
    max_text = g_match_info_fetch(match, 2);
    if (cur_text == NULL || max_text == NULL)
      return FALSE;

    cur = g_ascii_strtoll(cur_text, NULL, 10);
    max = g_ascii_strtoll(max_text, NULL, 10);
    if (max <= 0 || cur < 0)
      return FALSE;

    *current = (gint)cur;
    *maximum = (gint)max;
    return TRUE;
  }

  return FALSE;
}

gchar *ddc_parse_version_line(const gchar *output) {
  g_auto(GStrv) lines = NULL;
  gchar *version = NULL;

  if (output == NULL)
    return NULL;

  lines = g_strsplit(output, "\n", -1);
  for (gchar **raw = lines; *raw != NULL && version == NULL; raw++) {
    g_autofree gchar *text = g_strstrip(g_strdup(*raw));

    if (*text != '\0')
      version = g_strdup(text);
  }
  return version;
}

/* ---- Async helpers (GSubprocess, no shell) ---- */

static void run_result_free(gpointer data) {
  DdcRunResult *run = data;

  if (run == NULL)
    return;

  g_free(run->stdout_text);
  g_free(run->stderr_text);
  g_free(run);
}

static gchar *bytes_to_text(GBytes *bytes) {
  gsize length = 0;
  const gchar *data;

  if (bytes == NULL)
    return g_strdup("");

  data = g_bytes_get_data(bytes, &length);
  return g_strndup(data != NULL ? data : "", length);
}

static void communicate_done(GObject *source, GAsyncResult *result,
                             gpointer user_data) {
  GTask *task = user_data;
  GSubprocess *proc = G_SUBPROCESS(source);
  g_autoptr(GBytes) out = NULL;
  g_autoptr(GBytes) err = NULL;
  g_autoptr(GError) error = NULL;

  if (!g_subprocess_communicate_finish(proc, result, &out, &err, &error)) {
    g_task_return_error(task, g_steal_pointer(&error));
  } else {
    DdcRunResult *run = g_new0(DdcRunResult, 1);

    run->stdout_text = bytes_to_text(out);
    run->stderr_text = bytes_to_text(err);
    run->exit_status = g_subprocess_get_if_exited(proc)
                           ? g_subprocess_get_exit_status(proc)
                           : -1;
    g_task_return_pointer(task, run, run_result_free);
  }

  g_object_unref(task);
}

/* Spawns argv and completes the task with a DdcRunResult. The GTask owns
 * the subprocess (via task data) until the callback has run. */
static void run_async(const gchar *const *argv, GCancellable *cancellable,
                      GAsyncReadyCallback callback, gpointer user_data) {
  g_autoptr(GError) error = NULL;
  GSubprocess *proc;
  GTask *task = g_task_new(NULL, cancellable, callback, user_data);

  proc = g_subprocess_newv(argv,
                           G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                               G_SUBPROCESS_FLAGS_STDERR_PIPE,
                           &error);
  if (proc == NULL) {
    g_task_return_error(task, g_steal_pointer(&error));
    g_object_unref(task);
    return;
  }

  g_task_set_task_data(task, proc, g_object_unref);
  g_subprocess_communicate_async(proc, NULL, cancellable, communicate_done,
                                 task);
}

static DdcRunResult *run_finish(GAsyncResult *result, GError **error) {
  return g_task_propagate_pointer(G_TASK(result), error);
}

/* Turns a non-zero exit status into a GError (stderr preferred). */
static gboolean check_run(const DdcRunResult *run, GError **error) {
  const gchar *text;
  g_autofree gchar *detail = NULL;

  if (run->exit_status == 0)
    return TRUE;

  text = (run->stderr_text != NULL && *run->stderr_text != '\0')
             ? run->stderr_text
             : run->stdout_text;
  detail = g_strstrip(g_strdup(text != NULL ? text : ""));
  g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
              "ddcutil exited with status %d%s%s", run->exit_status,
              *detail != '\0' ? ": " : "", detail);
  return FALSE;
}

void ddc_detect_async(GCancellable *cancellable, GAsyncReadyCallback callback,
                      gpointer user_data) {
  const gchar *const argv[] = {"ddcutil", "detect", "--terse", NULL};

  run_async(argv, cancellable, callback, user_data);
}

gboolean ddc_detect_finish(GAsyncResult *result, GPtrArray **displays,
                           GError **error) {
  DdcRunResult *run;
  gboolean ok;

  if (displays != NULL)
    *displays = NULL;

  run = run_finish(result, error);
  if (run == NULL)
    return FALSE;

  ok = check_run(run, error);
  if (ok && displays != NULL)
    *displays = ddc_parse_detect(run->stdout_text);

  run_result_free(run);
  return ok;
}

void ddc_read_async(gint bus, GCancellable *cancellable,
                    GAsyncReadyCallback callback, gpointer user_data) {
  g_autofree gchar *bus_arg = g_strdup_printf("%d", bus);
  const gchar *const argv[] = {"ddcutil",      "--bus",
                               bus_arg,        "getvcp",
                               DDC_VCP_BRIGHTNESS, "--brief",
                               NULL};

  run_async(argv, cancellable, callback, user_data);
}

gboolean ddc_read_finish(GAsyncResult *result, gint *current, gint *maximum,
                         GError **error) {
  DdcRunResult *run = run_finish(result, error);
  gboolean ok = FALSE;

  if (run == NULL)
    return FALSE;

  if (check_run(run, error)) {
    ok = ddc_parse_vcp(run->stdout_text, current, maximum);
    if (!ok)
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "Unexpected ddcutil getvcp output");
  }

  run_result_free(run);
  return ok;
}

void ddc_write_async(gint bus, gint value, GCancellable *cancellable,
                     GAsyncReadyCallback callback, gpointer user_data) {
  g_autofree gchar *bus_arg = g_strdup_printf("%d", bus);
  g_autofree gchar *value_arg = g_strdup_printf("%d", value);
  // --noverify skips the slow read-back after each write
  const gchar *const argv[] = {"ddcutil",         "--bus",
                               bus_arg,           "--noverify",
                               "setvcp",          DDC_VCP_BRIGHTNESS,
                               value_arg,         NULL};

  run_async(argv, cancellable, callback, user_data);
}

gboolean ddc_write_finish(GAsyncResult *result, GError **error) {
  DdcRunResult *run = run_finish(result, error);
  gboolean ok = FALSE;

  if (run == NULL)
    return FALSE;

  ok = check_run(run, error);
  run_result_free(run);
  return ok;
}

void ddc_version_async(GCancellable *cancellable, GAsyncReadyCallback callback,
                       gpointer user_data) {
  const gchar *const argv[] = {"ddcutil", "--version", NULL};

  run_async(argv, cancellable, callback, user_data);
}

gboolean ddc_version_finish(GAsyncResult *result, gchar **version,
                            GError **error) {
  DdcRunResult *run;
  gboolean ok = FALSE;

  if (version != NULL)
    *version = NULL;

  run = run_finish(result, error);
  if (run == NULL)
    return FALSE;

  if (check_run(run, error)) {
    gchar *line = ddc_parse_version_line(run->stdout_text);

    if (line != NULL) {
      ok = TRUE;
      if (version != NULL)
        *version = line;
      else
        g_free(line);
    } else {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "Unexpected ddcutil --version output");
    }
  }

  run_result_free(run);
  return ok;
}
