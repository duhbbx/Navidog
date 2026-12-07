# Quesail 0.54.61

## Oracle package specification and body scope

- Complete and bind public package routines inside the body before their definitions appear. Read signatures from an earlier specification in the same script or from catalog metadata.
- Complete existing packages after `CREATE PACKAGE BODY` and `DROP PACKAGE BODY`, including schema-qualified names.
- Parse and regenerate body-only drops while retaining the public specification in the script context.
- Verify on Oracle that a cached public procedure is available before its definition and that a body-only drop leaves the specification.
