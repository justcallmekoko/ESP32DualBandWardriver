#include "settings.h"
#include "SettingsCommit.h"
#include <esp_partition.h>

String Settings::getSettingsString() {
  return this->json_settings_string;
}

#ifndef C5_BENCH_MODE
static bool settingsPartitionErased() {
  // SPIFFS.begin() mounts the first data/SPIFFS partition when no label is supplied.
  const esp_partition_t* partition = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!partition || !partition->size || partition->encrypted) return false;

  uint8_t bytes[512];
  for (size_t offset = 0; offset < partition->size;) {
    const size_t remaining = partition->size - offset;
    const size_t count = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
    if (esp_partition_read_raw(partition, offset, bytes, count) != ESP_OK) return false;
    for (size_t i = 0; i < count; ++i)
      if (bytes[i] != 0xff) return false;
    offset += count;
  }
  return true;
}
#endif

bool Settings::begin() {
  if (SPIFFS.begin(false)) return loadWithBackup(SPIFFS, WIFI_CONFIG);

#ifndef C5_BENCH_MODE
  if (settingsPartitionErased() && SPIFFS.format() && SPIFFS.begin(false)) {
    return writeFactoryDefaults(SPIFFS);
  }
#endif
  Logger::log(WARN_MSG, "Settings SPIFFS mount or initialization failed");
  return false;
}

bool Settings::loadWithBackup(fs::FS& fs, const char* path) {
  if (loadFile(fs, path)) return true;
  const String backup = String(path) + ".role.bak";
  if (!loadFile(fs, backup.c_str())) return false;
  Logger::log(WARN_MSG, "Loaded previous settings backup; filesystem left intact");
  return true;
}

bool Settings::saveRole(int mode) {
#ifdef C5_BENCH_MODE
  (void)mode;
  return false; // Diagnostic role changes must never modify live SPIFFS.
#else
  return saveRoleTo(SPIFFS, WIFI_CONFIG, mode);
#endif
}

bool Settings::saveRoleTo(fs::FS& fs, const char* path, int mode) {
  if (mode != SOLO_MODE && mode != NODE_MODE && mode != CORE_MODE) return false;
  // Do not replace a damaged primary file with a stale in-memory snapshot.
  Settings disk;
  if (!disk.loadFile(fs, path) || disk.json_settings_string != json_settings_string)
    return false;
  DynamicJsonDocument document(SETTINGS_JSON_SIZE);
  if (deserializeJson(document, json_settings_string) || !document["Settings"].is<JsonArray>())
    return false;
  unsigned matches = 0;
  for (JsonObject item : document["Settings"].as<JsonArray>()) {
    if (item["name"] == "m") {
      if (item["type"] != "Int" || !item["value"].is<int>()) return false;
      item["value"] = mode;
      ++matches;
    }
  }
  if (matches != 1 || document.overflowed()) return false;
  String candidate;
  const size_t length = measureJson(document);
  if (!length || serializeJson(document, candidate) != length || candidate.length() != length)
    return false;
  if (candidate == json_settings_string) return true;
  const char* mount = fs.mountpoint();
  if (!mount || !*mount) return false;
  const String live = String(mount) + path;
  const String temporary = live + ".role.tmp";
  const String backup = live + ".role.bak";
  if (!SettingsStorage::commitRoleSettings(live.c_str(), temporary.c_str(), backup.c_str(),
                                          candidate.c_str(), candidate.length())) return false;
  json_settings_string = candidate;
  return true;
}

bool Settings::loadFile(fs::FS& fs, const char* path) {
  File settingsFile = fs.open(path, FILE_READ);
  if (!settingsFile || settingsFile.isDirectory()) {
    Logger::log(WARN_MSG, "Could not open settings; files left intact");
    return false;
  }

  String json_string;
  DynamicJsonDocument jsonBuffer(SETTINGS_JSON_SIZE);
  DeserializationError error = deserializeJson(jsonBuffer, settingsFile);
  if (error) {
    Logger::log(WARN_MSG, "Invalid settings JSON; files left intact");
    return false;
  }
  if (!jsonBuffer["Settings"].is<JsonArray>()) return false;
  bool supported = false;
  for (JsonObject item : jsonBuffer["Settings"].as<JsonArray>()) {
    if (item["name"] == SETTING_SANITY && item["type"] == "String") supported = true;
  }
  if (!supported || serializeJson(jsonBuffer, json_string) == 0) {
    Logger::log(WARN_MSG, "Unsupported settings format; files left intact");
    return false;
  }

  this->json_settings_string = json_string;
  
  return true;
}

