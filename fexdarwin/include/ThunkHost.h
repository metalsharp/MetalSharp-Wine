// Thunk plugins named in FEXDARWIN_THUNKS (include/fexdarwin_thunks.h).
#pragma once

namespace FEXCore {
class ThunkHandler;
}

// Loads the plugins once, after the guest base is known; nullptr when FEXDARWIN_THUNKS names none.
FEXCore::ThunkHandler* FexdarwinLoadThunkPlugins();
