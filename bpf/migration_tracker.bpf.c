/**
 *  @file       migration_tracker.bpf.c
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  eBPF program for tracking scheduler migration events.
 */

/* vmlinux.h must be included first - provides all kernel type definitions */
#include "vmlinux.h"

/* BPF helper definitions */
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

/* Shared data structures with userspace (__BPF__ is auto-defined by clang) */
#include "bpf_common.h"

/**
 *  Ring buffer for sending migration events to userspace.
 */
struct
{
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 256 * 1024);
} events SEC(".maps");

/**
 *  Optional PID filter for targeted tracing.
 */
struct
{
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, __u32);
} migration_config SEC(".maps");

/* Configuration key for target PID */
#define CONFIG_TARGET_PID 0

/* Stops the compiler from moving memory accesses across this point */
#define compiler_barrier() asm volatile("" ::: "memory")

/**
 *  Busy time of each CPU, kept per CPU so that every update stays on its own CPU.
 */
struct
{
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct cpu_activity);
} activity_by_cpu SEC(".maps");

/**
 *  Layout of task_struct before Linux 5.16, which kept the CPU in task_struct itself.
 */
struct task_struct___pre_5_16
{
    unsigned int cpu;
} __attribute__((preserve_access_index));

/**
 *  Returns the CPU a task is currently assigned to.
 *
 *  @param      task  The task to inspect
 *  @return     The task's CPU
 */
static __always_inline __u32 task_cpu(const struct task_struct *task)
{
    if (bpf_core_field_exists(task->thread_info.cpu))
    {
        return BPF_CORE_READ(task, thread_info.cpu);
    }

    return BPF_CORE_READ((struct task_struct___pre_5_16 *)task, cpu);
}

/**
 *  BTF tracepoint handler for sched:sched_migrate_task.
 *
 *  @param      task      The task being migrated
 *  @param      dest_cpu  The CPU the task is moved to
 *  @return     0 on success (required by BPF verifier)
 */
SEC("tp_btf/sched_migrate_task")
int BPF_PROG(handle_sched_migrate_task, struct task_struct *task, int dest_cpu)
{
    struct migration_event *event;
    __u32 key = CONFIG_TARGET_PID;
    __u32 *target_pid;
    __u32 pid = BPF_CORE_READ(task, tgid);

    target_pid = bpf_map_lookup_elem(&migration_config, &key);
    if (target_pid && *target_pid != 0 && pid != *target_pid)
    {
        return 0;
    }

    event = bpf_ringbuf_reserve(&events, sizeof(*event), 0);
    if (!event)
    {
        return 0;
    }

    event->timestamp_ns = bpf_ktime_get_ns();
    event->pid = pid;
    event->tid = BPF_CORE_READ(task, pid);
    event->src_cpu = task_cpu(task);
    event->dst_cpu = dest_cpu;
    BPF_CORE_READ_STR_INTO(&event->comm, task, comm);

    bpf_ringbuf_submit(event, 0);

    return 0;
}

/**
 *  BTF tracepoint handler for sched:sched_switch.
 *
 *  @param      preempt  Whether the previous task was preempted
 *  @param      prev     The task that stops running
 *  @param      next     The task that starts running
 *  @return     0 on success (required by BPF verifier)
 */
SEC("tp_btf/sched_switch")
int BPF_PROG(handle_sched_switch, bool preempt, struct task_struct *prev, struct task_struct *next)
{
    __u32 key = 0;
    struct cpu_activity *activity = bpf_map_lookup_elem(&activity_by_cpu, &key);
    if (!activity)
    {
        return 0;
    }

    __u64 now = bpf_ktime_get_ns();
    __u64 last_switch_ns = activity->last_switch_ns;
    __u64 was_running = activity->running;

    activity->last_switch_ns = now;
    compiler_barrier();

    /* PID 0 is the idle task of each CPU */
    activity->running = BPF_CORE_READ(next, pid) != 0;
    compiler_barrier();

    if (was_running && last_switch_ns != 0)
    {
        activity->busy_ns += now - last_switch_ns;
    }

    return 0;
}

/**
 *  BPF program license declaration.
 */
char LICENSE[] SEC("license") = "GPL";
