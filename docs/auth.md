# libauth — accounts and authentication

Public API: `shared/include/lumen/auth.h`. Used by `login`, `su`, `lsudo`, `passwd`, `useradd`/`userdel`, the
greeter, the lock screen and the authentication agent. Both editions.

## Files
| File | Mode | Format |
|---|---|---|
| `/etc/passwd` | 0644 | `name:x:uid:gid:gecos:home:shell` |
| `/etc/group` | 0644 | `name:x:gid:member,member` (the password field is preserved: `x`, `!` or empty) |
| `/etc/shadow` | 0600 | `name:hash:lastchg:min:max:warn:inactive:expire:` (shadow(5) layout, days since 1970) |

**Parsing is strict.** A malformed line fails the load with the file and line number; the library never
"repairs" a database or rewrites one it could not parse. Names are `[a-z_][a-z0-9_-]*` (≤ 32, an optional
final `$`); passwd's password field must be `x`; uids/gids are canonical decimals below 2³²−1; home and shell
are absolute paths. No field may contain `:` or a control character, so field edits (e.g. a GECOS with an
embedded newline) cannot inject a line into the file — `lumen_user_set_field` rejects them.

**Saves are atomic.** Under an exclusive `flock` on `/etc/.pwd.lock`, each file is written to `<file>+`
(O_EXCL, fixed mode regardless of umask), fsynced, the old file hard-linked to `<file>-`, renamed into place,
and the directory fsynced. Order: group, shadow, passwd — a new user becomes visible only once their group and
shadow entry exist. A database loaded without the shadow file (non-root readers) cannot be saved.

## Passwords
Argon2id via Monocypher 4.0.2, PHC string format:
`$argon2id$v=19$m=65536,t=3,p=1$<salt>$<hash>` — 16-byte random salt (`getrandom`), 32-byte hash, unpadded
standard base64. Defaults are m = 64 MiB, t = 3, p = 1 (RFC 9106 §4's second recommendation with one lane).
Argon2i and Argon2d hashes verify too; `lumen_pw_needs_rehash` reports hashes weaker than the current defaults
so login can upgrade them.

Stored hashes are parsed with bounds (m ≤ 1 GiB, t ≤ 64, p ≤ 16, salt ≥ 8 bytes, hash ≥ 16 bytes, canonical
base64 only), so a crafted shadow entry cannot exhaust memory. Comparison is constant time and secrets are
wiped after use.

**Verified against** RFC 9106 §5 test vectors (Argon2d, Argon2i, Argon2id with secret and associated data)
and hashes from the reference implementation (via argon2-cffi), including multiple lanes and a UTF-8 password.

## Login (`lumen_auth_check`)
1. **Faillog delay** first: after 3 consecutive failures the next attempt must wait 2 s, then 4, 8, 16, then
   30 s per attempt, even with the right password. A success clears the count. State lives in
   `/var/lib/lumen/faillog` (0600); only existing users are recorded, so guesses cannot grow the file.
2. Unknown users, unusable hashes and `*` entries are verified against a fixed dummy hash at the default cost,
   so response time does not reveal which accounts exist.
3. **Locked accounts** (`!` prefix) are checked against the inner hash: a wrong password gets `DENIED`, and
   only the right password learns `LOCKED`, so locking does not leak to guessers.
4. An empty hash is refused unless `allow_empty` is set.
5. After a correct password: account expiry (`EXPIRED`), then password age (`PW_EXPIRED` when
   `lastchg = 0` or `lastchg + max` has passed).

Known limitation: the faillog delay applies only to existing users, so an attacker who triggers a delay learns
that the name exists. Recording guesses for unknown names would let anyone fill the faillog; we accept the
smaller leak.

## lsudo timestamps
`/run/lumen/lsudo/<uid>-<session>` (directory 0700, file 0600, both owned by the effective user — root in
production) holds the boot id and `CLOCK_BOOTTIME` seconds. A stamp is valid for 300 s, only in the same boot,
for the same user and session, and only if nobody else could have written it (owner and mode checked).
Wall-clock changes do not extend it. `lumen_ts_clear` removes all of a user's stamps (used at logout).
