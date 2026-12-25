#pragma once
// Windows: the display's scale from the system settings, for tests on a machine of their own. There is no public call
// for it: these are the two the settings app uses (DISPLAYCONFIG_DEVICE_INFO types -3 and -4).
#include <windows.h>

#include <cstdio>
#include <iterator>
#include <vector>

// false: not possible here, for example because the display is too small for that scale
inline bool setDisplayScale(int percent) {
	DEVMODEW mode{};
	mode.dmSize = sizeof(mode);
	mode.dmPelsWidth = 1920, mode.dmPelsHeight = 1080;
	mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
	const LONG resolution = ChangeDisplaySettingsW(&mode, 0);

	UINT32 paths = 0, modes = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return false;
	std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
	std::vector<DISPLAYCONFIG_MODE_INFO> modeInfo(modes);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, modeInfo.data(), nullptr) != ERROR_SUCCESS || !paths) return false;

	struct Get {
		DISPLAYCONFIG_DEVICE_INFO_HEADER header;
		INT32 min, current, max; // steps from the recommended scale
	} get{};
	get.header = {DISPLAYCONFIG_DEVICE_INFO_TYPE(-3), sizeof(get), path[0].sourceInfo.adapterId, path[0].sourceInfo.id};
	const LONG got = DisplayConfigGetDeviceInfo(&get.header);
	static const int steps[] = {100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};
	int wanted = 0;
	while (wanted < int(std::size(steps)) && steps[wanted] != percent) ++wanted;
	struct Set {
		DISPLAYCONFIG_DEVICE_INFO_HEADER header;
		INT32 step;
	} set{};
	set.header = {DISPLAYCONFIG_DEVICE_INFO_TYPE(-4), sizeof(set), path[0].sourceInfo.adapterId, path[0].sourceInfo.id};
	set.step = wanted + get.min; // `min` is 100 %
	const bool possible = got == ERROR_SUCCESS && set.step <= get.max;
	const LONG done = possible ? DisplayConfigSetDeviceInfo(&set.header) : -1;
	std::fprintf(stderr, "display scale %d %%: resolution %ld (%dx%d), read %ld (steps %d..%d, now %d), set %ld\n", percent, resolution,
	             GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), got, get.min, get.max, get.current, done);
	return done == ERROR_SUCCESS;
}
