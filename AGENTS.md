# ttyworld

ttyworld is a native-first C17 ASCII 3D renderer. [PLAN.md](PLAN.md) defines the milestones and checks. Start only the phase the operator approves.

- Keep the renderer independent of file and display I/O. The caller supplies the output and scratch buffers; do not allocate in the steady-state render path.
- Check visibility and lighting with small fixed scenes. Also inspect the real output when changing glyph presentation or viewer controls.
- Keep the native build independent of web tooling. Treat campus geometry as scene data, not renderer logic.
- Use the smallest design that meets a verified need. Add no abstraction, dependency, or optimization without a concrete reason.
