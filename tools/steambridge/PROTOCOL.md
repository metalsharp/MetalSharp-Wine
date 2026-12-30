<img src="../../docs/images/steambridge-protocol.svg" alt="" width="100%">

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

Both ends use one pipe class (in steamclient64.dll, its vtable at 0x1393753b0 in this build):

- **Write** (0x138919840): the 5-byte head in one `WriteFile`, then the payload. The writer sets its event **once per
  frame**: after the first payload write, which is at most 1 KiB when it signals, or after the head when there is no
  payload. The rest of the payload follows in writes of up to 1 MiB with no further signal. A caller can ask for no
  signal at all.
- **Has data** (0x138919640): `PeekNamedPipe` for 5 bytes, which also gives the frame's type.
- **Read** (0x1389196c0): resets the writer's event, then `ReadFile` for 4 bytes, which must come back whole, and
  `ReadFile` in pieces of at most 1 KiB until the frame is complete. Both block.
- **Wait** (0x1389197d0): waits on the writer's event.

What follows for a relay:

- **No signal of its own.** A signal with nothing behind it sends the reader into a blocking read of an empty pipe.
  In Steam that reader is the `IPC:CSteamEngine` thread, which every client shares, Steam's own UI included: Steam
  goes stale until the game's next frame. In the game it is the thread that asked.
- **Every signal the writer gives must arrive**, after the bytes it wrote before it. Steam's "callbacks waiting"
  notice (type 7) reaches the game's thread only through it.
- **A signal must not wait behind a large frame.** The writer signals after the first 1 KiB and may then block until
  the reader takes the rest.
- **A signal can come after the relay has read its frame's head.** The writer's event is looked at before every read of
  the pipe, or the rest of the frame overtakes the signal and the previous rule is broken.
- **The head in one write**, because of the 4-byte read.

| type | direction | content |
|---|---|---|
| 9 | both | hello. Client: u32 1, u32 pid, u32 tid. Steam answers with its own. |
| 1 | client → Steam | call: u8 interface, u32 user (0 for global), u32 method id, arguments, u32 trailer |
| 0x0b | Steam → client | the call's result |
| 2 | both | client: an empty poll. Steam: pushed messages (callbacks). |
| 7 | Steam → client | no payload: callbacks are waiting. The client then polls with type 2. |
| 3, 4, 5 | — | seen during setup and shutdown (pipe and user lifetime), not decoded yet |

- **Method ids** are 32-bit. The server dispatch in steamclient64.dll compares them with `cmpl $id, %eax`, and the
  handler names its interface and method in strings. Seen from ELDEN RING:
  - IClientUtils: GetAppID 0x09607ec2, SetAppIDForCurrentPipe 0x3378803e, GetSteamRealm 0xf90fd240,
    GetServerRealTime 0x8c575619, RecordSteamInterfaceCreation 0x108a4716.
  - IClientUser: GetSteamID 0xd6fc3200, BIsSubscribedApp 0x8d36eb50.
  - IClientAppManager: BIsDlcEnabled 0x143d455d, GetCurrentLanguage 0x35373621.
  - IClientUserStats: GetAchievement 0x6d29a975.
  - Going online (2026-11-30): IClientUser 0x25d6bb1c with (NULL, 0) returns an API call handle
    (RequestEncryptedAppTicket). Steam then pushes callback 703 (SteamAPICallCompleted) naming callback 154
    (EncryptedAppTicketResponse). The game fetches the result with IClientUtils 0x2d3d3979 and the ticket with
    IClientUser 0xe0468cb5 (GetEncryptedAppTicket).
  - Also seen: IClientFriends 0x8f40e116 (the persona name), IClientUser 0x65850106 (returns 1; BLoggedOn by its
    use).
- **Pids:** Steam takes the hello's pid as the game process ("Game process added: AppID ... ProcID"). It answers only
  when that process has steamclient64.dll loaded.

## The bridge's own connections

Each TCP connection from fake to host starts with a u32 that says what it is:

- `0xfffffffe`: a client's pipes. Chunks follow both ways: a u32 length and that many bytes read from a pipe, or a
  length of 0 for a signal of the writer's event.
- `0xffffffff`: the control connection, one for the game's life. host answers with Steam's `ActiveUser` (u32) and
  nothing else crosses it. Its end is the message: see README.md.
