/*
 * This file is part of the libsigrok project.
 *
 * Copyright (C) 2026 libsigrok contributors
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

/* Needed for realpath(). */
/** @cond PRIVATE */
#define _XOPEN_SOURCE 700
/** @endcond */
#include <config.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <glib.h>
#include <gmodule.h>
#include <libsigrok/libsigrok.h>
#include "libsigrok-internal.h"

/**
 * @file
 *
 * Runtime-loadable hardware driver plugin management and capability queries.
 */

/**
 * @defgroup grp_plugins Driver plugins
 *
 * Runtime loading, discovery, resolution, and capability introspection for
 * external hardware driver plugins.
 *
 * @{
 */

/** @cond PRIVATE */
#define LOG_PREFIX "plugin"

/** Baseline ABI 1.0 byte size of struct sr_plugin_descriptor. */
#define SR_PLUGIN_DESCRIPTOR_V1_0_SIZE \
	(offsetof(struct sr_plugin_descriptor, module_onunload) + \
	 sizeof(void (*)(void)))

enum sr_driver_prio {
	SR_DRV_PRIO_BUILTIN  = 0,
	SR_DRV_PRIO_SYSTEM   = 10,
	SR_DRV_PRIO_USER     = 20,
	SR_DRV_PRIO_ENV      = 30,
	SR_DRV_PRIO_API_PATH = 40,
	SR_DRV_PRIO_EXPLICIT = 50,
};

struct sr_loaded_module {
	char *filepath;
	GModule *module;
	const struct sr_plugin_descriptor *desc;
	guint refcount;
	gboolean onload_called;
};

struct sr_plugin_handle {
	struct sr_context *ctx;
	struct sr_loaded_module *loaded_mod;
	char *filepath;
	const struct sr_plugin_descriptor *desc;
	GList *slots;
};

struct sr_plugin_driver_slot {
	struct sr_context *ctx;
	struct sr_dev_driver drv;
	char *owned_name;
	char *owned_longname;
	char *manifest_longname;
	GSList *old_longnames;
	char *manifest_path;
	char *library_path;
	char *version;
	char *author;
	char *license;
	uint32_t transport_flags;
	uint32_t feature_flags;
	uint32_t load_flags;
	int prio;
	gboolean is_lazy;
	gboolean active_in_registry;
	struct sr_plugin_handle *handle;
	const struct sr_dev_driver *real_drv;
	const struct sr_driver_capabilities *real_caps;
	struct sr_driver_capabilities effective_caps;
	gboolean have_effective_caps;
	struct sr_dev_driver *shadowed_drv;
	int shadowed_prio;
	gboolean shadowed_was_init;
	GArray *manifest_classes;
	GArray *manifest_scan_opts;
	GArray *manifest_hw_matches;
};

G_LOCK_DEFINE_STATIC(loaded_modules_lock);
static GHashTable *loaded_modules;

struct sr_synthesized_caps {
	const struct sr_dev_driver *driver;
	struct sr_driver_capabilities caps;
	gboolean populated_from_sdi;
	GArray *device_classes;
	GArray *scan_options;
	GArray *device_options;
	GArray *trigger_matches;
	GArray *cg_caps;
	GPtrArray *owned_strs;
	GPtrArray *owned_u32s;
};

static int plugin_load_file_internal(struct sr_context *ctx,
		const char *filepath, uint32_t flags, int prio,
		struct sr_plugin_handle **handle_out);
/** @endcond */

#ifdef _WIN32
/**
 * Windows counterpart of realpath(). Like all glib functions this takes and
 * returns UTF-8. The result has the spelling that's stored in the filesystem,
 * so that differences in case or separators don't matter.
 */
static char *resolve_path(const char *path)
{
	wchar_t *wpath, *wfinal, *wlong, *start;
	HANDLE file;
	DWORD len;
	char *result;

	wpath = (wchar_t *)g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
	if (!wpath)
		return NULL;
	/* The flag is required for directories. */
	file = CreateFileW(wpath, 0,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	g_free(wpath);
	if (file == INVALID_HANDLE_VALUE)
		return NULL;

	result = NULL;
	len = GetFinalPathNameByHandleW(file, NULL, 0, 0);
	if (len > 0) {
		wfinal = g_new0(wchar_t, len + 1);
		len = GetFinalPathNameByHandleW(file, wfinal, len + 1, 0);
		if (len > 0) {
			/* Strip the prefix, "\\?\C:\x" or "\\?\UNC\srv\x". */
			start = wfinal;
			if (wcsncmp(start, L"\\\\?\\UNC\\", 8) == 0) {
				start += 6;
				*start = L'\\';
			} else if (wcsncmp(start, L"\\\\?\\", 4) == 0) {
				start += 4;
			}
			/* Get the stored spelling of all path components. */
			wlong = NULL;
			len = GetLongPathNameW(start, NULL, 0);
			if (len > 0) {
				wlong = g_new0(wchar_t, len + 1);
				if (GetLongPathNameW(start, wlong, len + 1) > 0)
					start = wlong;
			}
			result = g_utf16_to_utf8((const gunichar2 *)start, -1,
					NULL, NULL, NULL);
			g_free(wlong);
		}
		g_free(wfinal);
	}
	CloseHandle(file);

	return result;
}

/**
 * Get the plugin directory which belongs to this libsigrok installation.
 *
 * Installations can be moved on Windows, so derive the directory from the
 * location of the DLL (or of the executable when statically linked).
 */
static char *get_installed_plugin_dir(void)
{
	HMODULE module;
	char *prefix, *dir;

	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
			GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)(void *)&loaded_modules, &module))
		return NULL;
	prefix = g_win32_get_package_installation_directory_of_module(module);
	if (!prefix)
		return NULL;
	dir = g_build_filename(prefix, "lib", "libsigrok", "drivers", "1",
			NULL);
	g_free(prefix);

	return dir;
}
#else
static char *resolve_path(const char *path)
{
	char *resolved, *dup;

	resolved = realpath(path, NULL);
	if (!resolved)
		return NULL;
	dup = g_strdup(resolved);
	free(resolved);

	return dup;
}
#endif

static char *canonicalize_path(const char *path)
{
	char *resolved;

	if (!path || !*path)
		return NULL;

	resolved = resolve_path(path);

	return resolved ? resolved : g_strdup(path);
}

static gboolean plugins_disabled_by_env(void)
{
	const char *env;

	env = g_getenv("SIGROK_NO_PLUGINS");
	if (!env || !*env)
		return FALSE;
	if (g_strcmp0(env, "0") == 0 ||
	    g_ascii_strcasecmp(env, "false") == 0 ||
	    g_ascii_strcasecmp(env, "no") == 0)
		return FALSE;

	return TRUE;
}

static gboolean is_valid_driver_name(const char *name)
{
	const char *p;

	if (!name || !*name)
		return FALSE;

	for (p = name; *p; p++) {
		if (!((*p >= 'a' && *p <= 'z') ||
		      (*p >= '0' && *p <= '9') ||
		      *p == '-' || *p == '_'))
			return FALSE;
	}

	return TRUE;
}

static gboolean is_shared_library_filename(const char *filename)
{
	if (!filename || filename[0] == '.')
		return FALSE;

#if defined(_WIN32)
	return g_str_has_suffix(filename, ".dll") ||
	       g_str_has_suffix(filename, ".DLL");
#elif defined(__APPLE__)
	return g_str_has_suffix(filename, ".dylib") ||
	       g_str_has_suffix(filename, ".so");
#else
	return g_str_has_suffix(filename, ".so");
#endif
}

static gboolean is_explicit_path_spec(const char *spec)
{
	if (!spec || !*spec)
		return FALSE;
	if (strchr(spec, '/') || strchr(spec, '\\') || strchr(spec, '#'))
		return TRUE;
	if (is_shared_library_filename(spec))
		return TRUE;

	return FALSE;
}

/*--- Lazy Manifest Proxy Thunks --------------------------------------------*/

static struct sr_plugin_driver_slot *slot_from_lazy_driver(
		const struct sr_dev_driver *driver)
{
	return (struct sr_plugin_driver_slot *)
		((char *)driver - G_STRUCT_OFFSET(struct sr_plugin_driver_slot, drv));
}

static int lazy_driver_init(struct sr_dev_driver *di,
		struct sr_context *sr_ctx)
{
	int ret;

	ret = sr_plugin_driver_ensure_loaded(di);
	if (ret != SR_OK)
		return ret;
	if (!di->init || di->init == lazy_driver_init)
		return SR_ERR_BUG;

	return di->init(di, sr_ctx);
}

static int lazy_driver_cleanup(const struct sr_dev_driver *di)
{
	/* Never dlopen() an unused lazy proxy during teardown. */
	(void)di;

	return SR_OK;
}

static GSList *lazy_driver_scan(struct sr_dev_driver *di, GSList *options)
{
	if (sr_plugin_driver_ensure_loaded(di) != SR_OK)
		return NULL;
	if (!di->scan || di->scan == lazy_driver_scan)
		return NULL;

	return di->scan(di, options);
}

static GSList *lazy_driver_dev_list(const struct sr_dev_driver *di)
{
	(void)di;

	return NULL;
}

static int lazy_driver_dev_clear(const struct sr_dev_driver *di)
{
	(void)di;

	return SR_OK;
}

static int lazy_driver_config_set(uint32_t key, GVariant *data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	(void)key;
	(void)data;
	(void)sdi;
	(void)cg;

	return SR_ERR_DEV_CLOSED;
}

static int lazy_driver_config_list(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	(void)key;
	(void)data;
	(void)sdi;
	(void)cg;

	return SR_ERR_NA;
}

static int lazy_driver_dev_open(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR_BUG;
}

static int lazy_driver_dev_close(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR_BUG;
}

static int lazy_driver_acq_start(const struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR_BUG;
}

static int lazy_driver_acq_stop(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR_BUG;
}

static int unloaded_driver_init(struct sr_dev_driver *di,
		struct sr_context *sr_ctx)
{
	(void)di;
	(void)sr_ctx;

	return SR_ERR;
}

static int unloaded_driver_cleanup(const struct sr_dev_driver *di)
{
	(void)di;

	return SR_OK;
}

static GSList *unloaded_driver_scan(struct sr_dev_driver *di, GSList *options)
{
	(void)di;
	(void)options;

	return NULL;
}

static GSList *unloaded_driver_dev_list(const struct sr_dev_driver *di)
{
	(void)di;

	return NULL;
}

static int unloaded_driver_dev_clear(const struct sr_dev_driver *di)
{
	(void)di;

	return SR_OK;
}

static int unloaded_driver_config_set(uint32_t key, GVariant *data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	(void)key;
	(void)data;
	(void)sdi;
	(void)cg;

	return SR_ERR;
}

static int unloaded_driver_config_list(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	(void)key;
	(void)data;
	(void)sdi;
	(void)cg;

	return SR_ERR;
}

static int unloaded_driver_dev_open(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR;
}

static int unloaded_driver_dev_close(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR;
}

static int unloaded_driver_acq_start(const struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR;
}

static int unloaded_driver_acq_stop(struct sr_dev_inst *sdi)
{
	(void)sdi;

	return SR_ERR;
}

static void slot_populate_lazy_callbacks(struct sr_plugin_driver_slot *slot)
{
	slot->drv.api_version = 1;
	slot->drv.init = lazy_driver_init;
	slot->drv.cleanup = lazy_driver_cleanup;
	slot->drv.scan = lazy_driver_scan;
	slot->drv.dev_list = lazy_driver_dev_list;
	slot->drv.dev_clear = lazy_driver_dev_clear;
	slot->drv.config_get = NULL;
	slot->drv.config_set = lazy_driver_config_set;
	slot->drv.config_channel_set = NULL;
	slot->drv.config_commit = NULL;
	slot->drv.config_list = lazy_driver_config_list;
	slot->drv.dev_open = lazy_driver_dev_open;
	slot->drv.dev_close = lazy_driver_dev_close;
	slot->drv.dev_acquisition_start = lazy_driver_acq_start;
	slot->drv.dev_acquisition_stop = lazy_driver_acq_stop;
}

/**
 * Replace a slot's long name. The previous string is kept until the slot is
 * freed, since callers may have cached the driver's "longname" pointer.
 */
static void slot_set_longname(struct sr_plugin_driver_slot *slot,
		const char *longname)
{
	if (g_strcmp0(slot->owned_longname, longname) != 0) {
		if (slot->owned_longname)
			slot->old_longnames = g_slist_prepend(
					slot->old_longnames,
					slot->owned_longname);
		slot->owned_longname = g_strdup(longname);
	}
	slot->drv.longname = slot->owned_longname;
}

static void slot_revert_to_lazy(struct sr_plugin_driver_slot *slot,
		int orig_prio)
{
	if (!slot)
		return;

	if (slot->manifest_longname)
		slot_set_longname(slot, slot->manifest_longname);
	slot_populate_lazy_callbacks(slot);
	slot->handle = NULL;
	slot->real_drv = NULL;
	slot->real_caps = NULL;
	slot->have_effective_caps = FALSE;
	slot->prio = orig_prio;
	slot->is_lazy = TRUE;
}

static void slot_retire_unloaded(struct sr_context *ctx,
		struct sr_plugin_driver_slot *slot)
{
	/*
	 * Retain the slot struct until sr_exit() so any previously returned
	 * sr_driver_list() snapshot or cached sr_dev_driver pointer remains
	 * valid memory while replacing all GModule callbacks with inert stubs.
	 */
	slot->drv.init = unloaded_driver_init;
	slot->drv.cleanup = unloaded_driver_cleanup;
	slot->drv.scan = unloaded_driver_scan;
	slot->drv.dev_list = unloaded_driver_dev_list;
	slot->drv.dev_clear = unloaded_driver_dev_clear;
	slot->drv.config_get = NULL;
	slot->drv.config_set = unloaded_driver_config_set;
	slot->drv.config_channel_set = NULL;
	slot->drv.config_commit = NULL;
	slot->drv.config_list = unloaded_driver_config_list;
	slot->drv.dev_open = unloaded_driver_dev_open;
	slot->drv.dev_close = unloaded_driver_dev_close;
	slot->drv.dev_acquisition_start = unloaded_driver_acq_start;
	slot->drv.dev_acquisition_stop = unloaded_driver_acq_stop;

