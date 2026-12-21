# Vesta crash report

## CrashFs

At `67541c2` the ASan/UBSan CTest run passed `INV-1`, `INV-3`, `INV-4`, `INV-9`, `INV-10`, `INV-11`. `INV-1` swept
200 seeds with 0 failures, so there were 0 lost acks.

## LazyFS

On Ubuntu in WSL2, LazyFS mounted over ext4 without sudo. All 20 planned seeds (1–20) passed with zero lost acknowledgments out of 800 operations. The omitted-sync control lost 1 of 40 acknowledgments, and the verifier rejected it.

Runner commit `b464192`, LazyFS commit `3edad01aa936b81fed9bd64e47e725fc5ef6c977`. See the [run summary](../benchmarks/results/b464192/lazyfs/summary.json).

See [the crash testing guide](testing/lazyfs.md) and the
[invariant test map](invariants.md) for reproduction commands.
