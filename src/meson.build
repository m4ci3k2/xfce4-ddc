plugin_name = 'xfce4-ddc'

shared_module(
  plugin_name,
  'plugin.c',
  dependencies: [gtk, xfce_panel, xfce4ui],
  c_args: ['-Wall', '-Wextra'],
  name_prefix: '',
  install: true,
  install_dir: join_paths(get_option('libdir'), 'xfce4', 'panel', 'plugins')
)

install_data(
  'xfce4-ddc.desktop',
  install_dir: join_paths(get_option('datadir'), 'xfce4', 'panel', 'plugins')
)
