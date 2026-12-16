# AGENTS.md — Architectural Specifications

## Absolute restriction: read-only directory

**This directory is human-owned. AI agents MUST NOT modify its contents under any circumstances.**

This is a mandatory repository constraint, not a suggestion.

### 1. Prohibited operations

AI agents MUST NOT:

- Create files or directories here.
- Edit, rewrite, append to, or reformat existing files.
- Delete, rename, move, or reorganize files.
- Generate architectural specifications.
- Automatically update specifications to match implementation changes.
- Modify architectural requirements to accommodate implementation limitations.
- Weaken, remove, or reinterpret architectural invariants.
- Apply patches, scripts, formatters, generators, or automated migrations that modify this directory.
- Modify this `AGENTS.md` or the directory's `README.md`.

These restrictions apply even when:

- The user requests a repository-wide refactoring.
- A task explicitly asks to update documentation.
- An implementation change makes an architectural document appear outdated.
- An architectural document contains an apparent error or inconsistency.
- An automated tool proposes a change.
- The agent believes the change would improve clarity or correctness.

**Do not interpret a general request to modify the repository as authorization to modify this directory.**

### 2. Permitted operations

AI agents MAY:

- Read architectural specifications.
- Search and reference their contents.
- Use them as requirements when implementing software.
- Compare source code against their requirements.
- Identify implementation discrepancies.
- Report inconsistencies, ambiguities, or potentially incorrect requirements.
- Prepare proposed architectural changes outside this directory for human review.

Reading does not imply permission to modify.

### 3. Architectural authority

Specifications in this directory define the intended architecture of WinAnd.

They are authoritative for:

- System boundaries and component ownership.
- Architectural invariants.
- Execution and memory models.
- Interfaces and interaction contracts.
- Data-flow and lifecycle requirements.
- Correctness and consistency guarantees.
- Architectural constraints and non-goals.

Implementation code MUST conform to these specifications.

Do not redefine the architecture based on the current implementation.

If implementation and specification disagree, report the discrepancy. Do not silently change the specification.

### 4. Handling implementation discrepancies

When an implementation violates or incompletely satisfies an architectural requirement:

1. Identify the relevant specification and requirement.
2. Locate the corresponding implementation.
3. Explain the exact discrepancy.
4. Provide evidence from source code, tests, or runtime behavior.
5. Recommend an implementation correction.
6. Leave this directory untouched.

Do not label an implementation compliant merely because it compiles, initializes successfully, or passes a limited test.

Distinguish verified behavior from assumptions and incomplete work.

### 5. Architectural change proposals

Only an explicitly authorized human decision can change an architectural specification.

AI agents MAY prepare proposals outside this directory, but MUST NOT apply them.

A proposal should identify:

- The existing requirement.
- The proposed change.
- The motivation and supporting evidence.
- Affected components and invariants.
- Compatibility and migration consequences.
- Required implementation and validation work.

A proposal is not an approved architectural change.

### 6. Repository-wide operations

Before executing any operation that could affect multiple files, ensure that this directory is excluded.

This includes:

- Automated formatting.
- Documentation generation.
- Code generation.
- Bulk replacements.
- File moves and renames.
- Cleanup scripts.
- Repository-wide refactoring.
- Automated documentation synchronization.

If an operation cannot reliably exclude this directory, do not execute it. Find an alternative that preserves the restriction.

After repository-wide operations, verify that no file under this directory was modified.

### 7. Conflict resolution

If instructions conflict:

- This directory's read-only restriction MUST be preserved.
- General repository instructions do not authorize modification.
- Automated suggestions do not authorize modification.
- An implementation requirement does not authorize modification.
- An architectural proposal does not authorize modification.

If a human explicitly requests an architectural change, explain that the change requires a separately authorized human-controlled editing process. Do not independently interpret that request as permission for an AI agent to edit the directory.

---

## Final rule

**Read the architecture. Implement the architecture. Verify the implementation. Never rewrite the architecture to justify the implementation.**
