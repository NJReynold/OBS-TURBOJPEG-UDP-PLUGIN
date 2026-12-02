/*
Organized plugin entry.
This file only handles OBS module registration and dock registration.
*/

#include "udp_stream_dock.hpp"
#include "h264_udp_output.hpp"

extern "C" {
#include <obs-frontend-api.h>
#include <obs-module.h>
}

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-udpjpeg-stream", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Streams OBS video over UDP using TurboJPEG or H.264.";
}

namespace {
constexpr const char *kDockId = "obs_udpjpeg_stream_dock";
UdpStreamDock *g_dock = nullptr;

void SaveCallback(obs_data_t *save_data, bool saving, void *private_data)
{
	auto *dock = static_cast<UdpStreamDock *>(private_data);
	if (!dock)
		return;

	if (saving)
		dock->Save(save_data);
	else
		dock->Load(save_data);
}
}

bool obs_module_load(void)
{
	RegisterH264UdpOutput();
	obs_frontend_push_ui_translation(obs_module_get_string);
	g_dock = new UdpStreamDock();
	const bool added =
		obs_frontend_add_dock_by_id(kDockId, obs_module_text("OBS TURBOJPEG"), g_dock);
	obs_frontend_pop_ui_translation();

	if (!added) {
		delete g_dock;
		g_dock = nullptr;
		blog(LOG_ERROR, "Failed to add OBS UDP JPEG dock");
		return false;
	}

	obs_frontend_add_save_callback(SaveCallback, g_dock);
	blog(LOG_INFO, "obs-udpjpeg-stream loaded");
	return true;
}

void obs_module_unload(void)
{
	if (g_dock) {
		obs_frontend_remove_save_callback(SaveCallback, g_dock);
		obs_frontend_remove_dock(kDockId);
		delete g_dock;
		g_dock = nullptr;
	}

	blog(LOG_INFO, "obs-udpjpeg-stream unloaded");
}
