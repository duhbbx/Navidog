# Quesail 0.54.50

## PostgreSQL trigger syntax and completion

- Parse and regenerate CREATE, CREATE OR REPLACE, CONSTRAINT, and DROP TRIGGER statements, including row and statement events, transition tables, deferral, and native argument strings.
- Suggest the target and referenced tables, UPDATE OF columns, and available OLD and NEW fields in WHEN conditions, including while the definition is being typed.
- Use cached trigger-function signatures for EXECUTE FUNCTION and the legacy EXECUTE PROCEDURE spelling. Surface invalid handler types and invalid event or predicate combinations in local analysis.
- Verify trigger definitions and fired rows on PostgreSQL for original, formatted, and regenerated SQL.
