// The GL ES 3.0 entry points UT2004's OpenGLDrv calls, on Vulkan.
// Conventions (see README.md): images keep GL's row order (row 0 is the bottom), so nothing is flipped until the present;
// GL's counter-clockwise front face is Vulkan's clockwise; depth is remapped in the vertex shader.
#define GL_GLEXT_PROTOTYPES 1
#include "glesvk_impl.h"
extern "C" double glesvk_WaitMs[3];
struct VkTStat { const char* N; double Ms; unsigned Calls; double Worst; };
VkTStat g_vkt[200]; int g_vktN = 0;	// per call timing of the Vulkan calls was removed, the cost of timing them showed
#include "glesvk_xlate.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <chrono>
#include <atomic>
#include <thread>

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

using namespace glesvk;

#define GLF(Ret) extern "C" GL_APICALL Ret GL_APIENTRY

namespace
{

// ---- object tables ---------------------------------------------------------------------------------------

template<class T> struct Table
{
	std::vector<std::unique_ptr<T>> V;
	std::vector<GLuint> Free;
	Table() { V.emplace_back(nullptr); }
	GLuint Gen()
	{
		GLuint Id;
		if( !Free.empty() ) { Id = Free.back(); Free.pop_back(); V[Id].reset(new T()); }
		else { Id = (GLuint)V.size(); V.emplace_back(new T()); }
		return Id;
	}
	T* Get(GLuint Id) { return Id < V.size() ? V[Id].get() : nullptr; }
	void Del(GLuint Id) { if( Id && Id < V.size() && V[Id] ) { V[Id].reset(); Free.push_back(Id); } }
};

struct Buffer
{
	Alloc		A;
	VkDeviceSize Size = 0;
	uint64_t	LastUse = 0;
};

struct SamplerParams
{
	GLenum	MinF = GL_NEAREST_MIPMAP_LINEAR, MagF = GL_LINEAR, WrapS = GL_REPEAT, WrapT = GL_REPEAT, WrapR = GL_REPEAT;
	float	Aniso = 1.f;
};

struct Texture
{
	GLenum			Target = 0, IFormat = 0;
	Image			Img;
	bool			Has = false;
	SamplerParams	P;
};

struct Renderbuffer
{
	Image	Img;
	bool	Has = false;
};

struct SamplerObj { SamplerParams P; };

struct Attachment { int Kind = 0; GLuint Id = 0; };	// 1 texture, 2 renderbuffer

struct Framebuffer
{
	Attachment	Color[4], Depth;
	GLenum		DrawBuf[4] = {GL_COLOR_ATTACHMENT0, GL_NONE, GL_NONE, GL_NONE};
	GLenum		ReadBuf = GL_COLOR_ATTACHMENT0;
};

struct VAttrib
{
	bool		Enabled = false;
	GLuint		Buf = 0;
	GLint		Size = 4;
	GLenum		Type = GL_FLOAT;
	bool		Norm = false;
	GLsizei		Stride = 0;
	uintptr_t	Offset = 0;
	GLuint		Divisor = 0;
};

struct VertexArray
{
	VAttrib	A[16];
	GLuint	Elem = 0;
};

struct ShaderObj
{
	GLenum		Type = 0;
	std::string	Source;
};

struct ProgramObj
{
	GLuint		VS = 0, FS = 0;
	std::map<std::string, int> Attribs;
	bool		Linked = false;
	std::string	Log;
	Translation	T;
	VkShaderModule VSM = VK_NULL_HANDLE, FSM = VK_NULL_HANDLE;
	VkDescriptorSetLayout DSL = VK_NULL_HANDLE;
	VkPipelineLayout PL = VK_NULL_HANDLE;
	std::vector<uint8_t> Loose;			// shadow of the loose uniform block
	std::vector<int>	Unit;			// per uniform: the texture unit of a sampler
	std::vector<int>	LocUniform;		// GL location -> uniform index
	std::vector<GLuint>	BlockPoint;		// per block: the binding point
	bool		LooseDirty = true;
	VkBuffer	LooseBuf = VK_NULL_HANDLE;	// last upload into the ring
	VkDeviceSize LooseOffset = 0;
	uint64_t	LooseSerial = 0;			// command buffer the upload belongs to
	int			Id = 0;
	~ProgramObj();
};

ProgramObj::~ProgramObj()
{
	VkShaderModule A = VSM, B = FSM;
	VkDescriptorSetLayout L = DSL;
	VkPipelineLayout P = PL;
	if( A || B || L || P )
		Retire([A, B, L, P]()
		{
			if( A ) vkDestroyShaderModule(D.Dev, A, nullptr);
			if( B ) vkDestroyShaderModule(D.Dev, B, nullptr);
			if( P ) vkDestroyPipelineLayout(D.Dev, P, nullptr);
			if( L ) vkDestroyDescriptorSetLayout(D.Dev, L, nullptr);
		});
}

struct UboBinding { GLuint Buf = 0; VkDeviceSize Offset = 0, Size = 0; };

struct GLState
{
	GLuint		ArrayBuf = 0, UniformBuf = 0, Program = 0, VAO = 0, DrawFB = 0, ReadFB = 0, RB = 0;
	int			Unit = 0;
	GLuint		Tex2D[32] = {}, TexCube[32] = {}, Samp[32] = {};
	UboBinding	Ubo[16];
	bool		Blend = false, Cull = false, DepthTest = false, Scissor = false, PolyOffset = false;
	GLenum		SrcRGB = GL_ONE, DstRGB = GL_ZERO, SrcA = GL_ONE, DstA = GL_ZERO;
	GLenum		DepthFunc = GL_LESS, CullFace = GL_BACK;
	bool		DepthMask = true;
	bool		ColorMask[4] = {true, true, true, true};
	float		DepthNear = 0.f, DepthFar = 1.f;
	GLint		Viewport[4] = {0, 0, 0, 0}, ScissorRect[4] = {0, 0, 0, 0};
	float		ClearColor[4] = {0, 0, 0, 0}, ClearDepth = 1.f;
	float		PolyFactor = 0.f, PolyUnits = 0.f;
	float		AttribConst[16][4];
	GLint		UnpackAlign = 4;
	bool		ViewportSet = false, ScissorSet = false;
};

Table<Buffer>		Buffers;
Table<Texture>		Textures;
Table<Renderbuffer>	Renderbuffers;
Table<SamplerObj>	Samplers;
Table<Framebuffer>	Framebuffers;
Table<VertexArray>	VAOs;
Table<ShaderObj>	Shaders;
Table<ProgramObj>	Programs;
GLState				S;
VertexArray			DefaultVAO;

Image				Back;				// framebuffer 0
int					BackW = 0, BackH = 0;
glesvk_PresentFn	PresentFn = nullptr;
glesvk_PresentImageFn	PresentImageFn = nullptr;
void*			PresentImageUser = nullptr;
void*				PresentUser = nullptr;
GLenum				LastError = GL_NO_ERROR;

Image				DummyImage2D, DummyImageCube;

// ---- passes and pipelines --------------------------------------------------------------------------------

struct Targets
{
	Image*	Color[4] = {};
	int		NumColor = 0;
	Image*	Depth = nullptr;
	int		W = 0, H = 0;
	bool	Valid = false;
};

struct PassState
{
	bool		Active = false;
	std::string	Sig;
	int			W = 0, H = 0;
	uint64_t	Raw[6] = {};
	int			NRaw = 0;
} Pass;

std::unordered_map<std::string, VkRenderPass>	RenderPasses;
struct FbEntry { VkFramebuffer FB; std::vector<VkImageView> Views; };
std::unordered_map<std::string, FbEntry>		FbCache;
std::unordered_map<std::string, VkPipeline>		Pipelines;
std::unordered_map<std::string, VkSampler>		SamplerCache;

// What the command buffer has bound, to skip repeats.
struct CbCache
{
	VkPipeline	Pipeline = VK_NULL_HANDLE;
	bool		ViewportOk = false, ScissorOk = false, BiasOk = false;
	float		Viewport[6] = {};
	int			Scissor[4] = {};
	float		Bias[2] = {};
	// Descriptor set, vertex and index bindings last made, so repeats are skipped.
	VkPipelineLayout LastPL = VK_NULL_HANDLE, PL = VK_NULL_HANDLE;
	VkDescriptorSet DS = VK_NULL_HANDLE;
	uint32_t	DynOffset = 0;
	bool		VValid[16] = {}, VConst[16] = {};
	VkBuffer	VBuf[16] = {};
	VkDeviceSize VOff[16] = {};
	float		VConstVal[16][4] = {};
	VkBuffer	IBuf = VK_NULL_HANDLE;
	VkDeviceSize IOff = 0;
	int			IType = -1;
} Cb;

// Small direct mapped cache in front of the string keyed maps: the same few keys come up on every draw.
static inline uint64_t HashBytes(const void* P, size_t N)
{
	uint64_t H = 1469598103934665603ull;
	const unsigned char* B = (const unsigned char*)P;
	for( size_t i = 0; i < N; i++ ) { H ^= B[i]; H *= 1099511628211ull; }
	return H;
}
template<class V> struct HashMemo
{
	struct E { std::string K; V Val{}; bool Used = false; };
	E Slots[256];
	bool Find(const void* P, size_t N, V& Out)
	{
		E& e = Slots[HashBytes(P, N) & 255];
		if( !e.Used || e.K.size() != N || memcmp(e.K.data(), P, N) ) return false;
		Out = e.Val; return true;
	}
	void Put(const void* P, size_t N, const V& Val)
	{
		E& e = Slots[HashBytes(P, N) & 255];
		e.K.assign((const char*)P, N); e.Val = Val; e.Used = true;
	}
	void Clear() { for( E& e : Slots ) e.Used = false; }
};
static HashMemo<VkDescriptorSet> DescMemo;

template<class T> std::string KeyOf(const T& V) { return std::string((const char*)&V, sizeof(T)); }

void EndPass()
{
	if( Pass.Active )
	{
		vkCmdEndRenderPass(D.Cb());
		Pass.Active = false;
	}
}

void Flush(bool Wait)
{
	EndPass();
	Submit(Wait);
}

static VkRenderPass GetRenderPassSlow(const Targets& T);
VkRenderPass GetRenderPass(const Targets& T)
{
	struct { VkFormat Color[4]; int N; VkFormat Depth; } K;
	memset(&K, 0, sizeof(K));
	for( int i = 0; i < T.NumColor; i++ ) K.Color[i] = T.Color[i]->Format;
	K.N = T.NumColor;
	K.Depth = T.Depth ? T.Depth->Format : VK_FORMAT_UNDEFINED;
	static HashMemo<VkRenderPass> Memo;
	VkRenderPass R;
	if( Memo.Find(&K, sizeof(K), R) ) return R;
	R = GetRenderPassSlow(T);
	Memo.Put(&K, sizeof(K), R);
	return R;
}
static VkRenderPass GetRenderPassSlow(const Targets& T)
{
	struct { VkFormat Color[4]; int N; VkFormat Depth; } K;
	memset(&K, 0, sizeof(K));
	for( int i = 0; i < T.NumColor; i++ ) K.Color[i] = T.Color[i]->Format;
	K.N = T.NumColor;
	K.Depth = T.Depth ? T.Depth->Format : VK_FORMAT_UNDEFINED;
	std::string Key = KeyOf(K);
	auto It = RenderPasses.find(Key);
	if( It != RenderPasses.end() ) return It->second;
	VkAttachmentDescription A[5] = {};
	VkAttachmentReference CR[4] = {}, DR{};
	int N = 0;
	for( int i = 0; i < T.NumColor; i++, N++ )
	{
		A[N].format = T.Color[i]->Format;
		A[N].samples = VK_SAMPLE_COUNT_1_BIT;
		A[N].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		A[N].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		A[N].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; A[N].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		A[N].initialLayout = A[N].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		CR[i] = {(uint32_t)N, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	}
	if( T.Depth )
	{
		A[N].format = T.Depth->Format;
		A[N].samples = VK_SAMPLE_COUNT_1_BIT;
		A[N].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		A[N].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		A[N].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; A[N].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		A[N].initialLayout = A[N].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		DR = {(uint32_t)N, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
		N++;
	}
	VkSubpassDescription SP{};
	SP.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	SP.colorAttachmentCount = T.NumColor;
	SP.pColorAttachments = CR;
	SP.pDepthStencilAttachment = T.Depth ? &DR : nullptr;
	VkSubpassDependency Dep[2] = {};
	Dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; Dep[0].dstSubpass = 0;
	Dep[0].srcStageMask = Dep[0].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	Dep[0].srcAccessMask = Dep[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	Dep[1] = Dep[0];
	Dep[1].srcSubpass = 0; Dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	VkRenderPassCreateInfo CI{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	CI.attachmentCount = N; CI.pAttachments = A; CI.subpassCount = 1; CI.pSubpasses = &SP;
	CI.dependencyCount = 2; CI.pDependencies = Dep;
	VkRenderPass RP;
	VKC(vkCreateRenderPass(D.Dev, &CI, nullptr, &RP));
	RenderPasses[Key] = RP;
	return RP;
}

Image* ImageOfAttachment(const Attachment& A)
{
	if( A.Kind == 1 ) { Texture* T = Textures.Get(A.Id); return T && T->Has ? &T->Img : nullptr; }
	if( A.Kind == 2 ) { Renderbuffer* R = Renderbuffers.Get(A.Id); return R && R->Has ? &R->Img : nullptr; }
	return nullptr;
}

Targets CurrentTargets(GLuint FbId)
{
	Targets T;
	if( FbId == 0 )
	{
		if( !Back.Img ) return T;
		T.Color[0] = &Back; T.NumColor = 1; T.W = Back.Width; T.H = Back.Height; T.Valid = true;
		return T;
	}
	Framebuffer* F = Framebuffers.Get(FbId);
	if( !F ) return T;
	for( int i = 0; i < 4; i++ )
	{
		Image* I = ImageOfAttachment(F->Color[i]);
		if( !I ) break;
		T.Color[T.NumColor++] = I;
	}
	T.Depth = ImageOfAttachment(F->Depth);
	if( !T.NumColor && !T.Depth ) return T;
	Image* First = T.NumColor ? T.Color[0] : T.Depth;
	T.W = First->Width; T.H = First->Height; T.Valid = true;
	return T;
}

// Begins the render pass of the targets, ending another one if it is open.
void EnsurePass(const Targets& T)
{
	{
		// Same attachments as the open pass: nothing to do, without building any keys.
		uint64_t Raw[6]; int N = 0;
		for( int i = 0; i < T.NumColor; i++ ) Raw[N++] = (uint64_t)T.Color[i]->Attach;
		Raw[N++] = T.Depth ? (uint64_t)T.Depth->Attach : 0;
		if( Pass.Active && Pass.NRaw == N && !memcmp(Pass.Raw, Raw, N * 8) && Pass.W == T.W && Pass.H == T.H )
			return;
	}
	std::vector<VkImageView> Views;
	for( int i = 0; i < T.NumColor; i++ ) Views.push_back(T.Color[i]->Attach);
	if( T.Depth ) Views.push_back(T.Depth->Attach);
	VkRenderPass RP = GetRenderPass(T);
	std::string Sig = KeyOf(RP) + std::string((const char*)Views.data(), Views.size() * sizeof(VkImageView));
	if( Pass.Active && Pass.Sig == Sig )
		return;
	EndPass();
	for( int i = 0; i < T.NumColor; i++ ) Transition(*T.Color[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	if( T.Depth ) Transition(*T.Depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
	std::string FbKey = Sig + KeyOf(T.W) + KeyOf(T.H);
	auto It = FbCache.find(FbKey);
	if( It == FbCache.end() )
	{
		VkFramebufferCreateInfo FI{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		FI.renderPass = RP; FI.attachmentCount = (uint32_t)Views.size(); FI.pAttachments = Views.data();
		FI.width = T.W; FI.height = T.H; FI.layers = 1;
		VkFramebuffer FB;
		VKC(vkCreateFramebuffer(D.Dev, &FI, nullptr, &FB));
		It = FbCache.emplace(FbKey, FbEntry{FB, Views}).first;
	}
	VkRenderPassBeginInfo BI{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	BI.renderPass = RP; BI.framebuffer = It->second.FB;
	BI.renderArea = {{0, 0}, {(uint32_t)T.W, (uint32_t)T.H}};
	vkCmdBeginRenderPass(D.Cb(), &BI, VK_SUBPASS_CONTENTS_INLINE);
	Pass.Active = true; Pass.Sig = Sig; Pass.W = T.W; Pass.H = T.H;
	{
		int N = 0;
		for( int i = 0; i < T.NumColor; i++ ) Pass.Raw[N++] = (uint64_t)T.Color[i]->Attach;
		Pass.Raw[N++] = T.Depth ? (uint64_t)T.Depth->Attach : 0;
		Pass.NRaw = N;
	}
	Cb.ViewportOk = Cb.ScissorOk = Cb.BiasOk = false;
	for( int i = 0; i < T.NumColor; i++ ) T.Color[i]->LastUse = D.CurSerial;
	if( T.Depth ) T.Depth->LastUse = D.CurSerial;
}

void DropFramebuffersUsing(Image& I)
{
	for( auto It = FbCache.begin(); It != FbCache.end(); )
	{
		bool Uses = false;
		for( VkImageView V : It->second.Views ) if( V == I.Attach || V == I.Sampled ) Uses = true;
		if( Uses )
		{
			EndPass();
			VkFramebuffer FB = It->second.FB;
			Retire([FB]() { vkDestroyFramebuffer(D.Dev, FB, nullptr); });
			It = FbCache.erase(It);
		}
		else ++It;
	}
}

// ---- conversions -----------------------------------------------------------------------------------------

VkFormat FormatOf(GLenum F)
{
	switch( F )
	{
	case GL_RGBA8:		return VK_FORMAT_R8G8B8A8_UNORM;
	case GL_RG8:		return VK_FORMAT_R8G8_UNORM;
	case GL_R16F:		return VK_FORMAT_R16_SFLOAT;
	case GL_R32F:		return VK_FORMAT_R32_SFLOAT;
	case GL_RGBA16F:	return VK_FORMAT_R16G16B16A16_SFLOAT;
	case GL_RGBA32F:	return VK_FORMAT_R32G32B32A32_SFLOAT;
	case GL_R11F_G11F_B10F:	return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
	case GL_RGB10_A2:	return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
	case GL_DEPTH24_STENCIL8: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32F: return VK_FORMAT_D32_SFLOAT;
	case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return VK_FORMAT_BC2_UNORM_BLOCK;
	case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return VK_FORMAT_BC3_UNORM_BLOCK;
	}
	return VK_FORMAT_UNDEFINED;
}

bool IsCompressed(VkFormat F) { return F == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || F == VK_FORMAT_BC2_UNORM_BLOCK || F == VK_FORMAT_BC3_UNORM_BLOCK; }
uint32_t BlockBytes(VkFormat F) { return F == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ? 8 : 16; }

uint16_t FloatToHalf(float F)
{
	uint32_t X; memcpy(&X, &F, 4);
	uint32_t Sign = (X >> 16) & 0x8000, Exp = (X >> 23) & 0xff, Man = X & 0x7fffff;
	if( Exp == 0xff ) return (uint16_t)(Sign | 0x7c00 | (Man ? 0x200 : 0));
	int E = (int)Exp - 127 + 15;
	if( E >= 31 ) return (uint16_t)(Sign | 0x7c00);
	if( E <= 0 )
	{
		if( E < -10 ) return (uint16_t)Sign;
		Man |= 0x800000;
		uint32_t Shift = 14 - E;
		return (uint16_t)(Sign | ((Man + (1u << (Shift - 1))) >> Shift));
	}
	return (uint16_t)(Sign | (E << 10) | ((Man + 0x1000) >> 13));
}

size_t TexelBytes(GLenum Format, GLenum Type)
{
	size_t C = Format == GL_RGBA ? 4 : Format == GL_RGB ? 3 : Format == GL_RG ? 2 : 1;
	size_t B = Type == GL_FLOAT ? 4 : Type == GL_HALF_FLOAT ? 2 : 1;
	return C * B;
}

VkSamplerAddressMode Wrap(GLenum W)
{
	return W == GL_CLAMP_TO_EDGE ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : W == GL_MIRRORED_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkSampler GetSampler(const SamplerParams& P)
{
	std::string Key = KeyOf(P);
	auto It = SamplerCache.find(Key);
	if( It != SamplerCache.end() ) return It->second;
	VkSamplerCreateInfo CI{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	CI.magFilter = P.MagF == GL_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	bool MinNearest = P.MinF == GL_NEAREST || P.MinF == GL_NEAREST_MIPMAP_NEAREST || P.MinF == GL_NEAREST_MIPMAP_LINEAR;
	CI.minFilter = MinNearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	bool Mips = P.MinF != GL_NEAREST && P.MinF != GL_LINEAR;
	CI.mipmapMode = (P.MinF == GL_NEAREST_MIPMAP_NEAREST || P.MinF == GL_LINEAR_MIPMAP_NEAREST) ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
	CI.addressModeU = Wrap(P.WrapS); CI.addressModeV = Wrap(P.WrapT); CI.addressModeW = Wrap(P.WrapR);
	CI.anisotropyEnable = D.SupportsAniso && P.Aniso > 1.f;
	CI.maxAnisotropy = std::min(P.Aniso, D.Props.limits.maxSamplerAnisotropy);
	CI.minLod = 0.f;
	CI.maxLod = Mips ? VK_LOD_CLAMP_NONE : 0.25f;
	CI.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
	VkSampler Sm;
	VKC(vkCreateSampler(D.Dev, &CI, nullptr, &Sm));
	SamplerCache[Key] = Sm;
	return Sm;
}

VkBlendFactor BlendFactor(GLenum F)
{
	switch( F )
	{
	case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
	case GL_ONE: return VK_BLEND_FACTOR_ONE;
	case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
	}
	return VK_BLEND_FACTOR_ONE;
}

bool TopologyOf(GLenum Mode, VkPrimitiveTopology& T)
{
	switch( Mode )
	{
	case GL_POINTS: T = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; return true;
	case GL_LINES: T = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; return true;
	case GL_LINE_STRIP: T = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; return true;
	case GL_TRIANGLES: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; return true;
	case GL_TRIANGLE_STRIP: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; return true;
	case GL_TRIANGLE_FAN: T = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; return true;
	}
	return false;
}

bool AttribFormat(const VAttrib& A, VkFormat& F)
{
	if( A.Type == GL_FLOAT )
	{
		static const VkFormat Fl[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
		F = Fl[A.Size]; return true;
	}
	if( A.Type == GL_UNSIGNED_BYTE )
	{
		static const VkFormat N[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
		static const VkFormat U[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT};
		F = A.Norm ? N[A.Size] : U[A.Size]; return true;
	}
	if( A.Type == GL_SHORT || A.Type == GL_UNSIGNED_SHORT )
	{
		static const VkFormat S[5] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT};
		F = S[A.Size]; return true;
	}
	return false;
}

uint32_t AttribBytes(const VAttrib& A)
{
	return A.Size * (A.Type == GL_FLOAT ? 4 : (A.Type == GL_SHORT || A.Type == GL_UNSIGNED_SHORT) ? 2 : 1);
}

// ---- drawing ---------------------------------------------------------------------------------------------

struct PipelineKey
{
	uint64_t	Program, RenderPass;
	uint32_t	NumColor, Topology;
	uint32_t	BlendEnable, Src[2], Dst[2];
	uint32_t	ColorMask[4];
	uint32_t	DepthTest, DepthWrite, DepthFunc, HasDepth;
	uint32_t	CullMode, Bias;
	struct { uint32_t Format, Stride, Rate; } Attr[16];
};

VkDescriptorSet GetDescriptorSet(ProgramObj& P, const std::string& Key, const std::vector<VkWriteDescriptorSet>& Writes);

void BindProgramUniforms(ProgramObj& P) { (void)P; }

GLuint ElementBuffer() { return (S.VAO ? VAOs.Get(S.VAO) : &DefaultVAO)->Elem; }
VertexArray& CurVAO() { VertexArray* V = S.VAO ? VAOs.Get(S.VAO) : &DefaultVAO; return *V; }

void MarkBuffer(Buffer* B) { if( B ) B->LastUse = D.CurSerial; }

// Layout of an image a draw samples from.
void PrepareSampled(Image* I, const Targets& T)
{
	for( int i = 0; i < T.NumColor; i++ ) if( T.Color[i] == I ) return;	// a feedback loop: left as it is
	if( T.Depth == I ) return;
	if( I->Layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL )
	{
		EndPass();
		Transition(*I, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	I->LastUse = D.CurSerial;
}

Image* SampledImage(const UniformInfo& U, int Unit, VkSampler& Sm)
{
	Texture* Tx = nullptr;
	GLuint Id = U.Base == BaseType::SamplerCube ? S.TexCube[Unit] : S.Tex2D[Unit];
	if( Id ) Tx = Textures.Get(Id);
	SamplerParams SP = Tx ? Tx->P : SamplerParams();
	if( S.Samp[Unit] ) { SamplerObj* O = Samplers.Get(S.Samp[Unit]); if( O ) SP = O->P; }
	Sm = GetSampler(SP);
	if( Tx && Tx->Has ) return &Tx->Img;
	return U.Base == BaseType::SamplerCube ? &DummyImageCube : &DummyImage2D;
}

void UploadImageData(Image& I, int Layer, int Level, int X, int Y, int W, int H, const void* Data, size_t Bytes);

void EnsureDummyImages()
{
	if( DummyImage2D.Img ) return;
	const uint8_t White[4 * 6] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
	VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if( !CreateImage(DummyImage2D, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, false, U) ) Fatal("dummy image", 0);
	if( !CreateImage(DummyImageCube, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 6, true, U) ) Fatal("dummy cube", 0);
	UploadImageData(DummyImage2D, 0, 0, 0, 0, 1, 1, White, 4);
	for( int f = 0; f < 6; f++ ) UploadImageData(DummyImageCube, f, 0, 0, 0, 1, 1, White, 4);
}

// Per frame statistics for the log: draws, and the time spent in SwapBuffers (the wait for the display and the GPU).
static uint64_t StatDraws = 0;
static int StatPipelines = 0;
static double StatPipelineMs = 0;

// Where the CPU time goes inside the shim, per 300 frames: shader translation and link, texture and buffer
// uploads, draw recording. A single call over 8 ms is logged on its own so a hitch can be pinned to a cause.
enum { ProfLink, ProfTex, ProfBuf, ProfDraw, ProfCount };
static double ProfMs[ProfCount];
static int ProfCalls[ProfCount];
static double ProfWorst[ProfCount];
struct ProfScope
{
	int Id; std::chrono::steady_clock::time_point T0;
	explicit ProfScope(int I) : Id(I), T0(std::chrono::steady_clock::now()) {}
	~ProfScope()
	{
		double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count();
		ProfMs[Id] += Ms; ProfCalls[Id]++;
		if( Ms > ProfWorst[Id] ) ProfWorst[Id] = Ms;
		if( Ms > 8.0 && Id != ProfDraw ) fprintf(stderr, "[glesvk] slow %s call: %.1f ms\n", Id == ProfLink ? "link" : Id == ProfTex ? "texture upload" : "buffer", Ms);
	}
};

// Compiled pipelines survive between runs: the cache is read from and written to GLESVK_PIPELINE_CACHE, so a state
// combination the driver compiled once costs nothing the next time the game starts.
static VkPipelineCache PipeCache = VK_NULL_HANDLE;
static int PipeUnsaved = 0;

static VkPipelineCache GetPipeCache()
{
	if( PipeCache ) return PipeCache;
	std::vector<char> Data;
	if( const char* Path = getenv("GLESVK_PIPELINE_CACHE") )
		if( FILE* F = fopen(Path, "rb") )
		{
			fseek(F, 0, SEEK_END);
			long N = ftell(F);
			fseek(F, 0, SEEK_SET);
			if( N > 0 ) { Data.resize((size_t)N); if( fread(Data.data(), 1, (size_t)N, F) != (size_t)N ) Data.clear(); }
			fclose(F);
		}
	VkPipelineCacheCreateInfo CI{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
	CI.initialDataSize = Data.size(); CI.pInitialData = Data.empty() ? nullptr : Data.data();
	if( vkCreatePipelineCache(D.Dev, &CI, nullptr, &PipeCache) != VK_SUCCESS )
	{
		CI.initialDataSize = 0; CI.pInitialData = nullptr;
		if( vkCreatePipelineCache(D.Dev, &CI, nullptr, &PipeCache) != VK_SUCCESS ) PipeCache = VK_NULL_HANDLE;
		Data.clear();
	}
	fprintf(stderr, "[glesvk] pipeline cache loaded: %zu bytes\n", Data.size());
	return PipeCache;
}

static void SavePipeCache()
{
	const char* Path = getenv("GLESVK_PIPELINE_CACHE");
	if( !Path || !PipeCache || PipeUnsaved < 8 ) return;
	size_t N = 0;
	if( vkGetPipelineCacheData(D.Dev, PipeCache, &N, nullptr) != VK_SUCCESS || !N ) return;
	std::vector<char> Data(N);
	if( vkGetPipelineCacheData(D.Dev, PipeCache, &N, Data.data()) != VK_SUCCESS ) return;
	// The disk write takes about 90 ms on the console, so it runs on its own thread (it stalled the frame every time).
	static std::atomic<bool> Writing{false};
	if( Writing.exchange(true) ) return;
	std::thread([Data = std::move(Data), N, Final = std::string(Path), New = PipeUnsaved]
	{
		std::string Tmp = Final + ".tmp";
		if( FILE* F = fopen(Tmp.c_str(), "wb") )
		{
			bool Ok = fwrite(Data.data(), 1, N, F) == N;
			Ok = (fclose(F) == 0) && Ok;
			if( Ok && rename(Tmp.c_str(), Final.c_str()) == 0 )
				fprintf(stderr, "[glesvk] pipeline cache saved: %zu bytes, %d new pipelines\n", N, New);
		}
		Writing = false;
	}).detach();
	PipeUnsaved = 0;
}

void DoDraw(GLenum Mode, GLsizei Count, bool Indexed, GLenum IndexType, uintptr_t IndexOffset, GLsizei Instances, GLint BaseVertex, GLint FirstVertex)
{
	ProfScope Prof(ProfDraw);
	ProgramObj* P = Programs.Get(S.Program);
	if( !P || !P->Linked || Count <= 0 ) return;
	VkPrimitiveTopology Topo;
	if( !TopologyOf(Mode, Topo) ) return;
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid ) return;
	EnsureDummyImages();
	StatDraws++;

	// Samplers first: a texture that was a render target has to change layout outside a pass.
	struct Bound { const UniformInfo* U; Image* Img; VkSampler Sm; };
	static std::vector<Bound> Samp;
	Samp.clear();
	for( size_t i = 0; i < P->T.Layout.Uniforms.size(); i++ )
	{
		const UniformInfo& U = P->T.Layout.Uniforms[i];
		if( !U.IsSampler() ) continue;
		VkSampler Sm;
		Image* I = SampledImage(U, P->Unit[i], Sm);
		Samp.push_back({&U, I, Sm});
	}
	for( Bound& B : Samp ) PrepareSampled(B.Img, T);
	EnsurePass(T);

	VertexArray& VA = CurVAO();
	Framebuffer* FB = S.DrawFB ? Framebuffers.Get(S.DrawFB) : nullptr;

	// Pipeline.
	PipelineKey K;
	memset(&K, 0, sizeof(K));
	K.Program = (uint64_t)P->Id;
	{
		VkRenderPass RP = GetRenderPass(T);
		K.RenderPass = (uint64_t)RP;
	}
	K.NumColor = T.NumColor; K.Topology = Topo;
	K.BlendEnable = S.Blend; K.Src[0] = S.SrcRGB; K.Src[1] = S.SrcA; K.Dst[0] = S.DstRGB; K.Dst[1] = S.DstA;
	for( int i = 0; i < T.NumColor; i++ )
	{
		bool On = S.DrawFB == 0 || (FB && FB->DrawBuf[i] == GL_COLOR_ATTACHMENT0 + i);
		K.ColorMask[i] = On ? (S.ColorMask[0] | S.ColorMask[1] << 1 | S.ColorMask[2] << 2 | S.ColorMask[3] << 3) : 0;
	}
	K.HasDepth = T.Depth != nullptr;
	K.DepthTest = S.DepthTest && T.Depth; K.DepthWrite = S.DepthMask && T.Depth; K.DepthFunc = S.DepthFunc;
	K.CullMode = S.Cull ? S.CullFace : 0;
	K.Bias = S.PolyOffset;
	static std::vector<int> Locs;
	Locs.clear();
	for( int L : P->T.AttribLocations ) if( L < 16 && std::find(Locs.begin(), Locs.end(), L) == Locs.end() ) Locs.push_back(L);
	std::sort(Locs.begin(), Locs.end());
	for( int L : Locs )
	{
		VAttrib& A = VA.A[L];
		VkFormat F = VK_FORMAT_R32G32B32A32_SFLOAT;
		uint32_t Stride = 0, Rate = 0;
		if( A.Enabled && AttribFormat(A, F) )
		{
			Stride = A.Stride ? A.Stride : AttribBytes(A);
			Rate = A.Divisor ? 1 : 0;
		}
		else
			F = VK_FORMAT_R32G32B32A32_SFLOAT;
		K.Attr[L] = {(uint32_t)F, Stride, Rate};
		if( !(A.Enabled) ) K.Attr[L].Stride = 0xffffffffu;	// marks a constant attribute
	}
	static HashMemo<VkPipeline> PipeMemo;
	VkPipeline Pipe = VK_NULL_HANDLE;
	if( !PipeMemo.Find(&K, sizeof(K), Pipe) )
	{
	std::string Key = KeyOf(K);
	auto PIt = Pipelines.find(Key);
	if( PIt != Pipelines.end() ) Pipe = PIt->second;
	else
	{
		VkPipelineShaderStageCreateInfo St[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
		St[0].stage = VK_SHADER_STAGE_VERTEX_BIT; St[0].module = P->VSM; St[0].pName = "main";
		St[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; St[1].module = P->FSM; St[1].pName = "main";
		std::vector<VkVertexInputBindingDescription> VB;
		std::vector<VkVertexInputAttributeDescription> VAD;
		for( int L : Locs )
		{
			bool Constant = K.Attr[L].Stride == 0xffffffffu;
			VB.push_back({(uint32_t)L, Constant ? 0u : K.Attr[L].Stride, K.Attr[L].Rate ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
			VAD.push_back({(uint32_t)L, (uint32_t)L, (VkFormat)K.Attr[L].Format, 0});
		}
		VkPipelineVertexInputStateCreateInfo VI{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		VI.vertexBindingDescriptionCount = (uint32_t)VB.size(); VI.pVertexBindingDescriptions = VB.data();
		VI.vertexAttributeDescriptionCount = (uint32_t)VAD.size(); VI.pVertexAttributeDescriptions = VAD.data();
		VkPipelineInputAssemblyStateCreateInfo IA{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		IA.topology = Topo;
		VkPipelineViewportStateCreateInfo VP{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		VP.viewportCount = VP.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo RS{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		RS.polygonMode = VK_POLYGON_MODE_FILL;
		RS.cullMode = !S.Cull ? VK_CULL_MODE_NONE : S.CullFace == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : S.CullFace == GL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_AND_BACK;
		RS.frontFace = VK_FRONT_FACE_CLOCKWISE;	// GL's counter-clockwise, seen without a y flip
		RS.depthBiasEnable = S.PolyOffset;
		RS.lineWidth = 1.f;
		VkPipelineMultisampleStateCreateInfo MS{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		MS.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineDepthStencilStateCreateInfo DS{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		DS.depthTestEnable = K.DepthTest; DS.depthWriteEnable = K.DepthWrite;
		DS.depthCompareOp = (VkCompareOp)(S.DepthFunc - GL_NEVER);
		VkPipelineColorBlendAttachmentState CBA[4] = {};
		for( int i = 0; i < T.NumColor; i++ )
		{
			CBA[i].blendEnable = S.Blend;
			CBA[i].srcColorBlendFactor = BlendFactor(S.SrcRGB); CBA[i].dstColorBlendFactor = BlendFactor(S.DstRGB);
			CBA[i].srcAlphaBlendFactor = BlendFactor(S.SrcA); CBA[i].dstAlphaBlendFactor = BlendFactor(S.DstA);
			CBA[i].colorBlendOp = CBA[i].alphaBlendOp = VK_BLEND_OP_ADD;
			CBA[i].colorWriteMask = K.ColorMask[i];
		}
		VkPipelineColorBlendStateCreateInfo CB{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		CB.attachmentCount = T.NumColor; CB.pAttachments = CBA;
		VkDynamicState Dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
		VkPipelineDynamicStateCreateInfo DY{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
		DY.dynamicStateCount = 3; DY.pDynamicStates = Dyn;
		VkGraphicsPipelineCreateInfo PI{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		PI.stageCount = 2; PI.pStages = St; PI.pVertexInputState = &VI; PI.pInputAssemblyState = &IA; PI.pViewportState = &VP;
		PI.pRasterizationState = &RS; PI.pMultisampleState = &MS; PI.pDepthStencilState = T.Depth ? &DS : nullptr;
		PI.pColorBlendState = &CB; PI.pDynamicState = &DY; PI.layout = P->PL; PI.renderPass = (VkRenderPass)K.RenderPass;
		auto PT0 = std::chrono::steady_clock::now();
		VKC(vkCreateGraphicsPipelines(D.Dev, GetPipeCache(), 1, &PI, nullptr, &Pipe));
		StatPipelines++; PipeUnsaved++;
		StatPipelineMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - PT0).count();
		Pipelines[Key] = Pipe;
	}
	PipeMemo.Put(&K, sizeof(K), Pipe);
	}
	VkCommandBuffer C = D.Cb();
	if( Cb.Pipeline != Pipe )
	{
		vkCmdBindPipeline(C, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipe);
		Cb.Pipeline = Pipe;
	}

	// Dynamic state.
	{
		float Vp[6] = {(float)S.Viewport[0], (float)S.Viewport[1], (float)S.Viewport[2], (float)S.Viewport[3], S.DepthNear, S.DepthFar};
		if( !S.ViewportSet ) { Vp[0] = 0; Vp[1] = 0; Vp[2] = (float)T.W; Vp[3] = (float)T.H; }
		if( !Cb.ViewportOk || memcmp(Cb.Viewport, Vp, sizeof(Vp)) )
		{
			VkViewport V{Vp[0], Vp[1], Vp[2], Vp[3], std::min(std::max(Vp[4], 0.f), 1.f), std::min(std::max(Vp[5], 0.f), 1.f)};
			vkCmdSetViewport(C, 0, 1, &V);
			memcpy(Cb.Viewport, Vp, sizeof(Vp)); Cb.ViewportOk = true;
		}
		int Sc[4] = {0, 0, T.W, T.H};
		if( S.Scissor && S.ScissorSet ) { Sc[0] = S.ScissorRect[0]; Sc[1] = S.ScissorRect[1]; Sc[2] = S.ScissorRect[2]; Sc[3] = S.ScissorRect[3]; }
		// Vulkan wants a rectangle inside the framebuffer.
		int X0 = std::max(Sc[0], 0), Y0 = std::max(Sc[1], 0), X1 = std::min(Sc[0] + Sc[2], T.W), Y1 = std::min(Sc[1] + Sc[3], T.H);
		Sc[0] = X0; Sc[1] = Y0; Sc[2] = std::max(X1 - X0, 0); Sc[3] = std::max(Y1 - Y0, 0);
		if( !Cb.ScissorOk || memcmp(Cb.Scissor, Sc, sizeof(Sc)) )
		{
			VkRect2D R{{Sc[0], Sc[1]}, {(uint32_t)Sc[2], (uint32_t)Sc[3]}};
			vkCmdSetScissor(C, 0, 1, &R);
			memcpy(Cb.Scissor, Sc, sizeof(Sc)); Cb.ScissorOk = true;
		}
		float Bias[2] = {S.PolyUnits, S.PolyFactor};
		if( S.PolyOffset && (!Cb.BiasOk || memcmp(Cb.Bias, Bias, sizeof(Bias))) )
		{
			vkCmdSetDepthBias(C, Bias[0], 0.f, Bias[1]);
			memcpy(Cb.Bias, Bias, sizeof(Bias)); Cb.BiasOk = true;
		}
	}

	// Vertex and index buffers. Only bindings that changed are issued, neighbouring locations in one call.
	{
		VkBuffer RB[16]; VkDeviceSize RO[16];
		int RunStart = -1, RunEnd = -1;
		auto FlushRun = [&]()
		{
			if( RunStart >= 0 ) vkCmdBindVertexBuffers(C, RunStart, RunEnd - RunStart + 1, &RB[RunStart], &RO[RunStart]);
			RunStart = -1;
		};
		for( int L : Locs )
		{
			VAttrib& A = VA.A[L];
			VkBuffer Buf; VkDeviceSize Off;
			bool Const = false;
			if( A.Enabled )
			{
				Buffer* B = Buffers.Get(A.Buf);
				if( !B || !B->A.Valid() ) { Buf = D.BufHeap.Buffer(D.Slots[D.SlotIndex].Main.A); Off = D.Slots[D.SlotIndex].Main.A.Offset; }
				else { Buf = D.BufHeap.Buffer(B->A); Off = B->A.Offset + A.Offset; MarkBuffer(B); }
				if( Cb.VValid[L] && !Cb.VConst[L] && Cb.VBuf[L] == Buf && Cb.VOff[L] == Off ) continue;
			}
			else
			{
				Const = true;
				if( Cb.VValid[L] && Cb.VConst[L] && !memcmp(Cb.VConstVal[L], S.AttribConst[L], 16) ) continue;
				uint8_t* Mem = RingAlloc(16, 16, Buf, Off);
				memcpy(Mem, S.AttribConst[L], 16);
				memcpy(Cb.VConstVal[L], S.AttribConst[L], 16);
			}
			Cb.VValid[L] = true; Cb.VConst[L] = Const; Cb.VBuf[L] = Buf; Cb.VOff[L] = Off;
			RB[L] = Buf; RO[L] = Off;
			if( RunStart >= 0 && L == RunEnd + 1 ) RunEnd = L;
			else { FlushRun(); RunStart = RunEnd = L; }
		}
		FlushRun();
	}
	if( Indexed )
	{
		Buffer* B = Buffers.Get(VA.Elem);
		if( !B || !B->A.Valid() ) return;
		MarkBuffer(B);
		VkBuffer IB = D.BufHeap.Buffer(B->A); VkDeviceSize IO = B->A.Offset + IndexOffset; int IT = IndexType == GL_UNSIGNED_INT ? 1 : 0;
		if( Cb.IBuf != IB || Cb.IOff != IO || Cb.IType != IT )
		{
			vkCmdBindIndexBuffer(C, IB, IO, IT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
			Cb.IBuf = IB; Cb.IOff = IO; Cb.IType = IT;
		}
	}

	// Descriptors: the loose uniform block (dynamic offset), the blocks, the samplers.
	uint32_t DynOffset = 0;
	VkDescriptorBufferInfo BufInfos[8];
	VkDescriptorImageInfo ImgInfos[32];
	static std::vector<VkWriteDescriptorSet> W;
	W.clear();
	uint64_t DK[96]; int ND = 0;
	DK[ND++] = (uint64_t)P->Id;
	if( Cb.LastPL != P->PL ) { Cb.PL = VK_NULL_HANDLE; Cb.LastPL = P->PL; }
	if( P->T.Layout.LooseSize )
	{
		if( P->LooseDirty || P->LooseSerial != D.CurSerial )
		{
			VkBuffer B; VkDeviceSize O;
			uint8_t* Mem = RingAlloc(P->T.Layout.LooseSize, 256, B, O);
			memcpy(Mem, P->Loose.data(), P->T.Layout.LooseSize);
			P->LooseBuf = B; P->LooseOffset = O; P->LooseSerial = D.CurSerial; P->LooseDirty = false;
		}
		DynOffset = (uint32_t)P->LooseOffset;
		BufInfos[0] = {P->LooseBuf, 0, P->T.Layout.LooseSize};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = 0; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; X.pBufferInfo = &BufInfos[0];
		W.push_back(X);
		DK[ND++] = (uint64_t)P->LooseBuf;
	}
	for( size_t b = 0; b < P->T.Layout.Blocks.size() && b < 7; b++ )
	{
		UboBinding& U = S.Ubo[P->BlockPoint[b]];
		Buffer* B = Buffers.Get(U.Buf);
		if( !B || !B->A.Valid() ) continue;
		MarkBuffer(B);
		VkDeviceSize Range = U.Size ? U.Size : B->Size - U.Offset;
		Range = std::min<VkDeviceSize>(Range, D.Props.limits.maxUniformBufferRange);
		BufInfos[1 + b] = {D.BufHeap.Buffer(B->A), B->A.Offset + U.Offset, Range};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = P->T.Layout.Blocks[b].Binding; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; X.pBufferInfo = &BufInfos[1 + b];
		W.push_back(X);
		DK[ND++] = (uint64_t)BufInfos[1 + b].buffer; DK[ND++] = (uint64_t)BufInfos[1 + b].offset; DK[ND++] = (uint64_t)BufInfos[1 + b].range;
	}
	for( size_t i = 0; i < Samp.size() && i < 32; i++ )
	{
		ImgInfos[i] = {Samp[i].Sm, Samp[i].Img->Sampled, Samp[i].Img->Layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : Samp[i].Img->Layout};
		VkWriteDescriptorSet X{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		X.dstBinding = Samp[i].U->Binding; X.descriptorCount = 1; X.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; X.pImageInfo = &ImgInfos[i];
		W.push_back(X);
		DK[ND++] = (uint64_t)ImgInfos[i].sampler; DK[ND++] = (uint64_t)ImgInfos[i].imageView;
		Samp[i].Img->LastUse = D.CurSerial;
	}
	if( !W.empty() )
	{
		VkDescriptorSet DS;
		if( !DescMemo.Find(DK, ND * 8, DS) )
		{
			DS = GetDescriptorSet(*P, std::string((const char*)DK, ND * 8), W);
			DescMemo.Put(DK, ND * 8, DS);
		}
		if( Cb.PL != P->PL || Cb.DS != DS || Cb.DynOffset != DynOffset )
		{
			vkCmdBindDescriptorSets(C, VK_PIPELINE_BIND_POINT_GRAPHICS, P->PL, 0, 1, &DS, P->T.Layout.LooseSize ? 1 : 0, &DynOffset);
			Cb.PL = P->PL; Cb.DS = DS; Cb.DynOffset = DynOffset;
		}
	}

	if( Indexed )
		vkCmdDrawIndexed(C, Count, Instances, 0, BaseVertex, 0);
	else
		vkCmdDraw(C, Count, Instances, FirstVertex, 0);
}

VkDescriptorSet GetDescriptorSet(ProgramObj& P, const std::string& Key, const std::vector<VkWriteDescriptorSet>& Writes)
{
	Slot& Sl = D.Slots[D.SlotIndex];
	auto It = Sl.SetCache.find(Key);
	if( It != Sl.SetCache.end() ) return It->second;
	VkDescriptorSet Set = VK_NULL_HANDLE;
	for( int Try = 0; Try < 2 && !Set; Try++ )
	{
		if( Sl.PoolIndex < Sl.Pools.size() )
		{
			VkDescriptorSetAllocateInfo AI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
			AI.descriptorPool = Sl.Pools[Sl.PoolIndex]; AI.descriptorSetCount = 1; AI.pSetLayouts = &P.DSL;
			if( vkAllocateDescriptorSets(D.Dev, &AI, &Set) == VK_SUCCESS ) break;
			Set = VK_NULL_HANDLE;
			Sl.PoolIndex++;
			continue;
		}
		VkDescriptorPoolSize PS[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768}};
		VkDescriptorPoolCreateInfo CI{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
		CI.maxSets = 4096; CI.poolSizeCount = 3; CI.pPoolSizes = PS;
		VkDescriptorPool Pool;
		VKC(vkCreateDescriptorPool(D.Dev, &CI, nullptr, &Pool));
		Sl.Pools.push_back(Pool);
		Sl.PoolIndex = Sl.Pools.size() - 1;
	}
	if( !Set ) Fatal("descriptor set allocation", 0);
	std::vector<VkWriteDescriptorSet> W = Writes;
	for( auto& X : W ) X.dstSet = Set;
	vkUpdateDescriptorSets(D.Dev, (uint32_t)W.size(), W.data(), 0, nullptr);
	Sl.SetCache[Key] = Set;
	return Set;
}

// ---- uploads ---------------------------------------------------------------------------------------------

// Copies texel data into an image, inline in the command stream (outside any render pass).
void UploadImageData(Image& I, int Layer, int Level, int X, int Y, int W, int H, const void* Data, size_t Bytes)
{
	EndPass();
	VkBuffer SB; VkDeviceSize SO;
	uint8_t* Mem = RingAlloc(Bytes, 16, SB, SO);
	memcpy(Mem, Data, Bytes);
	Transition(I, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = SO;
	R.imageSubresource = {I.Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)Level, (uint32_t)Layer, 1};
	R.imageOffset = {X, Y, 0};
	R.imageExtent = {(uint32_t)W, (uint32_t)H, 1};
	vkCmdCopyBufferToImage(D.Cb(), SB, I.Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &R);
	Transition(I, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void NewBufferStore(Buffer& B, VkDeviceSize Size, bool CopyOld)
{
	Alloc Old = B.A;
	VkDeviceSize OldSize = B.Size;
	Alloc N;
	if( !D.BufHeap.Allocate(Size, 256, N) ) Fatal("buffer allocation", (int)Size);
	if( CopyOld && Old.Valid() ) memcpy(D.BufHeap.Ptr(N), D.BufHeap.Ptr(Old), std::min(OldSize, Size));
	else memset(D.BufHeap.Ptr(N), 0, std::min<VkDeviceSize>(Size, 64));
	if( Old.Valid() )
	{
		Retire([Old]() { D.BufHeap.Release(Old); });
	}
	B.A = N; B.Size = Size; B.LastUse = 0;
}

Buffer* BoundBuffer(GLenum Target)
{
	GLuint Id = Target == GL_ARRAY_BUFFER ? S.ArrayBuf : Target == GL_ELEMENT_ARRAY_BUFFER ? ElementBuffer() : Target == GL_UNIFORM_BUFFER ? S.UniformBuf : 0;
	return Buffers.Get(Id);
}

bool InFlight(const Buffer& B) { return B.LastUse > D.Completed; }

}	// namespace

// =========================================================================================================
// Platform side
// =========================================================================================================

int glesvk_Init(void)
{
	if( !InitDevice() ) return 0;
	static bool Hooked = false;
	if( !Hooked )
	{
		Hooked = true;
		OnDestroyImage = [](Image& I) { DropFramebuffersUsing(I); };
		OnNewCb = []() { Cb = CbCache(); DescMemo.Clear(); };
		for( int i = 0; i < 16; i++ ) { S.AttribConst[i][0] = S.AttribConst[i][1] = S.AttribConst[i][2] = 0.f; S.AttribConst[i][3] = 1.f; }
		DefaultVAO = VertexArray();
	}
	return 1;
}

void glesvk_SetWindowSize(int Width, int Height)
{
	if( !glesvk_Init() ) return;
	if( Back.Img && BackW == Width && BackH == Height ) return;
	if( Back.Img )
	{
		EndPass();
		DestroyImage(Back);
		Back = Image();
	}
	BackW = Width; BackH = Height;
	if( !CreateImage(Back, VK_FORMAT_R8G8B8A8_UNORM, Width, Height, 1, 1, false,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) )
		Fatal("default framebuffer", Width);
	S.ViewportSet = false;
}

void glesvk_SetPresentCallback(glesvk_PresentFn Fn, void* User) { PresentFn = Fn; PresentUser = User; }
void glesvk_SetPresentImageCallback(glesvk_PresentImageFn Fn, void* User) { PresentImageFn = Fn; PresentImageUser = User; }

static void FrameStats(double SwapMs)
{
	using Clock = std::chrono::steady_clock;
	static Clock::time_point Start = Clock::now();
	static int Frames = 0;
	static double SwapTotal = 0;
	static uint64_t DrawsBase = 0;
	Frames++;
	SwapTotal += SwapMs;
	if( Frames < 300 ) return;
	double Seconds = std::chrono::duration<double>(Clock::now() - Start).count();
	fprintf(stderr, "[glesvk] waits per frame: GPU behind %.1f ms, blit %.1f ms, display %.1f ms\n", glesvk_WaitMs[0] / Frames, glesvk_WaitMs[1] / Frames, glesvk_WaitMs[2] / Frames);
	glesvk_WaitMs[0] = glesvk_WaitMs[1] = glesvk_WaitMs[2] = 0;
	fprintf(stderr, "[glesvk] cpu in shim per frame: link %.1f ms (%d), textures %.1f ms (%d, worst %.1f), buffers %.1f ms (%d, worst %.1f), draws %.1f ms (worst %.2f)\n", ProfMs[ProfLink] / Frames, ProfCalls[ProfLink], ProfMs[ProfTex] / Frames, ProfCalls[ProfTex], ProfWorst[ProfTex], ProfMs[ProfBuf] / Frames, ProfCalls[ProfBuf], ProfWorst[ProfBuf], ProfMs[ProfDraw] / Frames, ProfWorst[ProfDraw]);
	{
		// Top Vulkan calls by total time this window.
		int Idx[200]; for( int i = 0; i < g_vktN; i++ ) Idx[i] = i;
		std::sort(Idx, Idx + g_vktN, [](int a, int b) { return g_vkt[a].Ms > g_vkt[b].Ms; });
		for( int i = 0; i < g_vktN && i < 6; i++ ) { VkTStat& V = g_vkt[Idx[i]]; fprintf(stderr, "[glesvk] vk %s: %.1f ms per frame, %u calls, worst %.1f ms\n", V.N, V.Ms / Frames, V.Calls, V.Worst); }
		for( int i = 0; i < g_vktN; i++ ) { g_vkt[i].Ms = 0; g_vkt[i].Calls = 0; g_vkt[i].Worst = 0; }
	}
	memset(ProfMs, 0, sizeof(ProfMs)); memset(ProfCalls, 0, sizeof(ProfCalls)); memset(ProfWorst, 0, sizeof(ProfWorst));
	fprintf(stderr, "[glesvk] %.1f fps, %.1f ms a frame, %.0f draws a frame, %.1f ms of it in SwapBuffers, %d pipelines built in %.0f ms\n", Frames / Seconds, Seconds * 1000.0 / Frames, (double)(StatDraws - DrawsBase) / Frames, SwapTotal / Frames, StatPipelines, StatPipelineMs);
	StatPipelines = 0; StatPipelineMs = 0;
	// Saved when there are new pipelines; the write happens off the frame thread.
	SavePipeCache();
	Start = Clock::now(); Frames = 0; SwapTotal = 0; DrawsBase = StatDraws;
}

void glesvk_SwapBuffers(void)
{
	if( !Back.Img ) return;
	auto T0 = std::chrono::steady_clock::now();
	struct Done { std::chrono::steady_clock::time_point T0; ~Done() { FrameStats(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count()); } } Guard{T0};
	EndPass();
	if( PresentImageFn )
	{
		// On the GPU: submit without waiting, the presenter blits the image to the display on the same queue.
		Transition(Back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Flush(false);
		if( PresentImageFn(Back.Img, BackW, BackH, PresentImageUser) ) return;
	}
	size_t Bytes = (size_t)BackW * BackH * 4;
	VkBuffer RB; VkDeviceSize RO;
	uint8_t* Mem = RingAlloc(Bytes, 16, RB, RO);
	Transition(Back, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = RO;
	R.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	R.imageExtent = {(uint32_t)BackW, (uint32_t)BackH, 1};
	vkCmdCopyImageToBuffer(D.Cb(), Back.Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RB, 1, &R);
	Transition(Back, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	Flush(true);
	if( PresentFn )
	{
		// GL rows run bottom up, the picture goes out top down.
		std::vector<uint8_t> Flip(Bytes);
		for( int Y = 0; Y < BackH; Y++ )
			memcpy(&Flip[(size_t)Y * BackW * 4], Mem + (size_t)(BackH - 1 - Y) * BackW * 4, (size_t)BackW * 4);
		PresentFn(Flip.data(), BackW, BackH, BackW * 4, PresentUser);
	}
}

int glesvk_ExtensionSupported(const char* Name)
{
	if( !glesvk_Init() ) return 0;
	static const char* Always[] = {"GL_OES_draw_elements_base_vertex", "GL_EXT_draw_elements_base_vertex", "GL_KHR_parallel_shader_compile", nullptr};
	for( const char** E = Always; *E; E++ ) if( !strcmp(Name, *E) ) return 1;
	if( !strcmp(Name, "GL_EXT_texture_compression_s3tc") || !strcmp(Name, "GL_EXT_texture_compression_dxt1") ) return D.SupportsBC;
	if( !strcmp(Name, "GL_EXT_texture_filter_anisotropic") ) return D.SupportsAniso;
	if( !strcmp(Name, "GL_EXT_color_buffer_float") ) return D.SupportsFloatTargets;
	return 0;
}

void* glesvk_GetProcAddress(const char* Name)
{
	struct E { const char* N; void* F; };
	static const E Table[] = {
		{"glDrawElementsBaseVertexOES", (void*)&glDrawElementsBaseVertexOES},
		{"glDrawElementsBaseVertexEXT", (void*)&glDrawElementsBaseVertexOES},
		{"glMaxShaderCompilerThreadsKHR", (void*)&glMaxShaderCompilerThreadsKHR},
	};
	for( const E& X : Table ) if( !strcmp(X.N, Name) ) return X.F;
	return nullptr;
}

// =========================================================================================================
// GL entry points
// =========================================================================================================

GLF(GLenum) glGetError(void) { GLenum E = LastError; LastError = GL_NO_ERROR; return E; }

GLF(const GLubyte*) glGetString(GLenum Name)
{
	static std::string Renderer;
	if( Renderer.empty() ) Renderer = "GLESVK (" + D.DeviceName + ")";
	switch( Name )
	{
	case GL_VENDOR: return (const GLubyte*)"UT2004 PS5 port";
	case GL_RENDERER: return (const GLubyte*)Renderer.c_str();
	case GL_VERSION: return (const GLubyte*)"OpenGL ES 3.0 GLESVK";
	case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte*)"OpenGL ES GLSL ES 3.00";
	}
	return (const GLubyte*)"";
}

GLF(void) glGetIntegerv(GLenum Name, GLint* V)
{
	switch( Name )
	{
	case GL_MAX_TEXTURE_SIZE: *V = (GLint)D.Props.limits.maxImageDimension2D; break;
	case GL_MAX_SAMPLES: *V = 0; break;	// no multisampling yet
	case GL_NUM_PROGRAM_BINARY_FORMATS: *V = 0; break;
	default: *V = 0;
	}
}

GLF(void) glGetFloatv(GLenum Name, GLfloat* V)
{
	if( Name == GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT ) *V = D.SupportsAniso ? D.Props.limits.maxSamplerAnisotropy : 1.f;
	else *V = 0.f;
}

GLF(void) glPixelStorei(GLenum Name, GLint V) { if( Name == GL_UNPACK_ALIGNMENT ) S.UnpackAlign = V; }

// ---- enables and fixed state ---------------------------------------------------------------------------

static void SetCap(GLenum Cap, bool On)
{
	switch( Cap )
	{
	case GL_BLEND: S.Blend = On; break;
	case GL_CULL_FACE: S.Cull = On; break;
	case GL_DEPTH_TEST: S.DepthTest = On; break;
	case GL_SCISSOR_TEST: S.Scissor = On; break;
	case GL_POLYGON_OFFSET_FILL: S.PolyOffset = On; break;
	}
}
GLF(void) glEnable(GLenum Cap) { SetCap(Cap, true); }
GLF(void) glDisable(GLenum Cap) { SetCap(Cap, false); }
GLF(void) glBlendFunc(GLenum Src, GLenum Dst) { S.SrcRGB = S.SrcA = Src; S.DstRGB = S.DstA = Dst; }
GLF(void) glBlendFuncSeparate(GLenum SrcRGB, GLenum DstRGB, GLenum SrcA, GLenum DstA) { S.SrcRGB = SrcRGB; S.DstRGB = DstRGB; S.SrcA = SrcA; S.DstA = DstA; }
GLF(void) glDepthFunc(GLenum F) { S.DepthFunc = F; }
GLF(void) glDepthMask(GLboolean M) { S.DepthMask = M != 0; }
GLF(void) glDepthRangef(GLfloat N, GLfloat F) { S.DepthNear = N; S.DepthFar = F; }
GLF(void) glCullFace(GLenum M) { S.CullFace = M; }
GLF(void) glColorMask(GLboolean R, GLboolean G, GLboolean B, GLboolean A) { S.ColorMask[0] = R; S.ColorMask[1] = G; S.ColorMask[2] = B; S.ColorMask[3] = A; }
GLF(void) glPolygonOffset(GLfloat Factor, GLfloat Units) { S.PolyFactor = Factor; S.PolyUnits = Units; }
GLF(void) glViewport(GLint X, GLint Y, GLsizei W, GLsizei H) { S.Viewport[0] = X; S.Viewport[1] = Y; S.Viewport[2] = W; S.Viewport[3] = H; S.ViewportSet = true; }
GLF(void) glScissor(GLint X, GLint Y, GLsizei W, GLsizei H) { S.ScissorRect[0] = X; S.ScissorRect[1] = Y; S.ScissorRect[2] = W; S.ScissorRect[3] = H; S.ScissorSet = true; }
GLF(void) glClearColor(GLfloat R, GLfloat G, GLfloat B, GLfloat A) { S.ClearColor[0] = R; S.ClearColor[1] = G; S.ClearColor[2] = B; S.ClearColor[3] = A; }
GLF(void) glClearDepthf(GLfloat D_) { S.ClearDepth = D_; }

GLF(void) glVertexAttrib4f(GLuint I, GLfloat X, GLfloat Y, GLfloat Z, GLfloat W)
{
	if( I < 16 ) { S.AttribConst[I][0] = X; S.AttribConst[I][1] = Y; S.AttribConst[I][2] = Z; S.AttribConst[I][3] = W; }
}

// ---- clears -----------------------------------------------------------------------------------------------

static void ClearRect(VkClearRect& R, const Targets& T)
{
	R.layerCount = 1; R.baseArrayLayer = 0;
	R.rect = {{0, 0}, {(uint32_t)T.W, (uint32_t)T.H}};
	if( S.Scissor && S.ScissorSet )
	{
		int X0 = std::max(S.ScissorRect[0], 0), Y0 = std::max(S.ScissorRect[1], 0);
		int X1 = std::min(S.ScissorRect[0] + S.ScissorRect[2], T.W), Y1 = std::min(S.ScissorRect[1] + S.ScissorRect[3], T.H);
		R.rect = {{X0, Y0}, {(uint32_t)std::max(X1 - X0, 0), (uint32_t)std::max(Y1 - Y0, 0)}};
	}
}

GLF(void) glClear(GLbitfield Mask)
{
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid ) return;
	EnsurePass(T);
	Framebuffer* FB = S.DrawFB ? Framebuffers.Get(S.DrawFB) : nullptr;
	VkClearAttachment A[5]; int N = 0;
	if( Mask & GL_COLOR_BUFFER_BIT )
		for( int i = 0; i < T.NumColor; i++ )
		{
			if( S.DrawFB && !(FB && FB->DrawBuf[i] == GL_COLOR_ATTACHMENT0 + i) ) continue;
			A[N] = {};
			A[N].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; A[N].colorAttachment = i;
			memcpy(A[N].clearValue.color.float32, S.ClearColor, 16);
			N++;
		}
	if( (Mask & GL_DEPTH_BUFFER_BIT) && T.Depth )
	{
		A[N] = {};
		A[N].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		A[N].clearValue.depthStencil = {S.ClearDepth, 0};
		N++;
	}
	if( !N ) return;
	VkClearRect R;
	ClearRect(R, T);
	if( R.rect.extent.width && R.rect.extent.height ) vkCmdClearAttachments(D.Cb(), N, A, 1, &R);
}

GLF(void) glClearBufferfv(GLenum Buffer_, GLint DrawBuffer, const GLfloat* V)
{
	if( Buffer_ != GL_COLOR ) return;
	Targets T = CurrentTargets(S.DrawFB);
	if( !T.Valid || DrawBuffer >= T.NumColor ) return;
	EnsurePass(T);
	VkClearAttachment A{};
	A.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; A.colorAttachment = DrawBuffer;
	memcpy(A.clearValue.color.float32, V, 16);
	VkClearRect R;
	ClearRect(R, T);
	if( R.rect.extent.width && R.rect.extent.height ) vkCmdClearAttachments(D.Cb(), 1, &A, 1, &R);
}

// ---- buffers ----------------------------------------------------------------------------------------------

GLF(void) glGenBuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Buffers.Gen(); }
GLF(void) glDeleteBuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		Buffer* B = Buffers.Get(Ids[i]);
		if( !B ) continue;
		Alloc A = B->A;
		if( A.Valid() ) Retire([A]() { D.BufHeap.Release(A); });
		if( S.ArrayBuf == Ids[i] ) S.ArrayBuf = 0;
		if( S.UniformBuf == Ids[i] ) S.UniformBuf = 0;
		if( DefaultVAO.Elem == Ids[i] ) DefaultVAO.Elem = 0;
		for( GLuint v = 1; v < VAOs.V.size(); v++ ) if( VAOs.V[v] && VAOs.V[v]->Elem == Ids[i] ) VAOs.V[v]->Elem = 0;
		Buffers.Del(Ids[i]);
	}
}
GLF(void) glBindBuffer(GLenum Target, GLuint Id)
{
	if( Id && !Buffers.Get(Id) ) return;
	if( Target == GL_ARRAY_BUFFER ) S.ArrayBuf = Id;
	else if( Target == GL_ELEMENT_ARRAY_BUFFER ) CurVAO().Elem = Id;
	else if( Target == GL_UNIFORM_BUFFER ) S.UniformBuf = Id;
}
GLF(void) glBindBufferBase(GLenum Target, GLuint Index, GLuint Id)
{
	if( Target == GL_UNIFORM_BUFFER && Index < 16 ) { S.Ubo[Index] = {Id, 0, 0}; S.UniformBuf = Id; }
}
GLF(void) glBufferData(GLenum Target, GLsizeiptr Size, const void* Data, GLenum Usage)
{
	ProfScope Prof(ProfBuf);
	(void)Usage;
	Buffer* B = BoundBuffer(Target);
	if( !B ) return;
	if( !B->A.Valid() || B->Size != (VkDeviceSize)Size || InFlight(*B) )
		NewBufferStore(*B, Size, false);
	if( Data && Size ) memcpy(D.BufHeap.Ptr(B->A), Data, Size);
}
GLF(void) glBufferSubData(GLenum Target, GLintptr Offset, GLsizeiptr Size, const void* Data)
{
	ProfScope Prof(ProfBuf);
	Buffer* B = BoundBuffer(Target);
	if( !B || !B->A.Valid() ) return;
	// Draws already recorded read the old bytes when they run: write into a copy.
	if( InFlight(*B) ) NewBufferStore(*B, B->Size, true);
	memcpy(D.BufHeap.Ptr(B->A) + Offset, Data, Size);
}
GLF(void*) glMapBufferRange(GLenum Target, GLintptr Offset, GLsizeiptr Length, GLbitfield Access)
{
	(void)Length;
	Buffer* B = BoundBuffer(Target);
	if( !B || !B->A.Valid() ) return nullptr;
	if( !(Access & GL_MAP_UNSYNCHRONIZED_BIT) && InFlight(*B) )
		NewBufferStore(*B, B->Size, !(Access & GL_MAP_INVALIDATE_BUFFER_BIT));
	return D.BufHeap.Ptr(B->A) + Offset;
}
GLF(GLboolean) glUnmapBuffer(GLenum) { return GL_TRUE; }

// ---- vertex arrays ----------------------------------------------------------------------------------------

GLF(void) glGenVertexArrays(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = VAOs.Gen(); }
GLF(void) glDeleteVertexArrays(GLsizei N, const GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) { if( S.VAO == Ids[i] ) S.VAO = 0; VAOs.Del(Ids[i]); } }
GLF(void) glBindVertexArray(GLuint Id) { S.VAO = VAOs.Get(Id) ? Id : 0; }
GLF(void) glEnableVertexAttribArray(GLuint I) { if( I < 16 ) CurVAO().A[I].Enabled = true; }
GLF(void) glDisableVertexAttribArray(GLuint I) { if( I < 16 ) CurVAO().A[I].Enabled = false; }
GLF(void) glVertexAttribPointer(GLuint I, GLint Size, GLenum Type, GLboolean Norm, GLsizei Stride, const void* Ptr)
{
	if( I >= 16 ) return;
	VAttrib& A = CurVAO().A[I];
	A.Buf = S.ArrayBuf; A.Size = Size; A.Type = Type; A.Norm = Norm != 0; A.Stride = Stride; A.Offset = (uintptr_t)Ptr;
}
GLF(void) glVertexAttribDivisor(GLuint I, GLuint Div) { if( I < 16 ) CurVAO().A[I].Divisor = Div; }

// ---- textures ---------------------------------------------------------------------------------------------

GLF(void) glGenTextures(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Textures.Gen(); }
GLF(void) glDeleteTextures(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		Texture* T = Textures.Get(Ids[i]);
		if( !T ) continue;
		DestroyImage(T->Img);
		for( int u = 0; u < 32; u++ ) { if( S.Tex2D[u] == Ids[i] ) S.Tex2D[u] = 0; if( S.TexCube[u] == Ids[i] ) S.TexCube[u] = 0; }
		for( GLuint F = 1; F < Framebuffers.V.size(); F++ )
			if( Framebuffer* Fb = Framebuffers.Get(F) )
			{
				for( Attachment& A : Fb->Color ) if( A.Kind == 1 && A.Id == Ids[i] ) A = Attachment();
				if( Fb->Depth.Kind == 1 && Fb->Depth.Id == Ids[i] ) Fb->Depth = Attachment();
			}
		Textures.Del(Ids[i]);
	}
}
GLF(void) glActiveTexture(GLenum Unit) { S.Unit = std::min<int>(Unit - GL_TEXTURE0, 31); }
GLF(void) glBindTexture(GLenum Target, GLuint Id)
{
	if( Id )
	{
		Texture* T = Textures.Get(Id);
		if( !T ) return;
		if( !T->Target ) T->Target = Target;
	}
	if( Target == GL_TEXTURE_2D ) S.Tex2D[S.Unit] = Id;
	else if( Target == GL_TEXTURE_CUBE_MAP ) S.TexCube[S.Unit] = Id;
}

static Texture* CurTexture(GLenum Target)
{
	return Textures.Get(Target == GL_TEXTURE_CUBE_MAP ? S.TexCube[S.Unit] : S.Tex2D[S.Unit]);
}

static void ApplyParam(SamplerParams& P, GLenum Name, GLfloat V)
{
	switch( Name )
	{
	case GL_TEXTURE_MIN_FILTER: P.MinF = (GLenum)V; break;
	case GL_TEXTURE_MAG_FILTER: P.MagF = (GLenum)V; break;
	case GL_TEXTURE_WRAP_S: P.WrapS = (GLenum)V; break;
	case GL_TEXTURE_WRAP_T: P.WrapT = (GLenum)V; break;
	case GL_TEXTURE_WRAP_R: P.WrapR = (GLenum)V; break;
	case GL_TEXTURE_MAX_ANISOTROPY_EXT: P.Aniso = V; break;
	}
}
GLF(void) glTexParameteri(GLenum Target, GLenum Name, GLint V) { if( Texture* T = CurTexture(Target) ) ApplyParam(T->P, Name, (float)V); }

GLF(void) glTexStorage2D(GLenum Target, GLsizei Levels, GLenum IFormat, GLsizei W, GLsizei H)
{
	Texture* T = CurTexture(Target);
	if( !T ) return;
	VkFormat F = FormatOf(IFormat);
	if( F == VK_FORMAT_UNDEFINED ) { Logf("glTexStorage2D: unsupported format 0x%x", IFormat); LastError = GL_INVALID_ENUM; return; }
	if( T->Has ) DestroyImage(T->Img), T->Img = Image();
	bool Cube = Target == GL_TEXTURE_CUBE_MAP;
	bool Depth = F == VK_FORMAT_D32_SFLOAT;
	VkImageUsageFlags U = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if( Depth ) U |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	else if( !IsCompressed(F) ) U |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if( !CreateImage(T->Img, F, W, H, Levels, Cube ? 6 : 1, Cube, U) ) { LastError = GL_OUT_OF_MEMORY; return; }
	T->Has = true; T->IFormat = IFormat;
}

static void TexUpload(GLenum Face, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, const void* Data, size_t CompressedSize)
{
	GLenum Target = (Face >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && Face <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
	Texture* T = CurTexture(Target);
	if( !T || !T->Has || !Data ) return;
	int Layer = Target == GL_TEXTURE_CUBE_MAP ? (int)(Face - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
	VkFormat F = T->Img.Format;
	if( CompressedSize )
	{
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Data, CompressedSize);
		return;
	}
	size_t Texel = TexelBytes(Format, Type);
	size_t SrcRow = ((size_t)W * Texel + S.UnpackAlign - 1) / S.UnpackAlign * S.UnpackAlign;
	std::vector<uint8_t> Packed;
	const uint8_t* Src = (const uint8_t*)Data;
	if( SrcRow != (size_t)W * Texel )
	{
		Packed.resize((size_t)W * Texel * H);
		for( int r = 0; r < H; r++ ) memcpy(&Packed[(size_t)r * W * Texel], Src + r * SrcRow, (size_t)W * Texel);
		Src = Packed.data();
	}
	if( F == VK_FORMAT_R16_SFLOAT && Type == GL_FLOAT )
	{
		std::vector<uint16_t> Half((size_t)W * H);
		const float* Fl = (const float*)Src;
		for( size_t i = 0; i < Half.size(); i++ ) Half[i] = FloatToHalf(Fl[i]);
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Half.data(), Half.size() * 2);
		return;
	}
	if( F == VK_FORMAT_R16G16B16A16_SFLOAT && Type == GL_FLOAT )
	{
		std::vector<uint16_t> Half((size_t)W * H * 4);
		const float* Fl = (const float*)Src;
		for( size_t i = 0; i < Half.size(); i++ ) Half[i] = FloatToHalf(Fl[i]);
		UploadImageData(T->Img, Layer, Level, X, Y, W, H, Half.data(), Half.size() * 2);
		return;
	}
	UploadImageData(T->Img, Layer, Level, X, Y, W, H, Src, (size_t)W * Texel * H);
}

GLF(void) glTexSubImage2D(GLenum Target, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, const void* Data)
{
	ProfScope Prof(ProfTex);
	TexUpload(Target, Level, X, Y, W, H, Format, Type, Data, 0);
}
GLF(void) glCompressedTexSubImage2D(GLenum Target, GLint Level, GLint X, GLint Y, GLsizei W, GLsizei H, GLenum, GLsizei Size, const void* Data)
{
	ProfScope Prof(ProfTex);
	TexUpload(Target, Level, X, Y, W, H, 0, 0, Data, (size_t)Size);
}

// ---- samplers ---------------------------------------------------------------------------------------------

GLF(void) glGenSamplers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Samplers.Gen(); }
GLF(void) glDeleteSamplers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ ) { for( int u = 0; u < 32; u++ ) if( S.Samp[u] == Ids[i] ) S.Samp[u] = 0; Samplers.Del(Ids[i]); }
}
GLF(void) glBindSampler(GLuint Unit, GLuint Id) { if( Unit < 32 ) S.Samp[Unit] = Id; }
GLF(void) glSamplerParameteri(GLuint Id, GLenum Name, GLint V) { if( SamplerObj* O = Samplers.Get(Id) ) ApplyParam(O->P, Name, (float)V); }
GLF(void) glSamplerParameterf(GLuint Id, GLenum Name, GLfloat V) { if( SamplerObj* O = Samplers.Get(Id) ) ApplyParam(O->P, Name, V); }

// ---- renderbuffers and framebuffers -----------------------------------------------------------------------

GLF(void) glGenRenderbuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Renderbuffers.Gen(); }
GLF(void) glDeleteRenderbuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
		if( Renderbuffer* R = Renderbuffers.Get(Ids[i]) ) { DestroyImage(R->Img); Renderbuffers.Del(Ids[i]); }
}
GLF(void) glBindRenderbuffer(GLenum, GLuint Id) { S.RB = Id; }
GLF(void) glRenderbufferStorage(GLenum, GLenum IFormat, GLsizei W, GLsizei H)
{
	Renderbuffer* R = Renderbuffers.Get(S.RB);
	if( !R ) return;
	VkFormat F = FormatOf(IFormat);
	if( F == VK_FORMAT_UNDEFINED ) { LastError = GL_INVALID_ENUM; return; }
	if( R->Has ) DestroyImage(R->Img), R->Img = Image();
	VkImageUsageFlags U = F == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	if( !CreateImage(R->Img, F, W, H, 1, 1, false, U | VK_IMAGE_USAGE_SAMPLED_BIT) ) { LastError = GL_OUT_OF_MEMORY; return; }
	R->Has = true;
}
GLF(void) glRenderbufferStorageMultisample(GLenum Target, GLsizei, GLenum IFormat, GLsizei W, GLsizei H) { glRenderbufferStorage(Target, IFormat, W, H); }

GLF(void) glGenFramebuffers(GLsizei N, GLuint* Ids) { for( GLsizei i = 0; i < N; i++ ) Ids[i] = Framebuffers.Gen(); }
GLF(void) glDeleteFramebuffers(GLsizei N, const GLuint* Ids)
{
	for( GLsizei i = 0; i < N; i++ )
	{
		if( S.DrawFB == Ids[i] ) S.DrawFB = 0;
		if( S.ReadFB == Ids[i] ) S.ReadFB = 0;
		Framebuffers.Del(Ids[i]);
	}
}
GLF(void) glBindFramebuffer(GLenum Target, GLuint Id)
{
	if( Id && !Framebuffers.Get(Id) ) return;
	if( Target == GL_FRAMEBUFFER || Target == GL_DRAW_FRAMEBUFFER ) S.DrawFB = Id;
	if( Target == GL_FRAMEBUFFER || Target == GL_READ_FRAMEBUFFER ) S.ReadFB = Id;
}
static Framebuffer* TargetFB(GLenum Target) { return Framebuffers.Get(Target == GL_READ_FRAMEBUFFER ? S.ReadFB : S.DrawFB); }
static Attachment* SlotOf(Framebuffer* F, GLenum A)
{
	if( A >= GL_COLOR_ATTACHMENT0 && A < GL_COLOR_ATTACHMENT0 + 4 ) return &F->Color[A - GL_COLOR_ATTACHMENT0];
	if( A == GL_DEPTH_STENCIL_ATTACHMENT || A == GL_DEPTH_ATTACHMENT ) return &F->Depth;
	return nullptr;
}
GLF(void) glFramebufferTexture2D(GLenum Target, GLenum Att, GLenum, GLuint Tex, GLint)
{
	Framebuffer* F = TargetFB(Target);
	Attachment* A = F ? SlotOf(F, Att) : nullptr;
	if( A ) { A->Kind = Tex ? 1 : 0; A->Id = Tex; }
}
GLF(void) glFramebufferRenderbuffer(GLenum Target, GLenum Att, GLenum, GLuint RB)
{
	Framebuffer* F = TargetFB(Target);
	Attachment* A = F ? SlotOf(F, Att) : nullptr;
	if( A ) { A->Kind = RB ? 2 : 0; A->Id = RB; }
}
GLF(GLenum) glCheckFramebufferStatus(GLenum Target)
{
	GLuint Id = Target == GL_READ_FRAMEBUFFER ? S.ReadFB : S.DrawFB;
	if( !Id ) return GL_FRAMEBUFFER_COMPLETE;
	Targets T = CurrentTargets(Id);
	return T.Valid ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}
GLF(void) glDrawBuffers(GLsizei N, const GLenum* Bufs)
{
	Framebuffer* F = Framebuffers.Get(S.DrawFB);
	if( !F ) return;
	for( int i = 0; i < 4; i++ ) F->DrawBuf[i] = i < N ? Bufs[i] : GL_NONE;
}
GLF(void) glReadBuffer(GLenum B) { if( Framebuffer* F = Framebuffers.Get(S.ReadFB) ) F->ReadBuf = B; }
GLF(void) glInvalidateFramebuffer(GLenum, GLsizei, const GLenum*) {}

GLF(void) glBlitFramebuffer(GLint SX0, GLint SY0, GLint SX1, GLint SY1, GLint DX0, GLint DY0, GLint DX1, GLint DY1, GLbitfield Mask, GLenum Filter)
{
	Targets Src = CurrentTargets(S.ReadFB), Dst = CurrentTargets(S.DrawFB);
	if( !Src.Valid || !Dst.Valid ) return;
	EndPass();
	Framebuffer* RF = S.ReadFB ? Framebuffers.Get(S.ReadFB) : nullptr;
	int SrcIdx = RF ? (int)(RF->ReadBuf - GL_COLOR_ATTACHMENT0) : 0;
	if( (Mask & GL_COLOR_BUFFER_BIT) && SrcIdx >= 0 && SrcIdx < Src.NumColor && Dst.NumColor )
	{
		Image* SI = Src.Color[SrcIdx]; Image* DI = Dst.Color[0];
		Transition(*SI, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Transition(*DI, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkImageBlit B{};
		B.srcSubresource = B.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		B.srcOffsets[0] = {SX0, SY0, 0}; B.srcOffsets[1] = {SX1, SY1, 1};
		B.dstOffsets[0] = {DX0, DY0, 0}; B.dstOffsets[1] = {DX1, DY1, 1};
		vkCmdBlitImage(D.Cb(), SI->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, DI->Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &B, Filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
	}
	if( (Mask & GL_DEPTH_BUFFER_BIT) && Src.Depth && Dst.Depth )
	{
		Transition(*Src.Depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		Transition(*Dst.Depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkImageCopy C{};
		C.srcSubresource = C.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
		C.extent = {(uint32_t)std::min(Src.W, Dst.W), (uint32_t)std::min(Src.H, Dst.H), 1};
		vkCmdCopyImage(D.Cb(), Src.Depth->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Dst.Depth->Img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &C);
	}
}

GLF(void) glReadPixels(GLint X, GLint Y, GLsizei W, GLsizei H, GLenum Format, GLenum Type, void* Out)
{
	if( Format != GL_RGBA || Type != GL_UNSIGNED_BYTE ) { LastError = GL_INVALID_ENUM; return; }
	Targets T = CurrentTargets(S.ReadFB);
	Framebuffer* RF = S.ReadFB ? Framebuffers.Get(S.ReadFB) : nullptr;
	int Idx = RF ? (int)(RF->ReadBuf - GL_COLOR_ATTACHMENT0) : 0;
	if( !T.Valid || Idx < 0 || Idx >= T.NumColor ) return;
	Image* I = T.Color[Idx];
	if( I->Format != VK_FORMAT_R8G8B8A8_UNORM ) { LastError = GL_INVALID_OPERATION; return; }
	EndPass();
	VkImageLayout Old = I->Layout;
	VkBuffer B; VkDeviceSize O;
	uint8_t* Mem = RingAlloc((size_t)W * H * 4, 16, B, O);
	Transition(*I, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	VkBufferImageCopy R{};
	R.bufferOffset = O;
	R.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	R.imageOffset = {X, Y, 0};
	R.imageExtent = {(uint32_t)W, (uint32_t)H, 1};
	vkCmdCopyImageToBuffer(D.Cb(), I->Img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, B, 1, &R);
	Transition(*I, Old == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : Old);
	Flush(true);
	memcpy(Out, Mem, (size_t)W * H * 4);
}

// ---- shaders and programs ---------------------------------------------------------------------------------

GLF(GLuint) glCreateShader(GLenum Type) { GLuint Id = Shaders.Gen(); Shaders.Get(Id)->Type = Type; return Id; }
GLF(void) glDeleteShader(GLuint Id) { Shaders.Del(Id); }
GLF(void) glShaderSource(GLuint Id, GLsizei Count, const GLchar* const* Str, const GLint* Len)
{
	ShaderObj* S_ = Shaders.Get(Id);
	if( !S_ ) return;
	S_->Source.clear();
	for( GLsizei i = 0; i < Count; i++ )
	{
		if( Len && Len[i] >= 0 ) S_->Source.append(Str[i], Len[i]);
		else S_->Source.append(Str[i]);
	}
}
GLF(void) glCompileShader(GLuint) {}
GLF(void) glGetShaderiv(GLuint Id, GLenum Name, GLint* V)
{
	ShaderObj* S_ = Shaders.Get(Id);
	switch( Name )
	{
	case GL_COMPILE_STATUS: *V = S_ != nullptr; break;
	case GL_SHADER_SOURCE_LENGTH: *V = S_ ? (GLint)S_->Source.size() + 1 : 0; break;
	default: *V = 0;
	}
}
GLF(void) glGetShaderInfoLog(GLuint, GLsizei Max, GLsizei* Len, GLchar* Log) { if( Len ) *Len = 0; if( Max > 0 ) Log[0] = 0; }
GLF(void) glGetShaderSource(GLuint Id, GLsizei Max, GLsizei* Len, GLchar* Out)
{
	ShaderObj* S_ = Shaders.Get(Id);
	size_t N = S_ ? std::min<size_t>(S_->Source.size(), Max > 0 ? Max - 1 : 0) : 0;
	if( N ) memcpy(Out, S_->Source.data(), N);
	if( Max > 0 ) Out[N] = 0;
	if( Len ) *Len = (GLsizei)N;
}

GLF(GLuint) glCreateProgram(void) { GLuint Id = Programs.Gen(); Programs.Get(Id)->Id = (int)Id; return Id; }
GLF(void) glDeleteProgram(GLuint Id)
{
	if( S.Program == Id ) S.Program = 0;
	// Pipelines of the program stay in the cache, their key holds the id, which can come back: drop them.
	if( ProgramObj* P = Programs.Get(Id) )
		for( auto It = Pipelines.begin(); It != Pipelines.end(); )
		{
			PipelineKey K; memcpy(&K, It->first.data(), sizeof(K));
			if( K.Program == (uint64_t)P->Id ) { VkPipeline Pl = It->second; Retire([Pl]() { vkDestroyPipeline(D.Dev, Pl, nullptr); }); It = Pipelines.erase(It); }
			else ++It;
		}
	Programs.Del(Id);
}
GLF(void) glAttachShader(GLuint Prog, GLuint Sh)
{
	ProgramObj* P = Programs.Get(Prog); ShaderObj* X = Shaders.Get(Sh);
	if( !P || !X ) return;
	(X->Type == GL_VERTEX_SHADER ? P->VS : P->FS) = Sh;
}
GLF(void) glBindAttribLocation(GLuint Prog, GLuint I, const GLchar* Name) { if( ProgramObj* P = Programs.Get(Prog) ) P->Attribs[Name] = (int)I; }

GLF(void) glLinkProgram(GLuint Id)
{
	ProfScope Prof(ProfLink);
	ProgramObj* P = Programs.Get(Id);
	if( !P ) return;
	ShaderObj* V = Shaders.Get(P->VS); ShaderObj* F = Shaders.Get(P->FS);
	P->Linked = false;
	if( !V || !F ) { P->Log = "missing shader"; return; }
	Translation T;
	if( !TranslateProgram(V->Source, F->Source, P->Attribs, T) )
	{
		P->Log = T.Log;
		fprintf(stderr, "glesvk: link failed: %s\n", T.Log.substr(0, 3000).c_str());
		return;
	}
	P->T = T;
	VkShaderModuleCreateInfo MI{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	MI.codeSize = T.Vertex.size() * 4; MI.pCode = T.Vertex.data();
	VKC(vkCreateShaderModule(D.Dev, &MI, nullptr, &P->VSM));
	MI.codeSize = T.Fragment.size() * 4; MI.pCode = T.Fragment.data();
	VKC(vkCreateShaderModule(D.Dev, &MI, nullptr, &P->FSM));
	std::vector<VkDescriptorSetLayoutBinding> B;
	if( T.Layout.LooseSize ) B.push_back({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	for( auto& Bk : T.Layout.Blocks ) B.push_back({(uint32_t)Bk.Binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	for( auto& U : T.Layout.Uniforms ) if( U.IsSampler() ) B.push_back({(uint32_t)U.Binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr});
	VkDescriptorSetLayoutCreateInfo LI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	LI.bindingCount = (uint32_t)B.size(); LI.pBindings = B.data();
	VKC(vkCreateDescriptorSetLayout(D.Dev, &LI, nullptr, &P->DSL));
	VkPipelineLayoutCreateInfo PI{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	PI.setLayoutCount = 1; PI.pSetLayouts = &P->DSL;
	VKC(vkCreatePipelineLayout(D.Dev, &PI, nullptr, &P->PL));
	P->Loose.assign(std::max<uint32_t>(T.Layout.LooseSize, 16), 0);
	P->Unit.assign(T.Layout.Uniforms.size(), 0);
	P->LocUniform.assign(T.Layout.TotalLocations, -1);
	for( size_t i = 0; i < T.Layout.Uniforms.size(); i++ )
		for( int k = 0; k < T.Layout.Uniforms[i].Slots(); k++ ) P->LocUniform[T.Layout.Uniforms[i].FirstLocation + k] = (int)i;
	P->BlockPoint.assign(T.Layout.Blocks.size(), 0);
	P->LooseDirty = true;
	P->Linked = true;
	P->Log.clear();
}

GLF(void) glGetProgramiv(GLuint Id, GLenum Name, GLint* V)
{
	ProgramObj* P = Programs.Get(Id);
	switch( Name )
	{
	case GL_LINK_STATUS: *V = P && P->Linked; break;
	case GL_COMPLETION_STATUS_KHR: *V = 1; break;
	case GL_PROGRAM_BINARY_LENGTH: *V = 0; break;
	default: *V = 0;
	}
}
GLF(void) glGetProgramInfoLog(GLuint Id, GLsizei Max, GLsizei* Len, GLchar* Log)
{
	ProgramObj* P = Programs.Get(Id);
	size_t N = P ? std::min<size_t>(P->Log.size(), Max > 0 ? Max - 1 : 0) : 0;
	if( N ) memcpy(Log, P->Log.data(), N);
	if( Max > 0 ) Log[N] = 0;
	if( Len ) *Len = (GLsizei)N;
}
GLF(void) glProgramBinary(GLuint, GLenum, const void*, GLsizei) {}
GLF(void) glGetProgramBinary(GLuint, GLsizei, GLsizei* Len, GLenum* Format, void*) { if( Len ) *Len = 0; if( Format ) *Format = 0; }
GLF(void) glMaxShaderCompilerThreadsKHR(GLuint) {}
GLF(void) glUseProgram(GLuint Id) { S.Program = Id; }

GLF(GLint) glGetUniformLocation(GLuint Id, const GLchar* Name)
{
	ProgramObj* P = Programs.Get(Id);
	if( !P || !P->Linked ) return -1;
	std::string N = Name;
	int Elem = 0;
	size_t B = N.find('[');
	if( B != std::string::npos ) { Elem = atoi(N.c_str() + B + 1); N = N.substr(0, B); }
	for( const UniformInfo& U : P->T.Layout.Uniforms )
		if( U.Name == N && Elem < U.Slots() ) return U.FirstLocation + Elem;
	return -1;
}
GLF(GLuint) glGetUniformBlockIndex(GLuint Id, const GLchar* Name)
{
	ProgramObj* P = Programs.Get(Id);
	if( P && P->Linked )
		for( size_t i = 0; i < P->T.Layout.Blocks.size(); i++ ) if( P->T.Layout.Blocks[i].Name == Name ) return (GLuint)i;
	return GL_INVALID_INDEX;
}
GLF(void) glUniformBlockBinding(GLuint Id, GLuint Block, GLuint Point)
{
	ProgramObj* P = Programs.Get(Id);
	if( P && Block < P->BlockPoint.size() && Point < 16 ) P->BlockPoint[Block] = Point;
}

// Writes `Count` elements of `Comps` 32-bit components (or `Cols` columns of them) to the uniform at a location.
static void WriteUniform(GLint Loc, GLsizei Count, const void* Data, int Comps, int Cols)
{
	ProgramObj* P = Programs.Get(S.Program);
	if( !P || !P->Linked || Loc < 0 || Loc >= (GLint)P->LocUniform.size() ) return;
	int Ui = P->LocUniform[Loc];
	if( Ui < 0 ) return;
	const UniformInfo& U = P->T.Layout.Uniforms[Ui];
	int Elem = Loc - U.FirstLocation;
	if( U.IsSampler() ) { P->Unit[Ui] = *(const GLint*)Data; return; }
	const uint8_t* Src = (const uint8_t*)Data;
	uint32_t Stride = U.ArraySize ? U.ElementStride : (Cols > 1 ? 16u * Cols : 16u);
	for( int e = 0; e < Count && Elem + e < U.Slots(); e++ )
	{
		uint8_t* Dst = P->Loose.data() + U.Offset + (uint32_t)(Elem + e) * (U.ArraySize ? Stride : 0);
		if( Cols > 1 )
			for( int c = 0; c < Cols; c++ ) memcpy(Dst + c * 16, Src + (size_t)(e * Cols + c) * Comps * 4, (size_t)Comps * 4);
		else
			memcpy(Dst, Src + (size_t)e * Comps * 4, (size_t)Comps * 4);
	}
	P->LooseDirty = true;
}
GLF(void) glUniform1i(GLint L, GLint V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform1ui(GLint L, GLuint V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform1f(GLint L, GLfloat V) { WriteUniform(L, 1, &V, 1, 1); }
GLF(void) glUniform2f(GLint L, GLfloat X, GLfloat Y) { GLfloat V[2] = {X, Y}; WriteUniform(L, 1, V, 2, 1); }
GLF(void) glUniform4f(GLint L, GLfloat X, GLfloat Y, GLfloat Z, GLfloat W) { GLfloat V[4] = {X, Y, Z, W}; WriteUniform(L, 1, V, 4, 1); }
GLF(void) glUniform3fv(GLint L, GLsizei N, const GLfloat* V) { WriteUniform(L, N, V, 3, 1); }
GLF(void) glUniform4fv(GLint L, GLsizei N, const GLfloat* V) { WriteUniform(L, N, V, 4, 1); }
GLF(void) glUniformMatrix3fv(GLint L, GLsizei N, GLboolean, const GLfloat* V) { WriteUniform(L, N, V, 3, 3); }
GLF(void) glUniformMatrix4fv(GLint L, GLsizei N, GLboolean, const GLfloat* V) { WriteUniform(L, N, V, 4, 4); }

// ---- draws ------------------------------------------------------------------------------------------------

GLF(void) glDrawArrays(GLenum Mode, GLint First, GLsizei Count) { DoDraw(Mode, Count, false, 0, 0, 1, 0, First); }
GLF(void) glDrawElements(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, 0, 0); }
GLF(void) glDrawRangeElements(GLenum Mode, GLuint, GLuint, GLsizei Count, GLenum Type, const void* Idx) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, 0, 0); }
GLF(void) glDrawElementsInstanced(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx, GLsizei N) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, N, 0, 0); }
GLF(void) glDrawElementsBaseVertexOES(GLenum Mode, GLsizei Count, GLenum Type, const void* Idx, GLint Base) { DoDraw(Mode, Count, true, Type, (uintptr_t)Idx, 1, Base, 0); }

// ---- sync -------------------------------------------------------------------------------------------------

GLF(GLsync) glFenceSync(GLenum, GLbitfield) { return (GLsync)1; }
GLF(GLenum) glClientWaitSync(GLsync, GLbitfield, GLuint64) { return GL_ALREADY_SIGNALED; }
GLF(void) glDeleteSync(GLsync) {}

static void* GWindow;
extern "C" void glesvk_SetWindow(void* Window) { GWindow = Window; }
extern "C" void* glesvk_GetWindow(void) { return GWindow; }
