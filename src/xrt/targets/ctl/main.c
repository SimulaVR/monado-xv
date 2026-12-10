// Copyright 2020-2023, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Small cli application to control IPC service.
 * @author Pete Black <pblack@collabora.com>
 * @ingroup ipc
 */

#include "util/u_file.h"

#include "client/ipc_client.h"
#include "client/ipc_client_connection.h"

#include "ipc_client_generated.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <string.h>


#define P(...) fprintf(stdout, __VA_ARGS__)
#define PE(...) fprintf(stderr, __VA_ARGS__)

typedef enum op_mode
{
	MODE_GET,
	MODE_SET_PRIMARY,
	MODE_SET_FOCUSED,
	MODE_TOGGLE_IO,
	MODE_RECENTER,
	MODE_APP_TIME,
} op_mode_t;


int
get_mode(struct ipc_connection *ipc_c)
{
	struct ipc_client_list clients;

	xrt_result_t r;

	r = ipc_call_system_get_clients(ipc_c, &clients);
	if (r != XRT_SUCCESS) {
		PE("Failed to get client list.\n");
		exit(1);
	}

	P("Clients:\n");
	for (uint32_t i = 0; i < clients.id_count; i++) {
		uint32_t id = clients.ids[i];

		struct ipc_app_state cs;
		r = ipc_call_system_get_client_info(ipc_c, id, &cs);
		if (r != XRT_SUCCESS) {
			PE("Failed to get client info for client %d.\n", id);
			return 1;
		}

		P("\tid: %d"
		  "\tact: %d"
		  "\tdisp: %d"
		  "\tfoc: %d"
		  "\tio: %d"
		  "\tovly: %d"
		  "\tz: %d"
		  "\tpid: %d"
		  "\t%s\n",
		  clients.ids[i],     //
		  cs.session_active,  //
		  cs.session_visible, //
		  cs.session_focused, //
		  cs.io_active,       //
		  cs.session_overlay, //
		  cs.z_order,         //
		  cs.pid,             //
		  cs.info.application_name);
	}

	P("\nDevices:\n");
	for (uint32_t i = 0; i < ipc_c->ism->isdev_count; i++) {
		struct ipc_shared_device *isdev = &ipc_c->ism->isdevs[i];
		P("\tid: %d"
		  "\tname: %d"
		  "\t\"%s\"\n",
		  i,           //
		  isdev->name, //
		  isdev->str); //
	}

	return 0;
}