#ifdef C5_BENCH_MODE
void Settings::debugStartupTest(fs::FS& fs) {
  // Use a fresh directory on SD, never the live SPIFFS settings file.
  unsigned index = 0;
  String dir;
  do { dir = "/bench-settings_" + String(index++); } while (fs.exists(dir));
  if (!fs.mkdir(dir)) { Serial.println("BENCH settings fixture failed"); return; }
  const char* fixtures[] = {
    "{", "{}", "{\"Settings\":{}}", "{\"Settings\":[]}",
    "{\"Settings\":[{\"name\":\"t_ssid\",\"type\":\"bool\",\"value\":false}]}",
    "{\"Settings\":[{\"name\":\"t_ssid\",\"type\":\"String\",\"value\":\"fixture\"}]}"
  };
  Settings probe;
  unsigned passed = 0;
  for (unsigned i = 0; i < 7; ++i) {
    String path = dir + "/case" + String(i) + ".json";
    if (i < 6) {
      File out = fs.open(path, FILE_WRITE);
      if (!out || out.print(fixtures[i]) != strlen(fixtures[i])) {
        Serial.println("BENCH settings fixture failed"); return;
      }
      out.close();
    }
    const String before = probe.getSettingsString();
    const bool accepted = probe.loadFile(fs, path.c_str());
    File in = fs.open(path, FILE_READ);
    const bool unchanged = i < 6 ? (in && in.readString() == fixtures[i]) : !in;
    const bool state = accepted ? probe.getSettingType(SETTING_SANITY) == "String"
                                : probe.getSettingsString() == before;
    const bool ok = accepted == (i == 5) && unchanged && state;
    passed += ok;
    Serial.printf("BENCH settings case=%u accepted=%u unchanged=%u state=%u pass=%u\n",
                  i, accepted, unchanged, state, ok);
  }
  Serial.printf("BENCH settings result=%u/7\n", passed);
  // Exercise the normal writer on a separate SD file, never live SPIFFS.
  const String rolePath = dir + "/role.json";
  const String original = String("{\"Settings\":[{\"name\":\"") + SETTING_SANITY +
    "\",\"type\":\"String\",\"value\":\"preserve-me\"},{\"name\":\"m\",\"type\":\"Int\",\"value\":3}]}";
  File roleFile = fs.open(rolePath, FILE_WRITE);
  if (!roleFile || roleFile.print(original) != original.length()) {
    Serial.println("BENCH settings role fixture failed"); return;
  }
  roleFile.close();
  Settings role;
  const bool committed = role.loadFile(fs, rolePath.c_str()) &&
    role.saveRoleTo(fs, rolePath.c_str(), SOLO_MODE);
  String expected = original;
  expected.replace("\"value\":3", "\"value\":1");
  const bool preserved = role.getSettingsString() == expected;
  Settings primary;
  const bool primaryWins = primary.loadWithBackup(fs, rolePath.c_str()) &&
    primary.getSettingsString() == expected;
  File damaged = fs.open(rolePath, FILE_WRITE);
  const bool injected = damaged && damaged.print("{") == 1;
  damaged.close();
  Settings recovered;
  const bool fallback = injected && recovered.loadWithBackup(fs, rolePath.c_str()) &&
    recovered.getSettingsString() == original;
  const bool refused = fallback && !recovered.saveRoleTo(fs, rolePath.c_str(), NODE_MODE);
  File unchanged = fs.open(rolePath, FILE_READ);
  const bool damageRetained = unchanged && unchanged.readString() == "{";
  unchanged.close();
  Serial.printf("BENCH settings role commit=%u primary=%u fallback=%u damaged_refused=%u preserved=%u bench_blocked=%u\n",
    committed, primaryWins, fallback, refused && damageRetained, preserved, !role.saveRole(NODE_MODE));
}
#endif

