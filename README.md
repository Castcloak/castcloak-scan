# castcloak-scan

Decides whether one video frame is safe to broadcast. A standalone Windows program that contains no OBS code
and talks to the app through `include/cloak-guard-protocol.h`. It works offline and never stores or logs what it reads.

    cmake -S . -B build -G "Visual Studio 18 2026" -A x64
    cmake --build build --config Release
    python test/eval.py <any long English text file> [random seed]

Copy `castcloak-scan.exe` next to `obs64.exe`. Without it Castcloak only sends the protection screen.

License: GNU GPL version 2 or later, see `LICENSE`.
