# WinAnd design documentation

This directory describes the runtime architecture, records completion
percentages, and identifies planned behavior. See the [project status](../../README.md#project-status)
for the current verified snapshot and the [roadmap](../ROADMAP.md) for completed
milestones, current priorities, and longer-term work.

- [Ahead-of-time native translation](1-AOT-Translation.md): native ELF
  preparation, syscall traps, TLS fixups, integrity, packaging, and debugging.
- [NT namespace and Binder IPC](2-nt-namespace-binder.md): implemented
  per-runtime Windows private namespace and a subset of cross-process Binder
  transport, with the remaining protocol and service gaps documented.
- [Interactive Android input and GPU presentation](3-interactive-rendering-and-gpu-presentation.md):
  verified ViewRoot input and vsync-driven software rendering, with the ANGLE
  D3D11 presentation design and current implementation boundary.
- [Android 16 desktop windowing for WinAnd](4-android16-desktop-windowing.md):
  proposed multi-task desktop architecture, process boundaries, Section/Event
  IPC safety, independent configuration, and implementation gates.
