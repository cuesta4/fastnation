# dnscope

One CLI for investigating the fastnation port without Ghidra, ReClass or rebuilding: decompiled code and symbols, live
memory, disassembly, Frida hooks with full SysV registers (xmm included), hardware watchpoints, parallel memory search,
GPU time of every frame with spikes traced to the pass, draw or dispatch and shader behind them.
Commands, address rules and pitfalls: [SKILL.md](SKILL.md).

Setup (Windows):

```
py -3.14 -m pip install uv frida frida-tools   # Frida ships abi3 wheels only: the CLI runs on a GIL build
uv python install 3.14t                         # free-threaded Python for memory.py (find, external polling)
py -3.14 -m pip install -e tools/dnscope       # puts dnscope.exe on PATH, pointing at this directory
```

`fn`, `xref` and `grep` use the EBOOT by default (`research/fastnation.c` or `research/all_decompiled.c`). Set `FASTNATION_DECOMP`
to override its path. Use `--module libc` or `--module libSceFios2` to query the corresponding `.c` under `research/`.

Agents pick the skill up through junctions to this directory (`%USERPROFILE%\.codex\skills\dnscope`, `%USERPROFILE%\.claude\skills\dnscope`).
Caches, captures, snapshots and the daemon state live in `tools/local/dnscope/` (ignored).
