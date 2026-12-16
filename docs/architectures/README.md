# Architectures

This directory contains the authoritative architectural specifications of WinAnd.

**Human-owned. AI agents MUST NOT modify this directory.**

## 1. Authority

Documents in this directory define the intended architecture of WinAnd, including its:

- Architectural principles and invariants.
- Component responsibilities and ownership boundaries.
- Interfaces and interaction contracts.
- Execution and data-flow models.
- Correctness and consistency requirements.
- Architectural constraints and non-goals.

These specifications define what the implementation MUST satisfy. They are not descriptions of whatever the current source code happens to implement.

An implementation discrepancy does not authorize changing the architecture to accommodate the implementation.

## 2. AI agent restrictions

AI agents MUST treat this directory as read-only.

AI agents MUST NOT:

- Create, modify, rewrite, or generate files in this directory.
- Delete, rename, move, or reorganize its contents.
- Weaken, remove, reinterpret, or silently replace architectural requirements.
- Change architectural principles to make an existing implementation appear compliant.
- Automatically synchronize architectural specifications with implementation changes.
- Treat temporary workarounds or incomplete implementations as new architectural requirements.
- Claim architectural compliance based solely on documentation or successful startup tests.

These restrictions apply to all AI-assisted workflows, including code generation, refactoring, documentation updates, automated maintenance, and repository-wide cleanup.

AI agents MAY read and reference these specifications when implementing or reviewing code.

## 3. Implementation conformance

Implementation MUST conform to the applicable architectural specifications.

When the implementation contradicts an architectural requirement, the discrepancy MUST be reported rather than silently resolved by changing the specification.

An AI agent encountering such a discrepancy MUST:

1. Identify the violated architectural requirement.
2. Locate the relevant implementation and explain the discrepancy.
3. Provide supporting evidence, such as source-code references, execution traces, or test results.
4. Propose an implementation correction or explain why the requirement appears infeasible.
5. Leave the architectural specification unchanged.

Architectural requirements remain authoritative even when they are incomplete, difficult to implement, or not yet satisfied.

## 4. Architectural changes

Only an explicitly authorized human decision may change an architectural specification.

An architectural change MUST be deliberate and reviewed. It should include:

- The requirement being changed.
- The reason for the change.
- The affected architectural components and invariants.
- The consequences for existing implementations.
- Required migration and conformance work.

AI agents may prepare proposals outside this directory, but MUST NOT apply the proposed architectural changes.

## 5. Separate architecture from implementation status

Architectural specifications describe the intended system.

Implementation status, progress reports, known limitations, experiments, and test results belong in their respective implementation documentation.

Use explicit distinctions:

| Classification | Meaning |
|---|---|
| Required | A normative architectural requirement. |
| Implemented | The implementation demonstrably satisfies the requirement. |
| Partial | Only some documented cases or conditions are supported. |
| Planned | Not yet implemented. |
| Unsupported | Explicitly outside current implementation support. |
| Unverified | Implementation may exist, but sufficient evidence is unavailable. |

Never change an architectural requirement merely because its implementation is incomplete.

A passing test proves only the behavior that the test actually exercises.

## 6. Conflict resolution

When source code, implementation documentation, AI-generated suggestions, and an architectural specification disagree, the architectural specification takes precedence.

The discrepancy must be resolved through implementation changes or an explicitly approved architectural revision.

No implementation change, automated refactoring, generated documentation, or agent decision implicitly modifies this directory's authority.

---

**Architecture defines what WinAnd must be. Implementation demonstrates whether WinAnd satisfies it. Evidence establishes what has actually been verified.**

These are separate responsibilities and MUST remain separate.
