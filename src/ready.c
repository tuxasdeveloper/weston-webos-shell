/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tells the rest of webOS that the compositor is up, the way surface-manager
 * does: files in XDG_RUNTIME_DIR, the lsm-ready event that starts the web app
 * manager and the on-screen keyboard, and the notification of systemd.
 */
#include <errno.h>
#include <spawn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <libweston/libweston.h>

#include "shell.h"

#define DAEMON_ENV "WEBOS_COMPOSITOR_DAEMON"
#define INITCTL "/sbin/initctl"

static void
write_number(const char *folder, const char *name, int number)
{
	char path[256];
	FILE *file;

	snprintf(path, sizeof path, "%s/%s", folder, name);
	file = fopen(path, "we");
	if (!file) {
		weston_log("webos-shell: cannot write %s: %m\n", path);
		return;
	}
	fprintf(file, "%d\n", number);
	fclose(file);
}

/* Apps run as other users, in the group that the folder belongs to. */
static void
open_socket_to_group(const char *folder)
{
	const char *name = getenv("WAYLAND_DISPLAY");
	struct stat info;
	char path[256];

	snprintf(path, sizeof path, "%s/%s", folder, name ? name : "wayland-0");
	if (stat(folder, &info) < 0 || chown(path, -1, info.st_gid) < 0 ||
	    chmod(path, 0660) < 0)
		weston_log("webos-shell: cannot open %s to its group: %m\n",
			   path);
}

static void
notify_systemd(void)
{
	static const char message[] = "READY=1";
	const char *name = getenv("NOTIFY_SOCKET");
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	socklen_t size;
	int fd;

	if (!name || strlen(name) >= sizeof address.sun_path)
		return;
	strcpy(address.sun_path, name);
	size = offsetof(struct sockaddr_un, sun_path) + strlen(name);
	if (name[0] == '@')
		address.sun_path[0] = '\0';
	fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0 ||
	    sendto(fd, message, strlen(message), MSG_NOSIGNAL,
		   (struct sockaddr *)&address, size) < 0)
		weston_log("webos-shell: cannot notify systemd: %m\n");
	if (fd >= 0)
		close(fd);
}

/*
 * Waits for the end, which is a matter of milliseconds: systemd goes on to the
 * web app manager once it was notified, and skips it without this event.
 */
static void
emit_lsm_ready(void)
{
	char *const args[] = { INITCTL, "emit", "--no-wait", "lsm-ready",
			       NULL };
	posix_spawnattr_t attributes;
	sigset_t none;
	pid_t pid;
	int error;

	sigemptyset(&none);
	posix_spawnattr_init(&attributes);
	posix_spawnattr_setsigmask(&attributes, &none);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
	error = posix_spawn(&pid, INITCTL, NULL, &attributes, args, environ);
	posix_spawnattr_destroy(&attributes);
	if (error)
		weston_log("webos-shell: cannot run %s: %s\n", INITCTL,
			   strerror(error));
	else
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
}

static void
handle_running(void *data)
{
	struct webos_shell *shell = data;
	const char *folder = getenv("XDG_RUNTIME_DIR");

	shell->ready = NULL;
	if (folder) {
		open_socket_to_group(folder);
		write_number(folder, "surface-manager.pid", getpid());
		write_number(folder, "surface-manager.windowcount",
			     wl_list_length(&shell->displays));
	}
	emit_lsm_ready();
	notify_systemd();
	weston_log("webos-shell: ready\n");
}

/* Only as the compositor of the system, not in tests or in a window. */
void
webos_ready_init(struct webos_shell *shell)
{
	/* This runs once Weston has its socket and its displays. */
	if (getenv(DAEMON_ENV))
		shell->ready = wl_event_loop_add_idle(
			wl_display_get_event_loop(shell->compositor->wl_display),
			handle_running, shell);
}

void
webos_ready_fini(struct webos_shell *shell)
{
	if (shell->ready)
		wl_event_source_remove(shell->ready);
}
