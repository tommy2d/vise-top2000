// SPDX-License-Identifier: GPL-3.0-or-later
#include "fake_game.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <thread>

namespace fake_game {
namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kShow = 0x2BE42A81u, kVault = 0x914C61B6u, kModelLabel = 0xFD094486u;
constexpr u32 kStations = 141, kShown = 22;
u8* image = nullptr;
u8* radio = nullptr;
std::array<u64, kStations> stock{};
u32 current = 0;

template <class T> T& at(void* p, u64 offset = 0) { return *reinterpret_cast<T*>(static_cast<u8*>(p) + offset); }
u8* ptr(u64 v) { return reinterpret_cast<u8*>(v); }
u64 num(const void* p) { return reinterpret_cast<u64>(p); }
u8* zero(std::size_t n) { return static_cast<u8*>(::VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)); }
u8* page(u64 rva)
{
    ::VirtualAlloc(image + (rva & ~0xFFFull), 0x2000, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    return image + rva;
}
template <class Fn> Fn* code(u64 rva) { return reinterpret_cast<Fn*>(image + rva); }

// The game's bytes at `rva`, what undoes them, then a jump to `to`.
void put_code(u64 rva, std::initializer_list<int> bytes, const void* to)
{
    u8* p = page(rva);
    for (const int b : bytes) *p++ = static_cast<u8>(b);
    *p++ = 0xFF, *p++ = 0x25;
    at<u32>(p) = 0;
    at<u64>(p, 4) = num(to);
}

// ---- the game's functions ----
u8* allocate(std::size_t n) { return static_cast<u8*>(std::calloc(1, n)); }
u64 voice_start(void*, void*, void*, void*) { return 1; }
bool id_name(u32, u32*) { return false; }
void id_ref(u32, u32* ref) { *ref = 0xFFFFFFFFu; }
u8* ref_record(void*, u32) { return nullptr; }
u8* id_record(void*, u32, u32, u8) { return nullptr; }
void* block_get(void*, u64, u32, u32, u8) { return nullptr; }
void* bag_check(void* station, u8*) { return station; }
u32 no_text(const u64*) { return 0; }
void station_of(u32* out, const u64*) { *out = current; }
struct TextObject { u64 type; const char* text; };
TextObject model_text{};
void* text_lookup(u32, u32 label) { return label == kModelLabel ? &model_text : nullptr; }

std::atomic<u64> heard_bytes{0};
std::atomic<int> peak{0};
u32 ring_write(u8* ring, const std::int16_t* data, u32 bytes, u32, u8)
{
    at<std::int32_t>(ptr(at<u64>(ring, 0x38)), 8) += static_cast<std::int32_t>(bytes);
    int top = 0;
    for (u32 i = 0; i < bytes / 2; ++i) top = std::max(top, std::abs(int{data[i]}));
    peak = std::max(peak.load(), top);
    heard_bytes += bytes;
    return bytes;
}
u64 stock_pump(void*, void*, void*, void*) { return 0; }
std::atomic<int> destroyed{0};
u64 destroy(void*, void*, void*, void*) { ++destroyed; return 0; }

// ---- playing ----
std::mutex playing;
u8* decoder = nullptr;
std::atomic<bool> paused{false};

u64 track_start(void*, u64 sound, u64, u64, u64, u64, u64, u64)
{
    u32 ref = 0;
    code<void(u32, u32*)>(0x4DD3330)(static_cast<u32>(sound), &ref);
    u8* const record = code<u8*(void*, u32)>(0x4DD3390)(nullptr, ref);
    if (!record) return 0;
    const u16 song = at<u16>(record, 0x1B);
    u8* const header_block = static_cast<u8*>(code<void*(void*, u64, u32, u32, u8)>(0x11CA840)(nullptr, u64{0xFFFFFFFFu} << 32 | song, 0, 0, 0));
    u8* const first_block = static_cast<u8*>(code<void*(void*, u64, u32, u32, u8)>(0x11CA840)(nullptr, song, 0, 0, 0));
    if (!header_block || !first_block || at<u32>(header_block, 0xC) != 4 || at<u32>(first_block, 0xC) != 4)
        return std::puts("game: the song is not there"), 0;
    u8* const slots = ptr(at<u64>(image, 0xA9246E8));
    at<u64>(slots, 3 * 0x868 + 0xC0) = num(header_block);
    at<u64>(slots, 3 * 0x868 + 0xD0) = at<u64>(header_block, 0xA0) + 0x2DC;
    u8* const d = zero(0x1000);
    at<u64>(d) = num(image + 0x65F4730);
    at<std::int32_t>(d, 0x10C) = 0x8000;
    at<u64>(d, 0x138) = num(d + 0x800);
    u8* const v = zero(0x1000);
    at<u64>(v, 0x60) = num(d);
    at<u16>(v, 0x68) = 3;
    at<u32>(v, 0x114) = 1u << 27;
    code<u64(void*, void*, void*, void*)>(0x7FC70)(v, nullptr, nullptr, nullptr);
    decoder = d;
    return 1;
}

void audio()
{
    bool loud = false;
    for (int quiet = 0;; ::Sleep(10)) {
        if (!paused) {
            const std::lock_guard lock(playing);
            if (decoder) {
                (*reinterpret_cast<u64 (***)(void*, void*, void*, void*)>(decoder))[5](decoder, nullptr, nullptr, nullptr);
                std::int32_t& fill = at<std::int32_t>(decoder, 0x808);
                fill = std::max(0, fill - 1920);
            }
        }
        quiet = peak.exchange(0) > 300 ? 0 : quiet + 1;
        if ((quiet == 0 && !loud) || (quiet > 20 && loud)) {
            loud = !loud;
            std::printf("%s ", loud ? "game: SOUND" : "game: SILENT"), std::fflush(stdout);
            std::printf("(%.1f s played)\n", static_cast<double>(heard_bytes) / 192000.0), std::fflush(stdout);
        }
    }
}

u64 node(u32 key, u64 value)
{
    u8* const n = allocate(0x18);
    at<u32>(n) = key, at<u64>(n, 8) = value;
    return num(n);
}
void hashed(u8* where, u32 key, u64 value)
{
    u8* const b = allocate(8 * 11);
    at<u64>(b, 8 * (key % 11)) = node(key, value);
    at<u64>(where) = num(b), at<u32>(where, 8) = 11, at<u32>(where, 0x10) = 1;
}

void build_radio()
{
    radio = zero(0x2000);
    u8* const tiles = allocate(0x18 * 24);
    // One bag of played tracks for all: four slots, one of them used.
    u8* const bag = allocate(0x68);
    u8* const slots = allocate(0x40);
    at<u32>(bag) = 1, at<u32>(bag, 4) = 4, at<u64>(bag, 8) = num(slots), at<u32>(bag, 0x10) = 4;
    u8* const ring = allocate(0x20);
    for (u32 i = 0; i < 4; ++i) at<u64>(ring, 8 * i) = num(slots + 0x10 * i);
    at<u64>(bag, 0x20) = num(ring), at<u32>(bag, 0x28) = 4, at<u32>(bag, 0x2C) = 1;
    u8* const used = allocate(0x20);
    at<u64>(used) = num(slots + 0x10);
    at<u64>(bag, 0x30) = num(used), at<u32>(bag, 0x38) = kShow;
    for (u32 i = 0; i < kStations; ++i) {
        u8* const s = zero(0x1000);
        stock[i] = num(s);
        at<u64>(s) = num(s), at<u64>(s, 0x18) = num(s + 0x20), at<u64>(s, 0x190) = num(s + 0x198), at<u64>(s, 0x268) = num(s + 0x270);
        u8* const settings = s + 0x800;
        settings[0] = 0x10, settings[2] = 0xA0;
        at<u32>(settings, 8) = i == 5 ? kVault : 1000u + i;
        settings[0x60] = 0x10, settings[0x62] = 0xA0, settings[0x63] = settings[0x64] = 0xAA;
        at<u64>(s, 0x360) = num(settings);
        u8* const value = allocate(0x28);
        u8* const entry = allocate(0x10);
        at<u32>(value) = at<u32>(value, 4) = 1, at<u64>(value, 8) = num(entry), at<u64>(entry, 8) = 7;
        hashed(s + 0x3B8, kShow, num(value));
        hashed(s + 0x3D0, kShow, num(bag));
        if (i < 24) at<u32>(tiles, 0x18 * i) = at<u32>(settings, 8), at<u64>(tiles, 0x18 * i + 8) = 500u + i;
    }
    at<u64>(radio, 8) = num(tiles), at<u16>(radio, 0x10) = at<u16>(radio, 0x12) = 24;
    reload();
}
} // namespace

