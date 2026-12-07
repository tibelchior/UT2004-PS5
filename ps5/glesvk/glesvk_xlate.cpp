#include "glesvk_xlate.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <SPIRV/GlslangToSpv.h>

namespace glesvk
{

namespace
{

// ---- text helpers ----------------------------------------------------------------------------------------

bool IsIdentChar(char C) { return isalnum((unsigned char)C) || C == '_'; }

std::vector<std::string> Tokenize(const std::string& S)
{
	std::vector<std::string> T;
	size_t i = 0;
	while( i < S.size() )
	{
		char C = S[i];
		if( isspace((unsigned char)C) ) { i++; continue; }
		size_t j = i;
		if( IsIdentChar(C) )
			while( j < S.size() && (IsIdentChar(S[j]) || S[j] == '.') ) j++;
		else
			j++;
		T.push_back(S.substr(i, j - i));
		i = j;
	}
	return T;
}

std::string ReplaceWord(const std::string& S, const char* From, const char* To)
{
	std::string R;
	size_t N = strlen(From), i = 0;
	while( i < S.size() )
	{
		if( S.compare(i, N, From) == 0 && (i == 0 || !IsIdentChar(S[i - 1])) && (i + N >= S.size() || !IsIdentChar(S[i + N])) )
		{
			R += To;
			i += N;
		}
		else
			R += S[i++];
	}
	return R;
}

// ---- integer expressions for array sizes -----------------------------------------------------------------

struct ExprParser
{
	const std::vector<std::string>& T;
	size_t P;
	bool Ok = true;
	ExprParser(const std::vector<std::string>& Tokens, size_t Start) : T(Tokens), P(Start) {}
	long Primary()
	{
		if( P >= T.size() ) { Ok = false; return 0; }
		const std::string& S = T[P++];
		if( S == "(" ) { long V = Sum(); if( P < T.size() && T[P] == ")" ) P++; else Ok = false; return V; }
		if( S == "-" ) return -Primary();
		if( isdigit((unsigned char)S[0]) ) return strtol(S.c_str(), nullptr, 0);
		Ok = false;
		return 0;
	}
	long Product()
	{
		long V = Primary();
		while( P < T.size() && (T[P] == "*" || T[P] == "/" || T[P] == "%") )
		{
			std::string Op = T[P++];
			long R = Primary();
			if( Op == "*" ) V *= R; else if( R == 0 ) Ok = false; else V = Op == "/" ? V / R : V % R;
		}
		return V;
	}
	long Sum()
	{
		long V = Product();
		while( P < T.size() && (T[P] == "+" || T[P] == "-") )
		{
			std::string Op = T[P++];
			long R = Product();
			V = Op == "+" ? V + R : V - R;
		}
		return V;
	}
};

// ---- types ----------------------------------------------------------------------------------------------

struct TypeDesc { BaseType Base; int Rows, Cols; };

bool ParseType(const std::string& N, TypeDesc& D)
{
	static const struct { const char* Name; TypeDesc D; } Table[] = {
		{"float", {BaseType::Float, 1, 1}}, {"vec2", {BaseType::Float, 2, 1}}, {"vec3", {BaseType::Float, 3, 1}}, {"vec4", {BaseType::Float, 4, 1}},
		{"int", {BaseType::Int, 1, 1}}, {"ivec2", {BaseType::Int, 2, 1}}, {"ivec3", {BaseType::Int, 3, 1}}, {"ivec4", {BaseType::Int, 4, 1}},
		{"uint", {BaseType::UInt, 1, 1}}, {"uvec2", {BaseType::UInt, 2, 1}}, {"uvec3", {BaseType::UInt, 3, 1}}, {"uvec4", {BaseType::UInt, 4, 1}},
		{"bool", {BaseType::Bool, 1, 1}}, {"mat2", {BaseType::Float, 2, 2}}, {"mat3", {BaseType::Float, 3, 3}}, {"mat4", {BaseType::Float, 4, 4}},
		{"sampler2D", {BaseType::Sampler2D, 1, 1}}, {"samplerCube", {BaseType::SamplerCube, 1, 1}},
	};
	for( auto& E : Table )
		if( N == E.Name ) { D = E.D; return true; }
	return false;
}

bool IsPrecision(const std::string& S) { return S == "highp" || S == "mediump" || S == "lowp"; }

// Slots a varying or attribute takes.
int LocationSlots(const TypeDesc& D, int ArraySize)
{
	int S = D.Cols > 1 ? D.Cols : 1;
	return S * (ArraySize ? ArraySize : 1);
}

// std140 size and alignment of one element (not of an array).
void Std140(const TypeDesc& D, bool Array, uint32_t& Size, uint32_t& Align, uint32_t& Stride)
{
	if( D.Cols > 1 )
	{
		Align = 16;
		Stride = 16 * D.Cols;	// per array element, columns sit 16 bytes apart
		Size = 16 * D.Cols;
	}
	else
	{
		Size = 4 * D.Rows;
		Align = D.Rows == 1 ? 4 : D.Rows == 2 ? 8 : 16;
		Stride = (Size + 15) & ~15u;
	}
	if( Array )
		Align = 16;
}

// ---- top-level statements --------------------------------------------------------------------------------

struct Stmt
{
	std::string	Text;
	bool		Directive = false;
};

std::vector<Stmt> SplitTopLevel(const std::string& S)
{
	std::vector<Stmt> R;
	std::string Cur;
	int Brace = 0, Paren = 0;
	size_t i = 0;
	auto Flush = [&]()
	{
		bool Blank = true;
		for( char C : Cur ) if( !isspace((unsigned char)C) ) Blank = false;
		if( !Blank ) R.push_back({Cur, false});
		Cur.clear();
	};
	while( i < S.size() )
	{
		char C = S[i];
		if( C == '#' && Brace == 0 && Paren == 0 )
		{
			bool Blank = true;
			for( char D : Cur ) if( !isspace((unsigned char)D) ) Blank = false;
			if( Blank )
			{
				Cur.clear();
				size_t E = S.find('\n', i);
				if( E == std::string::npos ) E = S.size();
				R.push_back({S.substr(i, E - i), true});
				i = E + 1;
				continue;
			}
		}
		Cur += C;
		i++;
		if( C == '(' ) Paren++;
		else if( C == ')' ) Paren--;
		else if( C == '{' ) Brace++;
		else if( C == '}' )
		{
			Brace--;
			if( Brace == 0 )
			{
				// A function body ends the statement, a struct or block waits for its semicolon.
				size_t B = Cur.find('{');
				std::string Head = Cur.substr(0, B);
				while( !Head.empty() && isspace((unsigned char)Head.back()) ) Head.pop_back();
				if( !Head.empty() && Head.back() == ')' )
					Flush();
			}
		}
		else if( C == ';' && Brace == 0 && Paren == 0 )
			Flush();
	}
	Flush();
	return R;
}

// ---- one stage, parsed ----------------------------------------------------------------------------------

struct Decl
{
	std::string	Name, TypeName, Interp;	// interp: centroid, flat, ...
	TypeDesc	T{BaseType::Float, 1, 1};
	int			ArraySize = 0;
	bool		HasLayout = false;
};

struct StageInfo
{
	bool					Vertex = false;
	std::vector<Stmt>		Stmts;
	// Per statement: what to do with it.
	enum Kind { Pass, LooseUniform, SamplerUniform, BlockUniform, In, Out } ;
	std::vector<Kind>		Kinds;
	std::vector<std::vector<Decl>> Decls;	// per statement, for uniforms, in and out
	std::vector<std::string> BlockNames;	// per statement, for blocks
};

bool ParseDeclarators(const std::vector<std::string>& T, size_t P, const TypeDesc& TD, const std::string& TypeName,
	const std::string& Interp, std::vector<Decl>& Out, std::string& Err)
{
	while( P < T.size() )
	{
		Decl D;
		D.T = TD;
		D.TypeName = TypeName;
		D.Interp = Interp;
		D.Name = T[P++];
		if( P < T.size() && T[P] == "[" )
		{
			ExprParser E(T, P + 1);
			long V = E.Sum();
			if( !E.Ok || E.P >= T.size() || T[E.P] != "]" || V <= 0 ) { Err = "array size of " + D.Name + " is not a plain integer expression"; return false; }
			D.ArraySize = (int)V;
			P = E.P + 1;
		}
		Out.push_back(D);
		if( P < T.size() && T[P] == "," ) { P++; continue; }
		if( P < T.size() && T[P] == ";" ) break;
		if( P >= T.size() ) break;
		Err = "unexpected '" + T[P] + "' in a declaration of " + D.Name;
		return false;
	}
	return true;
}

bool ParseStage(bool Vertex, const std::string& Pre, StageInfo& SI, std::string& Err)
{
	SI.Vertex = Vertex;
	SI.Stmts = SplitTopLevel(Pre);
	SI.Kinds.assign(SI.Stmts.size(), StageInfo::Pass);
	SI.Decls.assign(SI.Stmts.size(), {});
	SI.BlockNames.assign(SI.Stmts.size(), "");
	for( size_t n = 0; n < SI.Stmts.size(); n++ )
	{
		const Stmt& St = SI.Stmts[n];
		if( St.Directive )
			continue;
		std::vector<std::string> T = Tokenize(St.Text);
		if( T.empty() )
			continue;
		// Qualifiers up to the storage keyword.
		size_t P = 0;
		bool Layout = false;
		std::string Interp;
		int Storage = 0;	// 1 uniform, 2 in, 3 out
		if( T[0] == "struct" || T[0] == "const" || T[0] == "precision" )
			continue;
		while( P < T.size() )
		{
			const std::string& W = T[P];
			if( W == "layout" )
			{
				Layout = true;
				int Depth = 0;
				P++;	// the keyword, then its parenthesis
				do { if( T[P] == "(" ) Depth++; else if( T[P] == ")" ) Depth--; P++; } while( P < T.size() && Depth > 0 );
				continue;
			}
			if( W == "centroid" || W == "flat" || W == "smooth" || W == "invariant" ) { Interp += (Interp.empty() ? "" : " ") + W; P++; continue; }
			if( W == "uniform" ) Storage = 1;
			else if( W == "in" ) Storage = 2;
			else if( W == "out" ) Storage = 3;
			break;
		}
		if( !Storage )
			continue;
		P++;
		while( P < T.size() && IsPrecision(T[P]) ) P++;
		if( P >= T.size() ) continue;
		if( Storage == 1 && P + 1 < T.size() && T[P + 1] == "{" )
		{
			SI.Kinds[n] = StageInfo::BlockUniform;
			SI.BlockNames[n] = T[P];
			continue;
		}
		TypeDesc TD;
		std::string TypeName = T[P];
		if( !ParseType(TypeName, TD) )
		{
			Err = "unsupported type '" + TypeName + "' in a global declaration";
			return false;
		}
		std::vector<Decl> Ds;
		if( !ParseDeclarators(T, P + 1, TD, TypeName, Interp, Ds, Err) )
			return false;
		for( Decl& D : Ds ) D.HasLayout = Layout;
		SI.Decls[n] = Ds;
		SI.Kinds[n] = Storage == 1 ? (TD.Base == BaseType::Sampler2D || TD.Base == BaseType::SamplerCube ? StageInfo::SamplerUniform : StageInfo::LooseUniform)
			: Storage == 2 ? StageInfo::In : StageInfo::Out;
	}
	return true;
}

// ---- glslang --------------------------------------------------------------------------------------------

void InitGlslang()
{
	static std::once_flag Once;
	std::call_once(Once, [] { glslang::InitializeProcess(); });
}

bool Preprocess(bool Vertex, const std::string& Source, std::string& Out, std::string& Err)
{
	InitGlslang();
	glslang::TShader Sh(Vertex ? EShLangVertex : EShLangFragment);
	const char* Str = Source.c_str();
	Sh.setStrings(&Str, 1);
	Sh.setEnvInput(glslang::EShSourceGlsl, Vertex ? EShLangVertex : EShLangFragment, glslang::EShClientOpenGL, 300);
	Sh.setEnvClient(glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
	Sh.setEnvTarget(glslang::EShTargetNone, (glslang::EShTargetLanguageVersion)0);
	glslang::TShader::ForbidIncluder Inc;
	if( !Sh.preprocess(GetDefaultResources(), 300, ENoProfile, false, false, EShMsgDefault, &Out, Inc) )
	{
		Err = std::string("preprocess: ") + Sh.getInfoLog();
		return false;
	}
	return true;
}

bool Compile(bool Vertex, const std::string& Source, std::vector<uint32_t>& Spv, std::string& Log)
{
	InitGlslang();
	EShLanguage L = Vertex ? EShLangVertex : EShLangFragment;
	glslang::TShader Sh(L);
	const char* Str = Source.c_str();
	Sh.setStrings(&Str, 1);
	Sh.setEnvInput(glslang::EShSourceGlsl, L, glslang::EShClientVulkan, 450);
	Sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
	Sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
	EShMessages M = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
	if( !Sh.parse(GetDefaultResources(), 450, false, M) )
	{
		Log += std::string(Vertex ? "vertex: " : "fragment: ") + Sh.getInfoLog() + Sh.getInfoDebugLog();
		return false;
	}
	glslang::TProgram Prog;
	Prog.addShader(&Sh);
	if( !Prog.link(M) )
	{
		Log += std::string(Vertex ? "vertex link: " : "fragment link: ") + Prog.getInfoLog();
		return false;
	}
	glslang::SpvOptions Opt;
	Opt.disableOptimizer = true;	// spirv-opt is not part of the title
	glslang::GlslangToSpv(*Prog.getIntermediate(L), Spv, &Opt);
	return true;
}

// ---- rewriting ------------------------------------------------------------------------------------------

std::string Number(int V) { return std::to_string(V); }

std::string DeclText(const Decl& D, const std::string& Prefix)
{
	std::string S = Prefix + D.TypeName + " " + D.Name;
	if( D.ArraySize ) S += "[" + Number(D.ArraySize) + "]";
	return S + ";\n";
}

struct ProgramBuild
{
	ProgramLayout			Layout;
	std::map<std::string, int> VaryingLoc;		// by name
	int						NextVarying = 0;
	std::map<std::string, int> BlockBinding;
};

// Builds the uniform list of a program from its stages.
bool CollectUniforms(const StageInfo* Stages[], int NumStages, ProgramBuild& B, std::string& Err)
{
	std::map<std::string, size_t> Index;
	std::vector<UniformInfo> Loose, Samplers;
	for( int s = 0; s < NumStages; s++ )
	{
		const StageInfo& SI = *Stages[s];
		for( size_t n = 0; n < SI.Stmts.size(); n++ )
		{
			if( SI.Kinds[n] == StageInfo::BlockUniform )
			{
				bool Have = false;
				for( auto& Bk : B.Layout.Blocks ) if( Bk.Name == SI.BlockNames[n] ) Have = true;
				if( !Have ) B.Layout.Blocks.push_back({SI.BlockNames[n], 0});
				continue;
			}
			if( SI.Kinds[n] != StageInfo::LooseUniform && SI.Kinds[n] != StageInfo::SamplerUniform )
				continue;
			for( const Decl& D : SI.Decls[n] )
			{
				auto It = Index.find(D.Name);
				bool Sampler = SI.Kinds[n] == StageInfo::SamplerUniform;
				std::vector<UniformInfo>& List = Sampler ? Samplers : Loose;
				if( It != Index.end() )
				{
					const UniformInfo& U = (Sampler ? Samplers : Loose)[It->second];
					if( U.Base != D.T.Base || U.Rows != D.T.Rows || U.Cols != D.T.Cols || U.ArraySize != D.ArraySize )
					{
						Err = "uniform " + D.Name + " is declared differently by the two stages";
						return false;
					}
					continue;
				}
				UniformInfo U;
				U.Name = D.Name;
				U.Base = D.T.Base;
				U.Rows = D.T.Rows;
				U.Cols = D.T.Cols;
				U.ArraySize = D.ArraySize;
				Index[D.Name] = List.size();
				List.push_back(U);
			}
		}
	}
	// Bindings: 0 is the loose block, then the blocks, then the samplers.
	for( size_t i = 0; i < B.Layout.Blocks.size(); i++ )
		B.Layout.Blocks[i].Binding = 1 + (int)i;
	int SamplerBase = 1 + (int)B.Layout.Blocks.size();
	uint32_t Cur = 0;
	for( UniformInfo& U : Loose )
	{
		TypeDesc TD{U.Base, U.Rows, U.Cols};
		uint32_t Size, Align, Stride;
		Std140(TD, U.ArraySize != 0, Size, Align, Stride);
		Cur = (Cur + Align - 1) & ~(Align - 1);
		U.Offset = Cur;
		U.ElementStride = U.ArraySize ? Stride : 0;
		Cur += U.ArraySize ? Stride * U.ArraySize - (Stride - Size) : Size;
	}
	B.Layout.LooseSize = (Cur + 15) & ~15u;
	int Loc = 0;
	for( UniformInfo& U : Loose ) { U.FirstLocation = Loc; Loc += U.Slots(); }
	int NextBinding = SamplerBase;
	for( UniformInfo& U : Samplers ) { U.Binding = NextBinding++; U.FirstLocation = Loc; Loc += U.Slots(); }
	B.Layout.TotalLocations = Loc;
	B.Layout.Uniforms = Loose;
	B.Layout.Uniforms.insert(B.Layout.Uniforms.end(), Samplers.begin(), Samplers.end());
	return true;
}

const char* PrecisionOf(const std::string& Type) { (void)Type; return ""; }

std::string BuildLooseBlock(const ProgramLayout& L)
{
	std::string S;
	for( const UniformInfo& U : L.Uniforms )
	{
		if( U.IsSampler() ) continue;
		static const char* Names[3][4] = {{"float", "vec2", "vec3", "vec4"}, {"int", "ivec2", "ivec3", "ivec4"}, {"uint", "uvec2", "uvec3", "uvec4"}};
		std::string T;
		if( U.Cols > 1 ) T = "mat" + Number(U.Cols);
		else if( U.Base == BaseType::Bool ) T = "bool";
		else T = Names[(int)U.Base][U.Rows - 1];
		S += "\t" + T + " " + U.Name + (U.ArraySize ? "[" + Number(U.ArraySize) + "]" : "") + ";\n";
	}
	if( S.empty() ) return "";
	return "layout(std140, set = 0, binding = 0) uniform LooseUniforms\n{\n" + S + "};\n";
}

// Rewrites one stage. Locations of varyings come from the program build.
bool EmitStage(const StageInfo& SI, ProgramBuild& B, const std::map<std::string, int>& Attribs, std::string& Out, std::string& Err)
{
	Out = "#version 450\n";
	std::string Block = BuildLooseBlock(B.Layout);
	bool BlockDone = false;
	int NextOutput = 0, NextAttrib = 16;
	for( auto& A : Attribs ) NextAttrib = std::max(NextAttrib, A.second + 1);
	bool SeenCode = false;
	std::string Body;
	for( size_t n = 0; n < SI.Stmts.size(); n++ )
	{
		const Stmt& St = SI.Stmts[n];
		if( St.Directive )
		{
			// Only line markers and extensions go: #version is rewritten, and no other directive survives preprocessing.
			continue;
		}
		if( !SeenCode && !BlockDone )
		{
			Body += Block;
			BlockDone = true;
		}
		SeenCode = true;
		switch( SI.Kinds[n] )
		{
		case StageInfo::Pass:
			Body += St.Text + "\n";
			break;
		case StageInfo::LooseUniform:
			break;	// in the block
		case StageInfo::SamplerUniform:
			for( const Decl& D : SI.Decls[n] )
			{
				for( const UniformInfo& U : B.Layout.Uniforms )
					if( U.Name == D.Name )
						Body += "layout(set = 0, binding = " + Number(U.Binding) + ") uniform " + DeclText(D, "");
			}
			break;
		case StageInfo::BlockUniform:
		{
			int Binding = -1;
			for( auto& Bk : B.Layout.Blocks ) if( Bk.Name == SI.BlockNames[n] ) Binding = Bk.Binding;
			size_t Br = St.Text.find('{');
			std::string Head = St.Text.substr(0, Br);
			size_t Lay = Head.find("layout");
			std::string Qual = "std140";
			if( Lay != std::string::npos )
			{
				size_t O = Head.find('(', Lay), C = Head.find(')', Lay);
				if( O != std::string::npos && C != std::string::npos ) Qual = Head.substr(O + 1, C - O - 1);
			}
			std::string After = St.Text.substr(Br);
			Body += "layout(" + Qual + ", set = 0, binding = " + Number(Binding) + ") uniform " + SI.BlockNames[n] + "\n" + After + "\n";
			break;
		}
		case StageInfo::In:
		case StageInfo::Out:
			for( const Decl& D : SI.Decls[n] )
			{
				int Loc = -1;
				bool Keep = false;
				std::string Dir = SI.Kinds[n] == StageInfo::In ? "in" : "out";
				if( SI.Vertex && SI.Kinds[n] == StageInfo::In )
				{
					auto It = Attribs.find(D.Name);
					Loc = It != Attribs.end() ? It->second : NextAttrib;
					if( It == Attribs.end() ) NextAttrib += LocationSlots(D.T, D.ArraySize);
				}
				else if( !SI.Vertex && SI.Kinds[n] == StageInfo::Out )
				{
					if( D.HasLayout ) Keep = true;
					else { Loc = NextOutput; NextOutput += LocationSlots(D.T, D.ArraySize); }
				}
				else
				{
					auto It = B.VaryingLoc.find(D.Name);
					if( It == B.VaryingLoc.end() )
					{
						// A vertex output the fragment shader does not read, or the other way round.
						It = B.VaryingLoc.emplace(D.Name, B.NextVarying).first;
						B.NextVarying += LocationSlots(D.T, D.ArraySize);
					}
					Loc = It->second;
				}
				if( Keep )
				{
					// The original layout() is lost in the split declaration: rebuild it from the statement text.
					size_t O = St.Text.find("layout");
					size_t C = St.Text.find(')', O);
					Body += St.Text.substr(O, C - O + 1) + " " + (D.Interp.empty() ? "" : D.Interp + " ") + Dir + " " + DeclText(D, "");
				}
				else
					Body += "layout(location = " + Number(Loc) + ") " + (D.Interp.empty() ? "" : D.Interp + " ") + Dir + " " + DeclText(D, "");
			}
			break;
		}
	}
	if( !BlockDone ) Body = Block + Body;
	Body = ReplaceWord(Body, "gl_VertexID", "gl_VertexIndex");
	Body = ReplaceWord(Body, "gl_InstanceID", "gl_InstanceIndex");
	if( SI.Vertex )
	{
		// GL clip depth runs from -1 to 1, Vulkan's from 0 to 1.
		std::string R = ReplaceWord(Body, "main", "glesvk_main");
		if( R == Body ) { Err = "vertex shader has no main"; return false; }
		Body = R + "void main()\n{\n\tglesvk_main();\n\tgl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n}\n";
	}
	Out += Body;
	(void)PrecisionOf;
	return true;
}

std::string DefineWorkarounds(const std::string& Src)
{
	// The shim does not offer GL_OES_sample_variables, so the macro stays undefined and the code behind it is skipped.
	return Src;
}

bool PrepareStage(bool Vertex, const std::string& Source, StageInfo& SI, std::string& Err)
{
	std::string Pre;
	if( !Preprocess(Vertex, DefineWorkarounds(Source), Pre, Err) )
		return false;
	// Drop what glslang adds: line markers and extension lines (the OES ones mean nothing to Vulkan GLSL).
	std::string Clean;
	size_t i = 0;
	while( i < Pre.size() )
	{
		size_t E = Pre.find('\n', i);
		if( E == std::string::npos ) E = Pre.size();
		std::string Line = Pre.substr(i, E - i);
		size_t F = Line.find_first_not_of(" \t");
		bool Dir = F != std::string::npos && Line[F] == '#';
		if( !Dir ) Clean += Line + "\n";
		i = E + 1;
	}
	return ParseStage(Vertex, Clean, SI, Err);
}

}	// namespace

bool TranslateProgram(const std::string& VS, const std::string& FS, const std::map<std::string, int>& Attribs, Translation& Out)
{
	StageInfo V, F;
	std::string Err;
	if( !PrepareStage(true, VS, V, Err) || !PrepareStage(false, FS, F, Err) )
	{
		Out.Log = Err;
		return false;
	}
	ProgramBuild B;
	const StageInfo* Stages[2] = {&V, &F};
	if( !CollectUniforms(Stages, 2, B, Err) )
	{
		Out.Log = Err;
		return false;
	}
	// Varying locations follow the vertex shader's outputs.
	for( size_t n = 0; n < V.Stmts.size(); n++ )
		if( V.Kinds[n] == StageInfo::Out )
			for( const Decl& D : V.Decls[n] )
			{
				B.VaryingLoc[D.Name] = B.NextVarying;
				B.NextVarying += LocationSlots(D.T, D.ArraySize);
				Out.VaryingNames.push_back(D.Name);
			}
	std::string VSOut, FSOut;
	if( !EmitStage(V, B, Attribs, VSOut, Err) || !EmitStage(F, B, Attribs, FSOut, Err) )
	{
		Out.Log = Err;
		return false;
	}
	Out.Layout = B.Layout;
	for( size_t n = 0; n < V.Stmts.size(); n++ )
		if( V.Kinds[n] == StageInfo::In )
			for( const Decl& D : V.Decls[n] )
			{
				auto It = Attribs.find(D.Name);
				if( It != Attribs.end() )
					for( int k = 0; k < LocationSlots(D.T, D.ArraySize); k++ ) Out.AttribLocations.push_back(It->second + k);
			}
	bool Ok = Compile(true, VSOut, Out.Vertex, Out.Log);
	Ok = Compile(false, FSOut, Out.Fragment, Out.Log) && Ok;
	if( !Ok )
	{
		Out.Log += "\n---- vertex ----\n" + VSOut + "\n---- fragment ----\n" + FSOut;
		return false;
	}
	Out.Ok = true;
	return true;
}

bool TranslateStageForTest(bool Vertex, const std::string& Source, std::string& Rewritten, Translation& Out)
{
	StageInfo SI;
	std::string Err;
	if( !PrepareStage(Vertex, Source, SI, Err) )
	{
		Out.Log = Err;
		return false;
	}
	ProgramBuild B;
	const StageInfo* Stages[1] = {&SI};
	if( !CollectUniforms(Stages, 1, B, Err) )
	{
		Out.Log = Err;
		return false;
	}
	if( Vertex )
	{
		for( size_t n = 0; n < SI.Stmts.size(); n++ )
			if( SI.Kinds[n] == StageInfo::Out )
				for( const Decl& D : SI.Decls[n] ) { B.VaryingLoc[D.Name] = B.NextVarying; B.NextVarying += LocationSlots(D.T, D.ArraySize); }
	}
	std::map<std::string, int> Attribs;
	static const char* Names[] = {"aPosition", "aNormal", "aDiffuse", "aSpecular", "aTexCoord0", "aTexCoord1", "aTexCoord2", "aTexCoord3",
		"aTexCoord4", "aTexCoord5", "aTexCoord6", "aTexCoord7", "aInstance0", "aInstance1", "aInstance2", "aInstance3"};
	for( int i = 0; i < 16; i++ ) Attribs[Names[i]] = i;
	if( !EmitStage(SI, B, Attribs, Rewritten, Err) )
	{
		Out.Log = Err;
		return false;
	}
	Out.Layout = B.Layout;
	Out.Ok = Compile(Vertex, Rewritten, Vertex ? Out.Vertex : Out.Fragment, Out.Log);
	return Out.Ok;
}

}
