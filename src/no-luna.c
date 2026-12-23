/* SPDX-License-Identifier: Apache-2.0 */
/* Stands in for luna.c where there is no Luna bus, such as in the tests. */
#include "shell.h"

int
webos_luna_init(struct webos_shell *shell)
{
	return 0;
}

void
webos_luna_fini(struct webos_shell *shell)
{
}

void
webos_luna_foreground_changed(struct webos_shell *shell)
{
}

void
webos_system_launch(struct webos_shell *shell, const char *app_id,
		    int display_id)
{
	weston_log("webos-shell: launch %s on display %d\n", app_id,
		   display_id);
}
