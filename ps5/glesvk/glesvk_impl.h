// Internal: Vulkan infrastructure shared by the GL entry points (glesvk_gl.cpp) and the device layer (glesvk_core.cpp).
#pragma once
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "glesvk.h"

namespace glesvk
{

[[noreturn]] void Fatal(const char* What, int Code);
void Logf(const char* Fmt, ...);
#define VKC(X) do { VkResult R_ = (X); if( R_ != VK_SUCCESS ) ::glesvk::Fatal(#X, (int)R_); } while(0)

// ---- memory ----------------------------------------------------------------------------------------------

struct Alloc
{
	int			Block = -1;
	VkDeviceSize Offset = 0, Size = 0;
	bool Valid() const { return Block >= 0; }
};

struct HeapBlock
{
	VkDeviceMemory	Mem = VK_NULL_HANDLE;
	VkBuffer		Buf = VK_NULL_HANDLE;	// buffer heaps: one buffer over the whole block
	uint8_t*		Map = nullptr;
	VkDeviceSize	Size = 0;
	std::map<VkDeviceSize, VkDeviceSize> Free;	// offset -> size
};

// First-fit sub-allocator over big device memory blocks. A buffer heap's blocks are persistently mapped.
struct Heap
{
	uint32_t	TypeIndex = 0;
	bool		IsBuffer = false;
	VkDeviceSize BlockSize = 0;
	std::vector<HeapBlock> Blocks;
	bool Allocate(VkDeviceSize Size, VkDeviceSize Align, Alloc& Out);
	void Release(const Alloc& A);
	uint8_t* Ptr(const Alloc& A) const { return Blocks[A.Block].Map + A.Offset; }
	VkBuffer Buffer(const Alloc& A) const { return Blocks[A.Block].Buf; }
};

// ---- images ----------------------------------------------------------------------------------------------

struct Image
{
	VkImage			Img = VK_NULL_HANDLE;
	Alloc			Mem;
	VkFormat		Format = VK_FORMAT_UNDEFINED;
	int				Width = 0, Height = 0, Levels = 1, Layers = 1;
	bool			Cube = false, Depth = false, Color = true;
	VkImageLayout	Layout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkImageView		Sampled = VK_NULL_HANDLE;	// all levels and layers
	VkImageView		Attach = VK_NULL_HANDLE;	// level 0, layer 0
	uint64_t		LastUse = 0;
	bool			RenderTarget = false;
};

// ---- the device ------------------------------------------------------------------------------------------

struct Ring
{
	Alloc			A;
	VkDeviceSize	Cap = 0, Off = 0;
};

struct Slot
{
	VkCommandBuffer	Cb = VK_NULL_HANDLE;
	VkFence			Fence = VK_NULL_HANDLE;
	uint64_t		Serial = 0;
	bool			InFlight = false;
	std::vector<VkDescriptorPool> Pools;
	size_t			PoolIndex = 0;
	std::unordered_map<std::string, VkDescriptorSet> SetCache;
	Ring			Main;
	std::vector<Alloc> Overflow;	// extra ring blocks of this slot's frame
};

struct Device
{
	VkInstance			Inst = VK_NULL_HANDLE;
	VkPhysicalDevice	Phys = VK_NULL_HANDLE;
	VkDevice			Dev = VK_NULL_HANDLE;
	VkQueue				Queue = VK_NULL_HANDLE;
	uint32_t			QueueFamily = 0;
	VkPhysicalDeviceProperties Props{};
	VkPhysicalDeviceMemoryProperties MemProps{};
	VkPhysicalDeviceFeatures Features{};
	Heap				BufHeap, ImgHeap;
	VkCommandPool		Pool = VK_NULL_HANDLE;
	static constexpr int NumSlots = 3;
	Slot				Slots[NumSlots];
	int					SlotIndex = 0;
	uint64_t			CurSerial = 0;		// serial of the command buffer being recorded
	uint64_t			NextSerial = 0;
	uint64_t			Completed = 0;		// everything up to this has finished on the GPU
	struct Retired { uint64_t Serial; std::function<void()> Fn; };
	std::deque<Retired>	RetireQueue;
	bool				SupportsBC = false, SupportsAniso = false, SupportsFloatTargets = false;
	std::string			DeviceName;
	bool				Ready = false;
	VkCommandBuffer Cb() { return Slots[SlotIndex].Cb; }
};

extern Device D;
extern std::function<void(Image&)> OnDestroyImage;	// the GL layer drops framebuffers that use the image
extern std::function<void()> OnNewCb;				// a new command buffer started: cached binding state is gone

bool InitDevice();
void BeginSlot();						// waits for the slot's last use, starts its command buffer
void Submit(bool Wait);					// ends the command buffer, submits it, moves to the next slot
void Retire(std::function<void()> Fn);	// runs once the command buffer being recorded has finished
void CollectRetired();

uint8_t* RingAlloc(VkDeviceSize Size, VkDeviceSize Align, VkBuffer& Buf, VkDeviceSize& Offset);

bool CreateImage(Image& I, VkFormat Format, int Width, int Height, int Levels, int Layers, bool Cube, VkImageUsageFlags Usage);
void DestroyImage(Image& I);
void Transition(Image& I, VkImageLayout New);	// outside a render pass

}
