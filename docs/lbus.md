# Lumen Bus (`lbus`) — specification

The desktop IPC bus for both editions (PLAN.md §7.0.1). One **system bus** and one **session bus** per
user session. A daemon (`lbusd`) routes messages between connections over Unix domain stream sockets.
Clients use `liblbus` (`shared/include/lumen/lbus.h`). `lbusctl` is the command-line tool.

Status: **version 1**, implemented (S0): `shared/lib/liblbus`, `shared/services/lbusd`, `shared/cli/lbusctl`.
Tests: `tests/unit/test_lbus_codec.c`, `tests/integration/test_lbus_bus.c`, fuzzers in `tests/fuzz/`. Any incompatible change bumps the magic/version and is recorded here.

## 1. Addresses

| Bus | Default socket | Override |
|---|---|---|
| system | `/run/lumen/system.bus` | `LUMEN_BUS_SYSTEM` |
| session | `$XDG_RUNTIME_DIR/lumen/session.bus` | `LUMEN_BUS_SESSION` |

`LUMEN_BUS_ADDRESS` (set for activated services) names the bus that started the process.

## 2. Values

Every value is self-describing: a 1-byte tag followed by its payload. All integers are little-endian.

| Tag | Type | Payload |
|---|---|---|
| `n` | nil | — |
| `b` | bool | 1 byte, 0 or 1 |
| `i` | int64 | 8 bytes |
| `u` | uint64 | 8 bytes |
| `d` | double | 8 bytes, IEEE-754 |
| `s` | string | u32 length + bytes; valid UTF-8, no NUL bytes |
| `y` | bytes | u32 length + bytes |
| `a` | array | u32 count + `count` values (may be mixed types) |
| `m` | map | u32 count + `count` × (string key without tag: u32 len + bytes, then a value); keys unique |
| `h` | fd | u32 index into the message's fd list; each index used at most once |

Limits (decoders reject anything larger): nesting depth 32, string/bytes 16 MiB, total message 16 MiB,
16 fds per message, 1,000,000 elements in one array, 4096 entries in one map, map keys up to 4096 bytes.

**Signatures** describe the top-level arguments of a method or signal: one tag per argument, plus `v`
for "any type". Example: `su` = (string, uint64). The empty signature is `""`.

### Text form (used by `lbusctl` and logs)
`nil`, `true`/`false`, `42` (int), `42u` (uint), `1.5`, `"text"` (C-style escapes `\" \\ \n \t \r \uXXXX`),
`bytes:0aff`, `fd:3`, `[v, v]`, `{"key": v, "k2": v}`.

## 3. Messages

Fixed 24-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `LBS1` |
| 4 | 1 | type: 1 CALL, 2 REPLY, 3 ERROR, 4 SIGNAL |
| 5 | 1 | flags: 0x1 NO_REPLY_EXPECTED, 0x2 NO_AUTO_START |
| 6 | 1 | number of fds sent with this message (SCM_RIGHTS, in the same `sendmsg`) |
| 7 | 1 | reserved, 0 |
| 8 | 4 | serial (non-zero, per sender) |
| 12 | 4 | reply serial (REPLY/ERROR: serial of the CALL; else 0) |
| 16 | 4 | payload length |
| 20 | 4 | reserved, 0 |

Payload = **fields map** value, then **body** array value.

Fields: `dest` (string), `path`, `iface`, `member`, `error` (ERROR only), and — set by the daemon only,
ignored if a client sends them — `sender` (unique name) and `uid` (uint).

Required fields: CALL needs `path` + `member` (+ `dest` except to the daemon itself, which is the
default destination `lumen.Bus`); SIGNAL needs `path` + `iface` + `member`; ERROR needs `error`.

### Names
- **Unique names** `:1.<n>` are assigned by the daemon on connect and never reused while it runs.
- **Well-known names** are dotted identifiers like `lumen.Notifications` (2+ elements, each `[A-Za-z_][A-Za-z0-9_-]*`, max 255).
- **Paths**: `/` or `/seg/seg` with segments `[A-Za-z0-9_]+`.
- **Interfaces** follow well-known-name rules; **members** are `[A-Za-z_][A-Za-z0-9_]*`.

## 4. Daemon interface — destination `lumen.Bus`, path `/lumen/Bus`, interface `lumen.Bus`

