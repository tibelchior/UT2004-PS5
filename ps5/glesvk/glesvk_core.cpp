#include "glesvk_impl.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>

#ifdef UT_PS5
extern "C" PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char*);
#include "perf_panel.h"
static pp_vk_timer PanelTimer;	// GPU time of each command buffer, for the performance panel
// Milliseconds the CPU waited: [0] for a frame slot's fence (the GPU is behind), [1] for the presenter's blit fence, [2] for the display (vsync).
extern "C" double glesvk_WaitMs[3] = {0, 0, 0};
static double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
#endif
namespace glesvk
{

Device D;
std::function<void(Image&)> OnDestroyImage;
std::function<void()> OnNewCb;

static bool VerboseLog()
{
	static int V = -1;
	if( V < 0 ) { const char* E = getenv("GLESVK_LOG"); V = E && *E ? 1 : 0; }
	return V != 0;
}

void Logf(const char* Fmt, ...)
{
	if( !VerboseLog() ) return;
	va_list A; va_start(A, Fmt);
	fputs("glesvk: ", stderr);
	vfprintf(stderr, Fmt, A);
	fputc('\n', stderr);
	va_end(A);
}

void Fatal(const char* What, int Code)
{
	fprintf(stderr, "glesvk: fatal: %s failed (%d)\n", What, Code);
	fflush(stderr);
	abort();
}

// ---- heap ------------------------------------------------------------------------------------------------

bool Heap::Allocate(VkDeviceSize Size, VkDeviceSize Align, Alloc& Out)
{
	if( Size == 0 ) Size = 1;
	if( Align == 0 ) Align = 1;
	for( int Pass = 0; Pass < 2; Pass++ )
	{
		for( size_t b = 0; b < Blocks.size(); b++ )
		{
			HeapBlock& B = Blocks[b];
			for( auto It = B.Free.begin(); It != B.Free.end(); ++It )
			{
				VkDeviceSize Start = (It->first + Align - 1) / Align * Align;
				VkDeviceSize End = It->first + It->second;
				if( Start + Size > End ) continue;
				VkDeviceSize FreeOff = It->first, FreeEnd = End;
				B.Free.erase(It);
				if( Start > FreeOff ) B.Free[FreeOff] = Start - FreeOff;
				if( Start + Size < FreeEnd ) B.Free[Start + Size] = FreeEnd - (Start + Size);
				Out.Block = (int)b;
				Out.Offset = Start;
				Out.Size = Size;
				return true;
			}
		}
		if( Pass == 1 ) break;
		// A new block.
		HeapBlock B;
		B.Size = std::max(BlockSize, (Size + Align + 4095) & ~VkDeviceSize(4095));
		VkMemoryAllocateInfo MI{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		MI.allocationSize = B.Size;
		MI.memoryTypeIndex = TypeIndex;
		VkResult R = vkAllocateMemory(D.Dev, &MI, nullptr, &B.Mem);
		if( R != VK_SUCCESS )
		{
			Logf("heap: vkAllocateMemory(%llu) failed (%d)", (unsigned long long)B.Size, (int)R);
			return false;
		}
		if( IsBuffer )
		{
			VkBufferCreateInfo BI{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
			BI.size = B.Size;
			BI.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
				| VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			BI.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			VKC(vkCreateBuffer(D.Dev, &BI, nullptr, &B.Buf));
			VKC(vkBindBufferMemory(D.Dev, B.Buf, B.Mem, 0));
			VKC(vkMapMemory(D.Dev, B.Mem, 0, VK_WHOLE_SIZE, 0, (void**)&B.Map));
		}
		B.Free[0] = B.Size;
		Blocks.push_back(std::move(B));
	}
	return false;
}

void Heap::Release(const Alloc& A)
{
	if( !A.Valid() ) return;
	HeapBlock& B = Blocks[A.Block];
	VkDeviceSize Off = A.Offset, Size = A.Size;
	auto Next = B.Free.lower_bound(Off);
	if( Next != B.Free.end() && Off + Size == Next->first )
	{
		Size += Next->second;
		Next = B.Free.erase(Next);
	}
	if( Next != B.Free.begin() )
	{
		auto Prev = std::prev(Next);
		if( Prev->first + Prev->second == Off )
		{
			Off = Prev->first;
			Size += Prev->second;
			B.Free.erase(Prev);
		}
	}
	B.Free[Off] = Size;
}

// ---- device ----------------------------------------------------------------------------------------------

static uint32_t FindMemoryType(VkMemoryPropertyFlags Want, VkMemoryPropertyFlags Avoid, uint32_t Bits)
{
	for( uint32_t i = 0; i < D.MemProps.memoryTypeCount; i++ )
	{
		VkMemoryPropertyFlags F = D.MemProps.memoryTypes[i].propertyFlags;
		if( (Bits & (1u << i)) && (F & Want) == Want && !(F & Avoid) )
			return i;
	}
	return ~0u;
}

bool InitDevice()
{
	if( D.Ready ) return true;
	VkApplicationInfo AI{VK_STRUCTURE_TYPE_APPLICATION_INFO};
	AI.pApplicationName = "UT2004";
	AI.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo II{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	II.pApplicationInfo = &AI;
#ifdef UT_PS5
	// The console's display is reached through this instance and device (ps5_present.cpp adopts them).
	static const char* InstExt[] = { "VK_KHR_surface", "VK_KHR_display" };
	II.enabledExtensionCount = 2;
	II.ppEnabledExtensionNames = InstExt;
#endif
	if( vkCreateInstance(&II, nullptr, &D.Inst) != VK_SUCCESS )
	{
		fprintf(stderr, "glesvk: vkCreateInstance failed\n");
		return false;
	}
	uint32_t N = 0;
	vkEnumeratePhysicalDevices(D.Inst, &N, nullptr);
	if( !N ) { fprintf(stderr, "glesvk: no Vulkan device\n"); return false; }
	std::vector<VkPhysicalDevice> Devs(N);
	vkEnumeratePhysicalDevices(D.Inst, &N, Devs.data());
	// Prefer a discrete or integrated GPU over a software one.
	int Best = -1, BestScore = -1;
	for( uint32_t i = 0; i < N; i++ )
	{
		VkPhysicalDeviceProperties P;
		vkGetPhysicalDeviceProperties(Devs[i], &P);
		int Score = P.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : P.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : P.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
		if( Score > BestScore ) { BestScore = Score; Best = (int)i; }
	}
	D.Phys = Devs[Best];
#ifdef UT_PS5
	{
		// The console's VideoOut is opened by the first display query. The ports that run on the console ask before
		// they create a device, so do the same (the open failed with 0x80290001 when the device came first).
		auto GetDisplays = (PFN_vkGetPhysicalDeviceDisplayPropertiesKHR)vk_icdGetInstanceProcAddr(D.Inst, "vkGetPhysicalDeviceDisplayPropertiesKHR");
		auto GetModes = (PFN_vkGetDisplayModePropertiesKHR)vk_icdGetInstanceProcAddr(D.Inst, "vkGetDisplayModePropertiesKHR");
		VkDisplayPropertiesKHR Disp{};
		uint32_t DN = 1;
		if( GetDisplays && GetDisplays(D.Phys, &DN, &Disp) <= VK_INCOMPLETE && DN && GetModes )
		{
			VkDisplayModePropertiesKHR Modes[16];
			uint32_t MN = 16;
			GetModes(D.Phys, Disp.display, &MN, Modes);
			fprintf(stderr, "glesvk: display warmed up (%u modes)\n", MN);
		}
	}
#endif
	vkGetPhysicalDeviceProperties(D.Phys, &D.Props);
	vkGetPhysicalDeviceMemoryProperties(D.Phys, &D.MemProps);
	vkGetPhysicalDeviceFeatures(D.Phys, &D.Features);
	D.DeviceName = D.Props.deviceName;
	uint32_t QN = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(D.Phys, &QN, nullptr);
	std::vector<VkQueueFamilyProperties> QF(QN);
	vkGetPhysicalDeviceQueueFamilyProperties(D.Phys, &QN, QF.data());
	D.QueueFamily = ~0u;
	for( uint32_t i = 0; i < QN; i++ )
		if( QF[i].queueFlags & VK_QUEUE_GRAPHICS_BIT ) { D.QueueFamily = i; break; }
	if( D.QueueFamily == ~0u ) { fprintf(stderr, "glesvk: no graphics queue\n"); return false; }
	float Prio = 1.f;
	VkDeviceQueueCreateInfo QI{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	QI.queueFamilyIndex = D.QueueFamily;
	QI.queueCount = 1;
	QI.pQueuePriorities = &Prio;
	VkPhysicalDeviceFeatures F{};
	F.samplerAnisotropy = D.Features.samplerAnisotropy;
	F.textureCompressionBC = D.Features.textureCompressionBC;
	F.independentBlend = D.Features.independentBlend;
	F.depthBiasClamp = D.Features.depthBiasClamp;
	D.SupportsBC = D.Features.textureCompressionBC;
	D.SupportsAniso = D.Features.samplerAnisotropy;
	if( !D.Features.independentBlend ) { fprintf(stderr, "glesvk: independentBlend is required\n"); return false; }
	VkDeviceCreateInfo DI{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	DI.queueCreateInfoCount = 1;
	DI.pQueueCreateInfos = &QI;
	DI.pEnabledFeatures = &F;
#ifdef UT_PS5
	static const char* DevExt[] = { "VK_KHR_swapchain" };
	DI.enabledExtensionCount = 1;
	DI.ppEnabledExtensionNames = DevExt;
#endif
	if( vkCreateDevice(D.Phys, &DI, nullptr, &D.Dev) != VK_SUCCESS ) { fprintf(stderr, "glesvk: vkCreateDevice failed\n"); return false; }
	vkGetDeviceQueue(D.Dev, D.QueueFamily, 0, &D.Queue);

	// Float colour targets: the post processing needs R16F, R32F and RGBA32F as attachments.
	auto Renderable = [&](VkFormat Fm)
	{
		VkFormatProperties P; vkGetPhysicalDeviceFormatProperties(D.Phys, Fm, &P);
		return (P.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && (P.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
	};
	D.SupportsFloatTargets = Renderable(VK_FORMAT_R16_SFLOAT) && Renderable(VK_FORMAT_R32_SFLOAT) && Renderable(VK_FORMAT_R32G32B32A32_SFLOAT);

	// Memory: buffers want host visible and coherent (device local too where it exists, as on a console APU); images device local.
	uint32_t BT = FindMemoryType(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, ~0u);
	if( BT == ~0u ) BT = FindMemoryType(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, ~0u);
	uint32_t IT = FindMemoryType(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_PROTECTED_BIT, ~0u);
	if( BT == ~0u || IT == ~0u ) { fprintf(stderr, "glesvk: no suitable memory types\n"); return false; }
	D.BufHeap.TypeIndex = BT; D.BufHeap.IsBuffer = true; D.BufHeap.BlockSize = 128ull << 20;
	D.ImgHeap.TypeIndex = IT; D.ImgHeap.IsBuffer = false; D.ImgHeap.BlockSize = 256ull << 20;

	VkCommandPoolCreateInfo CI{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	CI.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	CI.queueFamilyIndex = D.QueueFamily;
	VKC(vkCreateCommandPool(D.Dev, &CI, nullptr, &D.Pool));
	for( Slot& S : D.Slots )
	{
		VkCommandBufferAllocateInfo AI2{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		AI2.commandPool = D.Pool;
		AI2.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		AI2.commandBufferCount = 1;
		VKC(vkAllocateCommandBuffers(D.Dev, &AI2, &S.Cb));
		VkFenceCreateInfo FI{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		VKC(vkCreateFence(D.Dev, &FI, nullptr, &S.Fence));
		S.Main.Cap = 16ull << 20;
		if( !D.BufHeap.Allocate(S.Main.Cap, 256, S.Main.A) ) { fprintf(stderr, "glesvk: no memory for the uniform ring\n"); return false; }
	}
	D.Ready = true;
	D.SlotIndex = 0;
	BeginSlot();
	Logf("device %s, BC %d, aniso %d, float targets %d", D.DeviceName.c_str(), D.SupportsBC, D.SupportsAniso, D.SupportsFloatTargets);
	return true;
}

void CollectRetired()
{
	while( !D.RetireQueue.empty() && D.RetireQueue.front().Serial <= D.Completed )
	{
		auto Fn = std::move(D.RetireQueue.front().Fn);
		D.RetireQueue.pop_front();
		Fn();
	}
}

void Retire(std::function<void()> Fn)
{
	D.RetireQueue.push_back({D.CurSerial, std::move(Fn)});
}

void BeginSlot()
{
	Slot& S = D.Slots[D.SlotIndex];
	if( S.InFlight )
	{
		double W0 = NowMs();
		VKC(vkWaitForFences(D.Dev, 1, &S.Fence, VK_TRUE, ~0ull));
		glesvk_WaitMs[0] += NowMs() - W0;
		VKC(vkResetFences(D.Dev, 1, &S.Fence));
		S.InFlight = false;
		D.Completed = std::max(D.Completed, S.Serial);
	}
#ifdef UT_PS5
	pp_gpu_add(pp_vk_timer_take(&PanelTimer, (unsigned)D.SlotIndex));
#endif
	for( VkDescriptorPool P : S.Pools ) vkResetDescriptorPool(D.Dev, P, 0);
	S.PoolIndex = 0;
	S.SetCache.clear();
	S.Main.Off = 0;
	for( const Alloc& A : S.Overflow ) D.BufHeap.Release(A);
	S.Overflow.clear();
	CollectRetired();
	VKC(vkResetCommandBuffer(S.Cb, 0));
	VkCommandBufferBeginInfo BI{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	BI.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VKC(vkBeginCommandBuffer(S.Cb, &BI));
#ifdef UT_PS5
	static bool PanelTimerTried = false;
	if( !PanelTimerTried )
	{
		PanelTimerTried = true;
		auto Get = (PFN_vkGetDeviceProcAddr)vk_icdGetInstanceProcAddr(D.Inst, "vkGetDeviceProcAddr");
		if( Get ) pp_vk_timer_init(&PanelTimer, D.Dev, Get, D.Props.limits.timestampPeriod);
	}
	pp_vk_timer_begin(&PanelTimer, S.Cb, (unsigned)D.SlotIndex);
#endif
	D.CurSerial = ++D.NextSerial;
	S.Serial = D.CurSerial;
	if( OnNewCb ) OnNewCb();
}

void Submit(bool Wait)
{
	Slot& S = D.Slots[D.SlotIndex];
#ifdef UT_PS5
	pp_vk_timer_end(&PanelTimer, S.Cb, (unsigned)D.SlotIndex);
#endif
	VKC(vkEndCommandBuffer(S.Cb));
	VkSubmitInfo SI{VK_STRUCTURE_TYPE_SUBMIT_INFO};
	SI.commandBufferCount = 1;
	SI.pCommandBuffers = &S.Cb;
	VKC(vkQueueSubmit(D.Queue, 1, &SI, S.Fence));
	S.InFlight = true;
	int Used = D.SlotIndex;
	D.SlotIndex = (D.SlotIndex + 1) % Device::NumSlots;
	if( Wait )
	{
		Slot& U = D.Slots[Used];
		VKC(vkWaitForFences(D.Dev, 1, &U.Fence, VK_TRUE, ~0ull));
		VKC(vkResetFences(D.Dev, 1, &U.Fence));
		U.InFlight = false;
		D.Completed = std::max(D.Completed, U.Serial);
	}
	BeginSlot();
}

uint8_t* RingAlloc(VkDeviceSize Size, VkDeviceSize Align, VkBuffer& Buf, VkDeviceSize& Offset)
{
	Slot& S = D.Slots[D.SlotIndex];
	VkDeviceSize Start = (S.Main.Off + Align - 1) / Align * Align;
	if( Start + Size <= S.Main.Cap )
	{
		S.Main.Off = Start + Size;
		Buf = D.BufHeap.Buffer(S.Main.A);
		Offset = S.Main.A.Offset + Start;
		return D.BufHeap.Ptr(S.Main.A) + Start;
	}
	Alloc A;
	if( !D.BufHeap.Allocate(Size, std::max<VkDeviceSize>(Align, 256), A) )
		Fatal("ring overflow allocation", 0);
	S.Overflow.push_back(A);
	Buf = D.BufHeap.Buffer(A);
	Offset = A.Offset;
	return D.BufHeap.Ptr(A);
}

// ---- images ----------------------------------------------------------------------------------------------

bool CreateImage(Image& I, VkFormat Format, int Width, int Height, int Levels, int Layers, bool Cube, VkImageUsageFlags Usage)
{
	I.Format = Format; I.Width = Width; I.Height = Height; I.Levels = Levels; I.Layers = Layers; I.Cube = Cube;
	I.Depth = Format == VK_FORMAT_D32_SFLOAT || Format == VK_FORMAT_D32_SFLOAT_S8_UINT || Format == VK_FORMAT_D24_UNORM_S8_UINT;
	I.Color = !I.Depth;
	VkImageCreateInfo CI{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	CI.flags = Cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
	CI.imageType = VK_IMAGE_TYPE_2D;
	CI.format = Format;
	CI.extent = {(uint32_t)Width, (uint32_t)Height, 1};
	CI.mipLevels = Levels;
	CI.arrayLayers = Layers;
	CI.samples = VK_SAMPLE_COUNT_1_BIT;
	CI.tiling = VK_IMAGE_TILING_OPTIMAL;
	CI.usage = Usage;
	CI.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	CI.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if( vkCreateImage(D.Dev, &CI, nullptr, &I.Img) != VK_SUCCESS ) return false;
	VkMemoryRequirements MR;
	vkGetImageMemoryRequirements(D.Dev, I.Img, &MR);
	if( !(MR.memoryTypeBits & (1u << D.ImgHeap.TypeIndex)) )
	{
		Logf("image memory type %u not allowed (bits %x)", D.ImgHeap.TypeIndex, MR.memoryTypeBits);
		vkDestroyImage(D.Dev, I.Img, nullptr);
		I.Img = VK_NULL_HANDLE;
		return false;
	}
	if( !D.ImgHeap.Allocate(MR.size, MR.alignment, I.Mem) )
	{
		vkDestroyImage(D.Dev, I.Img, nullptr);
		I.Img = VK_NULL_HANDLE;
		return false;
	}
	VKC(vkBindImageMemory(D.Dev, I.Img, D.ImgHeap.Blocks[I.Mem.Block].Mem, I.Mem.Offset));
	VkImageViewCreateInfo VI{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	VI.image = I.Img;
	VI.viewType = Cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
	VI.format = Format;
	VI.subresourceRange.aspectMask = I.Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	VI.subresourceRange.levelCount = Levels;
	VI.subresourceRange.layerCount = Layers;
	if( Usage & VK_IMAGE_USAGE_SAMPLED_BIT )
		VKC(vkCreateImageView(D.Dev, &VI, nullptr, &I.Sampled));
	if( Usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) )
	{
		VI.viewType = VK_IMAGE_VIEW_TYPE_2D;
		VI.subresourceRange.levelCount = 1;
		VI.subresourceRange.layerCount = 1;
		VKC(vkCreateImageView(D.Dev, &VI, nullptr, &I.Attach));
		I.RenderTarget = true;
	}
	I.Layout = VK_IMAGE_LAYOUT_UNDEFINED;
	return true;
}

void DestroyImage(Image& I)
{
	if( !I.Img ) return;
	if( OnDestroyImage ) OnDestroyImage(I);
	VkImage Img = I.Img;
	VkImageView V1 = I.Sampled, V2 = I.Attach;
	Alloc A = I.Mem;
	Retire([Img, V1, V2, A]()
	{
		if( V1 ) vkDestroyImageView(D.Dev, V1, nullptr);
		if( V2 ) vkDestroyImageView(D.Dev, V2, nullptr);
		vkDestroyImage(D.Dev, Img, nullptr);
		D.ImgHeap.Release(A);
	});
	I.Img = VK_NULL_HANDLE;
	I.Sampled = I.Attach = VK_NULL_HANDLE;
}

void Transition(Image& I, VkImageLayout New)
{
	if( I.Layout == New ) return;
	VkImageMemoryBarrier B{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	B.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
	B.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
	B.oldLayout = I.Layout;
	B.newLayout = New;
	B.srcQueueFamilyIndex = B.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	B.image = I.Img;
	B.subresourceRange.aspectMask = I.Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	B.subresourceRange.levelCount = I.Levels;
	B.subresourceRange.layerCount = I.Layers;
	vkCmdPipelineBarrier(D.Cb(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &B);
	I.Layout = New;
	I.LastUse = D.CurSerial;
}

}

extern "C" int glesvk_GetVulkan(void** Instance, void** Phys, void** Device, void** Queue, unsigned* Family)
{
	using namespace glesvk;
	if( !InitDevice() ) return 0;
	*Instance = (void*)D.Inst; *Phys = (void*)D.Phys; *Device = (void*)D.Dev; *Queue = (void*)D.Queue; *Family = D.QueueFamily;
	return 1;
}
