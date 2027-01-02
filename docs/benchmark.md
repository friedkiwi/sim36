# Benchmark

`test/benchmark.py` times SIM/36 on work an operator does: compiles, program
runs, a sort, a copy, listings, printing. It runs the same programs on both
control storage processors, `as36` (`set machine csp-type advanced36`) and
`microcode`. Use it to find out whether a change made the emulator faster, and
to give a profiler something to look at.

It needs Linux and Python 3.

## The disks

Each machine needs a disk with SSP 5.1. `autoinstall` makes one from
bitsavers' diskettes:

```text
sim36> create disk0 as36-installed.img 200M
sim36> autoinstall r5.1
```

```text
sim36> create disk0 microcode-installed.img 120M
sim36> autoinstall r5.1-csp
```

The second takes about half an hour. Then `--prepare` copies each disk,
enters the benchmark's programs with SEU, compiles them and makes the data
files. It does not change the installed disk.

```sh
test/benchmark.py --prepare as36-installed.img --machine as36 --volume as36-bench.img --sim36 build/sim36
test/benchmark.py --prepare microcode-installed.img --machine microcode --volume microcode-bench.img --sim36 build/sim36
```

Keep the two prepared disks: results only compare when they come from the
same disk. They hold IBM's software, so they never go into the repository.

## Timing

```sh
test/benchmark.py --machine as36 --volume as36-bench.img --sim36 build/sim36 --label now --json now-as36.json
test/benchmark.py --machine microcode --volume microcode-bench.img --sim36 build/sim36 --label now --json now-microcode.json
test/benchmark.py --compare now-as36.json fixed-as36.json now-microcode.json fixed-microcode.json
```

Each run starts a new emulator with the disk attached as an overlay, IPLs,
signs on and does the steps in this order:

| Step | What it does |
|---|---|
| `ipl` | from `ipl` to the sign-on display |
| `sign-on` | from the user ID to the command display |
| `seu` | enter and save a 4-line member with SEU |
| `rpg-compile` | compile an RPG II program |
| `rpg-run` | run it: arithmetic, write 2000 records, print |
| `sort` | sort those records on a 5-digit key |
| `cobol-compile` | compile a COBOL program |
| `cobol-run` | run it: read 2000 records, arithmetic, print |
| `copy` | copy a file of 16000 records |
| `library` | list the system library's state and load members, condense a library |
| `print` | print 500 records |
| `basic-run` | run a BASIC program: arithmetic, write and read 500 records |
| `idle` | nothing, for 30 s at the command display |

`basic-run` is left out on `microcode`: bitsavers has no BASIC for the 8-inch
release that `r5.1-csp` installs.  FORTRAN and the assembler are on neither
disk.

A step counts only when its result is right: the totals a program prints are
checked against the same sums made in Python, the listings must report what
they listed, and the copy's record count is read from the catalog. Any SSP
message, a stopped CSP or a missing print job fails the whole run.

| Option | What it does |
|---|---|
| `--repeat N` | runs, each from IPL (default 3); the table has the median |
| `--passes N` | times each step is done within a run (default 3 on `as36`, 2 on `microcode`, 1 with `--quick`); the results are for one pass |
| `--quick` | a short run: `rpg-compile`, `sort`, `copy` and 5 s idle |
| `--steps A,B` | only these steps, after the IPL and the sign-on |
| `--idle S` | length of the idle step |
| `--prefix CMD` | starts the emulator through a command: `--prefix 'perf stat -o stat.txt'` |
| `--during CMD` | runs a command during each step and interrupts it at the end; `{pid}` and `{step}` are filled in: `--during 'perf record -g -o {step}.data -p {pid}'` |
| `--json OUT` | writes the results, every run included |
| `--show-screen` | prints the console when a step fails |

Two timed runs at once disturb each other. Each run holds a lock on the file
`--lock` names (or `SIM36_BENCH_LOCK`), so give every user of the host the
same one, and put `flock FILE` before any other command you time.

Each run uses a free port and a folder of its own.

## The numbers

| Column | Meaning |
|---|---|
| elapsed | wall time of one pass |
| processor | user and system time of the emulator process |
| spread | (largest - smallest) / median over the runs |
| script | the part of elapsed in which the emulator waited for the script: from the last output to the next key, and to the end of the step |
| M MSP, M CSP, M WSC | millions of instructions the main storage processor, the CSP and the work station controller's processor ran, as `show cpu` and `show csp` count them |

A `*` marks a step whose processor time varied by more than 5%.

Things to know when you read them:

- **The microcode CSP rests only after a while.** Its wait loop is microcode
  too. The emulator runs it at full speed until the guest has waited for 30
  seconds of guest time, which takes some tenths of a second, and then in real
  time (`docs/hardware-csp.md`, section 22). So within a step elapsed and
  processor time are about the same, and time the script spends waiting counts
  as processor time. The `idle` step starts once the machine rests: look at its
  processor time, as on `as36`. Up to 0.6.1 the microcode CSP never rested:
  the step took one whole processor, and only its instructions a second said
  something. The script waits until the console has been still for 50 ms before
  it goes on.
- **On `as36` up to 0.6.1 SSP's later jobs are slower than its first ones**,
  because the system queue space fills up. The JSON has
  every pass (`cpu_each_pass`). Compare results with the same `--passes` and
  the same steps only; `--compare` warns when they differ.
- The shortest steps on `as36` (`ipl`, `sign-on`, `copy`) vary by about 10%
  between runs. To judge one of them, give it more passes:
  `--steps copy --passes 10`.
- `total, no idle` leaves the `idle` step out.
