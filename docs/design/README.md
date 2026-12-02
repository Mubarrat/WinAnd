# WinAnd design documentation

This directory describes the runtime architecture and separates implemented
behavior from proposed changes. See the [project status](../../README.md#project-status)
for verified capabilities and the [roadmap](../ROADMAP.md) for future work.

- [Ahead-of-time native translation](1-AOT-Translation.md): native ELF
  preparation, syscall traps, TLS fixups, integrity, packaging, and debugging.
