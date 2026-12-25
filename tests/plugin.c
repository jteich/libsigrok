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

#include <config.h>
#include <stdlib.h>
#include <string.h>
#include <check.h>
#include <glib/gstdio.h>
#include <libsigrok/libsigrok.h>
#include "lib.h"

#ifdef _WIN32
#define MODULE_EXT ".dll"
#else
#define MODULE_EXT ".so"
#endif

/* Relative to the build directory, which the testsuite gets run in. */
#define PLUGIN_DIR "tests/.libs"

static char *PLUGIN_A, *PLUGIN_B, *PLUGIN_BUNDLE;
static char *tmpdir;

/* Backslashes are special in manifests. Windows accepts slashes, too. */
static char *use_slashes(char *path)
{
#ifdef _WIN32
	g_strdelimit(path, "\\", '/');
#endif
	return path;
}

static char *plugin_path(const char *name)
{
	char *cwd, *path;

	cwd = g_get_current_dir();
	path = g_strdup_printf("%s/%s/%s%s", cwd, PLUGIN_DIR, name, MODULE_EXT);
	g_free(cwd);

	return use_slashes(path);
}

static void setup(void)
{
	PLUGIN_A = plugin_path("plugin_a");
	PLUGIN_B = plugin_path("plugin_b");
	PLUGIN_BUNDLE = plugin_path("plugin_bundle");

	/* Keep plugins which are installed on the system out of the tests. */
	g_setenv("SIGROK_NO_PLUGINS", "1", TRUE);
	srtest_setup();
	g_unsetenv("SIGROK_NO_PLUGINS");

	tmpdir = g_dir_make_tmp("sr-plugin-test-XXXXXX", NULL);
	ck_assert_msg(tmpdir != NULL, "No temporary directory.");
	use_slashes(tmpdir);
}

static void teardown(void)
{
	GDir *dir;
	const char *name;
	char *path;

	srtest_teardown();

	dir = g_dir_open(tmpdir, 0, NULL);
	while (dir && (name = g_dir_read_name(dir))) {
		path = g_build_filename(tmpdir, name, NULL);
		g_unlink(path);
		g_free(path);
	}
	if (dir)
		g_dir_close(dir);
	g_rmdir(tmpdir);
	g_free(tmpdir);
	tmpdir = NULL;
	g_free(PLUGIN_A);
	g_free(PLUGIN_B);
	g_free(PLUGIN_BUNDLE);
}

/* Copy a plugin to the temporary directory. Returns the copy's path. */
static char *copy_plugin(const char *src, const char *name)
{
	char *data, *path;
	gsize len;

	ck_assert_msg(g_file_get_contents(src, &data, &len, NULL),
		"Cannot read %s.", src);
	path = g_build_filename(tmpdir, name, NULL);
	ck_assert(g_file_set_contents(path, data, len, NULL));
	g_free(data);

	return path;
}

static void write_manifest(const char *driver, const char *library,
	const char *extra)
{
	char *name, *path, *text;

	name = g_strdup_printf("%s.manifest", driver);
	path = g_build_filename(tmpdir, name, NULL);
	text = g_strdup_printf("[Driver]\nName=%s\nLongName=Lazy\n"
		"Library=%s\nABIMajor=1\n%s\n", driver, library, extra);
	ck_assert(g_file_set_contents(path, text, -1, NULL));
	g_free(text);
	g_free(path);
	g_free(name);
}

static void discover(void)
{
	ck_assert_int_eq(sr_plugin_add_search_path(srtest_ctx, tmpdir), SR_OK);
	ck_assert_int_eq(sr_plugin_discover_all(srtest_ctx, NULL), SR_OK);
}

static struct sr_plugin_handle *load(const char *path)
{
	struct sr_plugin_handle *handle;

	handle = NULL;
	ck_assert_int_eq(sr_plugin_load_file(srtest_ctx, path, 0, &handle),
		SR_OK);
	ck_assert(handle != NULL);

	return handle;
}

/* Look up a driver in the registry. In contrast to srtest_driver_get() it's
 * fine when the driver doesn't exist. */
static struct sr_dev_driver *find(const char *name)
{
	struct sr_dev_driver **drivers;

	for (drivers = sr_driver_list(srtest_ctx); *drivers; drivers++) {
		if (!strcmp((*drivers)->name, name))
			return *drivers;
	}

	return NULL;
}