	slot->handle = NULL;
	slot->real_drv = NULL;
	slot->real_caps = NULL;
	slot->have_effective_caps = FALSE;
	slot->is_lazy = FALSE;
	slot->active_in_registry = FALSE;
	slot->shadowed_drv = NULL;
	slot->shadowed_was_init = FALSE;

	ctx->retired_plugin_slots = g_list_prepend(ctx->retired_plugin_slots,
			slot);
}

/** @private */
SR_PRIV gboolean sr_plugin_driver_is_lazy(const struct sr_dev_driver *driver)
{
	return (driver && driver->init == lazy_driver_init);
}

/** @private */
SR_PRIV int sr_plugin_lazy_config_list(const struct sr_dev_driver *driver,
		uint32_t key, GVariant **data)
{
	struct sr_plugin_driver_slot *slot;

	if (!sr_plugin_driver_is_lazy(driver) || !data)
		return SR_ERR_ARG;

	slot = slot_from_lazy_driver(driver);
	if (key == SR_CONF_DEVICE_OPTIONS && slot->manifest_classes &&
	    slot->manifest_classes->len > 0) {
		*data = g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32,
				slot->manifest_classes->data,
				slot->manifest_classes->len,
				sizeof(uint32_t));
		return SR_OK;
	}
	if (key == SR_CONF_SCAN_OPTIONS && slot->manifest_scan_opts) {
		*data = g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32,
				slot->manifest_scan_opts->data,
				slot->manifest_scan_opts->len,
				sizeof(uint32_t));
		return SR_OK;
	}

	return SR_ERR_NA;
}

/** @private */
SR_PRIV int sr_plugin_driver_ensure_loaded(const struct sr_dev_driver *driver)
{
	struct sr_plugin_driver_slot *slot;
	int ret;

	if (!driver)
		return SR_ERR_ARG;
	if (!sr_plugin_driver_is_lazy(driver))
		return SR_OK;

	slot = slot_from_lazy_driver(driver);
	sr_dbg("Lazy-loading plugin '%s' from %s.",
	       slot->owned_name, slot->library_path);

	ret = plugin_load_file_internal(slot->ctx, slot->library_path,
			slot->load_flags, slot->prio, NULL);
	if (ret != SR_OK)
		return ret;

	if (slot->is_lazy) {
		sr_err("Library %s did not provide expected driver '%s'.",
		       slot->library_path, slot->owned_name);
		return SR_ERR;
	}

	return SR_OK;
}

/*--- Slot & Registry Management --------------------------------------------*/

static struct sr_plugin_driver_slot *find_slot_by_drv(struct sr_context *ctx,
		const struct sr_dev_driver *drv)
{
	GList *l;
	struct sr_plugin_driver_slot *slot;

	for (l = ctx->plugin_slots; l; l = l->next) {
		slot = l->data;
		if (&slot->drv == drv)
			return slot;
	}

	return NULL;
}

