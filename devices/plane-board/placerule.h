// Plane board: what a new Wi-Fi name does to the place (owner decision 3 Dec 2026).
//
// A board that joins a Wi-Fi with a different name may have moved house, or the house may only have a new router.
// - A place that was only guessed from the internet address (or the fallback village) is reset and guessed again on
//   the new network, as before (place_forget in devices/plane-board.yaml).
// - A place the owner TYPED (a town found with "Find place", or latitude and longitude typed on the page) is kept.
//   The board asks for a guess on the new network all the same, and drops the typed place only when that guess lies
//   more than KEEP_KM away (great-circle distance): then the board really moved, and the guess replaces it. No
//   usable guess (no answer, the Worker has none, a broken answer) keeps the typed place.
// - A real place saved by firmware from before this rule has no record of how it came (SRC_UNKNOWN). It counts as
//   typed, so a board in the field never loses a town its owner typed; a guessed one is still replaced by the next
//   guess when the board moved far.
// Pure functions only, so the rule is unit tested on a computer.
#pragma once
#include <cmath>
#include <cstdint>

namespace plane_place {

// How the place came about, kept in flash (global place_src in devices/plane-board/common.yaml). Only append values.
enum : uint8_t { SRC_UNKNOWN = 0, SRC_GUESSED = 1, SRC_TYPED = 2 };

// A typed place is kept while the new network's guess lies at most this far away (km)
static constexpr double KEEP_KM = 50.0;

// A usable point: finite, on the globe, and not 0,0 (what a missing or broken answer looks like, never a town)
inline bool point_ok(double lat, double lon) {
  return std::isfinite(lat) && std::isfinite(lon) && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0 &&
         !(lat == 0.0 && lon == 0.0);
}

// Great-circle distance in km (haversine on the mean earth radius, 6371.0088 km). Good to a few metres at these
// distances, also across the 180 degree line and at the poles.
inline double distance_km(double lat1, double lon1, double lat2, double lon2) {
  constexpr double R = 6371.0088, D2R = 3.14159265358979323846 / 180.0;
  const double p1 = lat1 * D2R, p2 = lat2 * D2R;
  const double dp = (lat2 - lat1) * D2R, dl = (lon2 - lon1) * D2R;
  const double s1 = std::sin(dp / 2), s2 = std::sin(dl / 2);
  double a = s1 * s1 + std::cos(p1) * std::cos(p2) * s2 * s2;
  a = a < 0.0 ? 0.0 : a > 1.0 ? 1.0 : a;
  return 2.0 * R * std::asin(std::sqrt(a));
}

// The board joined a Wi-Fi with a different name. true: keep the place for now and compare it with a fresh guess
// (keep_typed). false: reset it to the fallback and guess again, as before. place_ok false means only the fallback
// is in use: nothing to keep. Any src other than SRC_GUESSED (typed, unknown, or a value from a later firmware)
// counts as typed: the side that never throws a typed town away.
inline bool verify_on_new_wifi(bool place_ok, uint8_t src) { return place_ok && src != SRC_GUESSED; }

// The guess on the new network is in (have_guess false: none came). true: keep the typed place at lat, lon.
// false: replace it with the guess. A guess that is not a usable point counts as none. A typed point that is not
// usable (it cannot be a real town) gives way to a usable guess.
inline bool keep_typed(double lat, double lon, bool have_guess, double glat, double glon) {
  if (!have_guess || !point_ok(glat, glon)) return true;
  if (!point_ok(lat, lon)) return false;
  return distance_km(lat, lon, glat, glon) <= KEEP_KM;
}

}  // namespace plane_place