template <typename T>
T Settings::loadSettingMin(String name) {}

template<>
int Settings::loadSettingMin<int>(String name) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == name)
      return json["Settings"][i]["range"]["min"];
  }

  return 0;
}

template <typename T>
T Settings::loadSettingMax(String name) {}

template<>
int Settings::loadSettingMax<int>(String name) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == name)
      return json["Settings"][i]["range"]["max"];
  }

  return 0;
}

template <typename T>
T Settings::loadSetting(String key) {}

// Get type int settings
template<>
int Settings::loadSetting<int>(String key) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key)
      return json["Settings"][i]["value"];
  }

  Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
  if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "Int", key))
    return 1;

  return 0;
}

// Get type string settings
template<>
String Settings::loadSetting<String>(String key) {
  //return this->json_settings_string;
  
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Serial.println("\nCould not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key)
      return json["Settings"][i]["value"];
  }

  Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
  if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "String", key))
    return "";

  return "";
}

// Get type bool settings
template<>
bool Settings::loadSetting<bool>(String key) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  if (deserializeJson(json, this->json_settings_string)) {
    Logger::log(WARN_MSG, "Could not parse json to load");
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key)
      return json["Settings"][i]["value"];
  }

  Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
  if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "bool", key))
    return true;

  return false;
}

//Get type uint8_t settings
template<>
uint8_t Settings::loadSetting<uint8_t>(String key) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key)
      return json["Settings"][i]["value"];
  }

  return 0;
}

template <typename T>
T Settings::saveSetting(String key, bool value) {}

template<>
bool Settings::saveSetting<bool>(String key, bool value) {
#ifdef C5_BENCH_MODE
  // Bench controls are RAM-only; never rewrite saved configuration.
  return false;
#endif
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  if (deserializeJson(json, this->json_settings_string)) {
    Logger::log(WARN_MSG, "Could not parse json to save");
  }

  String settings_string;

  bool found = false;

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key) {
      json["Settings"][i]["value"] = value;

      File settingsFile = SPIFFS.open(WIFI_CONFIG, FILE_WRITE);

      if (!settingsFile) {
        Logger::log(WARN_MSG, "Failed to create settings file");
        return false;
      }

      if (serializeJson(json, settingsFile) == 0) {
        Logger::log(WARN_MSG, "Failed to write to file");
      }
      if (serializeJson(json, settings_string) == 0) {
        Logger::log(WARN_MSG, "Failed to write to string");
      }
    
      // Close the file
      settingsFile.close();
    
      this->json_settings_string = settings_string;
          
      return true;
    }
  }

  if (!found) {
    Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
    if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "bool", key))
      return true;
  }

  return false;
}

template <typename T>
T Settings::saveSetting(String key, int value, bool is_int) {}

template<>
bool Settings::saveSetting<bool>(String key, int value, bool is_int) {
#ifdef C5_BENCH_MODE
  // Bench controls are RAM-only; never rewrite saved configuration.
  return false;
#endif
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  if (deserializeJson(json, this->json_settings_string)) {
    Logger::log(WARN_MSG, "Could not parse json to save");
  }

  String settings_string;

  bool found = false;

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key) {
      json["Settings"][i]["value"] = value;

      File settingsFile = SPIFFS.open(WIFI_CONFIG, FILE_WRITE);

      if (!settingsFile) {
        Logger::log(WARN_MSG, "Failed to create settings file");
        return false;
      }

      if (serializeJson(json, settingsFile) == 0) {
        Logger::log(WARN_MSG, "Failed to write to file");
      }
      if (serializeJson(json, settings_string) == 0) {
        Logger::log(WARN_MSG, "Failed to write to string");
      }
    
      // Close the file
      settingsFile.close();
    
      this->json_settings_string = settings_string;
          
      return true;
    }
  }

  if (!found) {
    Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
    if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "bool", key))
      return true;
  }
  return false;
}

template <typename T>
T Settings::saveSetting(String key, String value) {}

