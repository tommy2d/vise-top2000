// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the built vise-top2000-tv.asi against stand-ins for VISE's host, the
// game's natives and the game's Direct3D 12 work: turns a television on, plays
// for a while, walks away, turns it off and on again, and quits.
// Usage: top2000_tv_drive <vise-top2000-tv.asi> [seconds]
// The render target is saved as tv1.bmp, tv2.bmp... each few seconds.
#include <vise.h>
#include <vise_natives.hpp>

#include <windows.h>

#include <initguid.h>

#include <d3d12.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
namespace N = vise::natives;
constexpr std::uint64_t kMe = 7u, kTv = 9u;

ULONGLONG start = 0u;
vise_tick_fn tick = nullptr;
vise_key_fn key = nullptr;
float away = 1.0f;            // metres to the television
int film_asked = 0;
bool target_wanted = false;   // the game makes it a little later
bool bound = false, film_on = false;
int binds = 0;
int rays = 0;
bool hidden = false; // the search passes over the television, but it is in view
std::string problems;

double seconds() { return static_cast<double>(::GetTickCount64() - start) / 1000.0; }
void note(const char* text)
{
    std::printf("%7.2f s  game: %s\n", seconds(), text);
    std::fflush(stdout);
}
void check(bool ok, const char* what)
{
    if (!ok)
        problems += std::string(" [") + what + "]";
}

void VISE_CALL log_line(void*, vise_log_level_t, vise_str_view_t m)
{
    std::printf("%7.2f s  %.*s\n", seconds(), static_cast<int>(m.len), m.data);
    std::fflush(stdout);
}
vise_status_t VISE_CALL native(void*, std::uint64_t hash, vise_native_ctx_v1* c)
{
    namespace G = N::GRAPHICS;
    const auto real = [](float v) { return static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(v)); };
    c->return_count = 1u;
    c->returns[0] = 0u;
    if (hash == N::PLAYER::PLAYER_PED_ID) {
        c->return_count = 2u;
        c->returns[0] = kMe;
        c->returns[1] = 0u;
    } else if (hash == N::ENTITY::DOES_ENTITY_EXIST) {
        c->returns[0] = c->args[0] == kMe || c->args[0] == kTv;
    } else if (hash == N::ENTITY::GET_ENTITY_COORDS) {
        c->return_count = 3u;
        c->returns[0] = real(c->args[0] == kTv ? 100.0f + away : 100.0f);
        c->returns[1] = real(50.0f);
        c->returns[2] = real(3.0f);
    } else if (hash == N::OBJECT::GET_CLOSEST_OBJECT_OF_TYPE) {
        c->return_count = 2u;
        const bool found = std::any_of(c->args, c->args + c->arg_count,
                                       [](std::uint64_t a) { return a == 0xD7D2BDD6378113FEu; });
        c->returns[0] = found && !hidden && away < 6.0f ? kTv : 0u;
        c->returns[1] = 0u;
    } else if (hash == N::CAMERA::GET_GAMEPLAY_CAM_COORD || hash == N::CAMERA::GET_GAMEPLAY_CAM_ROT) {
        c->return_count = 3u; // at 0, 0, 0
        c->returns[1] = c->returns[2] = 0u;
    } else if (hash == N::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE) {
        c->returns[0] = static_cast<std::uint64_t>(++rays);
    } else if (hash == N::SHAPETEST::GET_SHAPE_TEST_RESULT) { // a television now and then, else a wall
        *reinterpret_cast<int*>(c->args[1]) = 1;
        const float point[4] = {100.0f, 53.0f, 3.0f, 0.0f};
        std::memcpy(reinterpret_cast<void*>(c->args[2]), point, sizeof(point));
        const std::uint64_t entity[2] = {c->args[0] % 3u == 0u ? kTv : 0u, 0u};
        std::memcpy(reinterpret_cast<void*>(c->args[4]), entity, sizeof(entity));
        c->returns[0] = 2u;
    } else if (hash == N::ENTITY::GET_ENTITY_MODEL) {
        c->returns[0] = hidden ? 0x5E8929157760868Eu : 0x1234567890ABCDEFu;
    } else if (hash == N::ENTITY::IS_ENTITY_AN_OBJECT) {
        c->returns[0] = 1u;
    } else if (hash == G::_SET_BINK_MOVIE_FROM_HASH) {
        c->returns[0] = 3u;
        film_asked = 0;
    } else if (hash == G::_GET_BINK_MOVIE_LOAD_STATE) {
        c->returns[0] = ++film_asked > 20 ? 2u : 1u;
    } else if (hash == G::PLAY_BINK_MOVIE) {
        film_on = true;
        note("film plays");
    } else if (hash == G::RELEASE_BINK_MOVIE) {
        film_on = false;
        note("film released");
    } else if (hash == G::_ALLOCATE_RENDER_TARGET) {
        check(!target_wanted, "a second render target");
        target_wanted = true;
        note("render target asked");
        c->returns[0] = 5u;
    } else if (hash == G::_UPDATE_RENDER_TARGET_ON_ENTITY) {
        check(c->args[0] == kTv && c->args[3] == 5u && !film_on, "binding");
        bound = true;
        ++binds;
    } else if (hash == G::_REMOVE_PER_ENTITY_RENDER_TARGET) {
        bound = false;
        note("render target taken off");
    } else if (hash != N::ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE && hash != G::SET_BINK_MOVIE_VOLUME &&
               hash != G::STOP_BINK_MOVIE && hash != G::_UPDATE_BINK_MOVIE_ON_ENTITY &&
               hash != G::_ATTACH_BINK_MOVIE_TO_ENTITY && hash != G::_ATTACH_BINK_MOVIE_TO_ENTITY_RENDER_TARGET) {
        check(false, "an unknown native");
        return VISE_ERR_NOT_FOUND;
    }
    return VISE_OK;
}

