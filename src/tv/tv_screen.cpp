// SPDX-License-Identifier: GPL-3.0-or-later
// Follows ViceTV 3.6 by xolde (MIT, see NOTICE.md) in how the render target is
// recognised, in what state the game is assumed to have it, and in the barriers
// around the copy. ViceTV records the copy in ViceHook's command list; here it
// has a list of its own.
#include "tv_screen.hpp"

#include "picture.hpp"

#include "../http.hpp"

#include <initguid.h>

#include <MinHook.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>

namespace top2000::tv {
namespace {

// Enhanced barriers, which older Windows SDK and MinGW headers lack.
constexpr GUID kCommandList7{0xDD171223, 0x8B61, 0x4769, {0x90, 0xE3, 0x16, 0x0C, 0xCD, 0xE4, 0xE2, 0xC1}};
constexpr UINT kUnknown = ~0u; // also D3D12_BARRIER_LAYOUT_UNDEFINED
constexpr UINT kSyncAll = 1u, kSyncCopy = 0x200u;
constexpr UINT kAccessShaderResource = 0x80u, kAccessCopyDest = 0x400u, kNoAccess = 0x80000000u;
constexpr UINT kLayoutGenericRead = 1u, kLayoutCopyDest = 8u;
constexpr UINT kDiscard = 1u;
struct TextureBarrier {
    UINT sync_before, sync_after, access_before, access_after, layout_before, layout_after;
    ID3D12Resource* resource;
    UINT first_mip, mips, first_slice, slices, first_plane, planes;
    UINT flags;
};
struct BarrierGroup {
    UINT type; // 1: texture
    UINT count;
    const TextureBarrier* textures;
};
struct Options12 {
    UINT culled;
    BOOL enhanced_barriers;
    BOOL relaxed_casting;
};
static_assert(sizeof(TextureBarrier) == 64u && sizeof(BarrierGroup) == 16u);

using CreateSrv = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*,
                                           D3D12_CPU_DESCRIPTOR_HANDLE);
using CreateRtv = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*,
                                           D3D12_CPU_DESCRIPTOR_HANDLE);
using OldBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
using NewBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const BarrierGroup*);
using Execute = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

CreateSrv real_srv = nullptr;
CreateRtv real_rtv = nullptr;
OldBarrier real_old_barrier = nullptr;
NewBarrier real_new_barrier = nullptr;
Execute real_execute = nullptr;

enum class SlotState { free, writing, ready, sent };
struct Slot {
    SlotState state = SlotState::free;
    ID3D12Resource* upload = nullptr;
    std::uint8_t* memory = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    UINT64 fence = 0u;
};
struct Queue {
    std::atomic<ID3D12CommandQueue*> it{nullptr};
    std::atomic<unsigned> submits{0u};
};

struct State {
    std::atomic<int> started{0}; // 1 looking, 2 ready, 3 failed
    std::atomic<bool> active{false};

    // The game's render target and what the game does with it.
    std::atomic<ID3D12Resource*> target{nullptr};
    std::atomic<ULONGLONG> found{0u};
    std::atomic<UINT> format{0u}, view{0u};
    std::atomic<UINT> layout{kUnknown}, old_state{kUnknown}; // the last ones for reading
    std::atomic<unsigned> touched{0u};
    std::array<Queue, 6> queues;

    std::atomic<unsigned> copies{0u};
    std::atomic<bool> ready{false}; // a slot is

    std::mutex mutex; // everything from here
    ID3D12Resource* set_up_for = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12GraphicsCommandList* list7 = nullptr;
    ID3D12Fence* fence = nullptr;
    UINT64 last_fence = 0u;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    std::array<Slot, 4> slots;
    bool enhanced = false;
    bool broken = false;
    ID3D12Resource* ours = nullptr; // the target as we left it...
    unsigned ours_touched = 0u;     // ...if the game has not touched it since
    UINT ours_layout = 0u;
    std::vector<std::string> log;

