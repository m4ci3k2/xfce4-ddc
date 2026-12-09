/* ddc-backend.h - ddcutil wrapper with GTK-free parsing and async helpers.
 *
 * Licensed under the GNU General Public License Version 2 (or later).
 */

#ifndef _DDC_BACKEND_H_
#define _DDC_BACKEND_H_

#include <gio/gio.h>

G_BEGIN_DECLS

/* One usable DDC/CI display as reported by "ddcutil detect --terse". */
typedef struct {
  gint bus;         /* I2C bus number, e.g. 16 for /dev/i2c-16 */
  gchar *model;     /* Monitor model, e.g. "DELL P2417H" (may be NULL) */
  gchar *serial;    /* Monitor serial number (may be NULL) */
  gchar *connector; /* DRM connector without the card prefix, e.g. "DP-3" */
  gchar *label;     /* Human readable name, e.g. "DELL P2417H (DP-3)" */
} DdcDisplay;

void ddc_display_free(gpointer display);
DdcDisplay *ddc_display_copy(const DdcDisplay *display);

/* Parses "ddcutil detect --terse" output. Only "Display N" blocks are kept.
 * The returned array owns its elements (free with g_ptr_array_unref). */
GPtrArray *ddc_parse_detect(const gchar *terse_output);

/* Parses either the brief ("VCP 10 C 6 100") or the long ("current value =
 * 6, max value = 100") getvcp output. Returns FALSE on any error message. */
gboolean ddc_parse_vcp(const gchar *output, gint *current, gint *maximum);

/* Returns the first non-blank line of "ddcutil --version" output, stripped
 * (e.g. "ddcutil version: 1.4.1"), or NULL when there is none. Free with
 * g_free(). */
gchar *ddc_parse_version_line(const gchar *output);

/* Asynchronous ddcutil operations. Each one runs a single ddcutil process
 * through GSubprocess (no shell). Finish functions return FALSE and set
 * error for spawn failures, non-zero exit status or unparseable output. */
void ddc_detect_async(GCancellable *cancellable, GAsyncReadyCallback callback,
                      gpointer user_data);
gboolean ddc_detect_finish(GAsyncResult *result, GPtrArray **displays,
                           GError **error);

void ddc_read_async(gint bus, GCancellable *cancellable,
                    GAsyncReadyCallback callback, gpointer user_data);
gboolean ddc_read_finish(GAsyncResult *result, gint *current, gint *maximum,
                         GError **error);

void ddc_write_async(gint bus, gint value, GCancellable *cancellable,
                     GAsyncReadyCallback callback, gpointer user_data);
gboolean ddc_write_finish(GAsyncResult *result, GError **error);

void ddc_version_async(GCancellable *cancellable, GAsyncReadyCallback callback,
                       gpointer user_data);
/* On success *version holds the first line of the output (free with g_free). */
gboolean ddc_version_finish(GAsyncResult *result, gchar **version,
                            GError **error);

G_END_DECLS

#endif /* _DDC_BACKEND_H_ */