static void check_provider(const char *name, const char *longname)
{
	struct sr_dev_driver *driver;

	driver = find(name);
	ck_assert_msg(driver != NULL, "Driver %s not found.", name);
	ck_assert_str_eq(driver->longname, longname);
}

/* Unloading twice must get rejected, not access the freed handle. */
START_TEST(test_unload_twice)
{
	struct sr_plugin_handle *h1, *h2;

	h1 = load(PLUGIN_A);
	h2 = load(PLUGIN_A);
	ck_assert(h1 == h2);
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, h1), SR_OK);
	ck_assert(find("test-x") == NULL);
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, h2), SR_ERR_ARG);
}
END_TEST

/* Explicitly loading an overridden plugin again must activate it. */
START_TEST(test_reload_promotes)
{
	struct sr_plugin_handle *ha, *hb;
	struct sr_dev_driver *driver;

	ha = load(PLUGIN_A);
	hb = load(PLUGIN_B);
	check_provider("test-x", "Plugin B");
	ck_assert(load(PLUGIN_A) == ha);
	check_provider("test-x", "Plugin A");

	ck_assert_int_eq(sr_driver_resolve(srtest_ctx, PLUGIN_B, 0, &driver),
		SR_OK);
	ck_assert(driver == find("test-x"));
	check_provider("test-x", "Plugin B");

	/* The chain of overridden drivers must remain intact. */
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, hb), SR_OK);
	check_provider("test-x", "Plugin A");
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, ha), SR_OK);
	ck_assert(find("test-x") == NULL);
}
END_TEST

/* The initialized state must follow the active driver. */
START_TEST(test_reload_keeps_init)
{
	struct sr_plugin_handle *ha;

	ha = load(PLUGIN_A);
	load(PLUGIN_B);
	srtest_driver_init(srtest_ctx, find("test-x"));
	load(PLUGIN_A);
	ck_assert(find("test-x")->context != NULL);
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, ha), SR_OK);
	check_provider("test-x", "Plugin B");
	ck_assert(find("test-x")->context != NULL);
}
END_TEST

/* Drivers with devices must not get overridden, nor partially so. */
START_TEST(test_reload_busy)
{
	struct sr_dev_driver *driver;
	GSList *devs;

	load(PLUGIN_BUNDLE);
	load(PLUGIN_A);
	driver = find("test-x");
	srtest_driver_init(srtest_ctx, driver);
	devs = sr_driver_scan(driver, NULL);
	ck_assert_int_eq(g_slist_length(devs), 1);
	g_slist_free(devs);

	ck_assert_int_eq(sr_plugin_load_file(srtest_ctx, PLUGIN_BUNDLE, 0,
		NULL), SR_ERR);
	ck_assert(find("test-x") == driver);
	ck_assert_int_eq(g_slist_length(sr_dev_list(driver)), 1);

	ck_assert_int_eq(sr_dev_clear(driver), SR_OK);
	load(PLUGIN_BUNDLE);
	check_provider("test-x", "Bundle");
}
END_TEST

/* A lazy driver which got overridden must become active, too. */
START_TEST(test_promote_lazy)
{
	write_manifest("test-x", PLUGIN_A, "");
	discover();
	check_provider("test-x", "Lazy");
	load(PLUGIN_B);
	check_provider("test-x", "Plugin B");
	load(PLUGIN_A);
	check_provider("test-x", "Plugin A");
}
END_TEST

/* Drivers of a bundle which initially were skipped must be available later. */
START_TEST(test_bundle_skipped_driver)
{
	struct sr_dev_driver *driver;
	char *path, *spec;

	load(PLUGIN_A);
	path = copy_plugin(PLUGIN_BUNDLE, "bundle" MODULE_EXT);
	discover();
	check_provider("test-x", "Plugin A");
	check_provider("test-y", "Bundle");

	spec = g_strdup_printf("%s#test-x", path);
	ck_assert_int_eq(sr_driver_resolve(srtest_ctx, spec, 0, &driver),
		SR_OK);
	ck_assert(driver == find("test-x"));
	check_provider("test-x", "Bundle");
	g_free(spec);
	g_free(path);
}
END_TEST

/* Backslashes in manifests must be doubled. */
START_TEST(test_scpi_match)
{
	GSList *l;

	write_manifest("test-x", PLUGIN_A, "SCPIMatches=^ACME,DS\\\\d+");
	discover();
	ck_assert(sr_drivers_find_by_scpi_idn(srtest_ctx, "ACME,FOO") == NULL);
	l = sr_drivers_find_by_scpi_idn(srtest_ctx, "ACME,DS1054");
	ck_assert_int_eq(g_slist_length(l), 1);
	g_slist_free(l);
}
END_TEST

