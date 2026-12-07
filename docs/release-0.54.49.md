# Quesail 0.54.49

## Oracle package completion

- Complete packages, packaged functions, and packaged procedures using the active schema and qualified paths. Named arguments are suggested from each available overload.
- Read package signatures from Oracle metadata and persist them in the local cache. Package members retain their owner and stay separate from standalone routines.
- Carry package declarations into subsequent statements in the same script. Replacement and DROP statements update the visible signatures before the script runs.
- Recognize VALUE as a legal Oracle identifier and emit zero-argument routine declarations without an empty parameter list.
