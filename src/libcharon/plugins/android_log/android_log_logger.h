/*
 * Copyright (C) 2010 Tobias Brunner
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

/**
 * @defgroup android_log_logger android_log_logger
 * @{ @ingroup android_log
 */

#ifndef ANDROID_LOG_LOGGER_H_
#define ANDROID_LOG_LOGGER_H_

#include <bus/bus.h>

typedef struct android_log_logger_t android_log_logger_t;

/**
 * Android specific logger.
 */
struct android_log_logger_t {

	/**
	 * Implements logger_t interface
	 */
	logger_t logger;

	/**
	 * Destroy the logger.
	 */
	void (*destroy)(android_log_logger_t *this);

};

/**
 * Create an Android specific logger instance.
 *
 * @return			logger instance
 */
android_log_logger_t *android_log_logger_create();

/**
 * Set the runtime log level (verbosity) and re-register the logger with the bus
 * so the new level takes effect immediately for subsequent messages.
 *
 * Intended to be driven from Java via CharonVpnService.setIKELogLevel().  Safe
 * to call after the android-log plugin has been loaded; a no-op (bar updating
 * the shared level) if no logger instance has been created yet.
 *
 * @param level		new log level (LEVEL_SILENT..LEVEL_PRIVATE, i.e. -1..4)
 */
void android_log_logger_set_level(int level);

#endif /** ANDROID_LOG_LOGGER_H_ @}*/
