project('wlskim', 'c', 'cpp', version: '0.1.4', meson_version: '>=1.1',
  default_options: ['cpp_std=c++20', 'c_std=c11', 'warning_level=2', 'werror=true'])

scanner = find_program('wayland-scanner', native: true)
protocols = dependency('wayland-protocols', version: '>=1.39').get_variable(pkgconfig: 'pkgdatadir')
xmls = [
  protocols / 'stable/viewporter/viewporter.xml',
  protocols / 'stable/xdg-shell/xdg-shell.xml',
  protocols / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  protocols / 'stable/tablet/tablet-v2.xml',
  protocols / 'staging/cursor-shape/cursor-shape-v1.xml',
  protocols / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  protocols / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  protocols / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  'protocols/wlr-layer-shell-unstable-v1.xml',
  'protocols/wlr-foreign-toplevel-management-unstable-v1.xml',
  'protocols/umbriel-capture-scale-v1.xml',
  'protocols/umbriel-toplevel-icon-v1.xml',
]
generated = []
foreach xml : xmls
  name = xml.split('/')[-1].split('.')[0]
  foreach mode, suffix : {'client-header': '-client-protocol.h', 'private-code': '-protocol.c'}
    generated += custom_target(name + suffix, input: xml, output: name + suffix,
      command: [scanner, mode, '@INPUT@', '@OUTPUT@'])
  endforeach
endforeach

deps = [
  dependency('wayland-client'), dependency('wayland-egl'),
  dependency('egl'), dependency('glesv2'), dependency('gbm'), dependency('libdrm'),
  dependency('xkbcommon'), dependency('pangocairo'), dependency('libpng'),
  dependency('librsvg-2.0', version: '>=2.46').partial_dependency(includes: true, compile_args: true),
  meson.get_compiler('cpp').find_library('dl'),
]
executable('wlskim', 'src/cli.c', install: true)
executable('wlskimd', 'src/main.cpp', 'src/daemon.cpp', 'src/config.cpp',
  'src/backend_umbriel.cpp', 'src/backend_wlr.cpp', 'src/hyprland.cpp', 'src/json_util.cpp', 'src/layout.cpp',
  'src/renderer.cpp',
  'src/capture.cpp', 'src/icons.cpp', generated, dependencies: deps, install: true)

if get_option('systemd')
  configure_file(input: 'systemd/wlskimd.service.in', output: 'wlskimd.service',
    configuration: {'bindir': get_option('prefix') / get_option('bindir')},
    install_dir: get_option('prefix') / 'lib/systemd/user')
endif
