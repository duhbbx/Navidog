# Navidog 0.54.63

## PostgreSQL row-level security configuration

- Parse, format, and regenerate `ALTER TABLE` actions to enable, disable, force, or stop forcing row-level security.
- Complete the target table and the action keywords, including when row-security changes appear alongside other table alterations.
- Track changes to security state in script-local metadata and restore previous state after rollback.
- Verify on PostgreSQL 18 that the original, formatted, and regenerated statements produce identical security flags and row visibility.
