// fw4bench: everything is in the shared object beside it (bench.cpp), built and linked as the VST3 is.
//
// fw4bench guard does nothing, on purpose: tools/bench.py ties it to the other hardware thread of the core that a
// benchmark runs on. As long as it runs there the scheduler puts no other program on that thread, and one that
// only waits takes next to nothing from the thread beside it; a program that worked there would slow the
// benchmark by a third, for as long as it happened to stay.
#include <csignal>
#include <cstring>

#include <sys/prctl.h>

extern "C" int fw4bench_main(int argc, char** argv);

int main(int argc, char** argv)
{
	if (argc > 1 && std::strcmp(argv[1], "guard") == 0)
	{
		prctl(PR_SET_PDEATHSIG, SIGKILL);	// gone with the script that started it
		for (;;)
		{
#if defined(__x86_64__) || defined(__i386__)
			__builtin_ia32_pause();
#elif defined(__aarch64__)
			__asm__ __volatile__("yield");
#endif
		}
	}
	return fw4bench_main(argc, argv);
}
