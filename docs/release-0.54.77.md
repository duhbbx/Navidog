# Quesail 0.54.77

- Parse, check, and regenerate MySQL and MariaDB `CREATE EVENT` and `ALTER EVENT` with single-statement or compound bodies.
- Complete tables, columns, functions, procedures, and local variables inside `DO`. Resolve unqualified references in the database named by a qualified event.
- Represent one-time and recurring schedules, start and end expressions, completion policy, status, and rename independently. Keep omitted attributes unchanged when emitting `ALTER EVENT`.
- Recognize the virtual `DUAL` source in schedule expressions and validate that known stored routines and user tables are confined to the event body.
- Compared original, formatted, and generated event definitions against isolated MySQL and MariaDB servers.
