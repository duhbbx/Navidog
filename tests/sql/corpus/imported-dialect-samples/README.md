# Imported dialect samples

These three source collections include server error codes, runtime outcomes,
and version-specific expectations. They are retained for grammar research
and for selecting standalone parser or native-engine regressions.

The default syntax suite reads `tests/sql/syntax`. Move a sample into that
suite after confirming its dialect and version, translating its expectation
into a Navidog diagnostic where applicable, and making its catalog dependencies
explicit. Use an isolated project-owned database for any native execution.
