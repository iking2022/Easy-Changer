#pragma once

#include <string>

namespace SkinRuntime {

inline bool PrivateResourcePath(const std::string& path) {
    return path.starts_with("skinmod/") ||
           path.starts_with("models/skinmod/") ||
           path.starts_with("materials/skinmod/") ||
           path.starts_with("particles/skinmod/") ||
           path.starts_with("sounds/skinmod/") ||
           path.starts_with("panorama/images/skinmod/") ||
           path.starts_with("panorama/skinmod/") ||
           path.starts_with("scripts/skinmod/") ||
           path.starts_with("animation/skinmod/") ||
           path.starts_with("animgraphs/skinmod/");
}

struct Route {
    std::string original;
    std::string replacement;
};

inline bool AudioResource(const std::string& path) {
    return path.starts_with("sounds/") ||
           path.starts_with("soundevents/") ||
           path.starts_with("scripts/talker/") ||
           path.ends_with(".vsnd") ||
           path.ends_with(".vsndevts") ||
           path.ends_with(".vsndstck") ||
           path.ends_with(".vmix") ||
           path.ends_with(".vdsp") ||
           path.ends_with(".vrr");
}

inline bool NativeHudImage(const std::string& path) {
    return path.starts_with("panorama/images/heroes/") ||
           path.starts_with("panorama/images/hud/abilities/");
}

// Stock Panorama UI code (layouts, styles, scripts). Mods ship replacements
// compiled for older client builds; loading incompatible stock layouts can crash
// match-found/hero pages, so only models, materials, particles, and images route.
inline bool NativePanoramaCode(const std::string& path) {
    return path.starts_with("panorama/") &&
           !path.starts_with("panorama/images/") &&
           (path.ends_with(".vxml") ||
            path.ends_with(".vcss") ||
            path.ends_with(".vjs") ||
            path.ends_with(".vts"));
}

} // namespace SkinRuntime
