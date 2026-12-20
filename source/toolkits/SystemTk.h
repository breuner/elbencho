// SPDX-FileCopyrightText: 2020-2025 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_SYSTEMTK_H_
#define TOOLKITS_SYSTEMTK_H_

#include <cstdint>
#include <string>

/**
 * Toolkit for system functions.
 */
class SystemTk
{
	public:
        static std::string getCurrentDateYYYYMMDD();
        static std::string getHostName();
		static std::string getUsername();
        static uint64_t raiseOpenFilesLimit();

	private:
		SystemTk() {}
};



#endif /* TOOLKITS_SYSTEMTK_H_ */
