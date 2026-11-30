#pragma once
#include <cstdint>

namespace ps2 {
// Display-only options, independent of emulated GS state and save states.
// bit 0: edge antialiasing (FXAA).
// bit 1: contrast-adaptive sharpening (CAS).
// bit 2: smooth PS2 video filter (bilinear video scaling instead of sharp-bilinear).
void set_video_options(std::uint32_t options);
std::uint32_t video_options();
}
