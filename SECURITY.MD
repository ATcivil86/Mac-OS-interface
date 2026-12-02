# Security Policy

WacOS is a one-person project maintained in spare time, so reports are
handled on a best-effort basis.

## Supported versions

Only the latest numbered release (`build-N`) gets security fixes. Update
through System Settings > General > Software Update and confirm the problem
still reproduces before reporting.

## Reporting a vulnerability

Please do not open a public issue or pull request for a security problem.

Report it privately through GitHub:
https://github.com/renzyxx/WacOS/security/advisories/new

Include the build number, your Windows version, the impact, and steps to
reproduce. If you attach `shell.log`, remove anything personal first.

Please allow a reasonable amount of time for a fix before publishing details.

## In scope

- The lock screen (experimental)
- The updater and its SHA-256 package check
- Siri API key storage (DPAPI) and what Siri sends over the network
- Clipboard history storage in the Dynamic Island
- The title bar DLL and its loader (`WacOSWindow.dll`, `WacOSGancho.dll`),
  which are loaded into other apps
- Network behavior that differs from what "Is it safe?" in the README lists

## Out of scope

- Antivirus false positives (open a normal issue with the threat name)
- Flaws in the third-party AI services you connect, in Windows itself, or in
  bundled Apple and third-party assets
- Attacks that already need administrator rights, or code running as your
  Windows user
- Flaws that exist only in upstream AuthUX, the project the lock screen is
  based on (GPL-3.0). Report those to that project, and tell us too if
  WacOS is affected.