template<>
bool Settings::saveSetting<bool>(String key, String value) {
#ifdef C5_BENCH_MODE
  // Bench controls are RAM-only; never rewrite saved configuration.
  return false;
#endif
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  if (deserializeJson(json, this->json_settings_string)) {
    Logger::log(WARN_MSG, "Could not parse json to save");
  }

  String settings_string;

  bool found = false;

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key) {
      json["Settings"][i]["value"] = value;

      File settingsFile = SPIFFS.open(WIFI_CONFIG, FILE_WRITE);

      if (!settingsFile) {
        Logger::log(WARN_MSG, "Failed to create settings file");
        return false;
      }

      if (serializeJson(json, settingsFile) == 0) {
        Logger::log(WARN_MSG, "Failed to write to file");
      }
      if (serializeJson(json, settings_string) == 0) {
        Logger::log(WARN_MSG, "Failed to write to string");
      }
    
      // Close the file
      settingsFile.close();
    
      this->json_settings_string = settings_string;
          
      return true;
    }
  }

  if (!found) {
    Logger::log(WARN_MSG, "Did not find setting named " + (String)key + ". Creating...");
    if (this->appendDefaultSetting(SPIFFS, json["Settings"].size(), "bool", key))
      return true;
  }
  return false;
}

bool Settings::toggleSetting(String key) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key) {
      if (json["Settings"][i]["value"]) {
        saveSetting<bool>(key, false);
        Logger::log(STD_MSG, "Setting value to false");
        return false;
      }
      else {
        saveSetting<bool>(key, true);
        Logger::log(STD_MSG, "Setting value to true");
        return true;
      }

      return false;
    }
  }
}

String Settings::setting_index_to_name(int i) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  return json["Settings"][i]["name"];
}

int Settings::getNumberSettings() {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }

  return json["Settings"].size();
}

String Settings::getSettingType(String key) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, this->json_settings_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json: ");
    Serial.println(error.f_str());
  }
  
  for (int i = 0; i < json["Settings"].size(); i++) {
    if (json["Settings"][i]["name"].as<String>() == key)
      return json["Settings"][i]["type"];
  }

  return "";
}

void Settings::printJsonSettings(String json_string) {
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  DeserializationError error = deserializeJson(json, json_string);

  if (error) {
    Logger::log(WARN_MSG, "Could not parse json to print: ");
    Serial.println(error.f_str());
  }

  Logger::log(WARN_MSG, "DynamicJsonDocument Capacity: " + (String)json.capacity() + " vs json_string Len: " + (String)json_string.length());
  
  Serial.println("Settings\n----------------------------------------------");
  for (int i = 0; i < json["Settings"].size(); i++) {
    Serial.println("Name: " + json["Settings"][i]["name"].as<String>());
    Serial.println("Type: " + json["Settings"][i]["type"].as<String>());
    Serial.println("Value: " + json["Settings"][i]["value"].as<String>());
    Serial.println("----------------------------------------------");
  }
}