void reload()
{
    for (u32 i = 0; i < at<u32>(radio, 0x840); ++i) {
        u8* const s = ptr(at<u64>(radio, 0x40 + 8 * i));
        if (std::find(stock.begin(), stock.end(), num(s)) == stock.end())
            at<u64>(s, 0x3B8) = 0, at<u32>(s, 0x3C0) = 0, at<u32>(s, 0x3C8) = 0;
    }
    std::memcpy(radio + 0x40, stock.data(), sizeof stock);
    at<u32>(radio, 0x840) = kStations, at<u32>(radio, 0x964) = kShown;
    at<u64>(radio, 0xF60) = stock[0];
}

void start(bool other_version)
{
    image = static_cast<u8*>(::VirtualAlloc(nullptr, 0xB000000, MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    constexpr std::array<u8, 21> anchor{0x80, 0x3D, 1, 2, 3, 4, 1, 0x75, 0x27, 0x48, 0x8D, 0x0D, 5, 6, 7, 8, 0xBA, 0x90, 0xBD, 0x91, 0x17};
    std::memcpy(page(0x496AAF), anchor.data(), anchor.size());
    const auto f = [](auto* fn) { return reinterpret_cast<const void*>(fn); };
    put_code(0x7FC70, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x68,0x8B,0x81,0x14,0x01,0,0, 0x48,0x83,0xC4,0x68,0x5B,0x5D,0x5F,0x5E}, f(&voice_start));
    put_code(0x4E641F0, {0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x28, 0x48,0x83,0xC4,0x28,0x5B,0x5D,0x5F,0x5E,0x41,0x5E,0x41,0x5F}, f(&stock_pump));
    put_code(0x4E64F00, {0x56,0x57,0x55,0x53,0x48,0x83,0xEC,0x58,0x45,0x85,0xC0,0x0F,0x84,0,0,0,0, 0x48,0x83,0xC4,0x58,0x5B,0x5D,0x5F,0x5E}, f(&ring_write));
    put_code(0x11CA840, {0x41,0x57,0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x30,0x48,0x89,0xC8, 0x48,0x83,0xC4,0x30,0x5B,0x5F,0x5E,0x41,0x5E,0x41,0x5F}, f(&block_get));
    put_code(0x245BA80, {0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53, 0x5B,0x5D,0x5F,0x5E,0x41,0x5C,0x41,0x5D,0x41,0x5E,0x41,0x5F}, f(&track_start));
    put_code(0x4E66290, {0x56,0x57,0x48,0x83,0xEC,0x28,0x83,0xF9,0xFD,0x77,0x2C,0xB8,0,0,0,0, 0x48,0x83,0xC4,0x28,0x5F,0x5E}, f(&id_name));
    put_code(0x4DD3330, {0x56,0x48,0x83,0xEC,0x30,0x48,0x89,0xD6,0x48,0x8D,0x54,0x24,0x20, 0x48,0x89,0xF2,0x48,0x83,0xC4,0x30,0x5E}, f(&id_ref));
    put_code(0x4DD3390, {0x8D,0x42,0x02,0x83,0xF8,0x03,0x73,0x03,0x31,0xC0,0xC3,0x0F,0x1F,0x00}, f(&ref_record));
    put_code(0x4E7E150, {0x56,0x48,0x83,0xEC,0x40,0x44,0x88,0x4C,0x24,0x28,0x44,0x89,0x44,0x24,0x20, 0x48,0x83,0xC4,0x40,0x5E}, f(&id_record));
    put_code(0xD6AEB0, {0x41,0x56,0x56,0x57,0x53,0x48,0x83,0xEC,0x38,0x48,0x85,0xD2, 0x48,0x83,0xC4,0x38,0x5B,0x5F,0x5E,0x41,0x5E}, f(&bag_check));
    put_code(0x4F97130, {0xBA,0x10,0,0,0,0xE9,0x36,0x50,0xE0,0xFF,0xCC,0xCC}, f(&allocate));
    put_code(0x4D9C170, {}, f(&allocate));
    put_code(0x4FFE10, {0x56,0x48,0x83,0xEC,0x20,0x89,0xC8,0xF7,0xD0,0xA9,0xFF,0xFF,0x3F,0x00, 0x48,0x83,0xC4,0x20,0x5E}, f(&text_lookup));
    for (const u64 rva : {0x4C0BBD0ull, 0x4C0BD00ull})
        put_code(rva, {0x56,0x48,0x83,0xEC,0x50,0x48,0x8B,0x01,0x48,0x8B,0x49,0x08,0x48,0x89,0x44,0x24,0x28, 0x48,0x83,0xC4,0x50,0x5E}, f(&no_text));
    put_code(0x4C08790, {0x56,0x57,0x48,0x83,0xEC,0x58,0x48,0x89,0xCE, 0x48,0x83,0xC4,0x58,0x5F,0x5E}, f(&station_of));
    at<u64>(page(0x61DA120)) = num(image + 0x807B80);
    u8* const methods = page(0x65F4730);
    put_code(0x65F5800, {}, f(&destroy));
    at<u64>(methods) = num(image + 0x65F5800);
    at<u64>(methods, 5 * 8) = num(image + 0x4E641F0);
    at<u64>(page(0xA9246E8)) = num(zero(0x10000));
    model_text = {num(image + 0x65F4730), "Thrillbilly Mud Club Radio"};
    build_radio();
    at<u64>(page(0xAB5CDF8)) = num(radio);
    if (other_version) image[0x245BA80] = 0x90;
    std::thread(audio).detach();
}

std::vector<u32> wheel()
{
    std::vector<u32> out;
    for (u32 i = 0; i < at<u32>(radio, 0x964); ++i)
        out.push_back(at<u32>(ptr(at<u64>(ptr(at<u64>(radio, 0x40 + 8 * i)), 0x360)), 8));
    return out;
}

bool label_exists(u32 label) { return code<void*(u32, u32)>(0x4FFE10)(1, label) != nullptr; }

std::string text(u32 label)
{
    const auto* const t = label ? static_cast<TextObject*>(code<void*(u32, u32)>(0x4FFE10)(1, label)) : nullptr;
    return t ? t->text : "-";
}

std::string wheel_entry(u32 station)
{
    u8* const tiles = ptr(at<u64>(radio, 8));
    const u64 entity[2] = {1, 2};
    for (u32 i = 0; i < at<u16>(radio, 0x10); ++i) {
        if (at<u32>(tiles, 0x18 * i) == station)
            return "'" + text(at<u32>(tiles, 0x18 * i + 4)) + "' picture " + std::to_string(at<u64>(tiles, 0x18 * i + 8)) +
                   ", song '" + text(code<u32(const u64*)>(0x4C0BBD0)(entity)) + "', artist '" +
                   text(code<u32(const u64*)>(0x4C0BD00)(entity)) + "'";
    }
    return "nothing";
}

void tune(u32 station)
{
    if (station == current) return;
    const std::lock_guard lock(playing);
    current = station;
    if (decoder) (*reinterpret_cast<u64 (***)(void*, void*, void*, void*)>(decoder))[0](decoder, nullptr, nullptr, nullptr);
    decoder = nullptr;
    const auto shown = wheel();
    const auto found = std::find(shown.begin(), shown.end(), station);
    if (station < 2000u || found == shown.end()) return; // stock stations are not simulated
    // Station -> table -> show -> list -> track -> sound, as the game walks it.
    u8* const s = ptr(at<u64>(radio, 0x40 + 8 * (found - shown.begin())));
    u8* const buckets = ptr(at<u64>(s, 0x3B8));
    if (!buckets) return (void)std::puts("game: the station has no tracks");
    u8* const value = ptr(at<u64>(ptr(at<u64>(buckets, 8 * (kShow % at<u32>(s, 0x3C0)))), 8));
    u8* const show = ptr(at<u64>(ptr(at<u64>(value, 8))));
    const auto record = code<u8*(void*, u32, u32, u8)>(0x4E7E150);
    u8* const list = record(nullptr, at<u32>(show, 0x44), 2, 0);
    u8* const track = record(nullptr, at<u32>(list, 0xC), 0xF, 0);
    code<void*(void*, u8*)>(0xD6AEB0)(s, track);
    u64 slot[1] = {num(s)};
    u8* const player = allocate(0x100);
    at<u64>(player) = num(image + 0x61DA120), at<u64>(player, 0x78) = num(slot);
    code<u64(void*, u64, u64, u64, u64, u64, u64, u64)>(0x245BA80)(player, at<u32>(track, 0xC), 0, 0, 0, 0, 0, 0);
}

void pause(bool on) { paused = on; }

} // namespace fake_game