    PictureWriter writer; // the feeding thread's
};
State& s()
{
    static auto& it = *new State;
    return it;
}

void say_locked(std::string line)
{
    if (s().log.size() < 64u)
        s().log.push_back(std::move(line));
}
void say(std::string line)
{
    const std::lock_guard lock(s().mutex);
    say_locked(std::move(line));
}
std::string hex(const char* what, unsigned long value)
{
    std::array<char, 96> text{};
    std::snprintf(text.data(), text.size(), "%s 0x%lX", what, value);
    return text.data();
}

// ---- What the game does; on the game's threads

void look_at(ID3D12Resource* resource)
{
    if (!resource || resource == s().target.load(std::memory_order_relaxed) || !s().active.load(std::memory_order_relaxed))
        return;
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width != UINT64(kTargetWidth) ||
        desc.Height != UINT(kTargetHeight))
        return;
    resource->AddRef(); // for good: the game may still be reading an old one
    s().layout = kUnknown;
    s().old_state = kUnknown;
    s().view = 0u;
    s().format = static_cast<UINT>(desc.Format);
    s().touched = 0u;
    s().found = ::GetTickCount64();
    s().target = resource;
}
void STDMETHODCALLTYPE on_srv(ID3D12Device* device, ID3D12Resource* resource,
                              const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE at)
{
    look_at(resource);
    if (resource && resource == s().target.load(std::memory_order_relaxed)) {
        UINT none = 0u; // the first one decides: changing later would make the picture jump
        s().view.compare_exchange_strong(none, desc && desc->Format ? static_cast<UINT>(desc->Format) : s().format.load());
    }
    real_srv(device, resource, desc, at);
}
void STDMETHODCALLTYPE on_rtv(ID3D12Device* device, ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                              D3D12_CPU_DESCRIPTOR_HANDLE at)
{
    look_at(resource);
    real_rtv(device, resource, desc, at);
}
constexpr bool for_reading(UINT layout) noexcept
{
    return layout == 0u || layout == 1u || layout == 6u || layout == 18u || layout == 19u || layout == 21u;
}
void STDMETHODCALLTYPE on_new_barrier(ID3D12GraphicsCommandList* list, UINT count, const BarrierGroup* groups)
{
    if (const auto* target = s().target.load(std::memory_order_relaxed)) {
        for (UINT i = 0; i < count; ++i) {
            for (UINT j = 0; groups[i].type == 1u && j < groups[i].count; ++j) {
                const TextureBarrier& b = groups[i].textures[j];
                if (b.resource != target)
                    continue;
                ++s().touched;
                if (for_reading(b.layout_after))
                    s().layout = b.layout_after;
            }
        }
    }
    real_new_barrier(list, count, groups);
}
void STDMETHODCALLTYPE on_old_barrier(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers)
{
    if (const auto* target = s().target.load(std::memory_order_relaxed)) {
        const UINT kWriting = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
                                  D3D12_RESOURCE_STATE_COPY_DEST;
        for (UINT i = 0; i < count; ++i) {
            if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || barriers[i].Transition.pResource != target)
                continue;
            ++s().touched;
            const auto after = static_cast<UINT>(barriers[i].Transition.StateAfter);
            if (!(after & kWriting))
                s().old_state = after;
        }
    }
    real_old_barrier(list, count, barriers);
}

