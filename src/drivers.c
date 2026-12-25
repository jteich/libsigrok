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
