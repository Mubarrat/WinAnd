# Security policy

## Report a vulnerability privately

Email [security@mubarrat.com](mailto:security@mubarrat.com). Use a subject that identifies WinAnd and the affected component. Please keep reports and sensitive attachments out of public issue trackers and pull requests while maintainers investigate.

Include the following information when available.

- WinAnd revision or build, runtime revision, Windows version, and architecture.
- The affected command or component, required permissions, and exact reproduction steps.
- What a person could do by triggering the issue and which files, settings, or privileges could be affected.
- A minimal sample or relevant logs with credentials and personal data removed. If the sample is sensitive or cannot be redistributed, describe it and ask for a private way to share it.

Maintainers will use the report to reproduce the issue, assess impact, and coordinate disclosure with you. Please allow time for investigation and remediation before publishing technical details. If you have a disclosure deadline, include it in your report. Affected versions and fix availability will depend on the issue.

## Security model

WinAnd runs Android code with the Windows permissions available to the launching process. Android application permissions do not form a Windows sandbox. Use external isolation when you need to restrict access to host resources.

Issues in package parsing, runtime loading, executable updates, installation, or service management may have security impact. Access that follows directly from the launching process's Windows permissions is expected. An unexpected increase in privileges or a bypass of a WinAnd security check is worth reporting.

For community abuse, use the reporting address in the [code of conduct](CODE_OF_CONDUCT.md).
