plugin_name = 'xfce4-dheddc'
warning_args = ['-Wall', '-Wextra']

shared_module(
  plugin_name,
  'plugin.c',
  'ddc-scalemenuitem.c',
  'ddc-backend.c',
  dependencies: [gtk, xfce_panel, xfce4ui, glib, gio],
  c_args: warning_args,
  install: true,
  install_dir: join_paths(get_option('libdir'), 'xfce4', 'panel', 'plugins')
)

install_data(
  'xfce4-dheddc.desktop',
  install_dir: join_paths(get_option('datadir'), 'xfce4', 'panel', 'plugins')
)

# Unit tests for the ddcutil parsing code. Only GLib/GIO is needed, no GTK.
test_backend = executable(
  'test-backend',
  'test-backend.c',
  'ddc-backend.c',
  dependencies: [glib, gio],
  c_args: warning_args
)

test('test-backend', test_backend)
