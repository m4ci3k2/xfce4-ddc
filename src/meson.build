plugin_name = 'xfce4-dheddc'

shared_module(
  plugin_name,
  'plugin.c',
  'ddc-scalemenuitem.c',
  dependencies: [gtk, xfce_panel, xfce4ui],
  c_args: ['-Wall', '-Wextra'],
  install: true,
  install_dir: join_paths(get_option('libdir'), 'xfce4', 'panel', 'plugins')
)

install_data(
  'xfce4-dheddc.desktop',
  install_dir: join_paths(get_option('datadir'), 'xfce4', 'panel', 'plugins')
)
