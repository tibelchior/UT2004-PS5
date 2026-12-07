// GLES-on-Vulkan shim for UT2004 (PS5 port): GLSL ES 3.00 -> Vulkan SPIR-V.
//
// OpenGLDrv builds `#version 300 es` shaders at run time, with loose uniforms, name-matched varyings and
// attribute slots set by glBindAttribLocation. Vulkan GLSL has none of that, so a program's two sources are
// rewritten together (loose uniforms into one std140 block, explicit locations and bindings) and compiled
// with glslang. The result carries the layout the GL entry points need (uniform offsets, sampler bindings).
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace glesvk
{

enum class BaseType : uint8_t { Float, Int, UInt, Bool, Sampler2D, SamplerCube };

struct UniformInfo
{
	std::string	Name;
	BaseType	Base = BaseType::Float;
	int			Rows = 1;			// vector size, or matrix rows
	int			Cols = 1;			// matrix columns, 1 for scalars and vectors
	int			ArraySize = 0;		// 0 when not an array
	uint32_t	Offset = 0;			// in the loose block (not for samplers)
	uint32_t	ElementStride = 0;	// std140 stride between array elements
	int			Binding = -1;		// samplers: descriptor binding
	int			FirstLocation = 0;	// GL location, array elements follow consecutively
	int			Slots() const { return ArraySize ? ArraySize : 1; }
	bool		IsSampler() const { return Base == BaseType::Sampler2D || Base == BaseType::SamplerCube; }
};

struct BlockInfo
{
	std::string	Name;
	int			Binding = 0;		// descriptor binding in set 0
};

struct ProgramLayout
{
	std::vector<UniformInfo>	Uniforms;
	std::vector<BlockInfo>		Blocks;
	uint32_t					LooseSize = 0;	// bytes of the loose block, 0 when there is none
	static constexpr int		LooseBinding = 0;
	int							TotalLocations = 0;
};

struct Translation
{
	bool					Ok = false;
	std::string				Log;
	std::vector<uint32_t>	Vertex, Fragment;
	ProgramLayout			Layout;
	std::vector<std::string> VaryingNames;	// debug
	std::vector<int>		AttribLocations;	// vertex inputs the vertex shader declares
};

// Attribs maps `in` names of the vertex shader to the locations given with glBindAttribLocation.
bool TranslateProgram(const std::string& VertexSource, const std::string& FragmentSource,
	const std::map<std::string, int>& Attribs, Translation& Out);

// Lets a test compile one stage alone, giving the rewritten GLSL as well.
bool TranslateStageForTest(bool Vertex, const std::string& Source, std::string& RewrittenOut, Translation& Out);

}