| Method | In | Out | Notes |
|---|---|---|---|
| `Hello` | `""` | `s` | Must be the first call; returns the unique name |
| `RequestName` | `su` | `u` | Flags: 1 ALLOW_REPLACEMENT, 2 REPLACE_EXISTING, 4 DO_NOT_QUEUE. Result: 1 PRIMARY_OWNER, 2 IN_QUEUE, 3 EXISTS, 4 ALREADY_OWNER |
| `ReleaseName` | `s` | `u` | 1 RELEASED, 2 NON_EXISTENT, 3 NOT_OWNER |
| `ListNames` | `""` | `a` | Unique and well-known names |
| `ListActivatableNames` | `""` | `a` | From service files |
| `NameHasOwner` | `s` | `b` | |
| `GetNameOwner` | `s` | `s` | Error `lumen.Error.NameHasNoOwner` |
| `AddMatch` / `RemoveMatch` | `m` | `""` | Rule keys (all optional): `type` (`"signal"`…), `sender`, `path`, `path_namespace`, `iface`, `member`, `arg0` |
| `GetConnectionCredentials` | `s` | `m` | `{uid, gid, pid}` |
| `StartServiceByName` | `s` | `u` | 1 STARTED, 2 ALREADY_RUNNING |
| `BecomeMonitor` | `""` | `""` | Receive a copy of every message; root on the system bus |

Signals from `lumen.Bus`: `NameOwnerChanged(s name, s old_owner, s new_owner)` (broadcast; empty string = none),
`NameAcquired(s)` and `NameLost(s)` (unicast to the affected connection).

Name ownership follows a queue: the first requester owns the name; later requesters queue unless they pass
DO_NOT_QUEUE; REPLACE_EXISTING takes over only if the owner allowed replacement. When an owner releases a
name or disconnects, the next in queue becomes the owner.

## 5. Activation

Service files (`*.service`, libconf INI) in the daemon's service directories
(`/usr/share/lumen/bus-services/` by default; `--services-dir` adds more):

```ini
[Service]
Name = lumen.Example
Exec = /usr/libexec/lumen-example --flag "quoted arg"
User = root            # system bus only (optional)
```

A CALL to a well-known name with no owner (and without NO_AUTO_START) starts the service with
`LUMEN_BUS_ADDRESS` set; the message is queued until the service owns the name. If the process exits
first, or 25 s pass, the caller gets `lumen.Error.ActivationFailed`.

## 6. Security

- Every message the daemon forwards carries the sender's unique name and uid, which receivers can trust.
- **Session bus:** only connections with the daemon's own uid (or root) are accepted.
- **System bus:** owning a well-known name needs uid 0, or a policy file (`--policy-dir`, default
  `/usr/share/lumen/bus-policy/`) that allows it:
  ```ini
  [Own lumen.NetworkManager]
  Users = 0
  Groups = netdev
  ```
- Receivers decide per method who may call it (using the uid); privileged actions go through the auth
  agent (PLAN.md §7.0.6).
- Connection limits: 4096 in total and, on the system bus, 256 per non-root uid.
- Per-connection limits: 64 MiB of queued outgoing data (a slow reader is disconnected), 512 match rules,
  64 well-known names, 4096 pending calls.

## 7. Standard errors

`lumen.Error.Failed`, `ServiceUnknown`, `NameHasNoOwner`, `UnknownObject`, `UnknownInterface`,
`UnknownMethod`, `UnknownProperty`, `PropertyReadOnly`, `InvalidArgs`, `AccessDenied`, `NoReply`,
`LimitsExceeded`, `ActivationFailed`, `Disconnected`. The body of an ERROR is `[s message]`.

## 8. Standard object interfaces (implemented by liblbus for every exported object)

- `lumen.Introspectable.Introspect() → m`: `{ "<iface>": { "methods": {name: {"in": sig, "out": sig}},
  "signals": {name: sig}, "properties": {name: {"sig": sig, "access": "read"|"readwrite"}} } }`.
- `lumen.Properties.Get(s iface, s name) → v`, `Set(s iface, s name, v value)`, `GetAll(s iface) → m`,
  signal `PropertiesChanged(s iface, m changed)`.
- `lumen.Peer.Ping() → ""`.
