# veilcast-scan

Decides whether one video frame is safe to broadcast. A standalone Windows program that contains no OBS code
and talks to the app through `include/veil-guard-protocol.h`. It works offline and never stores or logs what it reads.

    cmake -S . -B build -G "Visual Studio 18 2026" -A x64
    cmake --build build --config Release
    python test/eval.py <any long English text file> [random seed]

Copy `veilcast-scan.exe` next to `obs64.exe`. Without it Veilcast only sends the protection screen.
