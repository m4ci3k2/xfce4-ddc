plugin_name = 'xfce4-ddc'

shared_module(
  plugin_name,
  'plugin.c',
  dependencies: [gtk, xfce_panel, xfce4ui],
  c_args: ['-Wall', '-Wextra'],
  install: true,
  install_dir: join_paths(get_option('libdir'), 'xfce4', 'panel', 'plugins')
)
