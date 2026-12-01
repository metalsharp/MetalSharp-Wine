#pragma once
#include <cstdint>
// FEXDARWIN_CODE_EVENTS (CodeEvents.cpp). Kinds: 1 compile, 2 revive, 3 watch, 4 invalidate, 5 smc write fault,
// 6 guarded store, 7 page left write tracking.
namespace CodeEvents {
void Init();
bool Enabled();
void Note(int Kind, uint64_t Rip, uint64_t Start, uint64_t Len);
void DumpPage(uint64_t Addr);
} // namespace CodeEvents
