---
name: parallel-worktrees
description: Use when splitting a repository task across multiple AI agents or workstreams that can proceed independently.
---

# Parallel Worktrees

Run independent repository tasks in separate worktrees, then integrate their
commits in one checkout. This keeps edits and build outputs isolated while
making shared files and dependencies visible before integration.

## 1. Confirm the work can run in parallel

Split work only when each task can make progress without waiting for another
task's implementation. Record dependencies and decide which work must happen
first. If tasks need the same files or interface, assign one owner for that
boundary or define the interface before splitting the work.

Do not create branches or worktrees until the user has requested parallel work
or authorized those Git operations. Do not parallelize just to increase the
number of agents.

## 2. Set a shared base and task boundaries

In the real repository, record the root, base commit, remote, and working-tree
status. Preserve any pre-existing edits. Give each agent:

- the shared base commit and its own worktree path and branch name;
- the files or subsystem it owns, including files it must not edit;
- the behavior, boundaries, and compatibility constraints;
- acceptance criteria and the build or tests it must run;
- a requirement to report its commit SHA, changed files, checks, and known gaps.

Make ownership explicit for shared files such as CMake configuration, public
headers, central documentation, and test registration. Assign one owner or
sequence those edits.

## 3. Create isolated worktrees

From the integration checkout, create one branch and worktree per task at the
same base commit. On Windows PowerShell, for example:

```powershell
$base = git rev-parse HEAD
git worktree add -b codex/input ..\WinAnd-input $base
git worktree add -b codex/aosp-download ..\WinAnd-aosp-download $base
```

Each worktree has its own source tree and build directory. Use the repository's
documented presets from inside that worktree so `${sourceDir}` resolves to its
own build output. Do not point parallel builds at one mutable build directory,
package output, or temporary artifact path.

## 4. Keep agents within their contracts

Agents inspect the real source and callers before editing, make scoped changes,
add relevant regression coverage and documentation, and run their assigned
checks. They commit only their task changes on their own branch. If work reveals
a shared-interface change, pause dependent work and have the integration owner
review and define that contract before others continue.

Agent branches are local only. Never push or otherwise publish a task branch.
The integration owner merges approved work into `main`; only `main` may be
published, and only with the user's explicit authorization.

Keep runtime sessions, generated packages, caches, and temporary files isolated
when concurrent runs could overwrite or lock one another's inputs. Never stop
another agent's process or remove its worktree to resolve contention.

## 5. Integrate and verify

The integration owner reviews every commit and its complete diff, then merges or
cherry-picks commits into the integration branch sequentially. Resolve conflicts
there, keeping the behavior and tests from each task. Run the relevant build and
test suite on the combined tree; report any gates that remain red. Separate
green runs do not establish that the combined result is green.

Keep task branches local. Do not push them or open pull requests from them. If
publication is authorized, publish the integrated `main` branch only.

Keep each worktree until its changes are included and its status is understood.
Remove a worktree only after confirming it has no unique uncommitted work and
the user has authorized cleanup. Use `git worktree remove` from another
worktree; do not delete a registered worktree directly in Explorer.

## Example task split

For independent runtime input and AOSP download fixes, assign the input agent
the input dispatcher and focused tests, and the AOSP agent the downloader and
its tests. Have one integration owner review both changes and run the combined
Windows build and CTest suite.