#ifndef C5_BENCH_MODE
bool Settings::writeFactoryDefaults(fs::FS& fs) {
  const char* temporary = WIFI_CONFIG ".factory.tmp";
  size_t length;
  {
    DynamicJsonDocument jsonBuffer(SETTINGS_JSON_SIZE);

    jsonBuffer["Settings"][0]["name"] = "SavePCAP";
    jsonBuffer["Settings"][0]["type"] = "bool";
    jsonBuffer["Settings"][0]["value"] = true;
    jsonBuffer["Settings"][0]["range"]["min"] = false;
    jsonBuffer["Settings"][0]["range"]["max"] = true;

    jsonBuffer["Settings"][1]["name"] = "UpdateFile";
    jsonBuffer["Settings"][1]["type"] = "String";
    jsonBuffer["Settings"][1]["value"] = "";
    jsonBuffer["Settings"][1]["range"]["min"] = "";
    jsonBuffer["Settings"][1]["range"]["max"] = "";

    jsonBuffer["Settings"][2]["name"] = "e";
    jsonBuffer["Settings"][2]["type"] = "bool";
    jsonBuffer["Settings"][2]["value"] = false;
    jsonBuffer["Settings"][2]["range"]["min"] = false;
    jsonBuffer["Settings"][2]["range"]["max"] = true;

    jsonBuffer["Settings"][3]["name"] = "m";
    jsonBuffer["Settings"][3]["type"] = "Int";
    jsonBuffer["Settings"][3]["value"] = 1;
    jsonBuffer["Settings"][3]["range"]["min"] = 1;
    jsonBuffer["Settings"][3]["range"]["max"] = 10;

    // --------------------------------------------------------
    // Chunk 1: New settings entries (9-27)
    // --------------------------------------------------------

    // [9] WDG Wars API key
    jsonBuffer["Settings"][9]["name"] = WDG_KEY_NAME;
    jsonBuffer["Settings"][9]["type"] = "String";
    jsonBuffer["Settings"][9]["value"] = "";
    jsonBuffer["Settings"][9]["range"]["min"] = "";
    jsonBuffer["Settings"][9]["range"]["max"] = "";

    // [10] Dock trigger SSID
    jsonBuffer["Settings"][10]["name"] = TRIGGER_SSID_NAME;
    jsonBuffer["Settings"][10]["type"] = "String";
    jsonBuffer["Settings"][10]["value"] = "";
    jsonBuffer["Settings"][10]["range"]["min"] = "";
    jsonBuffer["Settings"][10]["range"]["max"] = "";

    // [11] Dock trigger SSID password
    jsonBuffer["Settings"][11]["name"] = TRIGGER_PASS_NAME;
    jsonBuffer["Settings"][11]["type"] = "String";
    jsonBuffer["Settings"][11]["value"] = "";
    jsonBuffer["Settings"][11]["range"]["min"] = "";
    jsonBuffer["Settings"][11]["range"]["max"] = "";

    // [12] Admin password for Basic Auth (empty = no auth)
    jsonBuffer["Settings"][12]["name"] = ADMIN_PASS_NAME;
    jsonBuffer["Settings"][12]["type"] = "String";
    jsonBuffer["Settings"][12]["value"] = "";
    jsonBuffer["Settings"][12]["range"]["min"] = "";
    jsonBuffer["Settings"][12]["range"]["max"] = "";

    // [13-22] SSID exclusion list (sx_0 through sx_9)
    for (int i = 0; i < MAX_SSID_EXCLUSIONS; i++) {
      String key = "sx_" + String(i);
      jsonBuffer["Settings"][13 + i]["name"] = key;
      jsonBuffer["Settings"][13 + i]["type"] = "String";
      jsonBuffer["Settings"][13 + i]["value"] = "";
      jsonBuffer["Settings"][13 + i]["range"]["min"] = "";
      jsonBuffer["Settings"][13 + i]["range"]["max"] = "";
    }

    // [23-27] Geofences (geo_0 through geo_4)
    // Value format: {"lat":0.000000,"lon":0.000000,"rad":0,"label":""}
    for (int i = 0; i < MAX_GEOFENCES; i++) {
      String key = "geo_" + String(i);
      jsonBuffer["Settings"][23 + i]["name"] = key;
      jsonBuffer["Settings"][23 + i]["type"] = "String";
      jsonBuffer["Settings"][23 + i]["value"] = "{\"lat\":0.000000,\"lon\":0.000000,\"rad\":0,\"label\":\"\"}";
      jsonBuffer["Settings"][23 + i]["range"]["min"] = "";
      jsonBuffer["Settings"][23 + i]["range"]["max"] = "";
    }

    // [28] SD debug log enabled (default: false)
    jsonBuffer["Settings"][28]["name"] = DEBUG_LOG_NAME;
    jsonBuffer["Settings"][28]["type"] = "bool";
    jsonBuffer["Settings"][28]["value"] = false;
    jsonBuffer["Settings"][28]["range"]["min"] = false;
    jsonBuffer["Settings"][28]["range"]["max"] = true;

    // [29-31] Admin AP identity and optional Node-to-Core binding
    jsonBuffer["Settings"][29]["name"] = ADMIN_AP_SSID_NAME;
    jsonBuffer["Settings"][29]["type"] = "String";
    jsonBuffer["Settings"][29]["value"] = "c5wardriver";
    jsonBuffer["Settings"][29]["range"]["min"] = "";
    jsonBuffer["Settings"][29]["range"]["max"] = "";

    jsonBuffer["Settings"][30]["name"] = ADMIN_AP_PASS_NAME;
    jsonBuffer["Settings"][30]["type"] = "String";
    jsonBuffer["Settings"][30]["value"] = "c5wardriver";
    jsonBuffer["Settings"][30]["range"]["min"] = "";
    jsonBuffer["Settings"][30]["range"]["max"] = "";

    jsonBuffer["Settings"][31]["name"] = CORE_MAC_NAME;
    jsonBuffer["Settings"][31]["type"] = "String";
    jsonBuffer["Settings"][31]["value"] = "";
    jsonBuffer["Settings"][31]["range"]["min"] = "";
    jsonBuffer["Settings"][31]["range"]["max"] = "";

    if (jsonBuffer.overflowed()) return false;
    File file = fs.open(temporary, FILE_WRITE);
    if (!file) return false;
    length = measureJson(jsonBuffer);
    const bool complete = serializeJson(jsonBuffer, file) == length;
    file.flush();
    const bool written = complete && !file.getWriteError() && file.size() == length;
    file.close();
    if (!written) return false;
  }
  if (!loadFile(fs, temporary) || json_settings_string.length() != length)
    return false;
  return fs.rename(temporary, WIFI_CONFIG) && loadFile(fs, WIFI_CONFIG);
}
#endif

