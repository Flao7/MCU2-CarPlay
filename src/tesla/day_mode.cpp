#include "tesla/day_mode.h"

#include "common/exec.h"
#include "common/log.h"
#include "tesla/data_value.h"

#include <optional>

namespace carplay {

namespace {
constexpr const char* kTag = "daymode";

std::optional<bool> as_bool(const std::string& v) {
    if (v == "true") return true;
    if (v == "false") return false;
    return std::nullopt;
}
} // namespace

std::optional<bool> read_car_night_mode() {
    const std::string raw = run_output(
        "timeout 3 sh -c 'for v in VAPI_isNighttime LOC_solarAngleDayMode GUI_displayMode GUI_dayMode; do "
        "echo \"$v=$(/usr/local/bin/lv $v)\"; done' 2>/dev/null");

    // 1. VAPI_isNighttime: a direct night flag (true = night).
    if (const auto night = as_bool(data_value(raw, "VAPI_isNighttime"))) {
        LOGI(kTag, "night=%d (VAPI_isNighttime)", *night ? 1 : 0);
        return night;
    }
    // 2. LOC_solarAngleDayMode: true = day, so the night flag is the inverse.
    if (const auto day = as_bool(data_value(raw, "LOC_solarAngleDayMode"))) {
        const bool night = !*day;
        LOGI(kTag, "night=%d (LOC_solarAngleDayMode)", night ? 1 : 0);
        return night;
    }
    // 3. GUI side: true = day, so the night flag is the inverse. This build publishes GUI_dayMode
    // rather than GUI_displayMode; whichever answers first wins, the other is skipped when absent.
    if (const auto day = as_bool(data_value(raw, "GUI_displayMode"))) {
        const bool night = !*day;
        LOGI(kTag, "night=%d (GUI_displayMode)", night ? 1 : 0);
        return night;
    }
    if (const auto day = as_bool(data_value(raw, "GUI_dayMode"))) {
        const bool night = !*day;
        LOGI(kTag, "night=%d (GUI_dayMode)", night ? 1 : 0);
        return night;
    }

    LOGW(kTag, "no readable day/night source answered");
    return std::nullopt;
}

} // namespace carplay
