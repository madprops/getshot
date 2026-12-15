project(
  'getshot',
  'c',
  version: '1.0.0',
  license: 'GPL-3.0-or-later',
  meson_version: '>=0.60.0',
  default_options: [
    'c_std=c11',
    'warning_level=2',
    'buildtype=release',
  ],
)

cc = meson.get_compiler('c')
prefix = get_option('prefix')
bindir = prefix / get_option('bindir')
datadir = prefix / get_option('datadir')

add_project_arguments(
  '-D_GNU_SOURCE',
  '-DGETSHOT_VERSION="@0@"'.format(meson.project_version()),
  language: 'c',
)

xcb = [
  dependency('xcb'),
  dependency('xcb-shm'),
  dependency('xcb-randr', version: '>=1.12'),
  dependency('xcb-xfixes'),
  dependency('xcb-composite'),
  dependency('xcb-shape'),
  dependency('xcb-present'),
  dependency('xcb-xinput'),
  dependency('xcb-cursor'),
]

cairo = dependency('cairo')
libpng = dependency('libpng')
libm = cc.find_library('m', required: false)

executable(
  'getshot',
  'src/main.c',
  'src/image.c',
  'src/x11.c',
  'src/region.c',
  'src/render.c',
  'src/clipboard.c',
  dependencies: [xcb, cairo, libpng, libm],
  install: true,
)

# Draws the region overlay into PNG files, for working on its look.
executable(
  'getshot-preview',
  'tools/preview.c',
  'src/render.c',
  'src/image.c',
  include_directories: 'src',
  dependencies: [cairo, libpng, libm],
  install: false,
)

# Makes GetShot show up in menus and in the shortcut settings.
configure_file(
  input: 'data/getshot.desktop.in',
  output: 'getshot.desktop',
  configuration: {'BINDIR': bindir},
  install: true,
  install_dir: datadir / 'applications',
)
