project(
  'xfce4-ddc',
  'c',
  version: '0.1.0',
  default_options: ['prefix=/usr']
)

add_project_arguments('-DPACKAGE_VERSION="' + meson.project_version() + '"',
                      language: 'c')

glib = dependency('glib-2.0')
gio = dependency('gio-2.0')
gtk = dependency('gtk+-3.0')
xfce_panel = dependency('libxfce4panel-2.0')
xfce4ui = dependency('libxfce4ui-2')

subdir('src')
