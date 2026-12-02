# Security and privacy

This is experimental firmware, not a hardened production release.

Do not post API keys, Wi-Fi passwords, vault passphrases, complete serial logs,
raw flash images, SD journals, precise GNSS tracks or captured device identifiers
in public issues or pull requests. Use synthetic examples and redact private
fields before sharing diagnostics.

Report suspected vulnerabilities privately using this repository's private
vulnerability reporting facility when available. If it is unavailable, open an
issue requesting a private contact channel without including exploit details,
credentials or private data.

The vault's protection depends on a strong passphrase and correct board
configuration. RAM-only credential handling does not protect against a compromised
firmware image or physical extraction. A private no-coredump layout reduces one
exposure path; it is not a substitute for a complete device security design.

Do not weaken battery, charging, watchdog, privacy, capture-bank, generation or
radio-ownership guards to reproduce an issue. Keep device backups private and
preserve a recovery path before installing development firmware.