bool ok(HRESULT hr, const char* what)
{
    if (FAILED(hr)) {
        std::printf("%s: 0x%08lX\n", what, static_cast<unsigned long>(hr));
        std::exit(2);
    }
    return true;
}

// As much of the game's drawing as matters: each frame a list that samples
// nothing but moves its own textures between states, and now and then a copy
// of the television's target to look at.
struct Game {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandQueue* other = nullptr; // used less
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    ID3D12DescriptorHeap *srv = nullptr, *rtv = nullptr;
    ID3D12Resource *target = nullptr, *back = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 value = 0u;

    void make()
    {
        ok(::D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, reinterpret_cast<void**>(&device)),
           "device");
        D3D12_COMMAND_QUEUE_DESC q{};
        ok(device->CreateCommandQueue(&q, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&queue)), "queue");
        ok(device->CreateCommandQueue(&q, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&other)), "queue");
        ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
                                          reinterpret_cast<void**>(&allocator)),
           "allocator");
        ok(device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                     IID_ID3D12GraphicsCommandList, reinterpret_cast<void**>(&list)),
           "list");
        ok(list->Close(), "close");
        ok(device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence, reinterpret_cast<void**>(&fence)), "fence");
        D3D12_DESCRIPTOR_HEAP_DESC h{};
        h.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        h.NumDescriptors = 4u;
        ok(device->CreateDescriptorHeap(&h, IID_ID3D12DescriptorHeap, reinterpret_cast<void**>(&srv)), "heap");
        h.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        ok(device->CreateDescriptorHeap(&h, IID_ID3D12DescriptorHeap, reinterpret_cast<void**>(&rtv)), "heap");
    }
    ID3D12Resource* texture(UINT width, UINT height)
    {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = width;
        d.Height = height;
        d.DepthOrArraySize = 1u;
        d.MipLevels = 1u;
        d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        d.SampleDesc.Count = 1u;
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ID3D12Resource* it = nullptr;
        ok(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           nullptr, IID_ID3D12Resource, reinterpret_cast<void**>(&it)),
           "texture");
        D3D12_RENDER_TARGET_VIEW_DESC r{};
        r.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        r.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device->CreateRenderTargetView(it, &r, rtv->GetCPUDescriptorHandleForHeapStart());
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture2D.MipLevels = 1u;
        device->CreateShaderResourceView(it, &s, srv->GetCPUDescriptorHandleForHeapStart());
        return it;
    }
    void make_target()
    {
        texture(640u, 360u)->Release();
        target = texture(1280u, 1084u);
        const D3D12_RESOURCE_DESC d = target->GetDesc();
        UINT64 size = 0u;
        device->GetCopyableFootprints(&d, 0u, 1u, 0u, &footprint, nullptr, nullptr, &size);
        footprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC b{};
        b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        b.Width = size;
        b.Height = 1u;
        b.DepthOrArraySize = 1u;
        b.MipLevels = 1u;
        b.SampleDesc.Count = 1u;
        b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ok(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                           IID_ID3D12Resource, reinterpret_cast<void**>(&back)),
           "readback");
        note("render target made");
    }
    void frame(bool read)
    {
        ok(allocator->Reset(), "reset");
        ok(list->Reset(allocator, nullptr), "reset");
        if (read && target) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = target;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            list->ResourceBarrier(1u, &b);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = back;
            to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint = footprint;
            from.pResource = target;
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0u, 0u, 0u, &from, nullptr);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1u, &b);
        }
        ok(list->Close(), "close");
        ID3D12CommandList* const lists[] = {list};
        queue->ExecuteCommandLists(1u, lists);
        ok(queue->Signal(fence, ++value), "signal");
        while (fence->GetCompletedValue() < value)
            ::Sleep(1u);
        check(fence->GetCompletedValue() != ~UINT64{0} && SUCCEEDED(device->GetDeviceRemovedReason()), "device lost");
    }
    // Saves the target; returns how much its pixels differ from one another.
    int look(const char* name)
    {
        frame(true);
        std::uint8_t* m = nullptr;
        ok(back->Map(0u, nullptr, reinterpret_cast<void**>(&m)), "map");
        const UINT w = 1280u, h = 1084u;
        std::vector<std::uint8_t> out(54u + w * h * 3u);
        const auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4u); };
        out[0] = 'B', out[1] = 'M', out[26] = 1u, out[28] = 24u;
        put(2u, static_cast<std::uint32_t>(out.size())), put(10u, 54u), put(14u, 40u), put(18u, w), put(22u, h);
        int low = 255, high = 0;
        for (UINT y = 0; y < h; ++y) {
            for (UINT x = 0; x < w; ++x) {
                const std::uint8_t* p = m + y * footprint.Footprint.RowPitch + x * 4u;
                std::uint8_t* to = &out[54u + (h - 1u - y) * w * 3u + x * 3u];
                to[0] = p[2], to[1] = p[1], to[2] = p[0];
                low = std::min<int>(low, p[1]);
                high = std::max<int>(high, p[1]);
            }
        }
        back->Unmap(0u, nullptr);
        if (std::FILE* f = std::fopen(name, "wb")) {
            std::fwrite(out.data(), 1u, out.size(), f);
            std::fclose(f);
        }
        return high - low;
    }
};
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
        return 1;
    const double play = argc > 2 ? std::atof(argv[2]) : 20.0;
    start = ::GetTickCount64();
    Game game;
    game.make();

    const HMODULE plugin = ::LoadLibraryA(argv[1]);
    const auto init = reinterpret_cast<vise_status_t(VISE_CALL*)(const vise_host_api_v1*, vise_plugin_info_v1*)>(
        reinterpret_cast<void*>(::GetProcAddress(plugin, "vise_plugin_init")));
    const auto quit = reinterpret_cast<void(VISE_CALL*)(const vise_host_api_v1*)>(
        reinterpret_cast<void*>(::GetProcAddress(plugin, "vise_plugin_shutdown")));
    if (!init || !quit) {
        std::printf("not a plugin (error %lu)\n", ::GetLastError());
        return 1;
    }
    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.abi_major = VISE_ABI_MAJOR;
    host.abi_minor = VISE_ABI_MINOR;
    host.log = &log_line;
    host.invoke_native = &native;
    host.query_capability = [](void*, vise_str_view_t, int32_t* present) -> vise_status_t {
        *present = 1;
        return VISE_OK;
    };
    host.register_tick = [](void*, vise_tick_fn fn, void*, vise_handle_t* out) -> vise_status_t {
        tick = fn;
        *out = {1u, 1u};
        return VISE_OK;
    };
    host.unregister_tick = [](void*, vise_handle_t) -> vise_status_t {
        tick = nullptr;
        return VISE_OK;
    };
    host.register_key = [](void*, vise_key_fn fn, void*, vise_handle_t* out) -> vise_status_t {
        key = fn;
        *out = {2u, 1u};
        return VISE_OK;
    };
    host.unregister_key = [](void*, vise_handle_t) -> vise_status_t {
        key = nullptr;
        return VISE_OK;
    };
    vise_plugin_info_v1 info{};
    info.size = sizeof(info);
    if (const auto status = init(&host, &info); status != VISE_OK || !tick || !key) {
        std::printf("init: %d\n", status);
        return 1;
    }
    const auto press = [] {
        key(nullptr, VK_F3, 1, 0u);
        key(nullptr, VK_F3, 1, VISE_KEY_MOD_REPEAT);
        key(nullptr, VK_F3, 0, 0u);
    };
    int made_in = -1;
    int frames = 0;
    double slowest = 0.0;
    const auto run = [&](double until) {
        const ULONGLONG end = ::GetTickCount64() + static_cast<ULONGLONG>(until * 1000.0);
        ULONGLONG last = ::GetTickCount64();
        while (::GetTickCount64() < end) {
            LARGE_INTEGER a, b, f;
            ::QueryPerformanceFrequency(&f);
            ::QueryPerformanceCounter(&a);
            const ULONGLONG now = ::GetTickCount64();
            tick(nullptr, static_cast<double>(now - last) / 1000.0);
            ::QueryPerformanceCounter(&b);
            slowest = std::max(slowest, static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart));
            last = now;
            if (target_wanted && !game.target && ++made_in > 5)
                game.make_target();
            game.frame(false);
            if (++frames % 7 == 0)
                game.other->ExecuteCommandLists(0u, nullptr);
            ::Sleep(12u);
        }
    };
    run(0.5);
    away = 10.0f;
    press(); // nothing within reach
    run(0.3);
    check(rays == 63, "looking around");
    away = 1.0f;
    press();
    char name[32];
    int pictures = 0;
    for (int i = 1; seconds() < play; ++i) {
        run(3.0);
        std::snprintf(name, sizeof(name), "tv%d.bmp", i);
        if (game.target) {
            const int spread = game.look(name);
            pictures += spread > 40;
            std::printf("%7.2f s  %s: spread %d, bound %d\n", seconds(), name, spread, bound);
        }
    }
    check(pictures >= 2, "no picture");
    check(bound, "not bound");
    note("walking away");
    away = 40.0f;
    run(0.3);
    check(!bound, "still bound after walking away");
    away = 1.0f;
    hidden = true;
    note("again");
    press();
    run(6.0);
    check(bound, "not bound the second time");
    press();
    run(0.5);
    check(!bound, "still bound after turning off");
    press(); // and quit while it is starting
    run(0.5);
    const ULONGLONG before = ::GetTickCount64();
    quit(&host);
    std::printf("quit in %llu ms; %d binds; slowest tick %.1f ms\n", ::GetTickCount64() - before, binds, slowest);
    ::FreeLibrary(plugin);
    for (int i = 0; i < 100; ++i)
        game.frame(false); // the hooks outlive the plugin
    std::printf(problems.empty() ? "ALL OK\n" : "PROBLEMS:%s\n", problems.c_str());
    return problems.empty() ? 0 : 1;
}