// Whether this is the queue the game draws with: the graphics queue it uses most.
bool main_queue(ID3D12CommandQueue* queue)
{
    unsigned most = 0u;
    unsigned mine = 0u;
    unsigned all = 0u;
    for (Queue& known : s().queues) {
        ID3D12CommandQueue* it = known.it.load();
        if (!it) {
            if (mine != 0u || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
                break;
            if (!known.it.compare_exchange_strong(it, queue) && it != queue)
                continue;
            it = queue;
        }
        const unsigned submits = it == queue ? ++known.submits : known.submits.load();
        mine = it == queue ? submits : mine;
        most = std::max(most, submits);
        all += submits;
    }
    return mine != 0u && mine == most && all >= 60u;
}

// Records and submits the copy of the newest picture.
void send(ID3D12CommandQueue* queue)
{
    State& g = s();
    const std::unique_lock lock(g.mutex, std::try_to_lock);
    ID3D12Resource* const target = g.target.load();
    if (!lock || g.broken || !target || target != g.set_up_for)
        return;
    const auto found = std::find_if(g.slots.begin(), g.slots.end(), [](const Slot& a) { return a.state == SlotState::ready; });
    g.ready = false;
    if (found == g.slots.end())
        return;
    Slot& slot = *found;
    if (FAILED(slot.allocator->Reset()) || FAILED(g.list->Reset(slot.allocator, nullptr))) {
        g.broken = true;
        say_locked("the copy cannot be recorded; stopping");
        return;
    }
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = slot.upload;
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint = g.footprint;
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = target;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

    const UINT seen = g.layout.load();
    if (g.enhanced && (seen != kUnknown || g.old_state.load() == kUnknown)) {
        const UINT read = seen == kUnknown ? kLayoutGenericRead : seen;
        const unsigned touched = g.touched.load();
        TextureBarrier b{};
        if (g.ours == target && g.ours_touched == touched) {
            b.sync_before = kSyncAll; // let the game finish reading
            b.access_before = kAccessShaderResource;
            b.layout_before = g.ours_layout;
        } else {
            b.access_before = kNoAccess; // whatever it is in: all of it is written anew
            b.layout_before = kUnknown;
            b.flags = kDiscard;
        }
        b.sync_after = kSyncCopy;
        b.access_after = kAccessCopyDest;
        b.layout_after = kLayoutCopyDest;
        b.resource = target;
        b.first_mip = ~0u; // all
        const BarrierGroup group{1u, 1u, &b};
        real_new_barrier(g.list7, 1u, &group);
        g.list->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
        b.sync_before = kSyncCopy;
        b.access_before = kAccessCopyDest;
        b.layout_before = kLayoutCopyDest;
        b.sync_after = kSyncAll;
        b.access_after = kAccessShaderResource;
        b.layout_after = read;
        b.flags = 0u;
        real_new_barrier(g.list7, 1u, &group);
        g.ours = target;
        g.ours_touched = touched;
        g.ours_layout = read;
    } else {
        const UINT state = g.old_state.load();
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = target;
        b.Transition.StateBefore =
            state == kUnknown ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : static_cast<D3D12_RESOURCE_STATES>(state);
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        real_old_barrier(g.list, 1u, &b);
        g.list->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        real_old_barrier(g.list, 1u, &b);
    }
    if (FAILED(g.list->Close())) {
        g.broken = true;
        say_locked("the copy cannot be recorded; stopping");
        return;
    }
    ID3D12CommandList* const lists[] = {g.list};
    real_execute(queue, 1u, lists);
    slot.fence = ++g.last_fence;
    slot.state = SlotState::sent;
    if (FAILED(queue->Signal(g.fence, slot.fence)))
        g.broken = true;
    ++g.copies;
}

void STDMETHODCALLTYPE on_execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists)
{
    real_execute(queue, count, lists);
    if (!s().active.load(std::memory_order_relaxed) || !s().target.load(std::memory_order_relaxed))
        return;
    if (main_queue(queue) && s().ready.load() && ::GetTickCount64() - s().found.load() > 150u)
        send(queue);
}

// ---- Finding Direct3D

template <class T>
void release(T*& it) noexcept
{
    if (it)
        it->Release();
    it = nullptr;
}

template <class Fn>
bool hook(void* object, std::size_t slot, Fn detour, Fn& real)
{
    void* const at = (*reinterpret_cast<void***>(object))[slot];
    return ::MH_CreateHook(at, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&real)) == MH_OK &&
           ::MH_EnableHook(at) == MH_OK;
}