static int warnings;

static int count_warnings(void *cb_data, int loglevel, const char *format,
	va_list args)
{
	(void)cb_data;
	(void)format;
	(void)args;

	if (loglevel == SR_LOG_WARN)
		warnings++;

	return SR_OK;
}

/* Malformed or unknown manifest values must not get dropped silently. */
START_TEST(test_manifest_warnings)
{
	int loglevel;

	write_manifest("test-x", PLUGIN_A, "SCPIMatches=^ACME,DS\\d+\n"
		"Classes=logic-analyzer;bogus;\nScanOptions=conn;bogus;");
	warnings = 0;
	/* Without fork(), other tests' log level remains in effect. */
	loglevel = sr_log_loglevel_get();
	sr_log_loglevel_set(SR_LOG_WARN);
	sr_log_callback_set(count_warnings, NULL);
	discover();
	sr_log_callback_set_default();
	sr_log_loglevel_set(loglevel);
	ck_assert_int_eq(warnings, 3);
	ck_assert(find("test-x") != NULL);
}
END_TEST

/* A new context must not touch built-in drivers in use by another one. */
START_TEST(test_two_contexts)
{
	struct sr_context *ctx2;
	struct sr_dev_driver *driver;
	char *text, *path;

	if (!(driver = find("demo")))
		return;
	srtest_driver_init(srtest_ctx, driver);

	text = g_strdup_printf("[Driver]\nName=demo\nLongName=Lazy\n"
		"Library=%s\nABIMajor=1\n", PLUGIN_A);
	path = g_build_filename(tmpdir, "demo.manifest", NULL);
	ck_assert(g_file_set_contents(path, text, -1, NULL));
	g_free(path);
	g_free(text);

	ck_assert_int_eq(sr_init(&ctx2), SR_OK);
	ck_assert_int_eq(sr_plugin_add_search_path(ctx2, tmpdir), SR_OK);
	ck_assert_int_eq(sr_plugin_discover_all(ctx2, NULL), SR_OK);
	ck_assert(driver->context != NULL);
	ck_assert_int_eq(sr_exit(ctx2), SR_OK);
	ck_assert(driver->context != NULL);
}
END_TEST

/* Cached name pointers must survive loading the library. */
START_TEST(test_cached_longname)
{
	struct sr_dev_driver *driver;
	const char *longname;

	write_manifest("test-x", PLUGIN_A, "");
	discover();
	driver = find("test-x");
	longname = driver->longname;
	srtest_driver_init(srtest_ctx, driver);
	ck_assert_str_eq(driver->longname, "Plugin A");
	ck_assert_str_eq(longname, "Lazy");
}
END_TEST

/* A lazy driver must take over the initialized state when overriding. */
START_TEST(test_lazy_override_keeps_init)
{
	struct sr_dev_driver *driver;
	struct sr_plugin_handle *handle;
	GSList *devs;
	char *path;

	/* Let the first driver have a lower priority than the second one. */
	path = copy_plugin(PLUGIN_B, "b" MODULE_EXT);
	g_setenv("SIGROK_DRIVER_PATH", tmpdir, TRUE);
	ck_assert_int_eq(sr_plugin_discover_all(srtest_ctx, NULL), SR_OK);
	g_unsetenv("SIGROK_DRIVER_PATH");
	check_provider("test-x", "Plugin B");
	srtest_driver_init(srtest_ctx, find("test-x"));

	write_manifest("test-x", PLUGIN_A, "");
	discover();
	driver = find("test-x");
	ck_assert_str_eq(driver->longname, "Plugin A");
	devs = sr_driver_scan(driver, NULL);
	ck_assert_int_eq(g_slist_length(devs), 1);
	g_slist_free(devs);
	ck_assert_int_eq(sr_dev_clear(driver), SR_OK);

	handle = load(PLUGIN_A);
	ck_assert_int_eq(sr_plugin_unload(srtest_ctx, handle), SR_OK);
	check_provider("test-x", "Plugin B");
	ck_assert(find("test-x")->context != NULL);
	g_free(path);
}
END_TEST

