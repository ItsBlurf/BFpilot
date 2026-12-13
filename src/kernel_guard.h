#pragma once
/*
 * Safe use and safe release of the SDK's kernel read/write pipe.
 *
 * The SDK reads and writes kernel memory by pointing a pipe's buffer at the
 * wanted kernel address with a pretend size of 1 GB, and leaves it there. When
 * the process ends, the kernel releases that "buffer" from its shared pipe
 * map. If the range overlaps the map, the buffers of live pipes in other
 * processes are unmapped and the next use of one stops the console.
 *
 * Programs call bfpilot_kernel_guard_init() first in main(), put every later
 * kernel_* call that touches kernel memory between begin and end, and leave
 * through bfpilot_process_exit(). Outside begin/end the pipe holds no buffer,
 * so ending in any way, including a crash or a kill, is safe. A crash inside
 * begin/end is handled by bfpilot_kernel_crash_release(); a kill there is not.
 */
#ifdef __cplusplus
extern "C" {
#endif

/* Returns 0, or -errno when the pipe could not be released. */
int bfpilot_kernel_guard_init(void);

/* The SDK functions share one pipe and have no lock of their own. */
void bfpilot_kernel_begin(void);
int bfpilot_kernel_end(void);

/* For a crash handler, just before _exit: releases the pipe when this thread
   crashed while using it, or waits briefly for the thread that is. */
int bfpilot_kernel_crash_release(void);

void bfpilot_process_exit(int code) __attribute__((noreturn));

/* Detaches the buffer of the pipe at kernel address pipe_kaddr. Exposed for
   the tests; use the functions above. */
int bfpilot_kernel_pipe_release(int master_sock, int victim_sock,
                                unsigned long pipe_kaddr);

#ifdef __cplusplus
}
#endif
