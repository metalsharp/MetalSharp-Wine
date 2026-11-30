# Steam client IPC on Windows

Notes for `steambridge`, from Steam build 1794536281 (`steamclient64.dll`, 26787480 bytes) under the arm64 MetalSharp
Wine, 2026-11-29. Sources:
- `probe.c`: the handshake capture tool.
- The client and server routines in `steamclient64.dll`, found from the references to the `%s%s_SharedMem*`
  strings.

## Discovery

`HKCU\Software\Valve\Steam\ActiveProcess`:
- `pid`: steam.exe's pid.
- `SteamClientDll64` / `SteamClientDll`: the DLL path.
- `ActiveUser`, `Universe`.

steam_api64 loads `SteamClientDll64` with `LOAD_WITH_ALTERED_SEARCH_PATH`, because it imports tier0_s64 and
vstdlib_s64 from its own folder. It then calls `CreateInterface("SteamClientNNN")`.

## Master objects (session `BaseNamedObjects`)

- `Steam3Master_SharedMemFile`: a 4 KiB section.
- `Steam3Master_SharedMemLock`: an auto-reset event used as a lock. The client opens it with SYNCHRONIZE and takes it;
  Steam gives it back.
- `Steam3Master_SharedMemConnect`: an event the client sets to wake Steam.

## Master section (u32 words)

| off | meaning |
|---|---|
| 0x00 | reply valid |
| 0x04 | state: 0 idle, 1 request, 2 reply, 3 the client took it |
| 0x08 | steam.exe pid (stays) |
| 0x0c | client pid |
| 0x10 | pipe the client reads |
| 0x14 | pipe the client writes |
| 0x18 | the client's "written" event, as a handle in Steam's process |
| 0x1c | the event the client waits on |
| 0x20 | 1: Steam uses the client's duplicates; 0: Steam duplicated its own into the client |

## Client handshake (CIPCClient)

1. Open the three objects, then `WaitForSingleObject(Lock, 5000)`.
2. Write its pid at 0x0c. Then `OpenProcess(PROCESS_DUP_HANDLE, pid at 0x08)` and `DuplicateHandle` into Steam:
   - its two events, at 0x1c and 0x18;
   - from two pipes it creates (8 KiB each), the write end of one (0x14) and the read end of the other (0x10).
3. 0x20 = 1 if every duplicate worked, state = 1, `SetEvent(Connect)`.
4. Poll every 25 ms, up to 5 s, for state 2.
5. If Steam cleared 0x20, close its own pipes and take the handles at 0x10, 0x14 and 0x1c.
6. State = 3, `SetEvent(Connect)`.

## Server side (CIPCServer)

1. `OpenProcess(PROCESS_DUP_HANDLE, client pid)`. When that works, Steam always builds the connection itself:
   - It uses the client's event at 0x18 (when 0x20 was 1).
   - It creates two pipes and an event, duplicates them into the client at 0x10, 0x14 and 0x1c, and sets 0x20 = 0.
2. Reply valid = 1, state = 2.
3. When state is 3: clear the section except 0x08, then `SetEvent(Lock)`.

## Stream

Frames are a u32 length (type byte included), a u8 type, and the payload.

Each side:
- **Writes** a frame as its 5-byte head, then the payload in writes of at most 8 KiB, setting its own "written" event
  after each write.
- **Reads** with `PeekNamedPipe`, resets the peer's event, then blocks in `ReadFile` for 4 bytes and for the rest.

Steam does not answer when the writes are merged. A relay must rebuild the head/payload split.

| type | direction | content |
|---|---|---|
| 9 | both | hello. Client: u32 1, u32 pid, u32 tid. Steam answers with its own. |
| 1 | client → Steam | call: u8 interface, u32 user (0 for global), u32 method id, arguments, u32 trailer |
| 0x0b | Steam → client | the call's result |
| 2 | both | client: an empty poll. Steam: pushed messages (callbacks). |
| 3, 4, 5, 7 | — | seen during setup and shutdown (pipe and user lifetime), not decoded yet |

- **Method ids** are 32-bit. The server dispatch in steamclient64.dll compares them with `cmpl $id, %eax`, and the
  handler names its interface and method in strings. Seen from ELDEN RING:
  - IClientUtils: GetAppID 0x09607ec2, SetAppIDForCurrentPipe 0x3378803e, GetSteamRealm 0xf90fd240,
    GetServerRealTime 0x8c575619, RecordSteamInterfaceCreation 0x108a4716.
  - IClientUser: GetSteamID 0xd6fc3200, BIsSubscribedApp 0x8d36eb50.
  - IClientAppManager: BIsDlcEnabled 0x143d455d, GetCurrentLanguage 0x35373621.
  - IClientUserStats: GetAchievement 0x6d29a975.
- **Pids:** Steam takes the hello's pid as the game process ("Game process added: AppID ... ProcID"). It answers only
  when that process has steamclient64.dll loaded.
