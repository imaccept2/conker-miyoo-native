/* Only in the instrumented build (PORT_PGO=gen; tools/miyoo/pgo.sh): the port ends with
 * _exit (host_exit, play mode), which skips the C library's exit handlers, where GCC's profiling runtime would
 * write its counts (the .gcda files). The link wraps _exit (-Wl,--wrap=_exit): a run that ends well writes them
 * here first. A failed run (a signal, the time limit) writes none: its counts are no profile. */
extern void __gcov_dump(void);
extern void __real__exit(int code) __attribute__((noreturn));

void __wrap__exit(int code) {
    if (code == 0) __gcov_dump(); /* once: the runtime remembers that it has written */
    __real__exit(code);
}
