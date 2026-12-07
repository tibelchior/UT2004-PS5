// Translates every shader of a corpus directory (*.vert, *.frag from UT2004_DUMP_SHADERS) one stage at a time.
#include "../glesvk_xlate.h"
#include <cstdio>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <algorithm>
using namespace glesvk;
int main(int argc, char** argv)
{
	if( argc < 3 ) { fprintf(stderr, "usage: xlate_test <corpus dir> <out dir>\n"); return 2; }
	std::vector<std::string> Files;
	DIR* D = opendir(argv[1]);
	while( dirent* E = readdir(D) ) { std::string N = E->d_name; if( N.size() > 5 && (N.substr(N.size() - 5) == ".vert" || N.substr(N.size() - 5) == ".frag") ) Files.push_back(N); }
	closedir(D);
	std::sort(Files.begin(), Files.end());
	int Fail = 0;
	for( auto& N : Files )
	{
		std::ifstream In(std::string(argv[1]) + "/" + N);
		std::stringstream SS; SS << In.rdbuf();
		bool Vertex = N.substr(N.size() - 5) == ".vert";
		Translation T; std::string RW;
		bool Ok = TranslateStageForTest(Vertex, SS.str(), RW, T);
		std::string Base = std::string(argv[2]) + "/" + N;
		std::ofstream(Base + ".glsl") << RW;
		if( Ok )
		{
			auto& V = Vertex ? T.Vertex : T.Fragment;
			FILE* F = fopen((Base + ".spv").c_str(), "wb"); fwrite(V.data(), 4, V.size(), F); fclose(F);
			printf("ok    %s  loose %u bytes, %zu uniforms\n", N.c_str(), T.Layout.LooseSize, T.Layout.Uniforms.size());
		}
		else { Fail++; printf("FAIL  %s\n%s\n", N.c_str(), T.Log.substr(0, 1500).c_str()); }
	}
	printf("%zu shaders, %d failed\n", Files.size(), Fail);
	return Fail != 0;
}
