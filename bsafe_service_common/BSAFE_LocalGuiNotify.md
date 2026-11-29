# BSAFE Local GUI Notify protocol

Version **1**. Normative wire format is defined here and in `local_gui_notify_protocol.h` (C++). The desktop Agent GUI implements the client in `LocalIpcNotifyClient.cs` / `LocalGuiNotifyProtocol.cs`.

## Role

The **BSAFE Service** pushes short **frames** to one or more **local subscribers** (typically the BSAFE Agent WPF app) when machine-local state changes in ways the GUI would otherwise learn only by polling. This path is **not** used by the Manager web app. The Manager still talks only to the service (HTTP / WebSocket / command queue).

## Transport

| Item | Value |
|------|--------|
| Mechanism | Windows **named pipe**, server in the service process |
| Pipe path (Win32) | `\\.\pipe\BSAFE.LocalNotify` |
| Logical name (.NET `NamedPipeClientStream`) | `BSAFE.LocalNotify` |
| Direction | **Outbound** from service: service writes, client reads |
| Encoding | **UTF-8** |
| Multiple clients | Supported (`PIPE_UNLIMITED_INSTANCES`). Each connected client receives a **copy** of every frame. |

### Security (reference)

The service creates the pipe with a DACL that allows **Authenticated Users** to **read** from the pipe (client side), matching the policy intent of the main control pipe. Exact SDDL is implementation-defined but must allow interactive Agent GUI sessions to connect.

## Framing

1. A **frame** is a byte sequence that **must** end with the two-byte delimiter **CRLF CRLF** or **LF LF** (`\n\n`). Implementations today use `\n\n` only.
2. Clients **must** buffer reads and **split** on the first `\n\n` that completes a frame. A single `Read` may contain **multiple** frames or a partial frame.
3. **Maximum frame size** (recommended): **65536** bytes. Senders must not exceed this; clients may drop or reset on overflow.

## Payload format (inside one frame)

Payload is **line-oriented text**, identical to the **serialize rules** of `BsafeIpc` in `ipc_protocol.h`:

- One line per `key=value`.
- Keys and values use the same **escape rules** as local IPC: `\` → `\\`, newline → `\n`, `=` → `\e`.
- The line with key **`verb`** is **required** and identifies the frame type.
- Other keys are frame-specific.
- Parsing ends at the **first empty line** after non-empty lines, or at end-of-frame (the outer `\n\n` delimiter already delimits the frame; inner empty line is optional if no extra blank lines appear before `\n\n`).

**Serialization reference:** `BsafeIpc::serialize` / `BsafeIpc::parse` in `ipc_protocol.h`. Notify frames are valid `BsafeIpc::Message` serializations with `verb` set.

### Protocol version (implicit)

**Version 1** has no required `proto` field. A future version may add `proto=2` as a field; clients that do not understand a `proto` value **must** ignore unknown frames or ignore unknown fields only.

## Frame types

### 1. `verb=license_state`

Emitted when the **license policy epoch** on the service advances (local IPC license actions, remote license CLI, etc.).

| Field | Required | Meaning |
|-------|----------|---------|
| `verb` | yes | Literal `license_state` |
| `epoch` | yes | Decimal `uint64` monotonic counter. GUI may align its last-seen epoch with this value. |

Example (unescaped):

```text
verb=license_state
epoch=7

```

### 2. `verb=manager_event`

Emitted when **Manager-driven** work on this agent completes or is denied: `ipc_query` command queue handling, or remote **CLI** execution (including policy denial before run).

| Field | Required | Meaning |
|-------|----------|---------|
| `verb` | yes | Literal `manager_event` |
| `source` | yes | `ipc_query` or `remote_cli` |
| `detail` | yes | For `ipc_query`: the IPC verb string (underscore form, e.g. `plan_add`). For `remote_cli`: first token of the CLI invocation (often hyphenated, e.g. `plan-add`, or `policy_blocked` when blocked before dispatch). |
| `status` | yes | See **Status values** below. |

Example:

```text
verb=manager_event
source=ipc_query
detail=plan_add
status=completed

```

## `status` values (`manager_event`)

| Value | Meaning |
|-------|---------|
| `completed` | Work finished with success (IPC `ok`, or CLI exit 0). |
| `failed` | Work finished with failure (IPC not ok, CLI non-zero exit, etc.). |
| `cancelled` | CLI run ended as cancelled/timeout (implementation-specific exit codes). |
| `denied` | Not executed: disallowed IPC verb, CLI policy block, etc. |

## Client behavior (normative)

1. **Connect** with retry/backoff if the service is not yet listening.
2. **Read in a loop**, maintain a **backlog** string, **split** on `\n\n`, parse each chunk with the same rules as `BsafeIpc::parse` (key/value unescape).
3. On **disconnect** or read error, **reconnect** with backoff.
4. **Idempotency**: duplicate frames are allowed; clients should tolerate repeated `license_state` or `manager_event` with the same `epoch` / semantic content.
5. **Threading**: callbacks may arrive on I/O threads; **marshal to the UI thread** before touching WPF state.

## Relationship to `activity_status`

The GUI may still poll `activity_status` over the **control pipe** for progress and as a fallback if the notify connection drops. Notify frames reduce latency for **completed** Manager interactions and **license** changes; they do not replace all polling unless extended in a future protocol version.

## File map

| Artifact | Purpose |
|----------|---------|
| `bsafe_service_common/BSAFE_LocalGuiNotify.md` | This specification |
| `bsafe_service_common/local_gui_notify_protocol.h` | C++ constants and frame builders |
| `bsafe_service_common/ipc_protocol.h` | Escape/serialize rules (shared) |
| `bsafe_ui/LocalGuiNotifyProtocol.cs` | C# constants (must stay aligned with this spec) |
| `bsafe_ui/LocalIpcNotifyClient.cs` | C# client (read, parse, reconnect) |
| `bsafe_ui/MainWindow.LocalGuiNotify.cs` | Agent GUI dispatch (license vs manager_event, plan reload heuristics) |
