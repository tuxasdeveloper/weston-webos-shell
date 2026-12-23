# SPDX-License-Identifier: Apache-2.0
dep_client = dependency('wayland-client')
dep_webos_client = dependency('wayland-webos-client', required: false)
dep_protocols = dependency('wayland-protocols', required: false)

if dep_webos_client.found() and dep_protocols.found()
	scanner = find_program('wayland-scanner')
	xdg_shell = dep_protocols.get_variable('pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml'
	executable('webos-test-client', 'client.c',
		custom_target('xdg-h', input: xdg_shell,
			output: 'xdg-shell-client-protocol.h',
			command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
		custom_target('xdg-c', input: xdg_shell,
			output: 'xdg-shell-protocol.c',
			command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@']),
		dependencies: [dep_client, dep_webos_client],
		install: false)
	shared_module('webos-test-input', 'input-module.c',
		dependencies: [dep_weston, dep_wayland],
		name_prefix: '',
		install: false)
endif
