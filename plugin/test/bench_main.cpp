// fw4bench: everything is in the shared object beside it (bench.cpp), built and linked as the VST3 is.
extern "C" int fw4bench_main(int argc, char** argv);

int main(int argc, char** argv)
{
	return fw4bench_main(argc, argv);
}