/* When the library is broken, the previous driver must remain in place. */
START_TEST(test_lazy_override_failure)
{
	struct sr_dev_driver *driver;
	char *path;

	path = copy_plugin(PLUGIN_B, "b" MODULE_EXT);
	g_setenv("SIGROK_DRIVER_PATH", tmpdir, TRUE);
	ck_assert_int_eq(sr_plugin_discover_all(srtest_ctx, NULL), SR_OK);
	g_unsetenv("SIGROK_DRIVER_PATH");
	driver = find("test-x");
	srtest_driver_init(srtest_ctx, driver);
	g_free(path);

	path = g_build_filename(tmpdir, "broken.bin", NULL);
	ck_assert(g_file_set_contents(path, "junk", -1, NULL));
	write_manifest("test-x", use_slashes(path), "");
	g_free(path);
	discover();
	ck_assert(find("test-x") == driver);
	ck_assert(driver->context != NULL);
}
END_TEST

/* Paths may contain '#'. Bare names must not search system directories. */
START_TEST(test_resolve_paths)
{
	struct sr_dev_driver *driver;
	char *path, *spec;

	path = copy_plugin(PLUGIN_BUNDLE, "a#b" MODULE_EXT);
	ck_assert_int_eq(sr_driver_resolve(srtest_ctx, path, 0, &driver),
		SR_OK);
	ck_assert_str_eq(driver->name, "test-x");
	spec = g_strdup_printf("%s#test-y", path);
	ck_assert_int_eq(sr_driver_resolve(srtest_ctx, spec, 0, &driver),
		SR_OK);
	ck_assert_str_eq(driver->name, "test-y");
	g_free(spec);
	spec = g_strdup_printf("%s#nope", path);
	ck_assert_int_eq(sr_driver_resolve(srtest_ctx, spec, 0, &driver),
		SR_ERR_ARG);
	g_free(spec);
	g_free(path);

	ck_assert_int_eq(sr_driver_resolve(srtest_ctx,
		"no-such-plugin" MODULE_EXT, 0, &driver), SR_ERR);
}
END_TEST

/* Different spellings of a path must yield the same plugin. */
START_TEST(test_path_spelling)
{
	struct sr_plugin_handle *handle;
	char *path, *dir, *other;

	/* "\303\244" is a small letter a with diaeresis in UTF-8. */
	path = copy_plugin(PLUGIN_A, "Pl\303\244gin" MODULE_EXT);
	handle = load(path);
	dir = g_path_get_basename(tmpdir);
	other = g_strdup_printf("%s/../%s/./Pl\303\244gin" MODULE_EXT,
		tmpdir, dir);
	ck_assert(load(other) == handle);
	g_free(other);
#ifdef _WIN32
	other = g_strdup_printf("%s\\pL\303\244GIN.DLL", tmpdir);
	ck_assert(load(other) == handle);
	g_free(other);
#endif
	g_free(dir);
	g_free(path);
}
END_TEST

/* SR_PLUGIN_LOAD_NO_OVERRIDE must not change active drivers. */
START_TEST(test_no_override)
{
	load(PLUGIN_A);
	load(PLUGIN_B);
	ck_assert_int_eq(sr_plugin_load_file(srtest_ctx, PLUGIN_A,
		SR_PLUGIN_LOAD_NO_OVERRIDE, NULL), SR_ERR);
	check_provider("test-x", "Plugin B");
	ck_assert_int_eq(sr_plugin_load_file(srtest_ctx, PLUGIN_B,
		SR_PLUGIN_LOAD_NO_OVERRIDE, NULL), SR_OK);
	check_provider("test-x", "Plugin B");
}
END_TEST

Suite *suite_plugin(void)
{
	Suite *s;
	TCase *tc;

	s = suite_create("plugin");

	tc = tcase_create("loader");
	tcase_add_checked_fixture(tc, setup, teardown);
	tcase_add_test(tc, test_unload_twice);
	tcase_add_test(tc, test_reload_promotes);
	tcase_add_test(tc, test_reload_keeps_init);
	tcase_add_test(tc, test_reload_busy);
	tcase_add_test(tc, test_promote_lazy);
	tcase_add_test(tc, test_bundle_skipped_driver);
	tcase_add_test(tc, test_scpi_match);
	tcase_add_test(tc, test_manifest_warnings);
	tcase_add_test(tc, test_two_contexts);
	tcase_add_test(tc, test_cached_longname);
	tcase_add_test(tc, test_lazy_override_keeps_init);
	tcase_add_test(tc, test_lazy_override_failure);
	tcase_add_test(tc, test_resolve_paths);
	tcase_add_test(tc, test_path_spelling);
	tcase_add_test(tc, test_no_override);
	suite_add_tcase(s, tc);

	return s;
}