bool look_for_d3d()
{
    HMODULE pinned = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(reinterpret_cast<void*>(&look_for_d3d)), &pinned);
    const HMODULE d3d = ::GetModuleHandleW(L"d3d12.dll");
    decltype(&::D3D12CreateDevice) create = nullptr;
    if (!find(d3d, "D3D12CreateDevice", create)) {
        say("the game does not use Direct3D 12");
        return false;
    }
    // Objects of our own, only for the addresses of the functions they share with the game's.
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12GraphicsCommandList* list7 = nullptr;
    const D3D12_COMMAND_QUEUE_DESC desc{}; // graphics
    HRESULT hr = create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, reinterpret_cast<void**>(&device));
    if (SUCCEEDED(hr))
        hr = device->CreateCommandQueue(&desc, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&queue));
    if (SUCCEEDED(hr))
        hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
                                            reinterpret_cast<void**>(&allocator));
    if (SUCCEEDED(hr))
        hr = device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                       IID_ID3D12GraphicsCommandList, reinterpret_cast<void**>(&list));
    bool ok = SUCCEEDED(hr);
    if (!ok)
        say(hex("Direct3D 12 does not answer:", static_cast<unsigned long>(hr)));
    if (ok) {
        const MH_STATUS ready = ::MH_Initialize();
        ok = (ready == MH_OK || ready == MH_ERROR_ALREADY_INITIALIZED) && hook(device, 18u, &on_srv, real_srv) &&
             hook(device, 20u, &on_rtv, real_rtv) && hook(list, 26u, &on_old_barrier, real_old_barrier);
        if (ok && SUCCEEDED(list->QueryInterface(kCommandList7, reinterpret_cast<void**>(&list7))))
            (void)hook(list7, 80u, &on_new_barrier, real_new_barrier); // only to know more
        ok = ok && hook(queue, 10u, &on_execute, real_execute);
        if (!ok)
            say("Direct3D 12 cannot be followed here");
    }
    release(list7);
    release(list);
    release(allocator);
    release(queue);
    release(device);
    return ok;
}

// ---- The feeding thread

// Memory and commands for the copies. With the lock.
bool set_up(ID3D12Resource* target)
{
    State& g = s();
    if (g.set_up_for == target)
        return true;
    if (g.device) { // a second target, of the same size: the same buffers do
        g.set_up_for = target;
        return true;
    }
    D3D12_RESOURCE_DESC desc = target->GetDesc();
    HRESULT hr = target->GetDevice(IID_ID3D12Device, reinterpret_cast<void**>(&g.device));
    if (FAILED(hr)) {
        say_locked(hex("no device:", static_cast<unsigned long>(hr)));
        return false;
    }
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    UINT64 size = 0u;
    g.device->GetCopyableFootprints(&desc, 0u, 1u, 0u, &g.footprint, nullptr, nullptr, &size);
    if (g.footprint.Footprint.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS)
        g.footprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (g.footprint.Footprint.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
        g.footprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (g.footprint.Footprint.RowPitch < UINT(kTargetWidth) * 4u || desc.SampleDesc.Count != 1u) {
        say_locked(hex("the render target is not as expected: format", desc.Format));
        return false;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = 1u;
    buffer.DepthOrArraySize = 1u;
    buffer.MipLevels = 1u;
    buffer.SampleDesc.Count = 1u;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    for (Slot& slot : g.slots) {
        if (SUCCEEDED(hr))
            hr = g.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_ID3D12Resource,
                                                   reinterpret_cast<void**>(&slot.upload));
        if (SUCCEEDED(hr)) {
            const D3D12_RANGE none{0u, 0u};
            hr = slot.upload->Map(0u, &none, reinterpret_cast<void**>(&slot.memory));
        }
        if (SUCCEEDED(hr))
            hr = g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
                                                  reinterpret_cast<void**>(&slot.allocator));
    }
    if (SUCCEEDED(hr))
        hr = g.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence, reinterpret_cast<void**>(&g.fence));
    if (SUCCEEDED(hr))
        hr = g.device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, g.slots[0].allocator, nullptr,
                                         IID_ID3D12GraphicsCommandList, reinterpret_cast<void**>(&g.list));
    if (SUCCEEDED(hr))
        hr = g.list->Close();
    if (FAILED(hr)) {
        say_locked(hex("no memory for the picture:", static_cast<unsigned long>(hr)));
        return false;
    }
    Options12 options{};
    g.enhanced = real_new_barrier &&
                 SUCCEEDED(g.device->CheckFeatureSupport(static_cast<D3D12_FEATURE>(41), &options, sizeof(options))) &&
                 options.enhanced_barriers &&
                 SUCCEEDED(g.list->QueryInterface(kCommandList7, reinterpret_cast<void**>(&g.list7)));
    g.set_up_for = target;
    return true;
}

} // namespace

