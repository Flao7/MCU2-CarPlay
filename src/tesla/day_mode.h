#pragma once

#include <optional>

namespace carplay {

// Reads the car's current day/night state over the Debug dbus value store (via the `lv` helper).
// Returns true = night (dark UI), false = day (light UI), nullopt when no readable source answered.
//
// Fallback order: VAPI_isNighttime (direct night flag) -> LOC_solarAngleDayMode (true = day) ->
// GUI_displayMode / GUI_dayMode (true = day; whichever the build publishes).
std::optional<bool> read_car_night_mode();

} // namespace carplay
