# Automatic SQLite maintenance

Both native applications schedule VACUUM without expiring records.
In `[general]`, configure:

| Setting | rrserver | rrclient |
|---|---|---|
| db.vacuum.interval | 6h | 3h |
| db.vacuum.restarts | not used | 3 |

Use d/h/m/s, e.g. 1d2h30m, or a bare number of minutes. Zero disables
that trigger. Invalid durations fall back to the documented default.

Each database stores its last successful VACUUM and launch count in
rr_db_maintenance. An unrecorded VACUUM is due at the first startup with
maintenance enabled. Later startup checks compare the persisted timestamp
against wall-clock time and increment the client launch count. A successful
manual Compact DB also resets both. Failed or interrupted attempts remain due.

Runtime maintenance runs on a separate SQLite connection. The server defers
while local or relayed client sessions or TX are active, and cancels if
activity resumes. The client defers during PTT. SQLite still needs its
writer lock for VACUUM, so runtime write contention is possible; failures
are logged and retried. Both applications join the worker before closing
the database. Receiver-directory caches and other auxiliary SQLite databases
are not included.
