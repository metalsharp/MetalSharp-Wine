// Names WineMetalGL in Apple's Metal performance HUD (MTL_HUD_ENABLED=1), as Mullion, DXVK and VKD3D-Proton name
// themselves in it.
#pragma once

namespace wmgl {

// Adds the "WineMetalGL <version>" line to this process's HUD, once. Call it after the process has a Metal device.
// Nothing happens without a HUD, and on iOS.
void showNameInMetalHud();

}  // namespace wmgl
