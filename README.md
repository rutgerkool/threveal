# Threveal

Threveal is a profiler for Intel hybrid CPUs. It records which CPUs the threads of a program run on, and how fast they run there.

It is developed and tested on an i7-13700H (6 P-cores with hyper-threading, 8 E-cores).

## What it records

- Thread migrations, from an eBPF program on the `sched_migrate_task` tracepoint.
- Hardware counters for each thread, read about once per millisecond: instructions, cycles, cache references, cache misses, branch misses, and how long the thread ran. Kernel code is counted too. Threveal looks for new threads about every 10 ms, so it can miss a thread that lives shorter than that.
- How long each CPU was busy, from an eBPF program on the `sched_switch` tracepoint. This shows whether the other hyper-thread of a P-core was in use by any task.

## What it reports

`threveal analyze` shows:

- How long all threads together ran on E-cores, alone on P-cores and on shared P-cores, and how many instructions per second they ran there. Each millisecond or so on a P-core counts as shared when the other hyper-thread was busy for at least half of it.
- For the threads that ran longest, by name, how their time was split over these. Threveal reads a thread's name when it finds the thread and again when the recording ends.
- The migrations by type (P→P, P→E, E→P, E→E) that have samples before and after, with the change in speed, IPC and cache miss rate.
- P→E and E→P migrations split by whether the other hyper-thread of the P-core was busy.
- The threads that migrated most.

## Requirements

- An Intel hybrid CPU.
- A kernel with BTF: `/sys/kernel/btf/vmlinux` must exist.
- Run `record` as root.

To build: CMake 3.25 or newer, a C++23 compiler, vcpkg with `VCPKG_ROOT` set, and for eBPF clang, bpftool, libelf, zlib and libbpf.

## Build

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Some tests need root. Run their test programs with `sudo` to include them.

## Usage

```bash
sudo ./build/debug/threveal record -p <pid> -d 10 -o recording.json
./build/debug/threveal analyze recording.json
```

Recording stops after the given number of seconds, when the process exits, or on Ctrl-C.

## Status

Work in progress.

## License

MIT. See LICENSE.
