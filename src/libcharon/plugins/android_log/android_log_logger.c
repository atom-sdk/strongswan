/*
 * Copyright (C) 2010-2012 Tobias Brunner
 *
 * Copyright (C) secunet Security Networks AG
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.  See <http://www.fsf.org/copyleft/gpl.txt>.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 */

#include <string.h>
#include <android/log.h>

#include "android_log_logger.h"

#include <library.h>
#include <daemon.h>
#include <threading/mutex.h>

/**
 * Runtime toggle controlling whether charon log messages are forwarded to the
 * Android logcat.  Defaults to FALSE so tunnel logs stay hidden; it is flipped
 * from Java via CharonVpnService.enableIKELogs() (see charonservice.c, which
 * also gates its own dbg_android() hook on this flag).
 */
bool android_logcat_enabled = FALSE;

/**
 * Runtime log level (verbosity) shared by both Android log sinks.  Defaults to
 * LEVEL_CTRL (1) and is changed from Java via CharonVpnService.setIKELogLevel()
 * through android_log_logger_set_level() below.
 */
int android_logcat_level = LEVEL_CTRL;

typedef struct private_android_log_logger_t private_android_log_logger_t;

/**
 * Single registered logger instance, used to re-register with the bus when the
 * log level changes at runtime (set in android_log_logger_create()).
 */
static private_android_log_logger_t *singleton = NULL;

/**
 * Private data of an android_log_logger_t object
 */
struct private_android_log_logger_t {

	/**
	 * Public interface
	 */
	android_log_logger_t public;

	/**
	 * logging level
	 */
	int level;

	/**
	 * Mutex to ensure multi-line log messages are not torn apart
	 */
	mutex_t *mutex;
};

METHOD(logger_t, log_, void,
	private_android_log_logger_t *this, debug_t group, level_t level,
	int thread, ike_sa_t* ike_sa, const char *message)
{
	int prio = level > 1 ? ANDROID_LOG_DEBUG : ANDROID_LOG_INFO;
	char sgroup[16];
	const char *current = message, *next;
	snprintf(sgroup, sizeof(sgroup), "%N", debug_names, group);
	this->mutex->lock(this->mutex);
	while (TRUE)
	{	/* log each line separately */
		next = strchr(current, '\n');
		if (next == NULL)
		{
			/* tunnel logs are hidden by default; only forward to Android
			 * logcat when enabled at runtime from Java */
			if (android_logcat_enabled)
			{
				__android_log_print(prio, "charon", "%.2d[%s] %s\n",
									thread, sgroup, current);
			}
			break;
		}
		/* tunnel logs are hidden by default; only forward to Android logcat
		 * when enabled at runtime from Java */
		if (android_logcat_enabled)
		{
			__android_log_print(prio, "charon", "%.2d[%s] %.*s\n",
								thread, sgroup, (int)(next - current), current);
		}
		current = next + 1;
	}
	this->mutex->unlock(this->mutex);
}

METHOD(logger_t, get_level, level_t,
	private_android_log_logger_t *this, debug_t group)
{
	return android_logcat_level;
}

/**
 * Described in header.
 */
void android_log_logger_set_level(int level)
{
	android_logcat_level = level;
	if (singleton)
	{	/* re-register the same logger pointer so the bus re-reads get_level()
		 * and recomputes its cached per-group max levels (see bus_t::add_logger) */
		charon->bus->add_logger(charon->bus, &singleton->public.logger);
	}
}

METHOD(android_log_logger_t, destroy, void,
	private_android_log_logger_t *this)
{
	if (singleton == this)
	{
		singleton = NULL;
	}
	this->mutex->destroy(this->mutex);
	free(this);
}

/**
 * Described in header.
 */
android_log_logger_t *android_log_logger_create()
{
	private_android_log_logger_t *this;

	INIT(this,
		.public = {
			.logger = {
				.log = _log_,
				.get_level = _get_level,
			},
			.destroy = _destroy,
		},
		.mutex = mutex_create(MUTEX_TYPE_DEFAULT),
		.level = lib->settings->get_int(lib->settings,
								"%s.plugins.android_log.loglevel", 1, lib->ns),
	);

	/* seed the runtime level from the configured value and remember the
	 * instance so android_log_logger_set_level() can re-register it */
	android_logcat_level = this->level;
	singleton = this;

	return &this->public;
}