int
set_primary(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_set_primary_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to set active client to %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
set_focused(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_set_focused_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to set focused client to %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
toggle_io(struct ipc_connection *ipc_c, int client_id)
{
	xrt_result_t r;

	r = ipc_call_system_toggle_io_client(ipc_c, client_id);
	if (r != XRT_SUCCESS) {
		PE("Failed to toggle io for client %d.\n", client_id);
		return 1;
	}

	return 0;
}

int
recenter_local_spaces(struct ipc_connection *ipc_c)
{
	xrt_result_t r;

	r = ipc_call_space_recenter_local_spaces(ipc_c);
	if (r != XRT_SUCCESS) {
		PE("Failed to recenter local spaces.\n");
		return 1;
	}

	return 0;
}
/* A PID selector lets an application target its own session across restarts. */
static int
app_time(struct ipc_connection *conn, uint32_t target, bool by_pid, float requested_ms, bool relative, bool toggle)
{
	if (by_pid) {
		struct ipc_client_list list;
		if (ipc_call_system_get_clients(conn, &list) != XRT_SUCCESS) return 1;
		uint32_t match = 0;
		for (uint32_t i = 0; i < list.id_count; ++i) {
			struct ipc_app_state state;
			if (ipc_call_system_get_client_info(conn, list.ids[i], &state) == XRT_SUCCESS &&
			    state.pid == target && state.session_active) {
				if (match != 0) return 1;
				match = list.ids[i];
			}
		}
		target = match;
	}
	float actual = 0;
	if (!target) {
		PE("No active client matches the requested target.\n");
		return 1;
	}
	xrt_result_t ret = toggle ? ipc_call_system_toggle_min_app_time_ms(conn, target, &actual)
	                          : ipc_call_system_min_app_time_ms(conn, target, requested_ms, relative, &actual);
	if (ret != XRT_SUCCESS) {
		PE("No live pacing control for the selected client.\n");
		return 1;
	}
	P("%.9g\n", actual);
	return 0;
}

int
main(int argc, char *argv[])
{
	op_mode_t op_mode = MODE_GET;

	// parse arguments
	int c;
	int s_val = 0;

	uint32_t target = 0;
	bool by_pid = false;
	float requested_ms = 0;
	bool get_time = argc > 1 && strcmp(argv[1], "--get-min-app-time-ms") == 0;
	bool set_time = argc > 1 && strcmp(argv[1], "--set-min-app-time-ms") == 0;
	bool relative = argc > 1 && strcmp(argv[1], "--adjust-min-app-time-ms") == 0;
	bool toggle = argc > 1 && strcmp(argv[1], "--toggle-min-app-time-ms") == 0;
	if (get_time || set_time || relative || toggle) {
		if (argc != ((set_time || relative) ? 4 : 3)) {
			PE("Expected a client ID (or pid:PID) and, for set, milliseconds.\n");
			return 1;
		}
		by_pid = strncmp(argv[2], "pid:", 4) == 0;
		const char *id = argv[2] + (by_pid ? 4 : 0);
		char *end;
		errno = 0;
		unsigned long n = strtoul(id, &end, 10);
		if (errno || !isdigit((unsigned char)*id) || *end || !n || n > INT_MAX) {
			PE("Invalid client ID or PID.\n");
			return 1;
		}
		target = (uint32_t)n;
		if (set_time || relative) {
			requested_ms = strtof(argv[3], &end);
			if (end == argv[3] || *end || !(requested_ms >= (relative ? -120 : 1) && requested_ms <= 120)) {
				PE("Expected a floor in [1,120] ms or an adjustment in [-120,120] ms.\n");
				return 1;
			}
		}
		op_mode = MODE_APP_TIME;
		optind = argc;
	}
	opterr = 0;
	while ((c = getopt(argc, argv, "p:f:i:c")) != -1) {
		switch (c) {
		case 'p':
			s_val = atoi(optarg);
			op_mode = MODE_SET_PRIMARY;
			break;
		case 'f':
			s_val = atoi(optarg);
			op_mode = MODE_SET_FOCUSED;
			break;
		case 'i':
			s_val = atoi(optarg);
			op_mode = MODE_TOGGLE_IO;
			break;
		case 'c': op_mode = MODE_RECENTER; break;
		case '?':
			if (optopt == 's') {
				PE("Option -s requires an id to set.\n");
			} else if (isprint(optopt)) {
				PE("Option `-%c' unknown. Usage:\n", optopt);
				PE("    --get-min-app-time-ms <id> | --set-min-app-time-ms <id> <ms> | --adjust-min-app-time-ms <id> <delta>\n");
				PE("    --toggle-min-app-time-ms <id>: Toggle between the startup floor and 1 ms\n");
				PE("    -c: Recenter local spaces\n");
				PE("    -f <id>: Set focused client\n");
				PE("    -p <id>: Set primary client\n");
				PE("    -i <id>: Toggle whether client receives input\n");
			} else {
				PE("Option `\\x%x' unknown.\n", optopt);
			}
			exit(1);
		default: exit(0);
		}
	}

	// Connection struct on the stack, super simple.
	struct ipc_connection ipc_c = {0};

	struct xrt_instance_info info = {
	    .application_name = "monado-ctl",
	};

	xrt_result_t xret = ipc_client_connection_init(&ipc_c, U_LOGGING_INFO, &info);
	if (xret != XRT_SUCCESS) {
		U_LOG_E("ipc_client_connection_init: %u", xret);
		return -1;
	}

	switch (op_mode) {
	case MODE_APP_TIME: return app_time(&ipc_c, target, by_pid, requested_ms, relative, toggle);
	case MODE_GET: exit(get_mode(&ipc_c)); break;
	case MODE_SET_PRIMARY: exit(set_primary(&ipc_c, s_val)); break;
	case MODE_SET_FOCUSED: exit(set_focused(&ipc_c, s_val)); break;
	case MODE_TOGGLE_IO: exit(toggle_io(&ipc_c, s_val)); break;
	case MODE_RECENTER: exit(recenter_local_spaces(&ipc_c)); break;
	default: P("Unrecognised operation mode.\n"); exit(1);
	}

	return 0;
}
