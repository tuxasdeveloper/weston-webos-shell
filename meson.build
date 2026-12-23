# SPDX-License-Identifier: Apache-2.0
project('weston-webos-shell', 'c',
	version: '0.1.0',
	license: 'Apache-2.0',
	meson_version: '>= 0.63.0',
	default_options: ['c_std=gnu11', 'warning_level=2', 'werror=true',
			  'b_lundef=true'],
)

dep_weston = dependency('libweston-15')
dep_wayland = dependency('wayland-server', version: '>= 1.22.0')
dep_wayland_cursor = dependency('wayland-cursor')
dep_wayland_client = dependency('wayland-client')
# Only for its header with the names of the formats
dep_drm = dependency('libdrm').partial_dependency(compile_args: true)
dep_png = dependency('libpng')
dep_jpeg = dependency('libjpeg')
dep_webos_protocols = dependency('wayland-webos-server')

add_project_arguments('-Wno-unused-parameter', '-D_GNU_SOURCE', language: 'c')

dep_luna = dependency('luna-service2', required: get_option('luna'))
dep_pbnjson = dependency('pbnjson_c', required: get_option('luna'))
dep_glib = dependency('glib-2.0', required: get_option('luna'))
if dep_luna.found() and dep_pbnjson.found() and dep_glib.found()
	srcs_luna = files('src/glib-loop.c', 'src/luna.c')
else
	srcs_luna = files('src/no-luna.c')
endif

scanner = find_program('wayland-scanner')
capture_xml = dependency('libweston-15-protocols').get_variable('pkgdatadir') / 'weston-output-capture.xml'
srcs_capture = [
	custom_target('capture-h', input: capture_xml,
		output: 'weston-output-capture-client-protocol.h',
		command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
	custom_target('capture-c', input: capture_xml,
		output: 'weston-output-capture-protocol.c',
		command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@']),
]

shared_module('webos-shell',
	'src/capture.c',
	'src/client.c',
	'src/cursor.c',
	'src/foreign.c',
	'src/frame.c',
	'src/hotspot.c',
	'src/image.c',
	'src/input.c',
	'src/ready.c',
	'src/shell.c',
	'src/surface-group.c',
	'src/text.c',
	'src/webos-shell-protocol.c',
	'src/wl-shell-protocol.c',
	srcs_capture,
	srcs_luna,
	dependencies: [dep_weston, dep_wayland, dep_webos_protocols,
		dep_wayland_client, dep_wayland_cursor, dep_drm, dep_png, dep_jpeg,
		dep_luna, dep_pbnjson, dep_glib],
	name_prefix: '',
	install: true,
	install_dir: get_option('libdir') / 'weston',
)

if dep_luna.found()
	install_data('data/surface-manager-weston.sh',
		install_dir: get_option('bindir'),
		install_mode: 'rwxr-xr-x')
	install_data('data/com.webos.surfacemanager.role.json',
		install_dir: get_option('datadir') / 'luna-service2/roles.d')
	install_data('data/com.webos.surfacemanager.service',
		install_dir: get_option('datadir') / 'luna-service2/services.d')
endif

subdir('tests')
