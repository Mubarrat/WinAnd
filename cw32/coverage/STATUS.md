# Coverage status

- Manual declaration macro invocations in this archive: **362**.
- Public headers: **19**.
- Current declaration list: `current-seed-declarations.txt`.
- Broad SDK family checklist: `api-families.csv` and `../docs/reference-index.md`.
- SDK header inventory tool: `../tools/scan-sdk-headers.cmake`.
- Declaration-level SDK comparison and automatic C++ projection: **not implemented**.

Therefore this archive is not a no-miss or complete Win32 API release. A header
inventory alone cannot establish that every function, type, constant, callback,
COM interface, alias, macro, or architecture-gated declaration has been
projected. Each selected SDK baseline still requires declaration-level
extraction, generation, and ABI validation.
