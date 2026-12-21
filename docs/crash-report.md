# Vesta crash report

## CrashFs

At `67541c2` the ASan/UBSan CTest run passed `INV-1`, `INV-3`, `INV-4`, `INV-9`, `INV-10`, `INV-11`. `INV-1` swept
200 seeds with 0 failures, so there were 0 lost acks.

## LazyFS

Mode `live`: 20 of 20 seeds passed with 0 lost acks out of 800 acknowledged operations. The negative control was `caught`.

Runner commit `c50b6a3`, LazyFS commit `3edad01aa936b81fed9bd64e47e725fc5ef6c977`.

See [the crash testing guide](testing/lazyfs.md) and the
[invariant test map](invariants.md) for reproduction commands.
