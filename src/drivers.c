/*
 * This file is part of the libsigrok project.
 *
 * Copyright (C) 2016 Lars-Peter Clausen <lars@metafoo.de>
 * Copyright (C) 2016 Aurelien Jacobs <aurel@gnuage.org>
 * Copyright (C) 2017 Marcus Comstedt <marcus@mc.pp.se>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <config.h>
#include <glib.h>
#include <libsigrok/libsigrok.h>
#include "libsigrok-internal.h"

/*
 * The special __sr_driver_list section contains pointers to all hardware
 * drivers which were built into the library according to its configuration
 * (will depend on the availability of dependencies, as well as user provided
 * specs). The __start and __stop symbols point to the start and end of the
 * section. They are used to iterate over the list of all drivers which were
 * included in the library.
 */
SR_PRIV extern const struct sr_dev_driver *sr_driver_list__start[];
SR_PRIV extern const struct sr_dev_driver *sr_driver_list__stop[];

/**
 * Rebuild the NULL-terminated ctx->driver_list snapshot from ctx->drivers.
 *
 * Previous snapshots are retained in ctx->old_driver_lists until sr_exit()
 * so callers holding an earlier sr_driver_list() pointer never see freed
 * memory if plugins are loaded or unloaded mid-context.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 *
 * @private
 */
SR_PRIV void sr_drivers_rebuild_list(struct sr_context *ctx)
{
	struct sr_dev_driver **list;
	guint i;

	if (!ctx || !ctx->drivers)
		return;

	list = g_new0(struct sr_dev_driver *, ctx->drivers->len + 1);
	for (i = 0; i < ctx->drivers->len; i++)
		list[i] = g_ptr_array_index(ctx->drivers, i);

	if (ctx->driver_list) {
		if (ctx->driver_list_exposed)
			ctx->old_driver_lists = g_slist_prepend(
					ctx->old_driver_lists,
					ctx->driver_list);
		else
			g_free(ctx->driver_list);
	}

	ctx->driver_list = list;
	ctx->driver_list_exposed = FALSE;
}

/**
 * Initialize the driver list in a fresh libsigrok context.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 *
 * @private
 */
SR_API void sr_drivers_init(struct sr_context *ctx)
{
#ifdef HAVE_DRIVERS
	const struct sr_dev_driver **drivers;
#endif

	ctx->drivers = g_ptr_array_new();
#ifdef HAVE_DRIVERS
	for (drivers = sr_driver_list__start + 1;
	     drivers < sr_driver_list__stop; drivers++)
		g_ptr_array_add(ctx->drivers, (gpointer)*drivers);
#endif
	sr_drivers_rebuild_list(ctx);
}

/**
 * Free the driver registry arrays in a libsigrok context.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 *
 * @private
 */
SR_PRIV void sr_drivers_cleanup(struct sr_context *ctx)
{
	if (!ctx)
		return;

	g_free(ctx->driver_list);
	ctx->driver_list = NULL;
	ctx->driver_list_exposed = FALSE;

	g_slist_free_full(ctx->old_driver_lists, g_free);
	ctx->old_driver_lists = NULL;

	if (ctx->drivers) {
		g_ptr_array_free(ctx->drivers, TRUE);
		ctx->drivers = NULL;
	}
}
