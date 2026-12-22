#include "station-state.hpp"

#include <obs-module.h>
#include <obs.hpp>
#include <util/platform.h>
#include <QByteArray>
#include <cstdlib>

namespace station {

static std::string ConfigFile()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *path = obs_module_config_path("station.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

static std::string GetStr(obs_data_t *d, const char *key, const std::string &def)
{
	return obs_data_has_user_value(d, key) ? obs_data_get_string(d, key) : def;
}

static int GetInt(obs_data_t *d, const char *key, int def)
{
	return obs_data_has_user_value(d, key) ? (int)obs_data_get_int(d, key) : def;
}

static bool GetBool(obs_data_t *d, const char *key, bool def)
{
	return obs_data_has_user_value(d, key) ? obs_data_get_bool(d, key) : def;
}

bool LoadState(Schedule &schedule, StationSettings &s)
{
	const std::string path = ConfigFile();
	if (path.empty()) {
		return false;
	}

	OBSDataAutoRelease root = obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!root) {
		if (os_file_exists(path.c_str()) || os_file_exists((path + ".bak").c_str())) return false;
		root = obs_data_create();
	}

	schedule.entries.clear();
	OBSDataArrayAutoRelease slotArray = obs_data_get_array(root, "slots");
	const size_t count = slotArray ? obs_data_array_count(slotArray) : 0;
	for (size_t i = 0; i < count; i++) {
		OBSDataAutoRelease item = obs_data_array_item(slotArray, i);
		Slot slot;
		slot.id = obs_data_get_string(item, "id");
		slot.title = obs_data_get_string(item, "title");
		slot.startMinute = (int)obs_data_get_int(item, "start_minute");
		slot.durationMinutes = (int)obs_data_get_int(item, "duration_minutes");
		slot.weekdays = (uint8_t)(obs_data_get_int(item, "weekdays") & kEveryDay);
		const char *date = obs_data_get_string(item, "date");
		if (date && *date) {
			slot.date = ParseDate(date);
		}
		const int kind = (int)obs_data_get_int(item, "kind");
		slot.kind = (kind >= 0 && kind < kSlotKindCount) ? (SlotKind)kind : SlotKind::Scene;
		slot.target = obs_data_get_string(item, "target");
		slot.targetUuid = obs_data_get_string(item, "target_uuid");
		slot.loop = GetBool(item, "loop", true);
		slot.enabled = GetBool(item, "enabled", true);
		if (slot.id.empty() || schedule.Find(slot.id)) {
			slot.id = schedule.GenerateId();
		}
		schedule.entries.push_back(std::move(slot));
	}

	const StationSettings def;
 OBSDataArrayAutoRelease media = obs_data_get_array(root, "media_library");
 s.mediaLibrary.clear();
 for (size_t i = 0; media && i < obs_data_array_count(media); ++i) {
  OBSDataAutoRelease item = obs_data_array_item(media, i);
  const char *path = obs_data_get_string(item, "path");
  if (path && *path) s.mediaLibrary.emplace_back(path);
 }
 s.restoreOutputs = GetBool(root, "restore_outputs", false);
 s.desiredOutputs = GetInt(root, "desired_outputs", 0) & 15;
 s.fallbackUuid = GetStr(root, "fallback_uuid", "");
	s.automationEnabled = GetBool(root, "automation_enabled", def.automationEnabled);
	s.fallbackScene = GetStr(root, "fallback_scene", def.fallbackScene);
	s.releaseManualAtNextSlot = GetBool(root, "release_manual_at_next_slot", def.releaseManualAtNextSlot);
	s.radioMonitoring = GetBool(root, "radio_monitoring", def.radioMonitoring);
	s.videoKbps = GetInt(root, "video_kbps", def.videoKbps);
	s.audioKbps = GetInt(root, "audio_kbps", def.audioKbps);
	s.hardwareEncoder = GetBool(root, "hardware_encoder", def.hardwareEncoder);
	s.receiverUrl = GetStr(root, "receiver_url", def.receiverUrl);
	s.receiverPassphrase = GetStr(root, "receiver_passphrase", def.receiverPassphrase);
	s.receiverRequiresPassphrase = GetBool(root, "receiver_requires_passphrase", !s.receiverPassphrase.empty());
	s.hlsFolder = GetStr(root, "hls_folder", def.hlsFolder);
	s.hlsPort = GetInt(root, "hls_port", def.hlsPort);
	s.hlsLanAccess = GetBool(root, "hls_lan_access", def.hlsLanAccess);
	s.youtubeServer = GetStr(root, "youtube_server", def.youtubeServer);
	s.youtubeKey = GetStr(root, "youtube_key", def.youtubeKey);
	s.facebookServer = GetStr(root, "facebook_server", def.facebookServer);
	s.facebookKey = GetStr(root, "facebook_key", def.facebookKey);
	/* Unattended launches can supply credentials without writing them to JSON. */
 auto secret = [](const char *name, std::string &value) {
  const QByteArray env = qgetenv(name);
  if (!env.isNull()) value = env.toStdString();
 };
 secret("STATION_SRT_PASSPHRASE", s.receiverPassphrase);
 secret("STATION_YOUTUBE_KEY", s.youtubeKey);
 secret("STATION_FACEBOOK_KEY", s.facebookKey);
 return true;
}

bool SaveState(const Schedule &schedule, const StationSettings &s)
{
	const std::string path = ConfigFile();
	if (path.empty()) {
		return false;
	}

	OBSDataAutoRelease root = obs_data_create();
	OBSDataArrayAutoRelease slotArray = obs_data_array_create();
	for (const Slot &slot : schedule.entries) {
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "id", slot.id.c_str());
		obs_data_set_string(item, "title", slot.title.c_str());
		obs_data_set_int(item, "start_minute", slot.startMinute);
		obs_data_set_int(item, "duration_minutes", slot.durationMinutes);
		obs_data_set_int(item, "weekdays", slot.weekdays);
		obs_data_set_string(item, "date", slot.date ? FormatDate(*slot.date).c_str() : "");
		obs_data_set_int(item, "kind", (int)slot.kind);
		obs_data_set_string(item, "target", slot.target.c_str());
		obs_data_set_string(item, "target_uuid", slot.targetUuid.c_str());
		obs_data_set_bool(item, "loop", slot.loop);
		obs_data_set_bool(item, "enabled", slot.enabled);
		obs_data_array_push_back(slotArray, item);
	}
	obs_data_set_array(root, "slots", slotArray);

