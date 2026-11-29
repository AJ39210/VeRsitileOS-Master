# Installed accounts

The installed `system2/` image uses the account setup and login flow. On first
boot, setup asks for a hostname, a regular account, and separate regular-user
and root passwords. Passwords must be 8–63 printable ASCII characters. Running
`setup` again as root adds another user instead of reinstalling the system.

Account records are stored in `/etc/passwd`, `/etc/shadow`, and `/etc/group`.
Password verifiers use salted PBKDF2-HMAC-SHA256; `/etc/shadow` is restricted
to mode `0600`. The terminal authenticates before starting `/bin/sh` and applies
the account's UID, GID, and supplementary groups.

Available account commands:

| Command | Purpose |
| --- | --- |
| `adduser USER` | Add an account and private home directory. |
| `passwd [USER]` | Change the caller's password, or another user's password as root. |
| `sudo COMMAND [ARGS]` | Run a command as root for members of `sudo` or `wheel`. |
| `su [USER]` | Start a shell as another user; defaults to root. |
| `groupadd GROUP` | Create a group. |
| `usermod -aG GROUP USER` | Add a user to a supplementary group. |
| `usermod -rG GROUP USER` | Remove a user from a supplementary group. |
| `userdel USER` | Remove an account and its group memberships. Its files and home directory are retained. |
| `groupdel GROUP` | Remove a group that is not a user's primary group. |
| `id`, `groups` | Display current identity and group IDs. |

Administrative commands are installed under `/sbin`; the installed shell and
`help` search both `/bin` and `/sbin`. The live `system/` image is separate: it
auto-logs into root and does not use this installed authentication flow. Do not
treat live-ISO autologin as password-protected.
