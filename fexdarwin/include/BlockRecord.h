#pragma once
// FEXDARWIN_BLOCK_RECORD_MATCH (BlockRecord.cpp): the guest state at each thread's latest block entries.
extern "C" void fexdarwin_block_record_entry(void* Entry);
void FexdarwinBlockRecordDump(const char* Why);