bool Settings::appendDefaultSetting(fs::FS& fs, uint8_t index, String typeStr, String name) {
#ifdef C5_BENCH_MODE
  return false;
#endif
  File settingsFile = fs.open(WIFI_CONFIG, FILE_WRITE);
  if (!settingsFile) return false;
  String settings_string;
  DynamicJsonDocument json(SETTINGS_JSON_SIZE); // ArduinoJson v6

  if (deserializeJson(json, this->json_settings_string)) {
    Logger::log(WARN_MSG, "Could not parse json to create new setting");
    return false;
  }

  if (typeStr == "bool") {
    Logger::log(WARN_MSG, "Creating bool setting...");
    json["Settings"][index]["name"] = name;
    json["Settings"][index]["type"] = typeStr;
    json["Settings"][index]["value"] = false;
    json["Settings"][index]["range"]["min"] = false;
    json["Settings"][index]["range"]["max"] = true;

    if (serializeJson(json, settings_string) == 0) {
      Logger::log(WARN_MSG, "Failed to write to string");
    }

    if (serializeJson(json, settingsFile) == 0) {
      Logger::log(WARN_MSG, "Failed to write to file");
    }
  }
  else if (typeStr == "String") {
    Logger::log(WARN_MSG, "Creating String setting...");
    json["Settings"][index]["name"] = name;
    json["Settings"][index]["type"] = typeStr;
    json["Settings"][index]["value"] = "";
    json["Settings"][index]["range"]["min"] = "";
    json["Settings"][index]["range"]["max"] = "";

    if (serializeJson(json, settings_string) == 0) {
      Logger::log(WARN_MSG, "Failed to write to string");
    }

    if (serializeJson(json, settingsFile) == 0) {
      Logger::log(WARN_MSG, "Failed to write to file");
    }
  }
  else if (typeStr == "Int") {
    Logger::log(WARN_MSG, "Creating Int setting...");
    json["Settings"][index]["name"] = name;
    json["Settings"][index]["type"] = typeStr;
    json["Settings"][index]["value"] = 1;
    json["Settings"][index]["range"]["min"] = 1;
    json["Settings"][index]["range"]["max"] = 10;

    if (serializeJson(json, settings_string) == 0) {
      Logger::log(WARN_MSG, "Failed to write to string");
    }

    if (serializeJson(json, settingsFile) == 0) {
      Logger::log(WARN_MSG, "Failed to write to file");
    }
  }
  settingsFile.close();
  if (settings_string != "") this->json_settings_string = settings_string;
  return true;
}

void Settings::main(uint32_t currentTime) {
  
}
