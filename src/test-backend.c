/* test-backend.c - unit tests for the GTK-free ddcutil parsing code.
 *
 * Licensed under the GNU General Public License Version 2 (or later).
 */

#include "ddc-backend.h"

// Real "ddcutil detect --terse" output from a machine with two DELL P2417H
static const gchar *const DETECT_OUTPUT =
    "Invalid display\n"
    "   I2C bus:          /dev/i2c-13\n"
    "   DRM connector:    card1-eDP-1\n"
    "   Monitor:          AUO::\n"
    "\n"
    "Invalid display\n"
    "   I2C bus:          /dev/i2c-14\n"
    "   DRM connector:    card1-DP-1\n"
    "   Monitor:          DEL:DELL P2417H:CW6Y781R6RYB\n"
    "\n"
    "Display 1\n"
    "   I2C bus:          /dev/i2c-16\n"
    "   DRM connector:    card1-DP-3\n"
    "   Monitor:          DEL:DELL P2417H:CW6Y781R6RYB\n"
    "\n"
    "Display 2\n"
    "   I2C bus:          /dev/i2c-17\n"
    "   DRM connector:    card1-DP-5\n"
    "   Monitor:          DEL:DELL P2417H:CW6Y78253HRB\n";

static const gchar *const INVALID_ONLY_OUTPUT =
    "Invalid display\n"
    "   I2C bus:          /dev/i2c-13\n"
    "   DRM connector:    card1-eDP-1\n"
    "   Monitor:          AUO::\n"
    "\n"
    "Invalid display\n"
    "   I2C bus:          /dev/i2c-14\n"
    "   DRM connector:    card1-DP-1\n"
    "   Monitor:          DEL:DELL P2417H:CW6Y781R6RYB\n";

static void test_detect_valid(void) {
  GPtrArray *displays = ddc_parse_detect(DETECT_OUTPUT);
  DdcDisplay *first, *second;

  g_assert_nonnull(displays);
  g_assert_cmpuint(displays->len, ==, 2);

  first = g_ptr_array_index(displays, 0);
  g_assert_cmpint(first->bus, ==, 16);
  g_assert_cmpstr(first->connector, ==, "DP-3");
  g_assert_cmpstr(first->model, ==, "DELL P2417H");
  g_assert_cmpstr(first->serial, ==, "CW6Y781R6RYB");
  g_assert_cmpstr(first->label, ==, "DELL P2417H (DP-3)");

  second = g_ptr_array_index(displays, 1);
  g_assert_cmpint(second->bus, ==, 17);
  g_assert_cmpstr(second->connector, ==, "DP-5");
  g_assert_cmpstr(second->serial, ==, "CW6Y78253HRB");
  g_assert_cmpstr(second->label, ==, "DELL P2417H (DP-5)");

  g_assert_cmpstr(first->label, !=, second->label);

  g_ptr_array_unref(displays);
}

static void test_detect_empty(void) {
  GPtrArray *displays = ddc_parse_detect("");

  g_assert_nonnull(displays);
  g_assert_cmpuint(displays->len, ==, 0);
  g_ptr_array_unref(displays);

  displays = ddc_parse_detect(NULL);
  g_assert_nonnull(displays);
  g_assert_cmpuint(displays->len, ==, 0);
  g_ptr_array_unref(displays);
}

static void test_detect_only_invalid(void) {
  GPtrArray *displays = ddc_parse_detect(INVALID_ONLY_OUTPUT);

  g_assert_nonnull(displays);
  g_assert_cmpuint(displays->len, ==, 0);
  g_ptr_array_unref(displays);
}

static void test_detect_missing_serial_and_connector(void) {
  GPtrArray *displays = ddc_parse_detect(
      "Display 3\n"
      "   I2C bus:          /dev/i2c-20\n"
      "   Monitor:          ACR:Acer XG270:\n");
  DdcDisplay *d;

  g_assert_nonnull(displays);
  g_assert_cmpuint(displays->len, ==, 1);
  d = g_ptr_array_index(displays, 0);
  g_assert_cmpint(d->bus, ==, 20);
  g_assert_cmpstr(d->model, ==, "Acer XG270");
  g_assert_null(d->serial);
  g_assert_null(d->connector);
  g_assert_cmpstr(d->label, ==, "Acer XG270 (Display 3)");
  g_ptr_array_unref(displays);
}

static void test_vcp_brief(void) {
  gint current = -1, maximum = -1;

  g_assert_true(ddc_parse_vcp("VCP 10 C 6 100\n", &current, &maximum));
  g_assert_cmpint(current, ==, 6);
  g_assert_cmpint(maximum, ==, 100);

  g_assert_true(ddc_parse_vcp("VCP 10 C 15 100", &current, &maximum));
  g_assert_cmpint(current, ==, 15);
  g_assert_cmpint(maximum, ==, 100);
}

static void test_vcp_long_padded(void) {
  gint current = -1, maximum = -1;
  const gchar *output =
      "VCP code 0x10 (Brightness                    ): current value =     6, "
      "max value =   100\n";

  g_assert_true(ddc_parse_vcp(output, &current, &maximum));
  g_assert_cmpint(current, ==, 6);
  g_assert_cmpint(maximum, ==, 100);
}

static void test_vcp_error(void) {
  gint current = -1, maximum = -1;

  g_assert_false(ddc_parse_vcp(
      "DDC communication failed for monitor on bus /dev/i2c-13", &current,
      &maximum));
  g_assert_false(ddc_parse_vcp("", &current, &maximum));
  g_assert_false(ddc_parse_vcp(NULL, &current, &maximum));
}

static void test_version_line(void) {
  g_autofree gchar *line = NULL;

  line = ddc_parse_version_line("ddcutil version: 1.4.1\nlibddcutil 1.4.1\n");
  g_assert_cmpstr(line, ==, "ddcutil version: 1.4.1");
  g_clear_pointer(&line, g_free);

  line = ddc_parse_version_line("\n   \n  ddcutil 2.0.0  \n");
  g_assert_cmpstr(line, ==, "ddcutil 2.0.0");
  g_clear_pointer(&line, g_free);

  line = ddc_parse_version_line("");
  g_assert_null(line);
  line = ddc_parse_version_line("  \n\n");
  g_assert_null(line);
  g_assert_null(ddc_parse_version_line(NULL));
}

int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);

  g_test_add_func("/backend/detect/valid", test_detect_valid);
  g_test_add_func("/backend/detect/empty", test_detect_empty);
  g_test_add_func("/backend/detect/only-invalid", test_detect_only_invalid);
  g_test_add_func("/backend/detect/missing-fields",
                  test_detect_missing_serial_and_connector);
  g_test_add_func("/backend/vcp/brief", test_vcp_brief);
  g_test_add_func("/backend/vcp/long-padded", test_vcp_long_padded);
  g_test_add_func("/backend/vcp/error", test_vcp_error);
  g_test_add_func("/backend/version/line", test_version_line);

  return g_test_run();
}
