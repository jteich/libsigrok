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

#ifndef LIBSIGROK_DRIVER_PLUGIN_H
#define LIBSIGROK_DRIVER_PLUGIN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file
 *
 * Runtime-loadable hardware driver plugin ABI definitions.
 */

/** Plugin ABI major version (incremented on breaking ABI changes). */
#define SR_PLUGIN_ABI_MAJOR 1

/** Plugin ABI minor version (incremented on backward-compatible additions). */
#define SR_PLUGIN_ABI_MINOR 0

/** Name of the single entry-point symbol exported by external driver plugins. */
#define SR_PLUGIN_ENTRY_SYMBOL "sr_plugin_query"

/** Symbol export macro for a plugin's sr_plugin_query() entry point. */
#ifndef SR_PLUGIN_EXPORT
#if defined(_WIN32)
#  define SR_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) && (__GNUC__ >= 4)
#  define SR_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#  define SR_PLUGIN_EXPORT
#endif
#endif

/** Flags controlling runtime plugin loading behavior. */
enum sr_plugin_load_flags {
	/** Default behavior: immediate symbol binding, overrides lower/equal driver. */
	SR_PLUGIN_LOAD_DEFAULT     = 0,
	/** Resolve plugin symbols lazily (G_MODULE_BIND_LAZY) where supported. */
	SR_PLUGIN_LOAD_LAZY        = (1U << 0),
	/** Fail instead of overriding an already-registered driver of the same name. */
	SR_PLUGIN_LOAD_NO_OVERRIDE = (1U << 1),
};

/** Opaque handle representing a dynamically loaded driver plugin module. */
struct sr_plugin_handle;

/** Forward declaration of the versioned host callback vtable (driver-sdk.h). */
struct sr_host_api;

/** Minimal ABI header at the start of struct sr_host_api. */
struct sr_host_api_header {
	uint32_t struct_size;
	uint16_t abi_major;
	uint16_t abi_minor;
};

/** Transport buses a driver can operate over. */
enum sr_transport_flags {
	SR_TRANSPORT_NONE   = 0,
	SR_TRANSPORT_SERIAL = (1U << 0),
	SR_TRANSPORT_USB    = (1U << 1),
	SR_TRANSPORT_HID    = (1U << 2),
	SR_TRANSPORT_SCPI   = (1U << 3),
	SR_TRANSPORT_TCP    = (1U << 4),
	SR_TRANSPORT_MODBUS = (1U << 5),
	SR_TRANSPORT_BT     = (1U << 6),
};

/** Behavioral feature flags queryable without opening hardware. */
enum sr_driver_feature_flags {
	SR_DRV_FEAT_CONTINUOUS   = (1U << 0),
	SR_DRV_FEAT_FRAME_LIMIT  = (1U << 1),
	SR_DRV_FEAT_HW_TRIGGER   = (1U << 2),
	SR_DRV_FEAT_SW_TRIGGER   = (1U << 3),
	SR_DRV_FEAT_FIRMWARE_REQ = (1U << 4),
	SR_DRV_FEAT_HOTPLUG      = (1U << 5),
};

/** Declarative hardware auto-detection rule type. */
enum sr_hw_match_type {
	SR_HW_MATCH_NONE = 0,
	SR_HW_MATCH_USB_VID_PID,
	SR_HW_MATCH_USB_SERIAL,
	SR_HW_MATCH_SCPI_IDN,
};

/** Declarative hardware match entry (USB VID:PID, SCPI *IDN? pattern, etc.). */
struct sr_hw_match {
	enum sr_hw_match_type type;
	uint16_t usb_vid;
	uint16_t usb_pid;
	const char *pattern;
	const char *model_hint;
};

/** Static description of a channel group template exposed by a driver. */
struct sr_cg_capability {
	const char *name;
	int channel_type;
	uint32_t max_channels;
	const uint32_t *cg_options;
	size_t cg_options_len;
};

/** Static and queryable capability descriptor for a device driver. */
struct sr_driver_capabilities {
	uint32_t struct_size;
	const char *driver_name;
	const char *longname;
	const char *driver_version;
	const char *author;
	const char *license;
	const char *plugin_path;

	uint32_t transport_flags;
	uint32_t feature_flags;

	const uint32_t *device_classes;
	size_t device_classes_len;

	const uint32_t *scan_options;
	size_t scan_options_len;

	const uint32_t *device_options;
	size_t device_options_len;

	const struct sr_cg_capability *channel_groups;
	size_t channel_groups_len;

	const int32_t *trigger_matches;
	size_t trigger_matches_len;

	const struct sr_hw_match *hw_matches;
	size_t hw_matches_len;
};

/** Descriptor returned by an external plugin's sr_plugin_query() entry point. */
struct sr_plugin_descriptor {
	uint32_t struct_size;
	uint16_t abi_major;
	uint16_t abi_minor;
	const char *plugin_id;

	struct sr_dev_driver *const *drivers;
	size_t num_drivers;

	const struct sr_driver_capabilities *const *capabilities;

	int (*module_onload)(const struct sr_host_api *host);
	void (*module_onunload)(void);
};

/** Signature of the entry symbol exported by every plugin shared library. */
typedef const struct sr_plugin_descriptor *(*sr_plugin_query_fn)(
	uint16_t host_abi_major,
	uint16_t host_abi_minor,
	const struct sr_host_api *host);

#ifdef __cplusplus
}
#endif

#endif
