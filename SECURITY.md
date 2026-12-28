# Security policy

SANG is an early-stage engine library built on pre-alpha Blood. It has not been
audited. Only the latest commit on `main` receives fixes.

## Reporting a vulnerability

Please do not open a public issue. Use GitHub's private form instead:
<https://github.com/96Ems/SANG/security/advisories/new>. Include the commit, the
platform, and the smallest file or code that triggers the problem.

Memory errors in the C layer and in the asset loaders (GLB, PNG, JPEG, WAV, OGG)
are the most useful reports. Load assets only from sources you trust.