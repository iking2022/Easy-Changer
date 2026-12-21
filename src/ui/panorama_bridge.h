#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace PanoramaBridge {

bool Init(int toggleVirtualKey = VK_F6);
void RequestToggle();
void Shutdown();

} // namespace PanoramaBridge
