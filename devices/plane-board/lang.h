// Plane board screen language (owner decision 3 Dec 2026): one firmware, the language is a run-time setting
// ("Language" select in common.yaml, copied here by sync_settings). Only the e-paper texts follow it. The web
// page stays English, because entity names and select options are the keys of the saved settings.
// Every text a person reads on the screen goes through LT() or a function below at draw time, so a language switch
// redraws everything in the new language without a new network request. Globals keep codes, never these texts.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

// 0 English (the default, as before), 1 Deutsch. Set only by sync_settings.
inline int pb_lang = 0;

// The text of the current language. Both are string literals, so nothing is allocated.
inline const char *LT(const char *en, const char *de) { return pb_lang == 1 ? de : en; }

// Cuts a text to at most max bytes without leaving half a letter at the end: since 3 Dec 2026 texts may hold ä ö ü
// (two bytes each in UTF-8), and a half letter would draw as nothing or a box. Plain ASCII is cut exactly as resize.
inline void pb_cut(std::string &s, size_t max) {
  if (s.size() <= max) return;
  s.resize(max);
  size_t i = s.size(), cont = 0;
  while (i > 0 && cont < 3 && ((uint8_t) s[i - 1] & 0xC0) == 0x80) { i--; cont++; }
  if (i == 0) { s.resize(0); return; }
  const uint8_t lead = (uint8_t) s[i - 1];
  if (lead < 0x80) { if (cont > 0) s.resize(i); return; }   // stray continuation bytes after ASCII
  const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
  if (cont + 1 < need) s.resize(i - 1);                      // the last letter lost its tail: drop it whole
}