static int find_registry_index_by_name(struct sr_context *ctx,
		const char *name)
{
	guint i;
	struct sr_dev_driver *drv;

	if (!ctx || !ctx->drivers || !name)
		return -1;

	for (i = 0; i < ctx->drivers->len; i++) {
		drv = g_ptr_array_index(ctx->drivers, i);
		if (drv && drv->name && strcmp(drv->name, name) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * Check whether a driver's runtime state was set up by another sr_context.
 *
 * Built-in drivers are static objects shared by all contexts in the process.
 * Plugin slots are per-context, so they are never foreign.
 */
static gboolean driver_context_is_foreign(struct sr_context *ctx,
		const struct sr_dev_driver *drv)
{
	const struct drv_context *drvc;

	if (!drv->context || find_slot_by_drv(ctx, drv))
		return FALSE;

	/* All built-in drivers use struct drv_context, see std_init(). */
	drvc = drv->context;

	return drvc->sr_ctx != ctx;
}

static gboolean driver_is_busy(struct sr_context *ctx,
		const struct sr_dev_driver *drv)
{
	if (!drv || sr_plugin_driver_is_lazy(drv))
		return FALSE;
	if (!drv->context || !drv->dev_list)
		return FALSE;
	if (driver_context_is_foreign(ctx, drv))
		return FALSE;

	/*
	 * Any allocated sr_dev_inst in dev_list() may be held by the caller
	 * (active or inactive after sr_driver_scan()) until sr_dev_clear().
	 */
	return (drv->dev_list(drv) != NULL);
}

static gboolean is_library_claimed_by_slot(struct sr_context *ctx,
		const char *canon_lib_path)
{
	GList *l;
	struct sr_plugin_driver_slot *slot;

	if (!ctx || !canon_lib_path)
		return FALSE;

	for (l = ctx->plugin_slots; l; l = l->next) {
		slot = l->data;
		if (slot && g_strcmp0(slot->library_path, canon_lib_path) == 0)
			return TRUE;
	}

	return FALSE;
}

static struct sr_plugin_driver_slot *find_lazy_slot_for_library(
		struct sr_context *ctx, const char *drv_name,
		const char *canon_lib_path)
{
	GList *l;
	struct sr_plugin_driver_slot *slot;

	if (!ctx || !drv_name || !canon_lib_path)
		return NULL;

	for (l = ctx->plugin_slots; l; l = l->next) {
		slot = l->data;
		if (slot && slot->is_lazy &&
		    g_strcmp0(slot->drv.name, drv_name) == 0 &&
		    g_strcmp0(slot->library_path, canon_lib_path) == 0)
			return slot;
	}

	return NULL;
}

static void slot_free(struct sr_plugin_driver_slot *slot)
{
	guint i;
	struct sr_hw_match *match;

	if (!slot)
		return;

	g_free(slot->owned_name);
	g_free(slot->owned_longname);
	g_free(slot->manifest_longname);
	g_slist_free_full(slot->old_longnames, g_free);
	g_free(slot->manifest_path);
	g_free(slot->library_path);
	g_free(slot->version);
	g_free(slot->author);
	g_free(slot->license);

	if (slot->manifest_classes)
		g_array_free(slot->manifest_classes, TRUE);
	if (slot->manifest_scan_opts)
		g_array_free(slot->manifest_scan_opts, TRUE);
	if (slot->manifest_hw_matches) {
		for (i = 0; i < slot->manifest_hw_matches->len; i++) {
			match = &g_array_index(slot->manifest_hw_matches,
					struct sr_hw_match, i);
			g_free((char *)match->pattern);
			g_free((char *)match->model_hint);
		}
		g_array_free(slot->manifest_hw_matches, TRUE);
	}

	g_free(slot);
}

static void synthesized_caps_free(struct sr_synthesized_caps *sc)
{
	guint i;

	if (!sc)
		return;

	if (sc->device_classes)
		g_array_free(sc->device_classes, TRUE);
	if (sc->scan_options)
		g_array_free(sc->scan_options, TRUE);
	if (sc->device_options)
		g_array_free(sc->device_options, TRUE);
	if (sc->trigger_matches)
		g_array_free(sc->trigger_matches, TRUE);
	if (sc->cg_caps)
		g_array_free(sc->cg_caps, TRUE);
	if (sc->owned_strs)
		g_ptr_array_free(sc->owned_strs, TRUE);
	if (sc->owned_u32s) {
		for (i = 0; i < sc->owned_u32s->len; i++)
			g_array_free(g_ptr_array_index(sc->owned_u32s, i), TRUE);
		g_ptr_array_free(sc->owned_u32s, TRUE);
	}

	g_free(sc);
}

static struct sr_synthesized_caps *find_synthesized_caps(
		struct sr_context *ctx, const struct sr_dev_driver *driver)
{
	GList *l;
	struct sr_synthesized_caps *sc;

	if (!ctx || !driver)
		return NULL;

	for (l = ctx->synthesized_caps; l; l = l->next) {
		sc = l->data;
		if (sc && sc->driver == driver)
			return sc;
	}

	return NULL;
}

static void remove_synthesized_caps_for_driver(struct sr_context *ctx,
		const struct sr_dev_driver *driver)
{
	GList *l, *next;
	struct sr_synthesized_caps *sc;

	if (!ctx || !driver)
		return;

	for (l = ctx->synthesized_caps; l; l = next) {
		next = l->next;
		sc = l->data;
		if (sc && sc->driver == driver) {
			ctx->synthesized_caps = g_list_delete_link(
					ctx->synthesized_caps, l);
			synthesized_caps_free(sc);
		}
	}
}

static void slot_bind_real_driver(struct sr_plugin_driver_slot *slot,
		struct sr_plugin_handle *handle,
		const struct sr_dev_driver *real_drv,
		const struct sr_driver_capabilities *real_caps)
{
	slot_set_longname(slot, real_drv->longname);
	slot->drv.api_version = real_drv->api_version;
	slot->drv.init = real_drv->init;
	slot->drv.cleanup = real_drv->cleanup;
	slot->drv.scan = real_drv->scan;
	slot->drv.dev_list = real_drv->dev_list;
	slot->drv.dev_clear = real_drv->dev_clear;
	slot->drv.config_get = real_drv->config_get;
	slot->drv.config_set = real_drv->config_set;
	slot->drv.config_channel_set = real_drv->config_channel_set;
	slot->drv.config_commit = real_drv->config_commit;
	slot->drv.config_list = real_drv->config_list;
	slot->drv.dev_open = real_drv->dev_open;
	slot->drv.dev_close = real_drv->dev_close;
	slot->drv.dev_acquisition_start = real_drv->dev_acquisition_start;
	slot->drv.dev_acquisition_stop = real_drv->dev_acquisition_stop;

	slot->handle = handle;
	slot->real_drv = real_drv;
	slot->real_caps = real_caps;
	slot->have_effective_caps = FALSE;
	slot->is_lazy = FALSE;

	if (!g_list_find(handle->slots, slot))
		handle->slots = g_list_append(handle->slots, slot);
}

/**
 * Put a slot in front of the driver currently registered at index @a idx.
 *
 * The slot must already be a member of ctx->plugin_slots. An initialized
 * driver is cleaned up first, and the slot gets initialized in its place.
 * Upon errors the previous driver is restored.
 */
static int slot_override_registered(struct sr_context *ctx,
		struct sr_plugin_driver_slot *slot, guint idx,
		const char *origin_label)
{
	struct sr_dev_driver *existing_drv, *prev_shadowed_drv;
	struct sr_plugin_driver_slot *existing_slot;
	gboolean existing_was_init, prev_shadowed_was_init;
	int prev_shadowed_prio, ret;

	existing_drv = g_ptr_array_index(ctx->drivers, idx);
	existing_slot = find_slot_by_drv(ctx, existing_drv);

	if (driver_is_busy(ctx, existing_drv)) {
		sr_err("Cannot override driver '%s': device instance(s) currently exist.",
		       slot->drv.name);
		return SR_ERR;
	}

	/* Clean up inactive state on the driver being shadowed. */
	remove_synthesized_caps_for_driver(ctx, existing_drv);
	existing_was_init = (!sr_plugin_driver_is_lazy(existing_drv) &&
			     existing_drv->context != NULL &&
			     !driver_context_is_foreign(ctx, existing_drv));
	if (existing_was_init) {
		if (existing_drv->cleanup)
			existing_drv->cleanup(existing_drv);
		existing_drv->context = NULL;
	}

	prev_shadowed_drv = slot->shadowed_drv;
	prev_shadowed_prio = slot->shadowed_prio;
	prev_shadowed_was_init = slot->shadowed_was_init;

	slot->shadowed_drv = existing_drv;
	slot->shadowed_prio = existing_slot ?
		existing_slot->prio : SR_DRV_PRIO_BUILTIN;
	slot->shadowed_was_init = existing_was_init;
	slot->active_in_registry = TRUE;
	if (existing_slot)
		existing_slot->active_in_registry = FALSE;
	g_ptr_array_index(ctx->drivers, idx) = &slot->drv;
	sr_drivers_rebuild_list(ctx);

	/*
	 * Carry over the initialized state. For lazy proxies this loads the
	 * library, which requires the slot to be registered at this point.
	 */
	if (existing_was_init && !slot->drv.context) {
		ret = sr_driver_init(ctx, &slot->drv);
		if (ret != SR_OK) {
			slot->drv.context = NULL;
			slot->shadowed_drv = prev_shadowed_drv;
			slot->shadowed_prio = prev_shadowed_prio;
			slot->shadowed_was_init = prev_shadowed_was_init;
			slot->active_in_registry = FALSE;
			if (existing_slot)
				existing_slot->active_in_registry = TRUE;
			g_ptr_array_index(ctx->drivers, idx) = existing_drv;
			sr_drivers_rebuild_list(ctx);
			(void)sr_driver_init(ctx, existing_drv);
			return ret;
		}
	}

	sr_info("Driver '%s' overridden by plugin %s.",
		slot->drv.name, origin_label);

	return SR_OK;
}

/** Bypass @a slot in the shadow chain, except for the link from @a skip. */
static void slot_unlink_shadow(struct sr_context *ctx,
		const struct sr_plugin_driver_slot *slot,
		const struct sr_plugin_driver_slot *skip,
		struct sr_dev_driver *shadowed_drv, int shadowed_prio,
		gboolean shadowed_was_init)
{
	GList *l;
	struct sr_plugin_driver_slot *other;

	for (l = ctx->plugin_slots; l; l = l->next) {
		other = l->data;
		if (other == skip || other->shadowed_drv != &slot->drv)
			continue;
		other->shadowed_drv = shadowed_drv;
		other->shadowed_prio = shadowed_prio;
		other->shadowed_was_init = other->shadowed_was_init ||
			shadowed_was_init;
	}
}

static int register_slot_in_context(struct sr_context *ctx,
		struct sr_plugin_driver_slot *slot, uint32_t flags,
		const char *origin_label, gboolean *registered_out)
{
	int idx, existing_prio, ret;
	struct sr_plugin_driver_slot *existing_slot;

	if (registered_out)
		*registered_out = FALSE;

	idx = find_registry_index_by_name(ctx, slot->drv.name);
	if (idx < 0) {
		slot->active_in_registry = TRUE;
		ctx->plugin_slots = g_list_append(ctx->plugin_slots, slot);
		g_ptr_array_add(ctx->drivers, &slot->drv);
		sr_drivers_rebuild_list(ctx);
		if (registered_out)
			*registered_out = TRUE;
		return SR_OK;
	}

	existing_slot = find_slot_by_drv(ctx,
			g_ptr_array_index(ctx->drivers, (guint)idx));
	existing_prio = existing_slot ?
		existing_slot->prio : SR_DRV_PRIO_BUILTIN;

	if (flags & SR_PLUGIN_LOAD_NO_OVERRIDE) {
		sr_err("Driver '%s' already exists and SR_PLUGIN_LOAD_NO_OVERRIDE was set.",
		       slot->drv.name);
		return SR_ERR;
	}

	if (slot->prio < SR_DRV_PRIO_EXPLICIT && slot->prio <= existing_prio) {
		sr_dbg("Skipping lower/equal-precedence plugin driver '%s' from %s.",
		       slot->drv.name, origin_label);
		return SR_OK;
	}

	ctx->plugin_slots = g_list_append(ctx->plugin_slots, slot);
	ret = slot_override_registered(ctx, slot, (guint)idx, origin_label);
	if (ret != SR_OK) {
		ctx->plugin_slots = g_list_remove(ctx->plugin_slots, slot);
		/* A lazy proxy may have been bound to its library meanwhile. */
		if (slot->handle)
			slot->handle->slots = g_list_remove(
					slot->handle->slots, slot);
		return ret;
	}
	if (registered_out)
		*registered_out = TRUE;

	return SR_OK;
}

static struct sr_plugin_handle *find_loaded_handle_by_path(
		struct sr_context *ctx, const char *canon_path)
{
	GList *l;
	struct sr_plugin_handle *h;

	for (l = ctx->plugin_handles; l; l = l->next) {
		h = l->data;
		if (g_strcmp0(h->filepath, canon_path) == 0)
			return h;
	}

	return NULL;
}

struct upgraded_lazy_record {
	struct sr_plugin_driver_slot *slot;
	int orig_prio;
};

static int acquire_loaded_module(const char *canon_path,
		const char *display_path, uint32_t flags,
		struct sr_loaded_module **mod_out)
{
	struct sr_loaded_module *mod;
	GModuleFlags mod_flags;
	GModule *module;
	gpointer sym;
	sr_plugin_query_fn query_fn;
	const struct sr_host_api *host_api;
	const struct sr_plugin_descriptor *desc;
	const struct sr_dev_driver *real_drv;
	size_t i;
	int ret;

	*mod_out = NULL;

	G_LOCK(loaded_modules_lock);

	if (!loaded_modules)
		loaded_modules = g_hash_table_new(g_str_hash, g_str_equal);

	mod = g_hash_table_lookup(loaded_modules, canon_path);
	if (mod) {
		mod->refcount++;
		*mod_out = mod;
		G_UNLOCK(loaded_modules_lock);
		return SR_OK;
	}

	mod_flags = G_MODULE_BIND_LOCAL;
	if (flags & SR_PLUGIN_LOAD_LAZY)
		mod_flags |= G_MODULE_BIND_LAZY;

	module = g_module_open(canon_path, mod_flags);
	if (!module) {
		sr_err("Failed to open plugin '%s': %s.",
		       display_path, g_module_error());
		if (g_hash_table_size(loaded_modules) == 0) {
			g_hash_table_destroy(loaded_modules);
			loaded_modules = NULL;
		}
		G_UNLOCK(loaded_modules_lock);
		return SR_ERR;
	}

	sym = NULL;
	if (!g_module_symbol(module, SR_PLUGIN_ENTRY_SYMBOL, &sym) || !sym) {
		sr_err("Plugin '%s' is missing entry symbol '%s'.",
		       display_path, SR_PLUGIN_ENTRY_SYMBOL);
		g_module_close(module);
		if (g_hash_table_size(loaded_modules) == 0) {
			g_hash_table_destroy(loaded_modules);
			loaded_modules = NULL;
		}
		G_UNLOCK(loaded_modules_lock);
		return SR_ERR;
	}

	/* ISO C forbids direct object-to-function pointer cast; copy bytes. */
	query_fn = NULL;
	memcpy(&query_fn, &sym, sizeof(query_fn));

	host_api = sr_plugin_host_api_get();
	desc = query_fn(SR_PLUGIN_ABI_MAJOR, SR_PLUGIN_ABI_MINOR, host_api);
	if (!desc) {
		sr_err("Plugin '%s' rejected host ABI %u.%u.",
		       display_path, SR_PLUGIN_ABI_MAJOR, SR_PLUGIN_ABI_MINOR);
		g_module_close(module);
		if (g_hash_table_size(loaded_modules) == 0) {
			g_hash_table_destroy(loaded_modules);
			loaded_modules = NULL;
		}
		G_UNLOCK(loaded_modules_lock);
		return SR_ERR;
	}

	if (desc->struct_size < SR_PLUGIN_DESCRIPTOR_V1_0_SIZE ||
	    desc->abi_major != SR_PLUGIN_ABI_MAJOR ||
	    desc->abi_minor > SR_PLUGIN_ABI_MINOR ||
	    !desc->drivers || desc->num_drivers == 0) {
		sr_err("Plugin '%s' returned invalid descriptor (ABI %u.%u, size %u, drivers %zu).",
		       display_path, desc->abi_major, desc->abi_minor,
		       desc->struct_size, desc->num_drivers);
		g_module_close(module);
		if (g_hash_table_size(loaded_modules) == 0) {
			g_hash_table_destroy(loaded_modules);
			loaded_modules = NULL;
		}
		G_UNLOCK(loaded_modules_lock);
		return SR_ERR;
	}

	for (i = 0; i < desc->num_drivers; i++) {
		real_drv = desc->drivers[i];
		if (!real_drv || !is_valid_driver_name(real_drv->name) ||
		    sr_driver_sanity_check(real_drv) != SR_OK) {
			sr_err("Plugin '%s' driver[%zu] failed sanity check.",
			       display_path, i);
			g_module_close(module);
			if (g_hash_table_size(loaded_modules) == 0) {
				g_hash_table_destroy(loaded_modules);
				loaded_modules = NULL;
			}
			G_UNLOCK(loaded_modules_lock);
			return SR_ERR;
		}
		if (desc->capabilities && desc->capabilities[i] &&
		    desc->capabilities[i]->struct_size < sizeof(uint32_t)) {
			sr_err("Plugin '%s' driver[%zu] has invalid capabilities struct_size (%u).",
			       display_path, i,
			       desc->capabilities[i]->struct_size);
			g_module_close(module);
			if (g_hash_table_size(loaded_modules) == 0) {
				g_hash_table_destroy(loaded_modules);
				loaded_modules = NULL;
			}
			G_UNLOCK(loaded_modules_lock);
			return SR_ERR;
		}
	}

	if (desc->module_onload) {
		ret = desc->module_onload(host_api);
		if (ret != SR_OK) {
			sr_err("Plugin '%s' module_onload() failed: %d.",
			       display_path, ret);
			g_module_close(module);
			if (g_hash_table_size(loaded_modules) == 0) {
				g_hash_table_destroy(loaded_modules);
				loaded_modules = NULL;
			}
			G_UNLOCK(loaded_modules_lock);
			return ret;
		}
	}

	mod = g_malloc0(sizeof(*mod));
	mod->filepath = g_strdup(canon_path);
	mod->module = module;
	mod->desc = desc;
	mod->refcount = 1;
	mod->onload_called = (desc->module_onload != NULL);

	g_hash_table_insert(loaded_modules, mod->filepath, mod);
	*mod_out = mod;

	G_UNLOCK(loaded_modules_lock);

	return SR_OK;
}

static void release_loaded_module(struct sr_loaded_module *mod)
{
	if (!mod)
		return;

	G_LOCK(loaded_modules_lock);

	if (mod->refcount > 0)
		mod->refcount--;

	if (mod->refcount == 0) {
		if (loaded_modules) {
			g_hash_table_remove(loaded_modules, mod->filepath);
			if (g_hash_table_size(loaded_modules) == 0) {
				g_hash_table_destroy(loaded_modules);
				loaded_modules = NULL;
			}
		}
		if (mod->onload_called && mod->desc &&
		    mod->desc->module_onunload)
			mod->desc->module_onunload();
		if (mod->module)
			g_module_close(mod->module);
		g_free(mod->filepath);
		g_free(mod);
	}

	G_UNLOCK(loaded_modules_lock);
}

/**
 * Create and register a slot for one driver of a loaded library.
 *
 * It's not an error when the driver gets skipped because of its priority, in
 * that case @a registered_out is set to FALSE.
 */
static int handle_register_driver(struct sr_context *ctx,
		struct sr_plugin_handle *handle, size_t drv_idx,
		uint32_t flags, int prio, gboolean *registered_out)
{
	const struct sr_dev_driver *real_drv;
	struct sr_plugin_driver_slot *slot;
	int ret;

	real_drv = handle->desc->drivers[drv_idx];

	slot = g_malloc0(sizeof(*slot));
	slot->ctx = ctx;
	slot->owned_name = g_strdup(real_drv->name);
	slot->drv.name = slot->owned_name;
	slot->library_path = g_strdup(handle->filepath);
	slot->load_flags = flags;
	slot->prio = prio;
	slot_bind_real_driver(slot, handle, real_drv,
			handle->desc->capabilities ?
			handle->desc->capabilities[drv_idx] : NULL);

	ret = register_slot_in_context(ctx, slot, flags, handle->filepath,
			registered_out);
	if (ret != SR_OK || !*registered_out) {
		handle->slots = g_list_remove(handle->slots, slot);
		slot_free(slot);
	}

	return ret;
}

static gboolean handle_has_driver(const struct sr_plugin_handle *handle,
		const char *name)
{
	GList *l;
	struct sr_plugin_driver_slot *slot;

	for (l = handle->slots; l; l = l->next) {
		slot = l->data;
		if (strcmp(slot->drv.name, name) == 0)
			return TRUE;
	}

	return FALSE;
}

/**
 * Check that an explicit load of a library won't have to override drivers
 * which are in use, so that either all or none of its drivers get activated.
 */
static int check_overrides_possible(struct sr_context *ctx,
		const struct sr_plugin_descriptor *desc,
		const struct sr_plugin_handle *handle)
{
	size_t i;
	int idx;
	struct sr_dev_driver *drv;
	struct sr_plugin_driver_slot *slot;

	for (i = 0; i < desc->num_drivers; i++) {
		idx = find_registry_index_by_name(ctx, desc->drivers[i]->name);
		if (idx < 0)
			continue;
		drv = g_ptr_array_index(ctx->drivers, (guint)idx);
		slot = find_slot_by_drv(ctx, drv);
		if (slot && slot->handle && slot->handle == handle)
			continue;
		if (driver_is_busy(ctx, drv)) {
			sr_err("Cannot override driver '%s': device instance(s) currently exist.",
			       drv->name);
			return SR_ERR;
		}
	}

	return SR_OK;
}

/**
 * Activate those drivers of an explicitly loaded library which are shadowed
 * by drivers from elsewhere.
 */
static int handle_promote_shadowed(struct sr_context *ctx,
		struct sr_plugin_handle *handle)
{
	GList *l;
	struct sr_plugin_driver_slot *slot, *active;
	struct sr_dev_driver *below_drv;
	gboolean below_was_init;
	int idx, below_prio, ret;

	for (l = handle->slots; l; l = l->next) {
		slot = l->data;
		if (slot->active_in_registry)
			continue;
		idx = find_registry_index_by_name(ctx, slot->drv.name);
		if (idx < 0)
			continue;
		active = find_slot_by_drv(ctx,
				g_ptr_array_index(ctx->drivers, (guint)idx));
		if (active && active->handle == handle)
			continue;

		below_drv = slot->shadowed_drv;
		below_prio = slot->shadowed_prio;
		below_was_init = slot->shadowed_was_init;
		ret = slot_override_registered(ctx, slot, (guint)idx,
				handle->filepath);
		if (ret != SR_OK)
			return ret;
		/* Close the gap at the slot's former place in the chain. */
		slot_unlink_shadow(ctx, slot, slot, below_drv, below_prio,
				below_was_init);
	}

	return SR_OK;
}

static int plugin_load_file_internal(struct sr_context *ctx,
		const char *filepath, uint32_t flags, int prio,
		struct sr_plugin_handle **handle_out)
{
	char *canon_path;
	struct sr_plugin_handle *existing_handle, *handle;
	struct sr_loaded_module *loaded_mod;
	const struct sr_plugin_descriptor *desc;
	const struct sr_dev_driver *real_drv;
	const struct sr_driver_capabilities *real_caps;
	struct sr_plugin_driver_slot *slot, *existing_slot;
	struct sr_dev_driver *reg_drv;
	GArray *upgraded_lazy;
	struct upgraded_lazy_record rec;
	GList *l;
	size_t i;
	guint u;
	int idx, ret;
	gboolean registered, any_registered, upgraded;

	if (!ctx || !filepath || !*filepath)
		return SR_ERR_ARG;

	if (!g_module_supported()) {
		sr_err("Dynamic module loading is not supported on this platform.");
		return SR_ERR_NA;
	}

	canon_path = canonicalize_path(filepath);
	/* Don't let the dynamic linker search for bare names elsewhere. */
	if (!g_file_test(canon_path, G_FILE_TEST_IS_REGULAR)) {
		sr_err("Plugin file '%s' not found.", filepath);
		g_free(canon_path);
		return SR_ERR;
	}
	existing_handle = find_loaded_handle_by_path(ctx, canon_path);
	if (existing_handle) {
		desc = existing_handle->desc;
		/* Bind any still-lazy manifest slots referencing this library. */
		if (desc) {
			for (i = 0; i < desc->num_drivers; i++) {
				real_drv = desc->drivers[i];
				real_caps = desc->capabilities ?
					desc->capabilities[i] : NULL;
				while ((existing_slot = find_lazy_slot_for_library(
						ctx, real_drv->name, canon_path)))
					slot_bind_real_driver(existing_slot,
							existing_handle,
							real_drv, real_caps);
			}
		}
		if (flags & SR_PLUGIN_LOAD_NO_OVERRIDE) {
			/*
			 * Reloading the same file with NO_OVERRIDE is idempotent
			 * unless one of its drivers is currently owned by a
			 * different driver in ctx->drivers.
			 */
			for (i = 0; desc && i < desc->num_drivers; i++) {
				real_drv = desc->drivers[i];
				idx = find_registry_index_by_name(ctx,
						real_drv->name);
				if (idx >= 0) {
					reg_drv = g_ptr_array_index(
						ctx->drivers, (guint)idx);
					existing_slot = find_slot_by_drv(ctx,
							reg_drv);
					if (!existing_slot ||
					    existing_slot->handle != existing_handle) {
						g_free(canon_path);
						sr_err("Driver '%s' already exists and SR_PLUGIN_LOAD_NO_OVERRIDE was set.",
						       real_drv->name);
						return SR_ERR;
					}
				}
			}
		} else {
			if (prio >= SR_DRV_PRIO_EXPLICIT) {
				ret = check_overrides_possible(ctx, desc,
						existing_handle);
				if (ret != SR_OK) {
					g_free(canon_path);
					return ret;
				}
			}
			for (l = existing_handle->slots; l; l = l->next) {
				slot = l->data;
				if (prio > slot->prio)
					slot->prio = prio;
			}
		}

		ret = SR_OK;
		/* Add drivers which were skipped when the library got loaded. */
		for (i = 0; ret == SR_OK && i < desc->num_drivers; i++) {
			if (handle_has_driver(existing_handle,
					desc->drivers[i]->name))
				continue;
			ret = handle_register_driver(ctx, existing_handle, i,
					flags, prio, &registered);
			/* Don't fail implicit loads of other drivers. */
			if (prio < SR_DRV_PRIO_EXPLICIT)
				ret = SR_OK;
		}
		if (ret == SR_OK && prio >= SR_DRV_PRIO_EXPLICIT &&
		    !(flags & SR_PLUGIN_LOAD_NO_OVERRIDE))
			ret = handle_promote_shadowed(ctx, existing_handle);

		g_free(canon_path);
		if (ret != SR_OK)
			return ret;
		if (handle_out)
			*handle_out = existing_handle;
		return SR_OK;
	}

	loaded_mod = NULL;
	ret = acquire_loaded_module(canon_path, filepath, flags, &loaded_mod);
	if (ret != SR_OK || !loaded_mod) {
		g_free(canon_path);
		return (ret != SR_OK) ? ret : SR_ERR;
	}
	desc = loaded_mod->desc;

	if (prio >= SR_DRV_PRIO_EXPLICIT &&
	    !(flags & SR_PLUGIN_LOAD_NO_OVERRIDE)) {
		ret = check_overrides_possible(ctx, desc, NULL);
		if (ret != SR_OK) {
			release_loaded_module(loaded_mod);
			g_free(canon_path);
			return ret;
		}
	}

	handle = g_malloc0(sizeof(*handle));
	handle->ctx = ctx;
	handle->loaded_mod = loaded_mod;
	handle->filepath = canon_path;
	handle->desc = desc;

	upgraded_lazy = g_array_new(FALSE, FALSE,
			sizeof(struct upgraded_lazy_record));
	any_registered = FALSE;
	for (i = 0; i < desc->num_drivers; i++) {
		real_drv = desc->drivers[i];
		real_caps = desc->capabilities ? desc->capabilities[i] : NULL;

		/*
		 * If a lazy manifest proxy is already registered in this
		 * context (active or shadowed) for this driver and library
		 * path, upgrade that slot in-place so all previously returned
		 * sr_dev_driver pointers stay valid.
		 */
		upgraded = FALSE;
		while ((existing_slot = find_lazy_slot_for_library(ctx,
				real_drv->name, canon_path))) {
			rec.slot = existing_slot;
			rec.orig_prio = existing_slot->prio;
			g_array_append_val(upgraded_lazy, rec);

			slot_bind_real_driver(existing_slot, handle,
					real_drv, real_caps);
			if (!(flags & SR_PLUGIN_LOAD_NO_OVERRIDE) &&
			    prio > existing_slot->prio)
				existing_slot->prio = prio;
			upgraded = TRUE;
		}
		if (upgraded) {
			any_registered = TRUE;
			continue;
		}

		ret = handle_register_driver(ctx, handle, i, flags, prio,
				&registered);
		if (ret != SR_OK) {
			/*
			 * Revert any pre-existing lazy manifest slots back to
			 * their lazy proxy state rather than deleting them.
			 */
			for (u = 0; u < upgraded_lazy->len; u++) {
				rec = g_array_index(upgraded_lazy,
						struct upgraded_lazy_record, u);
				handle->slots = g_list_remove(handle->slots,
						rec.slot);
				slot_revert_to_lazy(rec.slot, rec.orig_prio);
			}
			g_array_free(upgraded_lazy, TRUE);

			if (handle->slots) {
				ctx->plugin_handles = g_list_append(
						ctx->plugin_handles, handle);
				(void)sr_plugin_unload(ctx, handle);
				return ret;
			}
			release_loaded_module(handle->loaded_mod);
			g_free(handle->filepath);
			g_free(handle);
			return ret;
		}
		if (registered)
			any_registered = TRUE;
	}
	g_array_free(upgraded_lazy, TRUE);

	if (!any_registered && !handle->slots) {
		release_loaded_module(handle->loaded_mod);
		g_free(handle->filepath);
		g_free(handle);
		if (handle_out)
			*handle_out = NULL;
		return SR_OK;
	}

	ctx->plugin_handles = g_list_append(ctx->plugin_handles, handle);

	if (prio >= SR_DRV_PRIO_EXPLICIT &&
	    !(flags & SR_PLUGIN_LOAD_NO_OVERRIDE)) {
		/* The library remains loaded should a driver's init() fail. */
		ret = handle_promote_shadowed(ctx, handle);
		if (ret != SR_OK)
			return ret;
	}

	if (handle_out)
		*handle_out = handle;

	return SR_OK;
}

/*--- Manifest Parsing & Hybrid Directory Discovery -------------------------*/

static uint32_t parse_device_class_token(const char *tok)
{
	static const struct {
		const char *slug;
		uint32_t key;
	} map[] = {
		{ "logic-analyzer",    SR_CONF_LOGIC_ANALYZER },
		{ "oscilloscope",      SR_CONF_OSCILLOSCOPE },
		{ "multimeter",        SR_CONF_MULTIMETER },
		{ "demo",              SR_CONF_DEMO_DEV },
		{ "sound-level-meter", SR_CONF_SOUNDLEVELMETER },
		{ "thermometer",       SR_CONF_THERMOMETER },
		{ "hygrometer",        SR_CONF_HYGROMETER },
		{ "energy-meter",      SR_CONF_ENERGYMETER },
		{ "demodulator",       SR_CONF_DEMODULATOR },
		{ "power-supply",      SR_CONF_POWER_SUPPLY },
		{ "lcr-meter",         SR_CONF_LCRMETER },
		{ "electronic-load",   SR_CONF_ELECTRONIC_LOAD },
		{ "scale",             SR_CONF_SCALE },
		{ "signal-generator",  SR_CONF_SIGNAL_GENERATOR },
		{ "power-meter",       SR_CONF_POWERMETER },
		{ "multiplexer",       SR_CONF_MULTIPLEXER },
		{ "delay-generator",   SR_CONF_DELAY_GENERATOR },
		{ "frequency-counter", SR_CONF_FREQUENCY_COUNTER },
	};
	size_t i;

	if (!tok || !*tok)
		return 0;

	for (i = 0; i < G_N_ELEMENTS(map); i++) {
		if (g_ascii_strcasecmp(tok, map[i].slug) == 0)
			return map[i].key;
	}

	return 0;
}

/**
 * Get an optional string list from a manifest's [Driver] group.
 *
 * @return The list (free with g_strfreev()), or NULL if the key is absent or
 *         its value is malformed. The latter gets logged.
 */
static char **manifest_get_list(GKeyFile *kf, const char *key,
		const char *manifest_path)
{
	GError *err;
	char **tokens;

	if (!g_key_file_has_key(kf, "Driver", key, NULL))
		return NULL;

	err = NULL;
	tokens = g_key_file_get_string_list(kf, "Driver", key, NULL, &err);
	if (err) {
		sr_warn("Ignoring malformed %s in '%s' (literal backslashes must be doubled): %s.",
			key, manifest_path, err->message);
		g_error_free(err);
		g_strfreev(tokens);
		return NULL;
	}

	return tokens;
}

static uint32_t parse_transport_tokens(char **tokens)
{
	uint32_t flags;
	char **p, *tok;

	flags = 0;
	if (!tokens)
		return 0;

	for (p = tokens; *p; p++) {
		tok = g_strstrip(*p);
		if (g_ascii_strcasecmp(tok, "serial") == 0)
			flags |= SR_TRANSPORT_SERIAL;
		else if (g_ascii_strcasecmp(tok, "usb") == 0)
			flags |= SR_TRANSPORT_USB;
		else if (g_ascii_strcasecmp(tok, "hid") == 0)
			flags |= SR_TRANSPORT_HID;
		else if (g_ascii_strcasecmp(tok, "scpi") == 0)
			flags |= SR_TRANSPORT_SCPI;
		else if (g_ascii_strcasecmp(tok, "tcp") == 0)
			flags |= SR_TRANSPORT_TCP;
		else if (g_ascii_strcasecmp(tok, "modbus") == 0)
			flags |= SR_TRANSPORT_MODBUS;
		else if (g_ascii_strcasecmp(tok, "bt") == 0 ||
			 g_ascii_strcasecmp(tok, "bluetooth") == 0)
			flags |= SR_TRANSPORT_BT;
	}

	return flags;
}

static uint32_t parse_feature_tokens(char **tokens)
{
	uint32_t flags;
	char **p, *tok;

	flags = 0;
	if (!tokens)
		return 0;

	for (p = tokens; *p; p++) {
		tok = g_strstrip(*p);
		if (g_ascii_strcasecmp(tok, "continuous") == 0)
			flags |= SR_DRV_FEAT_CONTINUOUS;
		else if (g_ascii_strcasecmp(tok, "frame-limit") == 0)
			flags |= SR_DRV_FEAT_FRAME_LIMIT;
		else if (g_ascii_strcasecmp(tok, "hw-trigger") == 0)
			flags |= SR_DRV_FEAT_HW_TRIGGER;
		else if (g_ascii_strcasecmp(tok, "sw-trigger") == 0)
			flags |= SR_DRV_FEAT_SW_TRIGGER;
		else if (g_ascii_strcasecmp(tok, "firmware-req") == 0)
			flags |= SR_DRV_FEAT_FIRMWARE_REQ;
		else if (g_ascii_strcasecmp(tok, "hotplug") == 0)
			flags |= SR_DRV_FEAT_HOTPLUG;
	}

	return flags;
}

static gboolean parse_usb_vid_pid(const char *tok, uint16_t *vid_out,
		uint16_t *pid_out)
{
	const char *colon, *p;
	char *endptr;
	unsigned long vid, pid;

	if (!tok || !*tok || !vid_out || !pid_out)
		return FALSE;

	colon = strchr(tok, ':');
	if (!colon || colon == tok || !*(colon + 1))
		return FALSE;

	for (p = tok; p < colon; p++) {
		if (!g_ascii_isxdigit(*p))
			return FALSE;
	}
	for (p = colon + 1; *p; p++) {
		if (!g_ascii_isxdigit(*p))
			return FALSE;
	}

	endptr = NULL;
	vid = strtoul(tok, &endptr, 16);
	if (endptr != colon || vid == 0 || vid > 0xffff)
		return FALSE;

	endptr = NULL;
	pid = strtoul(colon + 1, &endptr, 16);
	if (!endptr || *endptr != '\0' || pid == 0 || pid > 0xffff)
		return FALSE;

	*vid_out = (uint16_t)vid;
	*pid_out = (uint16_t)pid;

	return TRUE;
}

static int register_manifest_file(struct sr_context *ctx,
		const char *dir_path, const char *manifest_path,
		const char *expected_name, int prio,
		GHashTable *claimed_libs, gboolean *added_out)
{
	GKeyFile *kf;
	GError *err;
	char *name, *longname, *library, *raw_lib_path, *canon_lib_path;
	char **tokens, **p, *tok;
	int abi_major, existing_idx, ret;
	struct sr_plugin_driver_slot *slot, *existing_slot;
	struct sr_dev_driver *existing_drv;
	const struct sr_key_info *kinfo;
	uint32_t key_id;
	uint16_t vid, pid;
	struct sr_hw_match match;
	gboolean registered;

	if (added_out)
		*added_out = FALSE;

	kf = g_key_file_new();
	err = NULL;
	if (!g_key_file_load_from_file(kf, manifest_path, G_KEY_FILE_NONE, &err)) {
		sr_warn("Failed to parse plugin manifest '%s': %s.",
			manifest_path, err ? err->message : "unknown error");
		if (err)
			g_error_free(err);
		g_key_file_free(kf);
		return SR_ERR;
	}

	abi_major = g_key_file_get_integer(kf, "Driver", "ABIMajor", &err);
	if (err || abi_major != SR_PLUGIN_ABI_MAJOR) {
		sr_warn("Skipping manifest '%s': unsupported ABIMajor (%d).",
			manifest_path, abi_major);
		if (err)
			g_error_free(err);
		g_key_file_free(kf);
		return SR_ERR;
	}

	name = g_key_file_get_string(kf, "Driver", "Name", NULL);
	longname = g_key_file_get_string(kf, "Driver", "LongName", NULL);
	library = g_key_file_get_string(kf, "Driver", "Library", NULL);

	if (!is_valid_driver_name(name) || !longname || !*longname ||
	    !library || !*library) {
		sr_warn("Skipping manifest '%s': missing or invalid Name/LongName/Library.",
			manifest_path);
		g_free(name);
		g_free(longname);
		g_free(library);
		g_key_file_free(kf);
		return SR_ERR;
	}

	if (expected_name && strcmp(name, expected_name) != 0) {
		g_free(name);
		g_free(longname);
		g_free(library);
		g_key_file_free(kf);
		return SR_ERR;
	}

	if (g_path_is_absolute(library))
		raw_lib_path = g_strdup(library);
	else
		raw_lib_path = g_build_filename(dir_path, library, NULL);
	g_free(library);

	if (!g_file_test(raw_lib_path, G_FILE_TEST_IS_REGULAR)) {
		sr_warn("Skipping manifest '%s': library '%s' not found.",
			manifest_path, raw_lib_path);
		g_free(name);
		g_free(longname);
		g_free(raw_lib_path);
		g_key_file_free(kf);
		return SR_ERR;
	}

	canon_lib_path = canonicalize_path(raw_lib_path);
	g_free(raw_lib_path);

	if (claimed_libs)
		g_hash_table_insert(claimed_libs, g_strdup(canon_lib_path),
				GINT_TO_POINTER(1));

	existing_idx = find_registry_index_by_name(ctx, name);
	if (existing_idx >= 0) {
		existing_drv = g_ptr_array_index(ctx->drivers,
				(guint)existing_idx);
		existing_slot = find_slot_by_drv(ctx, existing_drv);
		if (existing_slot &&
		    g_strcmp0(existing_slot->library_path, canon_lib_path) == 0) {
			if (prio > existing_slot->prio)
				existing_slot->prio = prio;
			g_free(name);
			g_free(longname);
			g_free(canon_lib_path);
			g_key_file_free(kf);
			return SR_OK;
		}
	}

	slot = g_malloc0(sizeof(*slot));
	slot->ctx = ctx;
	slot->owned_name = name;
	slot->owned_longname = longname;
	slot->manifest_longname = g_strdup(longname);
	slot->manifest_path = canonicalize_path(manifest_path);
	slot->library_path = canon_lib_path;
	slot->version = g_key_file_get_string(kf, "Driver", "Version", NULL);
	slot->author = g_key_file_get_string(kf, "Driver", "Author", NULL);
	slot->license = g_key_file_get_string(kf, "Driver", "License", NULL);
	slot->prio = prio;
	slot->is_lazy = TRUE;

	/* Populate lazy proxy sr_dev_driver callbacks. */
	slot->drv.name = slot->owned_name;
	slot->drv.longname = slot->owned_longname;
	slot_populate_lazy_callbacks(slot);

	tokens = manifest_get_list(kf, "Transports", manifest_path);
	if (tokens) {
		slot->transport_flags = parse_transport_tokens(tokens);
		g_strfreev(tokens);
	}

	tokens = manifest_get_list(kf, "Features", manifest_path);
	if (tokens) {
		slot->feature_flags = parse_feature_tokens(tokens);
		g_strfreev(tokens);
	}

	tokens = manifest_get_list(kf, "Classes", manifest_path);
	if (tokens) {
		slot->manifest_classes = g_array_new(FALSE, FALSE,
				sizeof(uint32_t));
		for (p = tokens; *p; p++) {
			g_strstrip(*p);
			key_id = parse_device_class_token(*p);
			if (key_id != 0)
				g_array_append_val(slot->manifest_classes,
						key_id);
			else if (**p)
				sr_warn("Ignoring unknown Classes entry '%s' in '%s'.",
					*p, manifest_path);
		}
		g_strfreev(tokens);
	}

	if (g_key_file_has_key(kf, "Driver", "ScanOptions", NULL)) {
		slot->manifest_scan_opts = g_array_new(FALSE, FALSE,
				sizeof(uint32_t));
		tokens = manifest_get_list(kf, "ScanOptions", manifest_path);
		if (tokens) {
			for (p = tokens; *p; p++) {
				tok = g_strstrip(*p);
				if (!*tok)
					continue;
				kinfo = sr_key_info_name_get(SR_KEY_CONFIG, tok);
				if (kinfo) {
					key_id = kinfo->key;
					g_array_append_val(
						slot->manifest_scan_opts,
						key_id);
				} else {
					sr_warn("Ignoring unknown ScanOptions entry '%s' in '%s'.",
						tok, manifest_path);
				}
			}
			g_strfreev(tokens);
		}
	}

	tokens = manifest_get_list(kf, "USBMatches", manifest_path);
	if (tokens) {
		if (!slot->manifest_hw_matches)
			slot->manifest_hw_matches = g_array_new(FALSE, FALSE,
					sizeof(struct sr_hw_match));
		for (p = tokens; *p; p++) {
			tok = g_strstrip(*p);
			if (!*tok)
				continue;
			if (parse_usb_vid_pid(tok, &vid, &pid)) {
				memset(&match, 0, sizeof(match));
				match.type = SR_HW_MATCH_USB_VID_PID;
				match.usb_vid = vid;
				match.usb_pid = pid;
				g_array_append_val(slot->manifest_hw_matches,
						match);
			} else {
				sr_warn("Ignoring malformed USBMatches entry '%s' in '%s'.",
					tok, manifest_path);
			}
		}
		g_strfreev(tokens);
	}

	tokens = manifest_get_list(kf, "SCPIMatches", manifest_path);
	if (tokens) {
		if (!slot->manifest_hw_matches)
			slot->manifest_hw_matches = g_array_new(FALSE, FALSE,
					sizeof(struct sr_hw_match));
		for (p = tokens; *p; p++) {
			tok = g_strstrip(*p);
			if (!*tok)
				continue;
			memset(&match, 0, sizeof(match));
			match.type = SR_HW_MATCH_SCPI_IDN;
			match.pattern = g_strdup(tok);
			g_array_append_val(slot->manifest_hw_matches, match);
		}
		g_strfreev(tokens);
	}

	g_key_file_free(kf);

	registered = FALSE;
	ret = register_slot_in_context(ctx, slot, SR_PLUGIN_LOAD_DEFAULT,
			manifest_path, &registered);
	if (ret != SR_OK || !registered) {
		slot_free(slot);
		return ret;
	}

	if (added_out)
		*added_out = TRUE;

	return SR_OK;
}

static size_t scan_plugin_directory(struct sr_context *ctx,
		const char *dir_path, int prio, GHashTable *claimed_libs)
{
	GDir *dir;
	const char *entry;
	GList *manifests, *shlibs, *l;
	char *full_path, *canon_lib;
	struct sr_plugin_handle *handle;
	gboolean added;
	size_t count;

	if (!dir_path || !g_file_test(dir_path, G_FILE_TEST_IS_DIR))
		return 0;

	dir = g_dir_open(dir_path, 0, NULL);
	if (!dir)
		return 0;

	manifests = NULL;
	shlibs = NULL;
	entry = g_dir_read_name(dir);
	while (entry != NULL) {
		if (g_str_has_suffix(entry, ".manifest"))
			manifests = g_list_prepend(manifests, g_strdup(entry));
		else if (is_shared_library_filename(entry))
			shlibs = g_list_prepend(shlibs, g_strdup(entry));
		entry = g_dir_read_name(dir);
	}
	g_dir_close(dir);

	manifests = g_list_sort(manifests, (GCompareFunc)g_strcmp0);
	shlibs = g_list_sort(shlibs, (GCompareFunc)g_strcmp0);

	count = 0;

	/* Tier 1: Register lazy proxies for every valid .manifest sidecar. */
	for (l = manifests; l; l = l->next) {
		full_path = g_build_filename(dir_path, (const char *)l->data,
				NULL);
		added = FALSE;
		if (register_manifest_file(ctx, dir_path, full_path, NULL, prio,
				claimed_libs, &added) == SR_OK && added)
			count++;
		g_free(full_path);
	}

	/* Tier 2: Eagerly load bare shared libraries that have no manifest. */
	for (l = shlibs; l; l = l->next) {
		full_path = g_build_filename(dir_path, (const char *)l->data,
				NULL);
		canon_lib = canonicalize_path(full_path);
		if ((!claimed_libs ||
		     !g_hash_table_contains(claimed_libs, canon_lib)) &&
		    !is_library_claimed_by_slot(ctx, canon_lib) &&
		    !find_loaded_handle_by_path(ctx, canon_lib)) {
			handle = NULL;
			if (plugin_load_file_internal(ctx, canon_lib,
					SR_PLUGIN_LOAD_DEFAULT, prio,
					&handle) != SR_OK)
				sr_warn("Skipping non-plugin or invalid shared library '%s'.",
					full_path);
			else if (handle)
				count++;
			else
				sr_dbg("Skipping '%s', its drivers are already provided with higher precedence.",
				       full_path);
		}
		g_free(canon_lib);
		g_free(full_path);
	}

	g_list_free_full(manifests, g_free);
	g_list_free_full(shlibs, g_free);

	return count;
}

static GSList *collect_search_paths_with_prio(struct sr_context *ctx,
		GArray **prios_out)
{
	GSList *paths, *l;
	GArray *prios;
	const char *env;
	char **parts, **p, *user_dir, *sys_dir;
	const char *const *datadirs;
	int prio;

	paths = NULL;
	prios = g_array_new(FALSE, FALSE, sizeof(int));

	/* 1. Explicit programmatic search paths (highest directory priority). */
	prio = SR_DRV_PRIO_API_PATH;
	for (l = ctx->plugin_search_paths; l; l = l->next) {
		paths = g_slist_append(paths, g_strdup((const char *)l->data));
		g_array_append_val(prios, prio);
	}

	/* 2. $SIGROK_DRIVER_PATH environment variable. */
	env = g_getenv("SIGROK_DRIVER_PATH");
	if (env && *env) {
		prio = SR_DRV_PRIO_ENV;
		parts = g_strsplit(env, G_SEARCHPATH_SEPARATOR_S, 0);
		for (p = parts; *p; p++) {
			if (**p) {
				paths = g_slist_append(paths, g_strdup(*p));
				g_array_append_val(prios, prio);
			}
		}
		g_strfreev(parts);
	}

	/* 3. User XDG plugin directory ($XDG_DATA_HOME/libsigrok/drivers/1). */
	prio = SR_DRV_PRIO_USER;
	user_dir = g_build_filename(g_get_user_data_dir(), "libsigrok",
			"drivers", "1", NULL);
	paths = g_slist_append(paths, user_dir);
	g_array_append_val(prios, prio);

	/* 4. System plugin directories (${libdir}/libsigrok/drivers/1). */
	prio = SR_DRV_PRIO_SYSTEM;
#ifdef SR_SYSTEM_DRIVER_DIR
	paths = g_slist_append(paths, g_strdup(SR_SYSTEM_DRIVER_DIR));
	g_array_append_val(prios, prio);
#endif
#ifdef _WIN32
	sys_dir = get_installed_plugin_dir();
	if (sys_dir) {
		paths = g_slist_append(paths, sys_dir);
		g_array_append_val(prios, prio);
	}
#endif
	datadirs = g_get_system_data_dirs();
	while (datadirs && *datadirs) {
		sys_dir = g_build_filename(*datadirs++, "libsigrok",
				"drivers", "1", NULL);
		paths = g_slist_append(paths, sys_dir);
		g_array_append_val(prios, prio);
	}

	*prios_out = prios;

	return paths;
}

/** @private */
SR_PRIV void sr_plugins_init(struct sr_context *ctx)
{
	if (!ctx)
		return;

	if (plugins_disabled_by_env()) {
		sr_dbg("External driver plugins disabled via SIGROK_NO_PLUGINS.");
		return;
	}

	(void)sr_plugin_discover_all(ctx, NULL);
}

/** @private */
SR_PRIV void sr_plugins_cleanup(struct sr_context *ctx)
{
	GList *l;
	struct sr_plugin_driver_slot *slot;
	struct sr_plugin_handle *handle;

	if (!ctx)
		return;

	/*
	 * Clean up any shadowed drivers that were initialized before being
	 * overridden (active drivers were already cleaned up by
	 * sr_hw_cleanup_all() prior to sr_plugins_cleanup()).
	 */
	for (l = ctx->plugin_slots; l; l = l->next) {
		slot = l->data;
		if (!slot->active_in_registry && !slot->is_lazy &&
		    slot->drv.context && slot->drv.cleanup) {
			slot->drv.cleanup(&slot->drv);
			slot->drv.context = NULL;
		}
		if (slot->shadowed_drv &&
		    !find_slot_by_drv(ctx, slot->shadowed_drv) &&
		    slot->shadowed_drv->context &&
		    !driver_context_is_foreign(ctx, slot->shadowed_drv) &&
		    slot->shadowed_drv->cleanup) {
			slot->shadowed_drv->cleanup(slot->shadowed_drv);
			slot->shadowed_drv->context = NULL;
		}
	}

	/* Unload GModules in reverse load order after all driver cleanups. */
	for (l = g_list_last(ctx->plugin_handles); l; l = l->prev) {
		handle = l->data;
		release_loaded_module(handle->loaded_mod);
		g_list_free(handle->slots);
		g_free(handle->filepath);
		g_free(handle);
	}
	g_list_free(ctx->plugin_handles);
	ctx->plugin_handles = NULL;

	for (l = ctx->plugin_slots; l; l = l->next)
		slot_free(l->data);
	g_list_free(ctx->plugin_slots);
	ctx->plugin_slots = NULL;

	for (l = ctx->retired_plugin_slots; l; l = l->next)
		slot_free(l->data);
	g_list_free(ctx->retired_plugin_slots);
	ctx->retired_plugin_slots = NULL;

	for (l = ctx->synthesized_caps; l; l = l->next)
		synthesized_caps_free(l->data);
	g_list_free(ctx->synthesized_caps);
	ctx->synthesized_caps = NULL;

	g_slist_free_full(ctx->plugin_search_paths, g_free);
	ctx->plugin_search_paths = NULL;
}

/*--- Public Plugin API -----------------------------------------------------*/

/**
 * Add a directory to the context's external driver plugin search path.
 *
 * Directories added later via this call are prepended so they take precedence
 * over earlier programmatic paths, $SIGROK_DRIVER_PATH, user/system paths,
 * and compiled-in drivers when sr_plugin_discover_all() or sr_driver_resolve()
 * runs.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param dir_path Directory path to add. Must not be NULL or empty.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments.
 *
 * @since 0.6.0
 */
SR_API int sr_plugin_add_search_path(struct sr_context *ctx,
		const char *dir_path)
{
	GSList *l;

	if (!ctx || !dir_path || !*dir_path)
		return SR_ERR_ARG;

	for (l = ctx->plugin_search_paths; l; l = l->next) {
		if (g_strcmp0((const char *)l->data, dir_path) == 0)
			return SR_OK;
	}

	ctx->plugin_search_paths = g_slist_prepend(ctx->plugin_search_paths,
			g_strdup(dir_path));

	return SR_OK;
}

/**
 * Discover and register external driver plugins across all search paths.
 *
 * Uses the 3-tier hybrid model:
 *  - `.manifest` sidecars register zero-dlopen lazy proxy drivers.
 *  - Bare shared libraries without a manifest are eagerly loaded.
 *
 * If SIGROK_NO_PLUGINS is set (to a non-zero / non-false value), discovery
 * is skipped and 0 plugins are loaded.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param[out] num_loaded Optional count of newly registered plugins/proxies.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid context.
 *
 * @since 0.6.0
 */
SR_API int sr_plugin_discover_all(struct sr_context *ctx, size_t *num_loaded)
{
	GSList *paths, *l;
	GArray *prios;
	GHashTable *claimed_libs;
	size_t total;
	guint idx;
	int prio;

	if (!ctx)
		return SR_ERR_ARG;

	if (num_loaded)
		*num_loaded = 0;

	if (plugins_disabled_by_env())
		return SR_OK;

	prios = NULL;
	paths = collect_search_paths_with_prio(ctx, &prios);
	claimed_libs = g_hash_table_new_full(g_str_hash, g_str_equal,
			g_free, NULL);
	total = 0;
	idx = 0;

	for (l = paths; l; l = l->next, idx++) {
		prio = g_array_index(prios, int, idx);
		total += scan_plugin_directory(ctx, (const char *)l->data,
				prio, claimed_libs);
	}

	g_hash_table_destroy(claimed_libs);
	g_array_free(prios, TRUE);
	g_slist_free_full(paths, g_free);

	if (num_loaded)
		*num_loaded = total;

	return SR_OK;
}

/**
 * Dynamically load a specific external driver shared library by file path.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param filepath Path to the plugin `.so` / `.dylib` / `.dll`. Must not be NULL.
 * @param flags Bitmask of enum sr_plugin_load_flags.
 * @param[out] handle_out Optional output pointer receiving the plugin handle.
 *
 * Loading a file which is already loaded returns the existing handle, and
 * makes its drivers take precedence again unless SR_PLUGIN_LOAD_NO_OVERRIDE
 * is set. Loads are not counted: a single sr_plugin_unload() call unloads the
 * plugin and invalidates the handle.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments.
 * @retval SR_ERR Failed to open, validate, or register the plugin.
 *
 * @since 0.6.0
 */
SR_API int sr_plugin_load_file(struct sr_context *ctx,
		const char *filepath, uint32_t flags,
		struct sr_plugin_handle **handle_out)
{
	if (!ctx || !filepath || !*filepath)
		return SR_ERR_ARG;

	return plugin_load_file_internal(ctx, filepath, flags,
			SR_DRV_PRIO_EXPLICIT, handle_out);
}

/**
 * Unload a previously loaded external driver plugin.
 *
 * Fails if any device instance owned by the plugin is currently open or
 * attached to a session. If the plugin overrode a built-in or lower-priority
 * driver, the shadowed driver is restored in the driver registry.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param handle Plugin handle returned by sr_plugin_load_file(). Must not be NULL.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments or handle does not belong to ctx.
 * @retval SR_ERR Plugin has active device instances and cannot be unloaded.
 *
 * @since 0.6.0
 */
SR_API int sr_plugin_unload(struct sr_context *ctx,
		struct sr_plugin_handle *handle)
{
	GList *l;
	GSList *lazy_reinit, *r;
	struct sr_plugin_driver_slot *slot, *other;
	gboolean was_init;
	guint i;

	if (!ctx || !handle)
		return SR_ERR_ARG;
	/* Must not access *handle before knowing that it's still valid. */
	if (!g_list_find(ctx->plugin_handles, handle))
		return SR_ERR_ARG;

	for (l = handle->slots; l; l = l->next) {
		slot = l->data;
		if (driver_is_busy(ctx, &slot->drv)) {
			sr_err("Cannot unload plugin '%s': driver '%s' has live device instance(s).",
			       handle->filepath, slot->drv.name);
			return SR_ERR;
		}
	}

	lazy_reinit = NULL;
	for (l = handle->slots; l; l = l->next) {
		slot = l->data;
		was_init = (!slot->is_lazy && slot->drv.context != NULL) ||
			   slot->shadowed_was_init;
		if (!slot->is_lazy && slot->drv.context && slot->drv.cleanup) {
			slot->drv.cleanup(&slot->drv);
			slot->drv.context = NULL;
		}

		if (slot->active_in_registry) {
			for (i = 0; i < ctx->drivers->len; i++) {
				if (g_ptr_array_index(ctx->drivers, i) == &slot->drv) {
					if (slot->shadowed_drv) {
						g_ptr_array_index(ctx->drivers, i) =
							slot->shadowed_drv;
						other = find_slot_by_drv(ctx,
								slot->shadowed_drv);
						if (other)
							other->active_in_registry = TRUE;
						if (was_init &&
						    sr_plugin_driver_is_lazy(slot->shadowed_drv))
							lazy_reinit = g_slist_append(
								lazy_reinit,
								slot->shadowed_drv);
						else if (was_init &&
						    !slot->shadowed_drv->context)
							(void)sr_driver_init(ctx,
								slot->shadowed_drv);
					} else {
						g_ptr_array_remove_index(ctx->drivers, i);
					}
					break;
				}
			}
		} else {
			/* Relink any higher-priority slot that shadowed this slot. */
			slot_unlink_shadow(ctx, slot, NULL,
					slot->shadowed_drv,
					slot->shadowed_prio,
					slot->shadowed_was_init);
		}

		remove_synthesized_caps_for_driver(ctx, &slot->drv);
		ctx->plugin_slots = g_list_remove(ctx->plugin_slots, slot);
		slot_retire_unloaded(ctx, slot);
	}

	sr_drivers_rebuild_list(ctx);

	release_loaded_module(handle->loaded_mod);

	ctx->plugin_handles = g_list_remove(ctx->plugin_handles, handle);
	g_list_free(handle->slots);
	g_free(handle->filepath);
	g_free(handle);

	/* This loads libraries, so it has to wait until the unload is done. */
	for (r = lazy_reinit; r; r = r->next)
		(void)sr_driver_init(ctx, r->data);
	g_slist_free(lazy_reinit);

	return SR_OK;
}

static struct sr_dev_driver *find_and_load_in_search_paths(
		struct sr_context *ctx, const char *driver_name,
		uint32_t flags)
{
	static const char *const exts[] = {
#if defined(_WIN32)
		".dll",
#elif defined(__APPLE__)
		".dylib", ".so",
#else
		".so",
#endif
	};
	GSList *paths, *l;
	GArray *prios;
	char *underscored, *manifest_file, *candidate, *canon_candidate;
	guint idx;
	size_t e;
	int prio, reg_idx;
	struct sr_dev_driver *drv;
	struct sr_plugin_handle *handle;
	gboolean was_loaded;

	if (plugins_disabled_by_env())
		return NULL;

	underscored = g_strdup(driver_name);
	g_strcanon(underscored, "abcdefghijklmnopqrstuvwxyz0123456789", '_');

	prios = NULL;
	paths = collect_search_paths_with_prio(ctx, &prios);
	drv = NULL;
	idx = 0;

	for (l = paths; l && !drv; l = l->next, idx++) {
		prio = g_array_index(prios, int, idx);

		manifest_file = g_strdup_printf("%s%s%s.manifest",
				(const char *)l->data, G_DIR_SEPARATOR_S,
				driver_name);
		if (g_file_test(manifest_file, G_FILE_TEST_IS_REGULAR)) {
			if (register_manifest_file(ctx, (const char *)l->data,
					manifest_file, driver_name, prio,
					NULL, NULL) == SR_OK) {
				reg_idx = find_registry_index_by_name(ctx,
						driver_name);
				if (reg_idx >= 0) {
					drv = g_ptr_array_index(ctx->drivers,
							(guint)reg_idx);
					g_free(manifest_file);
					break;
				}
			}
		}
		g_free(manifest_file);

		for (e = 0; e < G_N_ELEMENTS(exts) && !drv; e++) {
			candidate = g_strdup_printf("%s%slibsr_drv_%s%s",
					(const char *)l->data,
					G_DIR_SEPARATOR_S, driver_name,
					exts[e]);
			if (!g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
				g_free(candidate);
				candidate = g_strdup_printf("%s%slibsr_drv_%s%s",
						(const char *)l->data,
						G_DIR_SEPARATOR_S, underscored,
						exts[e]);
			}
			if (!g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
				g_free(candidate);
				candidate = g_strdup_printf("%s%s%s%s",
						(const char *)l->data,
						G_DIR_SEPARATOR_S, driver_name,
						exts[e]);
			}
			if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
				canon_candidate = canonicalize_path(candidate);
				was_loaded = (find_loaded_handle_by_path(ctx,
						canon_candidate) != NULL);
				g_free(canon_candidate);

				handle = NULL;
				if (plugin_load_file_internal(ctx, candidate,
						flags, prio, &handle) == SR_OK) {
					reg_idx = find_registry_index_by_name(
							ctx, driver_name);
					if (reg_idx >= 0) {
						drv = g_ptr_array_index(
							ctx->drivers,
							(guint)reg_idx);
					} else if (!was_loaded && handle) {
						(void)sr_plugin_unload(ctx,
								handle);
					}
				}
			}
			g_free(candidate);
		}
	}

	g_free(underscored);
	g_array_free(prios, TRUE);
	g_slist_free_full(paths, g_free);

	return drv;
}

/**
 * Resolve a hardware driver by registered name or dynamic plugin path.
 *
 * Accepts:
 *  - A registered or discoverable driver name (e.g. `"link-mso19"`).
 *  - A filesystem path to a plugin binary (e.g. `"./libsr_drv_mso19.so"`).
 *  - A path with a subdriver selector (e.g. `"/path/to/bundle.so#sub-id"`).
 *
 * If the matched driver is a lazy manifest proxy, its underlying shared
 * library is loaded and validated before returning.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param driver_spec Driver name or plugin file path. Must not be NULL.
 * @param flags Bitmask of enum sr_plugin_load_flags.
 * @param[out] driver_out Output pointer receiving the resolved sr_dev_driver.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments or driver not found.
 * @retval SR_ERR Plugin failed to load.
 *
 * @since 0.6.0
 */
SR_API int sr_driver_resolve(struct sr_context *ctx,
		const char *driver_spec, uint32_t flags,
		struct sr_dev_driver **driver_out)
{
	const char *hash;
	char *path_part, *canon_part;
	const char *sub_id;
	struct sr_plugin_handle *handle;
	struct sr_plugin_driver_slot *slot;
	struct sr_dev_driver *drv;
	GList *l;
	int idx, ret;
	gboolean was_loaded;

	if (!ctx || !driver_spec || !*driver_spec || !driver_out)
		return SR_ERR_ARG;

	*driver_out = NULL;

	if (is_explicit_path_spec(driver_spec)) {
		/* Paths may contain '#', too. Prefer the literal file name. */
		hash = g_file_test(driver_spec, G_FILE_TEST_IS_REGULAR) ?
			NULL : strrchr(driver_spec, '#');
		if (hash) {
			path_part = g_strndup(driver_spec,
					(gsize)(hash - driver_spec));
			sub_id = hash + 1;
		} else {
			path_part = g_strdup(driver_spec);
			sub_id = NULL;
		}

		canon_part = canonicalize_path(path_part);
		was_loaded = (find_loaded_handle_by_path(ctx,
				canon_part) != NULL);
		g_free(canon_part);

		handle = NULL;
		ret = sr_plugin_load_file(ctx, path_part, flags, &handle);
		g_free(path_part);
		if (ret != SR_OK || !handle)
			return (ret != SR_OK) ? ret : SR_ERR;

		for (l = handle->slots; l; l = l->next) {
			slot = l->data;
			if (!sub_id || !*sub_id ||
			    strcmp(slot->drv.name, sub_id) == 0) {
				if (!*driver_out || slot->active_in_registry)
					*driver_out = &slot->drv;
				if (slot->active_in_registry)
					break;
			}
		}
		if (*driver_out)
			return SR_OK;

		sr_err("Plugin '%s' does not contain subdriver '%s'.",
		       driver_spec, sub_id ? sub_id : "");
		if (!was_loaded)
			(void)sr_plugin_unload(ctx, handle);
		return SR_ERR_ARG;
	}

	idx = find_registry_index_by_name(ctx, driver_spec);
	if (idx >= 0)
		drv = g_ptr_array_index(ctx->drivers, (guint)idx);
	else
		drv = find_and_load_in_search_paths(ctx, driver_spec, flags);

	if (!drv)
		return SR_ERR_ARG;

	if (sr_plugin_driver_is_lazy(drv)) {
		ret = sr_plugin_driver_ensure_loaded(drv);
		if (ret != SR_OK)
			return ret;
	}

	*driver_out = drv;

	return SR_OK;
}

/**
 * Resolve, initialize (if needed), and scan for devices using a dynamically
 * specified driver name or plugin file path.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param driver_spec Driver name or plugin file path. Must not be NULL.
 * @param scan_options Optional GSList of struct sr_config scan options.
 * @param[out] devices_out Output GSList of discovered struct sr_dev_inst *
 *             (caller frees the GSList node list via g_slist_free(), not items).
 *
 * @retval SR_OK Success (devices_out may be NULL if no hardware matched).
 * @retval SR_ERR_ARG Invalid arguments or unknown driver.
 * @retval other Negative error code on load or init failure.
 *
 * @since 0.6.0
 */
SR_API int sr_device_probe_with_driver(struct sr_context *ctx,
		const char *driver_spec, GSList *scan_options,
		GSList **devices_out)
{
	struct sr_dev_driver *driver;
	int ret;

	if (!ctx || !driver_spec || !devices_out)
		return SR_ERR_ARG;

	*devices_out = NULL;
	driver = NULL;
	ret = sr_driver_resolve(ctx, driver_spec, SR_PLUGIN_LOAD_DEFAULT,
			&driver);
	if (ret != SR_OK)
		return ret;

	if (!driver->context) {
		ret = sr_driver_init(ctx, driver);
		if (ret != SR_OK)
			return ret;
	}

	*devices_out = sr_driver_scan(driver, scan_options);

	return SR_OK;
}

/*--- Capability & Hardware-Match Introspection -----------------------------*/

static GArray *dup_gvar_u32_array(GVariant *gvar)
{
	const uint32_t *vals;
	gsize len;
	GArray *arr;

	vals = g_variant_get_fixed_array(gvar, &len, sizeof(uint32_t));
	arr = g_array_sized_new(FALSE, FALSE, sizeof(uint32_t), (guint)len);
	if (vals && len > 0)
		g_array_append_vals(arr, vals, (guint)len);

	return arr;
}

static GArray *dup_gvar_i32_array(GVariant *gvar)
{
	const int32_t *vals;
	gsize len;
	GArray *arr;

	vals = g_variant_get_fixed_array(gvar, &len, sizeof(int32_t));
	arr = g_array_sized_new(FALSE, FALSE, sizeof(int32_t), (guint)len);
	if (vals && len > 0)
		g_array_append_vals(arr, vals, (guint)len);

	return arr;
}

static void enrich_synthesized_from_sdi(const struct sr_dev_driver *driver,
		struct sr_synthesized_caps *sc, struct sr_dev_inst *sdi)
{
	GVariant *gvar, *tm_gvar, *cg_gvar;
	const uint32_t *opts;
	gsize num_opts, i;
	uint32_t opt, key;
	GSList *l;
	struct sr_channel_group *cg;
	struct sr_cg_capability cg_cap;
	char *cg_name;
	GArray *cg_opts;

	if (sc->device_options) {
		g_array_free(sc->device_options, TRUE);
		sc->device_options = NULL;
	}
	sc->caps.device_options = NULL;
	sc->caps.device_options_len = 0;

	switch (sdi->inst_type) {
	case SR_INST_USB:
		sc->caps.transport_flags |= SR_TRANSPORT_USB;
		break;
	case SR_INST_SERIAL:
		sc->caps.transport_flags |= SR_TRANSPORT_SERIAL;
		break;
	case SR_INST_SCPI:
		sc->caps.transport_flags |= SR_TRANSPORT_SCPI;
		break;
	case SR_INST_MODBUS:
		sc->caps.transport_flags |= SR_TRANSPORT_MODBUS;
		break;
	default:
		break;
	}

	if (sr_config_list(driver, sdi, NULL, SR_CONF_DEVICE_OPTIONS,
			&gvar) == SR_OK) {
		sc->device_options = dup_gvar_u32_array(gvar);
		if (sc->device_options->len > 0) {
			sc->caps.device_options =
				(const uint32_t *)sc->device_options->data;
			sc->caps.device_options_len = sc->device_options->len;
		}

		opts = g_variant_get_fixed_array(gvar, &num_opts,
				sizeof(uint32_t));
		for (i = 0; i < num_opts; i++) {
			opt = opts[i];
			key = opt & SR_CONF_MASK;
			if (key == SR_CONF_CONTINUOUS) {
				sc->caps.feature_flags |= SR_DRV_FEAT_CONTINUOUS;
			} else if (key == SR_CONF_LIMIT_FRAMES) {
				sc->caps.feature_flags |= SR_DRV_FEAT_FRAME_LIMIT;
			} else if (key == SR_CONF_TRIGGER_MATCH) {
				sc->caps.feature_flags |= SR_DRV_FEAT_HW_TRIGGER;
				if ((opt & SR_CONF_LIST) && !sc->trigger_matches &&
				    sr_config_list(driver, sdi, NULL,
					SR_CONF_TRIGGER_MATCH, &tm_gvar) == SR_OK) {
					sc->trigger_matches =
						dup_gvar_i32_array(tm_gvar);
					if (sc->trigger_matches->len > 0) {
						sc->caps.trigger_matches =
							(const int32_t *)
							sc->trigger_matches->data;
						sc->caps.trigger_matches_len =
							sc->trigger_matches->len;
					}
					g_variant_unref(tm_gvar);
				}
			}
		}
		g_variant_unref(gvar);
	}

	if (sdi->channel_groups && !sc->cg_caps) {
		sc->cg_caps = g_array_new(FALSE, TRUE,
				sizeof(struct sr_cg_capability));
		sc->owned_strs = g_ptr_array_new_with_free_func(g_free);
		sc->owned_u32s = g_ptr_array_new();

		for (l = sdi->channel_groups; l; l = l->next) {
			cg = l->data;
			if (!cg)
				continue;

			memset(&cg_cap, 0, sizeof(cg_cap));
			cg_name = g_strdup(cg->name ? cg->name : "");
			g_ptr_array_add(sc->owned_strs, cg_name);
			cg_cap.name = cg_name;
			cg_cap.max_channels = g_slist_length(cg->channels);
			cg_cap.channel_type =
				(cg->channels && cg->channels->data) ?
				((struct sr_channel *)cg->channels->data)->type : 0;

			if (sr_config_list(driver, sdi, cg,
					SR_CONF_DEVICE_OPTIONS,
					&cg_gvar) == SR_OK) {
				cg_opts = dup_gvar_u32_array(cg_gvar);
				g_ptr_array_add(sc->owned_u32s, cg_opts);
				if (cg_opts->len > 0) {
					cg_cap.cg_options =
						(const uint32_t *)cg_opts->data;
					cg_cap.cg_options_len = cg_opts->len;
				}
				g_variant_unref(cg_gvar);
			}

			g_array_append_val(sc->cg_caps, cg_cap);
		}

		if (sc->cg_caps->len > 0) {
			sc->caps.channel_groups =
				(const struct sr_cg_capability *)
				sc->cg_caps->data;
			sc->caps.channel_groups_len = sc->cg_caps->len;
		}
	}

	sc->populated_from_sdi = TRUE;
}

static struct sr_synthesized_caps *build_or_update_synthesized_caps(
		struct sr_context *ctx, const struct sr_dev_driver *driver,
		struct sr_plugin_driver_slot *slot)
{
	struct sr_synthesized_caps *sc;
	GVariant *gvar;
	const uint32_t *opts;
	gsize num_opts, i;
	GSList *devs;

	sc = find_synthesized_caps(ctx, driver);
	if (!sc) {
		sc = g_malloc0(sizeof(*sc));
		sc->driver = driver;
		sc->caps.struct_size = sizeof(struct sr_driver_capabilities);
		sc->caps.driver_name = driver->name;
		sc->caps.longname = driver->longname;

		if (slot) {
			sc->caps.plugin_path = slot->library_path;
			sc->caps.driver_version = slot->version;
			sc->caps.author = slot->author;
			sc->caps.license = slot->license;
			sc->caps.transport_flags = slot->transport_flags;
			sc->caps.feature_flags = slot->feature_flags;
			if (slot->manifest_hw_matches &&
			    slot->manifest_hw_matches->len > 0) {
				sc->caps.hw_matches =
					(const struct sr_hw_match *)
					slot->manifest_hw_matches->data;
				sc->caps.hw_matches_len =
					slot->manifest_hw_matches->len;
			}
		}

		if (sr_config_list(driver, NULL, NULL, SR_CONF_DEVICE_OPTIONS,
				&gvar) == SR_OK) {
			sc->device_classes = dup_gvar_u32_array(gvar);
			if (sc->device_classes->len > 0) {
				sc->caps.device_classes =
					(const uint32_t *)
					sc->device_classes->data;
				sc->caps.device_classes_len =
					sc->device_classes->len;
			}
			g_variant_unref(gvar);
		} else if (slot && slot->manifest_classes &&
			   slot->manifest_classes->len > 0) {
			sc->caps.device_classes =
				(const uint32_t *)slot->manifest_classes->data;
			sc->caps.device_classes_len =
				slot->manifest_classes->len;
		}

		if (sr_config_list(driver, NULL, NULL, SR_CONF_SCAN_OPTIONS,
				&gvar) == SR_OK) {
			sc->scan_options = dup_gvar_u32_array(gvar);
			if (sc->scan_options->len > 0) {
				sc->caps.scan_options =
					(const uint32_t *)
					sc->scan_options->data;
				sc->caps.scan_options_len =
					sc->scan_options->len;
			}
			opts = g_variant_get_fixed_array(gvar, &num_opts,
					sizeof(uint32_t));
			for (i = 0; i < num_opts; i++) {
				if ((opts[i] & SR_CONF_MASK) == SR_CONF_SERIALCOMM)
					sc->caps.transport_flags |=
						SR_TRANSPORT_SERIAL;
				else if ((opts[i] & SR_CONF_MASK) == SR_CONF_MODBUSADDR)
					sc->caps.transport_flags |=
						SR_TRANSPORT_MODBUS;
			}
			g_variant_unref(gvar);
		} else if (slot && slot->manifest_scan_opts &&
			   slot->manifest_scan_opts->len > 0) {
			sc->caps.scan_options =
				(const uint32_t *)slot->manifest_scan_opts->data;
			sc->caps.scan_options_len =
				slot->manifest_scan_opts->len;
		}

		ctx->synthesized_caps = g_list_append(ctx->synthesized_caps,
				sc);
	}

	if (!sc->populated_from_sdi && !sr_plugin_driver_is_lazy(driver) &&
	    driver->context && driver->dev_list) {
		devs = driver->dev_list(driver);
		if (devs && devs->data)
			enrich_synthesized_from_sdi(driver, sc, devs->data);
	}

	return sc;
}

static const struct sr_driver_capabilities *slot_get_effective_caps(
		struct sr_plugin_driver_slot *slot)
{
	size_t copy_len;

	if (!slot || !slot->real_caps)
		return NULL;

	if (!slot->have_effective_caps) {
		memset(&slot->effective_caps, 0, sizeof(slot->effective_caps));
		copy_len = MIN(sizeof(slot->effective_caps),
				slot->real_caps->struct_size);
		memcpy(&slot->effective_caps, slot->real_caps, copy_len);
		slot->effective_caps.struct_size =
			sizeof(struct sr_driver_capabilities);
		if (!slot->effective_caps.driver_name)
			slot->effective_caps.driver_name = slot->drv.name;
		if (!slot->effective_caps.longname)
			slot->effective_caps.longname = slot->drv.longname;
		slot->effective_caps.plugin_path = slot->library_path;
		if (!slot->effective_caps.driver_version)
			slot->effective_caps.driver_version = slot->version;
		if (!slot->effective_caps.author)
			slot->effective_caps.author = slot->author;
		if (!slot->effective_caps.license)
			slot->effective_caps.license = slot->license;
		if (!slot->effective_caps.transport_flags)
			slot->effective_caps.transport_flags =
				slot->transport_flags;
		if (!slot->effective_caps.feature_flags)
			slot->effective_caps.feature_flags =
				slot->feature_flags;
		if (!slot->effective_caps.device_classes &&
		    slot->manifest_classes &&
		    slot->manifest_classes->len > 0) {
			slot->effective_caps.device_classes =
				(const uint32_t *)slot->manifest_classes->data;
			slot->effective_caps.device_classes_len =
				slot->manifest_classes->len;
		}
		if (!slot->effective_caps.scan_options &&
		    slot->manifest_scan_opts &&
		    slot->manifest_scan_opts->len > 0) {
			slot->effective_caps.scan_options =
				(const uint32_t *)slot->manifest_scan_opts->data;
			slot->effective_caps.scan_options_len =
				slot->manifest_scan_opts->len;
		}
		if (!slot->effective_caps.hw_matches &&
		    slot->manifest_hw_matches &&
		    slot->manifest_hw_matches->len > 0) {
			slot->effective_caps.hw_matches =
				(const struct sr_hw_match *)
				slot->manifest_hw_matches->data;
			slot->effective_caps.hw_matches_len =
				slot->manifest_hw_matches->len;
		}
		slot->have_effective_caps = TRUE;
	}

	return &slot->effective_caps;
}

/**
 * Query capability metadata for a hardware driver.
 *
 * Returns a pointer to a capability descriptor owned by libsigrok (valid
 * until the plugin is unloaded or sr_exit() is called).
 *
 * If @a driver is a loaded external plugin declaring struct
 * sr_driver_capabilities, its descriptor is returned enriched with manifest
 * defaults and plugin_path. If @a driver is a lazy manifest proxy, the plugin
 * shared object is loaded on demand. For plugins without an explicit
 * capability struct or compiled-in legacy drivers, capabilities are synthesized
 * via config_list() and enriched once a scanned sr_dev_inst exists.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param driver Registered driver to query. Must not be NULL.
 * @param[out] caps_out Output pointer receiving the capability descriptor.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments or unknown driver.
 * @retval other Negative error code if lazy plugin loading fails.
 *
 * @since 0.6.0
 */
SR_API int sr_driver_get_capabilities(struct sr_context *ctx,
		const struct sr_dev_driver *driver,
		const struct sr_driver_capabilities **caps_out)
{
	struct sr_plugin_driver_slot *slot;
	const struct sr_driver_capabilities *eff_caps;
	struct sr_synthesized_caps *sc;
	gboolean known;
	guint i;
	int ret;

	if (!ctx || !driver || !caps_out)
		return SR_ERR_ARG;

	*caps_out = NULL;

	slot = find_slot_by_drv(ctx, driver);
	known = (slot != NULL);
	if (!known && ctx->drivers) {
		for (i = 0; i < ctx->drivers->len; i++) {
			if (g_ptr_array_index(ctx->drivers, i) == driver) {
				known = TRUE;
				break;
			}
		}
	}
	if (!known)
		return SR_ERR_ARG;

	if (sr_plugin_driver_is_lazy(driver)) {
		ret = sr_plugin_driver_ensure_loaded(driver);
		if (ret != SR_OK)
			return ret;
	}

	eff_caps = slot_get_effective_caps(slot);
	if (eff_caps) {
		*caps_out = eff_caps;
		return SR_OK;
	}

	sc = build_or_update_synthesized_caps(ctx, driver, slot);
	*caps_out = &sc->caps;

	return SR_OK;
}

/**
 * Query supported parameter domains for a driver or concrete device instance.
 *
 * Returns a GVariant dictionary (`"a{sv}"`) mapping option IDs (e.g.,
 * `"samplerate"`, `"vdiv"`, `"pattern"` when @a sdi is provided, or
 * `"device_classes"` and `"scan_options"` when @a sdi is NULL) to the
 * corresponding GVariant returned by sr_config_list().
 *
 * @param driver Driver to query. Must not be NULL.
 * @param sdi Optional device instance (NULL for pre-scan driver options).
 * @param cg Optional channel group (must be NULL if sdi is NULL).
 * @param[out] dict_out Output GVariant dictionary; caller must call
 *             g_variant_unref() when done.
 *
 * @retval SR_OK Success.
 * @retval SR_ERR_ARG Invalid arguments.
 * @retval other Error code from sr_config_list().
 *
 * @since 0.6.0
 */
SR_API int sr_driver_query_option_domains(const struct sr_dev_driver *driver,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg,
		GVariant **dict_out)
{
	GVariantBuilder builder;
	GVariant *gvar, *gvar_opts, *dom;
	const uint32_t *opts;
	const struct sr_key_info *kinfo;
	gsize num_opts, i;
	uint32_t key;
	int ret;

	if (!driver || !dict_out)
		return SR_ERR_ARG;

	*dict_out = NULL;

	if ((sdi && sdi->driver != driver) || (cg && !sdi))
		return SR_ERR_ARG;

	g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);

	if (!sdi) {
		if (sr_config_list(driver, NULL, NULL, SR_CONF_DEVICE_OPTIONS,
				&gvar) == SR_OK && gvar) {
			g_variant_builder_add(&builder, "{sv}",
					"device_classes", gvar);
			g_variant_unref(gvar);
		}
		if (sr_config_list(driver, NULL, NULL, SR_CONF_SCAN_OPTIONS,
				&gvar) == SR_OK && gvar) {
			g_variant_builder_add(&builder, "{sv}",
					"scan_options", gvar);
			g_variant_unref(gvar);
		}
	} else {
		ret = sr_config_list(driver, sdi, cg, SR_CONF_DEVICE_OPTIONS,
				&gvar_opts);
		if (ret != SR_OK) {
			g_variant_builder_clear(&builder);
			return ret;
		}
		opts = g_variant_get_fixed_array(gvar_opts, &num_opts,
				sizeof(uint32_t));
		for (i = 0; i < num_opts; i++) {
			if (!(opts[i] & SR_CONF_LIST))
				continue;
			key = opts[i] & SR_CONF_MASK;
			kinfo = sr_key_info_get(SR_KEY_CONFIG, key);
			if (!kinfo || !kinfo->id)
				continue;
			dom = NULL;
			if (sr_config_list(driver, sdi, cg, key, &dom) == SR_OK &&
			    dom) {
				g_variant_builder_add(&builder, "{sv}",
						kinfo->id, dom);
				g_variant_unref(dom);
			}
		}
		g_variant_unref(gvar_opts);
	}

	*dict_out = g_variant_ref_sink(g_variant_builder_end(&builder));

	return SR_OK;
}

struct usb_match_key {
	uint16_t vid;
	uint16_t pid;
};

typedef gboolean (*sr_hw_match_pred)(const struct sr_hw_match *matches,
		size_t n, const void *key_data);

static gboolean hw_matches_has_usb(const struct sr_hw_match *matches, size_t n,
		const void *key_data)
{
	const struct usb_match_key *uk;
	size_t i;

	uk = key_data;
	if (!matches || n == 0 || !uk)
		return FALSE;

	for (i = 0; i < n; i++) {
		if ((matches[i].type == SR_HW_MATCH_USB_VID_PID ||
		     matches[i].type == SR_HW_MATCH_USB_SERIAL) &&
		    matches[i].usb_vid == uk->vid &&
		    matches[i].usb_pid == uk->pid)
			return TRUE;
	}

	return FALSE;
}

static gboolean hw_matches_has_scpi_idn(const struct sr_hw_match *matches,
		size_t n, const void *key_data)
{
	const char *idn_reply;
	size_t i;
	GRegex *re;
	GError *err;
	gboolean matched;

	idn_reply = key_data;
	if (!matches || n == 0 || !idn_reply || !*idn_reply)
		return FALSE;

	for (i = 0; i < n; i++) {
		if (matches[i].type != SR_HW_MATCH_SCPI_IDN ||
		    !matches[i].pattern || !*matches[i].pattern)
			continue;

		err = NULL;
		re = g_regex_new(matches[i].pattern, G_REGEX_CASELESS, 0, &err);
		if (!re) {
			sr_warn("Invalid SCPI match pattern '%s': %s.",
				matches[i].pattern,
				err ? err->message : "unknown error");
			if (err)
				g_error_free(err);
			continue;
		}
		matched = g_regex_match(re, idn_reply, 0, NULL);
		g_regex_unref(re);
		if (matched)
			return TRUE;
	}

	return FALSE;
}

static gboolean slot_matches_pred(struct sr_plugin_driver_slot *slot,
		sr_hw_match_pred pred, const void *key_data)
{
	const struct sr_driver_capabilities *eff_caps;

	eff_caps = slot_get_effective_caps(slot);
	if (eff_caps && eff_caps->hw_matches && eff_caps->hw_matches_len > 0)
		return pred(eff_caps->hw_matches,
				eff_caps->hw_matches_len, key_data);

	if (slot->manifest_hw_matches && slot->manifest_hw_matches->len > 0)
		return pred(
			(const struct sr_hw_match *)slot->manifest_hw_matches->data,
			slot->manifest_hw_matches->len, key_data);

	return FALSE;
}

static GSList *drivers_find_matching(struct sr_context *ctx,
		sr_hw_match_pred pred, const void *key_data)
{
	GSList *matches;
	guint i;
	struct sr_dev_driver *drv;
	struct sr_plugin_driver_slot *slot;
	const struct sr_driver_capabilities *eff_caps;

	if (!ctx || !ctx->drivers)
		return NULL;

	matches = NULL;
	for (i = 0; i < ctx->drivers->len; i++) {
		drv = g_ptr_array_index(ctx->drivers, i);
		slot = find_slot_by_drv(ctx, drv);
		if (!slot)
			continue;

		if (slot->is_lazy) {
			if (!slot->manifest_hw_matches ||
			    !pred((const struct sr_hw_match *)
				slot->manifest_hw_matches->data,
				slot->manifest_hw_matches->len, key_data))
				continue;

			if (sr_plugin_driver_ensure_loaded(drv) != SR_OK)
				continue;

			eff_caps = slot_get_effective_caps(slot);
			if (eff_caps &&
			    eff_caps->hw_matches &&
			    eff_caps->hw_matches_len > 0 &&
			    !pred(eff_caps->hw_matches,
				eff_caps->hw_matches_len, key_data))
				continue;

			matches = g_slist_append(matches, drv);
		} else if (slot_matches_pred(slot, pred, key_data)) {
			matches = g_slist_append(matches, drv);
		}
	}

	return matches;
}

/**
 * Find all plugin drivers whose hardware match descriptors claim a USB VID:PID.
 *
 * Inspects manifest match metadata for lazy proxy drivers without calling
 * dlopen() on non-matching plugins; only matching lazy plugins are loaded.
 * Note: Only drivers declaring struct sr_hw_match descriptors (external plugins
 * and `.manifest` sidecars) are matched; legacy compiled-in drivers without
 * declarative match descriptors are not included.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param vid USB Vendor ID (non-zero).
 * @param pid USB Product ID (non-zero).
 *
 * @return Newly allocated GSList of matching struct sr_dev_driver * (caller
 *         must free via g_slist_free(), not the driver structs), or NULL.
 *
 * @since 0.6.0
 */
SR_API GSList *sr_drivers_find_by_usb(struct sr_context *ctx,
		uint16_t vid, uint16_t pid)
{
	struct usb_match_key uk;

	if (!ctx || vid == 0 || pid == 0)
		return NULL;

	uk.vid = vid;
	uk.pid = pid;

	return drivers_find_matching(ctx, hw_matches_has_usb, &uk);
}

/**
 * Find all plugin drivers whose SCPI match descriptors match an `*IDN?` reply.
 *
 * Inspects manifest match metadata for lazy proxy drivers without calling
 * dlopen() on non-matching plugins; only matching lazy plugins are loaded.
 * Note: Only drivers declaring struct sr_hw_match descriptors (external plugins
 * and `.manifest` sidecars) are matched; legacy compiled-in drivers without
 * declarative match descriptors are not included.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param idn_reply SCPI `*IDN?` identification string to match.
 *
 * @return Newly allocated GSList of matching struct sr_dev_driver * (caller
 *         must free via g_slist_free(), not the driver structs), or NULL.
 *
 * @since 0.6.0
 */
SR_API GSList *sr_drivers_find_by_scpi_idn(struct sr_context *ctx,
		const char *idn_reply)
{
	if (!ctx || !idn_reply || !*idn_reply)
		return NULL;

	return drivers_find_matching(ctx, hw_matches_has_scpi_idn, idn_reply);
}

/**
 * Perform targeted auto-scan across currently attached USB devices for drivers
 * providing declarative USB match metadata.
 *
 * Enumerates attached USB VID:PID pairs once via libusb, looks up matching
 * plugin drivers via sr_drivers_find_by_usb(), initializes them if needed,
 * and scans only those drivers. Legacy compiled-in drivers without declarative
 * struct sr_hw_match descriptors are not scanned by this function.
 *
 * @param ctx Pointer to a libsigrok context struct. Must not be NULL.
 * @param[out] devices_out Output GSList of discovered struct sr_dev_inst *
 *             (caller frees the GSList node list via g_slist_free(), not items).
 *
 * @retval SR_OK Success (devices_out may be NULL if no hardware matched).
 * @retval SR_ERR_ARG Invalid arguments.
 * @retval SR_ERR_NA libusb is unavailable.
 * @retval SR_ERR USB enumeration error.
 *
 * @since 0.6.0
 */
SR_API int sr_drivers_scan_usb(struct sr_context *ctx, GSList **devices_out)
{
#ifdef HAVE_LIBUSB_1_0
	libusb_device **devlist;
	struct libusb_device_descriptor des;
	ssize_t cnt, i;
	GArray *vid_pids;
	uint32_t vp;
	guint j;
	gboolean seen;
	GSList *matched, *drivers_to_scan, *devs, *l;
	struct sr_dev_driver *drv;
	uint16_t vid, pid;

	if (!ctx || !devices_out)
		return SR_ERR_ARG;

	*devices_out = NULL;
	if (!ctx->libusb_ctx)
		return SR_ERR_NA;

	cnt = libusb_get_device_list(ctx->libusb_ctx, &devlist);
	if (cnt < 0) {
		sr_err("Failed to retrieve USB device list: %s.",
		       libusb_error_name((int)cnt));
		return SR_ERR;
	}

	vid_pids = g_array_new(FALSE, FALSE, sizeof(uint32_t));
	for (i = 0; i < cnt; i++) {
		if (libusb_get_device_descriptor(devlist[i], &des) != 0)
			continue;
		if (des.idVendor == 0 || des.idProduct == 0)
			continue;
		vp = ((uint32_t)des.idVendor << 16) | des.idProduct;
		seen = FALSE;
		for (j = 0; j < vid_pids->len; j++) {
			if (g_array_index(vid_pids, uint32_t, j) == vp) {
				seen = TRUE;
				break;
			}
		}
		if (!seen)
			g_array_append_val(vid_pids, vp);
	}
	libusb_free_device_list(devlist, 1);

	drivers_to_scan = NULL;
	for (j = 0; j < vid_pids->len; j++) {
		vp = g_array_index(vid_pids, uint32_t, j);
		vid = (uint16_t)(vp >> 16);
		pid = (uint16_t)(vp & 0xffff);
		matched = sr_drivers_find_by_usb(ctx, vid, pid);
		for (l = matched; l; l = l->next) {
			if (!g_slist_find(drivers_to_scan, l->data))
				drivers_to_scan = g_slist_append(
						drivers_to_scan, l->data);
		}
		g_slist_free(matched);
	}
	g_array_free(vid_pids, TRUE);

	for (l = drivers_to_scan; l; l = l->next) {
		drv = l->data;
		if (!drv->context && sr_driver_init(ctx, drv) != SR_OK)
			continue;
		devs = sr_driver_scan(drv, NULL);
		*devices_out = g_slist_concat(*devices_out, devs);
	}
	g_slist_free(drivers_to_scan);

	return SR_OK;
#else
	if (!ctx || !devices_out)
		return SR_ERR_ARG;

	*devices_out = NULL;
	return SR_ERR_NA;
#endif
}

/** @} */
