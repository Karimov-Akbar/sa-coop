#pragma once
#include <string>

namespace coop::launcher::coopcfg {

// coop\coop.ini of the current game folder: what the mod reads at its start. Read through a copy checked against the
// file's time once a second (the mod writes it too, from its F9 window); every change goes to the file at once.
std::string Get(const char* section, const char* key, const std::string& def = "");
int GetInt(const char* section, const char* key, int def);
bool GetBool(const char* section, const char* key, bool def);
float GetFloat(const char* section, const char* key, float def);

bool Set(const char* section, const char* key, const std::string& value);
inline bool SetInt(const char* section, const char* key, int value) { return Set(section, key, std::to_string(value)); }
inline bool SetBool(const char* section, const char* key, bool value) { return Set(section, key, value ? "1" : "0"); }
bool SetFloat(const char* section, const char* key, float value);

}  // namespace coop::launcher::coopcfg
