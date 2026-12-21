# Examples

Two small programs that show Vesta doing its job: keeping committed state across a crash.
Both were built and run from this tree (GCC 14, Python 3.12, release preset).

| Example | What it shows | Source |
| --- | --- | --- |
| Python crash-resume agent | An agent commits one step per checkpoint, `vestad` is killed with SIGKILL, and the agent resumes from the last acknowledged step. | [`python/crash_resume_agent.py`](python/crash_resume_agent.py) |
| C++ embedded engine | A C++ process links the storage engine directly, commits, exits, and a second process recovers the state from disk. | [`cpp/embedded_engine.cpp`](cpp/embedded_engine.cpp) |

## Build

Build the C++ example with the release preset (the same one used for `vestad`):

```sh
cmake --preset release
cmake --build --preset release --target vesta_embedded_example vestad
```

## Python crash-resume agent

Requires Python 3 and the stdlib-only SDK in `sdk/python`. It starts its own `vestad`
from `build/release/vestad` (override with `--vestad` or `VESTAD`), so no separate server is needed.

```sh
python3 examples/python/crash_resume_agent.py --workdir build/tmp/agent
```

Expected tail of output:

```text
agent: committed step 4 at version 5
driver: vestad killed with SIGKILL after an acknowledged step
agent: resuming at step 5 from version 5 (4 steps done)
...
driver: all 8 steps present; checkpoint step-4 still resolves
driver: OK
```

The agent does not keep its own progress. On every start it reads the session back, checks that
the recovered log is a prefix of its plan, and continues from the next step. Each step is one
`commit` with a `bind` checkpoint named `step-N`, so an earlier point can be read back with
`get(..., checkpoint=...)`.

This example kills the server between acknowledged steps. It does not kill the server while a
commit is in flight; the client's operation ids make a retried commit safe, but that path is not
exercised here.

## C++ embedded engine

The engine uses a per-directory `LOCK` taken through the process's filesystem object, so two
engines on one store cannot be open in the same process. The example therefore runs as two
processes:

```sh
build/release/examples/vesta_embedded_example init   build/tmp/store
build/release/examples/vesta_embedded_example resume build/tmp/store
build/release/examples/vesta_embedded_example resume build/tmp/store
```

`init` formats the store, creates a session, and commits three lines. Each `resume` recovers the
session from disk, reports the recovered version, and commits one more line:

```text
committed line 3 at version 4 (wal_seq 4)
recovered version 4 after restart
committed after restart at version 5
recovered version 5 after restart
committed after restart at version 6
```

The example uses `Engine::submit` with a completion callback and the default background writer.