	obs_data_set_bool(root, "automation_enabled", s.automationEnabled);
	obs_data_set_string(root, "fallback_scene", s.fallbackScene.c_str());
 obs_data_set_string(root, "fallback_uuid", s.fallbackUuid.c_str());
 obs_data_set_bool(root, "restore_outputs", s.restoreOutputs);
 obs_data_set_int(root, "desired_outputs", s.desiredOutputs & 15);
 OBSDataArrayAutoRelease media = obs_data_array_create();
 for (const auto &path : s.mediaLibrary) {
  OBSDataAutoRelease item = obs_data_create();
  obs_data_set_string(item, "path", path.c_str());
  obs_data_array_push_back(media, item);
 }
 obs_data_set_array(root, "media_library", media);
	obs_data_set_bool(root, "release_manual_at_next_slot", s.releaseManualAtNextSlot);
	obs_data_set_bool(root, "radio_monitoring", s.radioMonitoring);
	obs_data_set_int(root, "video_kbps", s.videoKbps);
	obs_data_set_int(root, "audio_kbps", s.audioKbps);
	obs_data_set_bool(root, "hardware_encoder", s.hardwareEncoder);
	obs_data_set_string(root, "receiver_url", s.receiverUrl.c_str());
	/* Credentials remain in memory or the launch environment. */
	obs_data_set_bool(root, "receiver_requires_passphrase", s.receiverRequiresPassphrase || !s.receiverPassphrase.empty());
	obs_data_set_string(root, "hls_folder", s.hlsFolder.c_str());
	obs_data_set_int(root, "hls_port", s.hlsPort);
	obs_data_set_bool(root, "hls_lan_access", s.hlsLanAccess);
	obs_data_set_string(root, "youtube_server", s.youtubeServer.c_str());
	obs_data_set_string(root, "facebook_server", s.facebookServer.c_str());

	if (!obs_data_save_json_safe(root, path.c_str(), "tmp", "bak"))
  return false;
 /* Refresh the backup with sanitized state as well; older versions persisted secrets. */
 return obs_data_save_json_safe(root, path.c_str(), "tmp", "bak");
}

} // namespace station
