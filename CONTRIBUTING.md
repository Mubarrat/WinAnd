# Contributing to WinAnd

Contributions can include compatibility reports, fixes, C++ tests, and documentation. Follow the [code of conduct](CODE_OF_CONDUCT.md) in all project discussions.

WinAnd is a non-commercial project without a paid support team. Maintainers and
contributors check the repository occasionally, so responses are not guaranteed.

## Report a problem

For bugs, open an Issue first so the problem can be tracked. You do not need to
provide a fix to report a bug; if you can fix it, a Pull Request is welcome too.
Report suspected security issues promptly through the
[private security reporting process](SECURITY.md), not in a public Issue or
Discussion.

For feature requests and improvements, start a Discussion before opening an
Issue or Pull Request. If you can, try building the improvement yourself and
share what you learn.

Include the WinAnd revision, command and options, Windows version and architecture, and the runtime revision or folder in use. Describe what you expected and what happened. For launch failures, include the complete diagnostic and the output of `winand doctor --json`. Identify the input format and whether split APKs were involved when relevant.

For an ART import failure, attach the file shown under **Full report** in the launch dialog. Include the AOSP branch, target, and build ID. For a VM probe failure, include the last startup stage and the translation plans used. See the [ART diagnostics guide](winand/SUPPORT.md#art-startup-diagnostics).

Use a small, redistributable reproduction when possible. Remove credentials and personal information from logs. Send suspected vulnerabilities through the [private security reporting process](SECURITY.md).

## Make and test a change

1. Build and run the existing tests using the [README](README.md).
2. Keep public headers under the owning project's `include/` directory and implementations in `src/`. Follow the surrounding project's conventions.
3. Write separate Arrange–Act–Assert test functions and follow the test style in the nearest project. Cover affected failure paths as well as the expected behavior. Use CRLF line endings for edited source and documentation.
4. Preserve compatibility with existing package overlays, configuration files, and launch ABIs. If a change touches one of these contracts, describe how you verified it against previously built artifacts.
5. Run `ctest --test-dir build/winand --output-on-failure`. For Windows registration, services, elevation, or signing changes, use the relevant checks in the [support guide](winand/SUPPORT.md).

For libc changes, compare the declarations, struct layout, and behavior with
the corresponding AOSP Bionic source. Exercise guest-facing ABI changes
with a compiled x86-64 ELF fixture when applicable. For changes to ART
imports, rerun the staged-image audit and record the image revision, the
remaining imports, and how far startup progressed. See the
[focused test commands and ART diagnostics](winand/SUPPORT.md#art-startup-diagnostics).

## Submit a change

Explain the problem, what changed, and how you verified it. Mention any behavior that still needs testing on Windows or with an Android runtime. Keep unrelated changes out of the review.

Preserve existing copyright and license notices. For imported code or test fixtures, document the source, applicable terms, and any modifications. Keep local build output, downloaded system images, and proprietary application binaries out of the submission. See the [licensing guide](LICENSING.md).

General project questions can be sent to [contact@mubarrat.com](mailto:contact@mubarrat.com).