// Compass point 0..7 from north, clockwise. German east is O (Ost).
inline const char *pb_compass(int i) {
  static const char *const en[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  static const char *const de[] = {"N", "NO", "O", "SO", "S", "SW", "W", "NW"};
  i = ((i % 8) + 8) % 8;
  return pb_lang == 1 ? de[i] : en[i];
}

// Compass point 0..7 of a direction of flight in degrees, -1 when there is none (NAN). Shared by the drawing and
// the redraw signature, so the arrow and the check agree.
inline int pb_track_point(float deg) {
  if (!(deg >= 0.0f && deg < 360.0f)) return -1;
  return ((int) floorf((deg + 22.5f) / 45.0f)) % 8;
}

// Climb or descent of a plane as shown: metres per second with one decimal at most ("3", "12,5" in German), from
// feet per minute. Empty for level flight (150 ft/min or less either way, about 0.8 m/s) or no value: no mark then.
inline std::string pb_vrate_text(float ft_min) {
  if (!(ft_min > 150.0f || ft_min < -150.0f)) return "";
  const int tenths = (int) lroundf(fabsf(ft_min) * 0.00508f * 10.0f);
  char b[16];
  if (tenths % 10 == 0) snprintf(b, sizeof(b), "%d m/s", tenths / 10);
  else snprintf(b, sizeof(b), pb_lang == 1 ? "%d,%d m/s" : "%d.%d m/s", tenths / 10, tenths % 10);
  return b;
}

// Country of a plane's owner on a German board (adsbdb sends English names): the German name for the countries
// near the board's home, else the two letter ISO code itself, which reads the same in both languages. Empty when the
// code is not two capitals A to Z.
inline std::string pb_country_de(const std::string &iso) {
  if (iso.size() != 2 || iso[0] < 'A' || iso[0] > 'Z' || iso[1] < 'A' || iso[1] > 'Z') return "";
  static const char *const tab[][2] = {
      {"CH", "Schweiz"},      {"DE", "Deutschland"}, {"AT", "Österreich"},    {"FR", "Frankreich"}, {"IT", "Italien"},
      {"LI", "Liechtenstein"}, {"GB", "Großbritannien"}, {"US", "USA"},        {"NL", "Niederlande"}, {"BE", "Belgien"},
      {"LU", "Luxemburg"},    {"ES", "Spanien"},     {"PL", "Polen"},         {"CZ", "Tschechien"}, {"DK", "Dänemark"},
      {"SE", "Schweden"},     {"NO", "Norwegen"}};
  for (auto &t : tab)
    if (iso == t[0]) return t[1];
  return iso;
}

// Short day name, 0 = Sunday (Sakamoto's formula in parse_weather)
inline const char *pb_day(int dow) {
  static const char *const en[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *const de[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};
  if (dow < 0 || dow > 6) return "";
  return pb_lang == 1 ? de[dow] : en[dow];
}

// Why the last plane check failed (fail_kind in common.yaml), with the HTTP code where there is one
enum PbFail {
  PB_FAIL_NONE = 0,
  PB_FAIL_FI_NO_ANSWER,    // adsb.fi did not answer
  PB_FAIL_FI_HTTP,         // adsb.fi answered with an HTTP error
  PB_FAIL_TOO_BIG,         // the list did not fit the reply buffer
  PB_FAIL_LOL_BUSY,        // adsb.fi failed and the adsb.lol fallback was resting
  PB_FAIL_LOL_HTTP,        // adsb.fi failed and adsb.lol answered with an HTTP error
  PB_FAIL_BOTH_NO_ANSWER,  // neither answered
  PB_FAIL_NO_WIFI,         // no Wi-Fi, no check
  PB_FAIL_UNREADABLE,      // the list came but could not be read
};
inline std::string pb_fail_text(int kind, int http) {
  char b[80];
  switch (kind) {
    case PB_FAIL_FI_NO_ANSWER: return LT("No answer from adsb.fi", "Keine Antwort von adsb.fi");
    case PB_FAIL_FI_HTTP: snprintf(b, sizeof(b), LT("adsb.fi answered %d", "adsb.fi meldet %d"), http); return b;
    case PB_FAIL_TOO_BIG: return LT("Plane list too big for the buffer", "Flugzeugliste zu groß für den Speicher");
    case PB_FAIL_LOL_BUSY: return LT("adsb.fi failed, adsb.lol busy", "adsb.fi ausgefallen, adsb.lol überlastet");
    case PB_FAIL_LOL_HTTP:
      snprintf(b, sizeof(b), LT("adsb.fi failed, adsb.lol answered %d", "adsb.fi ausgefallen, adsb.lol meldet %d"), http);
      return b;
    case PB_FAIL_BOTH_NO_ANSWER: return LT("No answer from adsb.fi or adsb.lol", "Keine Antwort von adsb.fi und adsb.lol");
    case PB_FAIL_NO_WIFI: return LT("No Wi-Fi", "Kein WLAN");
    case PB_FAIL_UNREADABLE: return LT("Could not read the plane list", "Flugzeugliste nicht lesbar");
    default: return "";
  }
}

// Why the last weather try failed (wx_why_kind in common.yaml)
enum PbWxWhy {
  PB_WXW_NONE = 0,
  PB_WXW_NO_ANSWER,   // no connection at all
  PB_WXW_UNREADABLE,  // 200, but parse_weather could not read it
  PB_WXW_HTTP,        // an HTTP error code
  PB_WXW_TOO_BIG,     // 200 with an empty body: the reply buffer could not be allocated
};
inline std::string pb_wx_why_text(int kind, int http) {
  char b[48];
  switch (kind) {
    case PB_WXW_NO_ANSWER: return LT("Open-Meteo did not answer", "Open-Meteo antwortet nicht");
    case PB_WXW_UNREADABLE: return LT("Could not read the answer", "Antwort nicht lesbar");
    case PB_WXW_HTTP: snprintf(b, sizeof(b), LT("Open-Meteo said %d", "Open-Meteo meldet %d"), http); return b;
    case PB_WXW_TOO_BIG: return LT("Answer too big for memory", "Antwort zu groß für den Speicher");
    default: return "";
  }
}
