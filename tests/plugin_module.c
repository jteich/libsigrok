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

/*
 * Minimal driver plugin for the tests in tests/plugin.c. It gets built several
 * times, with different TEST_LONGNAME values. With TEST_BUNDLE defined it
 * provides a second driver.
 */

#include <libsigrok/driver-plugin.h>
#include <libsigrok/driver-sdk.h>

#define LOG_PREFIX "test-plugin"

SR_SDK_DECLARE_HOST();

SR_PLUGIN_EXPORT const struct sr_plugin_descriptor *sr_plugin_query(
	uint16_t host_abi_major, uint16_t host_abi_minor,
	const struct sr_host_api *host);

static const uint32_t scanopts[] = {
	SR_CONF_CONN,
};

static const uint32_t drvopts[] = {
	SR_CONF_LOGIC_ANALYZER,
};

static const uint32_t devopts[] = {
	SR_CONF_CONTINUOUS,
};

static GSList *scan(struct sr_dev_driver *di, GSList *options)
{
	struct sr_dev_inst *sdi;

	(void)options;

	sdi = sr_sdk_host->dev_inst_new();
	sr_sdk_host->dev_inst_set_meta(sdi, "Test", TEST_LONGNAME,
		NULL, NULL, NULL);
	sr_sdk_host->channel_new(sdi, 0, SR_CHANNEL_LOGIC, TRUE, "D0");

	return sr_sdk_std_scan_complete(di, g_slist_append(NULL, sdi));
}

static int config_set(uint32_t key, GVariant *data,
	const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	(void)key;
	(void)data;
	(void)sdi;
	(void)cg;

	return SR_ERR_NA;
}

static int config_list(uint32_t key, GVariant **data,
	const struct sr_dev_inst *sdi, const struct sr_channel_group *cg)
{
	return STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts);
}

#define TEST_DRIVER(var, drvname) \
	static struct sr_dev_driver var = { \
		.name = drvname, \
		.longname = TEST_LONGNAME, \
		.api_version = 1, \
		.init = sr_sdk_std_init, \
		.cleanup = sr_sdk_std_cleanup, \
		.scan = scan, \
		.dev_list = sr_sdk_std_dev_list, \
		.dev_clear = sr_sdk_std_dev_clear, \
		.config_set = config_set, \
		.config_list = config_list, \
		.dev_open = sr_sdk_std_dummy_dev_open, \
		.dev_close = sr_sdk_std_dummy_dev_close, \
		.dev_acquisition_start = sr_sdk_std_dummy_dev_acquisition_start, \
		.dev_acquisition_stop = sr_sdk_std_dummy_dev_acquisition_stop, \
	}

TEST_DRIVER(driver_x, "test-x");
#ifdef TEST_BUNDLE
TEST_DRIVER(driver_y, "test-y");
#endif

static struct sr_dev_driver *const drivers[] = {
	&driver_x,
#ifdef TEST_BUNDLE
	&driver_y,
#endif
};

static const struct sr_plugin_descriptor plugin_desc = {
	.struct_size = sizeof(struct sr_plugin_descriptor),
	.abi_major = SR_PLUGIN_ABI_MAJOR,
	.abi_minor = SR_PLUGIN_ABI_MINOR,
	.plugin_id = "test-plugin",
	.drivers = drivers,
	.num_drivers = ARRAY_SIZE(drivers),
	.module_onload = sr_sdk_bind_host,
};

SR_PLUGIN_EXPORT const struct sr_plugin_descriptor *sr_plugin_query(
	uint16_t host_abi_major, uint16_t host_abi_minor,
	const struct sr_host_api *host)
{
	(void)host_abi_minor;
	(void)host;

	return (host_abi_major == SR_PLUGIN_ABI_MAJOR) ? &plugin_desc : NULL;
}