TvScreen::TvScreen() = default;
TvScreen& TvScreen::get()
{
    static auto& it = *new TvScreen;
    return it;
}

void TvScreen::start()
{
    int idle = 0;
    if (!s().started.compare_exchange_strong(idle, 1))
        return;
    try {
        std::thread([] { s().started = look_for_d3d() ? 2 : 3; }).detach();
    } catch (...) {
        s().started = 3;
    }
}
bool TvScreen::ready() const noexcept { return s().started == 2; }
bool TvScreen::failed() const noexcept { return s().started == 3; }
void TvScreen::active(bool on) noexcept { s().active = on; }
unsigned TvScreen::copies() const noexcept { return s().copies; }

void TvScreen::feed(const Frame& frame)
{
    State& g = s();
    ID3D12Resource* const target = g.target.load();
    if (!g.active || !target)
        return;
    Slot* slot = nullptr;
    {
        const std::lock_guard lock(g.mutex);
        if (g.broken)
            return;
        if (!set_up(target)) {
            g.broken = true;
            return;
        }
        const UINT64 done = g.fence->GetCompletedValue();
        if (done == ~UINT64{0}) { // the graphics device was lost
            g.broken = true;
            return;
        }
        for (Slot& it : g.slots) {
            if (it.state == SlotState::sent && it.fence <= done)
                it.state = SlotState::free;
            if (it.state == SlotState::free)
                slot = &it;
        }
        if (!slot)
            return; // the graphics card is behind: skip this picture
        slot->state = SlotState::writing;
    }
    const UINT format = g.footprint.Footprint.Format;
    const bool bgr = format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const UINT view = g.view.load();
    const bool linear = view == DXGI_FORMAT_R8G8B8A8_UNORM || view == DXGI_FORMAT_B8G8R8A8_UNORM;
    g.writer.write(frame.nv12.data(), frame.width, frame.height, slot->memory, g.footprint.Footprint.RowPitch,
                   kTargetWidth, kTargetHeight, bgr, linear);
    const std::lock_guard lock(g.mutex);
    for (Slot& it : g.slots) {
        if (it.state == SlotState::ready)
            it.state = SlotState::free; // never sent; this one is newer
    }
    slot->state = SlotState::ready;
    g.ready = true;
}

std::string TvScreen::status() const
{
    const State& g = s();
    unsigned queues = 0u;
    unsigned submits = 0u;
    for (const Queue& queue : g.queues) {
        queues += queue.it.load() ? 1u : 0u;
        submits = std::max(submits, queue.submits.load());
    }
    std::array<char, 256> text{};
    std::snprintf(text.data(), text.size(),
                  "render target %s, format %u, read as %u, touched %u times, layout %X, state %X, %u queues, %u submits, "
                  "%u copies",
                  g.target.load() ? "found" : "not seen", g.format.load(), g.view.load(), g.touched.load(),
                  g.layout.load(), g.old_state.load(), queues, submits, g.copies.load());
    return text.data();
}
std::vector<std::string> TvScreen::take_log()
{
    const std::lock_guard lock(s().mutex);
    return std::exchange(s().log, {});
}

} // namespace top2000::tv
