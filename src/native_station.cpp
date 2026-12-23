// SPDX-License-Identifier: GPL-3.0-or-later
// How a station of our own works in game build 1.0.2.1. Ported to a single live
// station from Custom Radio by kunaiss and contributors (wheel_inject, real_station,
// text_hook, song_hook), itself built on work by mastersword64. The layouts,
// addresses and record bytes are theirs. See NOTICE.md.
//
//   wheel    a copy of a stock station, emptied, in the radio's station list
//   track    station -> track table -> show -> track list -> track -> sound ->
//            wave part -> song; the game's record lookups answer with ours
//   song     a silent song in memory; its voice gets a decoder that copies the
//            broadcast into the voice's sample ring
//   text     labels of our own in the game's text lookup

#include "native_station.hpp"

#include "game_memory.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace top2000::native {
namespace {

using game::address;
using game::get;
using game::put;
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ---- code and data of the game -------------------------------------------------

constexpr u64 kRadio = 0x0AB5CDF8u;       // -> the radio object
constexpr u64 kPlayerClass = 0x61DA120u;  // radio track player
constexpr u64 kPlayerFirst = 0x807B80u;   // its first method
constexpr u64 kDecoderClass = 0x65F4730u; // hardware decoder
constexpr u64 kWaveSlots = 0xA9246E8u;    // -> wave slots, 0x868 bytes each

struct Code {
    u64 rva;
    std::array<u8, 12> bytes;
    const char* name;
};
constexpr Code kVoiceStart{0x7FC70u, {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x68, 0x8B, 0x81, 0x14, 0x01}, "voice start"};
constexpr Code kPump{0x4E641F0u, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28}, "decoder pump"};
constexpr Code kRingWrite{0x4E64F00u, {0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58, 0x45, 0x85, 0xC0, 0x0F}, "ring write"};
constexpr Code kBlockGet{0x11CA840u, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48}, "block cache"};
constexpr Code kTrackStart{0x245BA80u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53}, "track start"};
constexpr Code kIdName{0x4E66290u, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0xF9, 0xFD, 0x77, 0x2C, 0xB8}, "id to name"};
constexpr Code kIdRef{0x4DD3330u, {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xD6, 0x48, 0x8D, 0x54, 0x24}, "id to ref"};
constexpr Code kRefRecord{0x4DD3390u, {0x8D, 0x42, 0x02, 0x83, 0xF8, 0x03, 0x73, 0x03, 0x31, 0xC0, 0xC3, 0x0F}, "ref to record"};
constexpr Code kIdRecord{0x4E7E150u, {0x56, 0x48, 0x83, 0xEC, 0x40, 0x44, 0x88, 0x4C, 0x24, 0x28, 0x44, 0x89}, "id to record"};
constexpr Code kBagCheck{0xD6AEB0u, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x85, 0xD2}, "track pick"};
constexpr Code kAllocate{0x4F97130u, {0xBA, 0x10, 0x00, 0x00, 0x00, 0xE9, 0x36, 0x50, 0xE0, 0xFF, 0xCC, 0xCC}, "allocator"};
constexpr Code kSongText{0x4C0BBD0u, {0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x08}, "song text"};
constexpr Code kArtistText{0x4C0BD00u, {0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x08}, "artist text"};
constexpr std::array<const Code*, 13> kCode{&kVoiceStart, &kPump,     &kRingWrite, &kBlockGet, &kTrackStart,
                                            &kIdName,     &kIdRef,    &kRefRecord, &kIdRecord, &kBagCheck,
                                            &kAllocate,   &kSongText, &kArtistText};
constexpr u64 kTextLookup = 0x4FFE10u;
constexpr std::array<u8, 12> kTextLookupBytes{0x56, 0x48, 0x83, 0xEC, 0x20, 0x89, 0xC8, 0xF7, 0xD0, 0xA9, 0xFF, 0xFF};
constexpr u64 kStationOf = 0x4C08790u;
constexpr std::array<u8, 8> kStationOfBytes{0x56, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x89};

// Radio object
constexpr u32 kTiles = 0x8, kTileCount = 0x10, kTileRoom = 0x12, kTileBytes = 0x18;
constexpr u32 kList = 0x40, kCount = 0x840, kOnWheel = 0x964, kChanged = 0x978, kCurrent = 0xF60;
constexpr u32 kWheelRoom = 30; // the wheel mixes its slices up past this
// Station
constexpr u32 kStationBytes = 0x668, kSettings = 0x360, kTracks = 0x3B8, kBag = 0x3D0;
// Our station's block: the station, its settings, then zeros the game may read past them.
constexpr u32 kBlockBytes = 0x10000, kSettingsAt = 0x700, kSettingsMax = 0x400;
constexpr u32 kVault = 0x914C61B6u; // The Vault: its track table holds a single show, like ours

Log g_log = nullptr;
Broadcast* g_broadcast = nullptr;
u64 g_image = 0;
u8* g_station = nullptr; // set once the station is fully built
std::atomic<u64> g_station_address{0};

template <class... Args>
void say(const char* format, Args... args)
{
    char line[256];
    std::snprintf(line, sizeof line, format, args...);
    g_log(line);
}

template <class T>
void set(u8* at, T value) noexcept { std::memcpy(at, &value, sizeof(value)); }
template <class T>
T at(const u8* from) noexcept
{
    T value;
    std::memcpy(&value, from, sizeof(value));
    return value;
}

u8* allocate(std::size_t bytes) noexcept // the game's allocator: it frees some of these itself
{
    u8* const p = reinterpret_cast<u8*(__fastcall*)(std::size_t)>(g_image + kAllocate.rva)(bytes);
    if (p)
        std::memset(p, 0, bytes);
    return p;
}

// ---- records -------------------------------------------------------------------

constexpr u32 kShowCategory = 0x2BE42A81u, kOtherCategory = 0xF2E0DEB8u, kShowCategoryId = 0x002000B2u;
constexpr u32 kSong = 0xFF7Eu; // no song of the game has this number
constexpr u32 kRefBase = 0xFE000000u;

struct Part {
    u32 id, name, offset;
};
constexpr Part kTrackList{0x002FFE94u, 0x5C0570E1u, 0x200u};
constexpr Part kTrack{0x002FFE95u, 0x5C0570E0u, 0x240u};
constexpr Part kSound{0x002FFE96u, 0x5C0570DEu, 0x100u};
constexpr Part kWave{0x002FFE97u, 0x5C0570DFu, 0x119u};
constexpr std::array<Part, 4> kParts{kTrackList, kTrack, kSound, kWave}; // by id, from the first
constexpr u32 kShowAt = 0x300u;

u8* g_records = nullptr;

const Part* part(u32 id) noexcept
{
    const u32 i = id - kParts[0].id;
    return i < kParts.size() ? &kParts[i] : nullptr;
}

bool build_records() noexcept
{
    static constexpr std::array<u8, 0x2E> sound{
        0x08, 0x0B, 0x00, 0x01, 0x02, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xA8, 0xAA, 0xAA, 0x00, 0x00, 0x43,
        0x82, 0x4C, 0x00, 0x0C, 0x01, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x24,
        0xF2, 0xB3, 0x69, 0x00, 0x00, 0x02, 0x23, 0xB4, 0x12, 0x00, 0x24, 0xB4, 0x12, 0x00};
    g_records = game::zeroed(0x1000u);
    if (!g_records)
        return false;
    u8* p = g_records + kSound.offset;
    std::memcpy(p, sound.data(), sound.size());
    set(p + 0x15, kWave.id);
    set(p + 0x1B, static_cast<std::uint16_t>(kSong));
    p = g_records + kTrackList.offset;
    set(p, 0xAAAAAA02u), set(p + 4, 0xAAu), set(p + 8, 1u), set(p + 0xC, kTrack.id);
    p = g_records + kTrack.offset;
    set(p, 0xAAAAAA0Fu), set(p + 4, 0xAAu), set(p + 8, kTrack.name), set(p + 0xC, kSound.id);
    set(p + 0x10, 0xFFFFFFFFu);
    p = g_records + kShowAt;
    set(p, 0xAA800011u), set(p + 4, 0xAAu), set(p + 8, kShowCategoryId), set(p + 0x10, 0xA00u);
    set(p + 0x44, kTrackList.id);
    return true;
}

bool(__fastcall* o_id_name)(u32, u32*) = nullptr;
bool __fastcall id_name(u32 id, u32* name)
{
    const Part* const ours = part(id);
    if (!ours)
        return o_id_name(id, name);
    if (name)
        *name = ours->name;
    return true;
}

void(__fastcall* o_id_ref)(u32, u32*) = nullptr;
void __fastcall id_ref(u32 id, u32* ref)
{
    if (const Part* const ours = part(id))
        *ref = kRefBase | ours->offset;
    else
        o_id_ref(id, ref);
}

u8*(__fastcall* o_ref_record)(void*, u32) = nullptr;
u8* __fastcall ref_record(void* store, u32 ref)
{
    for (const Part& ours : kParts) {
        if (ref == (kRefBase | ours.offset))
            return g_records + ours.offset;
    }
    return o_ref_record(store, ref);
}

u8*(__fastcall* o_id_record)(void*, u32, u32, u8) = nullptr;
u8* __fastcall id_record(void* store, u32 id, u32 type, u8 flag)
{
    if (const Part* const ours = part(id))
        return g_records + ours->offset;
    return id == kTrack.name ? g_records + kTrack.offset : o_id_record(store, id, type, flag);
}

// ---- the song: a header and blocks of silence, never read from disk ---------------

constexpr u32 kBlocks = 165u, kBlockObject = 0xB0u, kBlockSamples = 0x2CA600u, kEverUsed = 0x100000u;
u8* g_song_blocks = nullptr; // the header's block object, then one per block

bool build_song() noexcept
{
    u8* const header = game::zeroed(0x6000u);
    u8* const block = game::zeroed(0x80000u);
    g_song_blocks = game::zeroed(kBlockObject * (kBlocks + 1u));
    if (!header || !block || !g_song_blocks)
        return false;
    static constexpr std::array<u32, 18> container{
        0x54414441u, 0xFF250001u, 0x00000002u, 0x00000048u, 0x00030000u, 0x04408737u,
        0x00000000u, 0xE38FAA84u, 0x60000000u, 0x29B3F224u, 0xC00002DCu, 0x48000001u,
        0x00002290u, 0x55524100u, 0x40000048u, 0xA3000029u, 0x000002F8u, 0xBD000000u};
    std::memcpy(header, container.data(), sizeof container);
    for (u32 i = 0; i < kBlocks; ++i)
        set(header + 0x48 + i * 4u, i * kBlockSamples);
    static constexpr std::array<u32, 7> format{kBlocks,     0x80000u,    1u,         0x09B3F224u,
                                               0x1CB0D940u, 0xBB80FF9Au, 0xFFFF020Bu};
    std::memcpy(header + 0x2DC, format.data(), sizeof format);

    u8* o = g_song_blocks;
    set(o, 0x00C00000u);
    set(o + 4, u64{0xFFFFFFFFu} << 32 | kSong);
    set(o + 0xC, 4u), set(o + 0x10, 0x80u), set(o + 0x18, 0x10u);
    for (const u32 size : {0x30u, 0x38u, 0x50u, 0x58u, 0x94u})
        set(o + size, 0x6000u);
    for (const u32 none : {0x20u, 0x70u, 0x80u, 0x84u})
        set(o + none, 0xFFFFFFFFu);
    set(o + 0x8C, kEverUsed);
    set(o + 0xA0, address(header));
    set(o + 0xA8, 0x080081FFu);

    set(block, 0xFFFFFFFFu), set(block + 4, 0xFEu), set(block + 0xC, kBlockSamples);
    for (u32 i = 0; i < 0xFEu; ++i)
        set(block + 0x18 + i * 4u, i * (kBlockSamples / 0xFEu));
    for (u32 b = 0; b < kBlocks; ++b) {
        o = g_song_blocks + kBlockObject * (b + 1u);
        set(o + 4, u64{b} << 32 | kSong);
        set(o + 0xC, 4u), set(o + 0x8C, kEverUsed), set(o + 0x90, 0x2290u), set(o + 0x98, 0x80000u);
        set(o + 0xA0, address(block));
    }
    return true;
}

void*(__fastcall* o_block_get)(void*, u64, u32, u32, u8) = nullptr;
void* __fastcall block_get(void* cache, u64 key, u32 a3, u32 a4, u8 priority)
{
    if (static_cast<u32>(key) != kSong)
        return o_block_get(cache, key, a3, a4, priority);
    const u32 block = static_cast<u32>(key >> 32);
    u8* const o = g_song_blocks + kBlockObject * (block == 0xFFFFFFFFu ? 0u : block % kBlocks + 1u);
    set(o + 0x8C, kEverUsed); // its user count never runs down, so the game never frees it
    return o;
}

// ---- the station's track table and shuffle bag, in memory the game can free ---------

constexpr u32 kBuckets = 11u;

struct Hashed { // {buckets, bucket count, node count} in a station
    u64 table;
    u32 buckets, pad, nodes, pad2;
};
static_assert(sizeof(Hashed) == 0x18);

u64 find_value(const Hashed& map, u32 key) noexcept
{
    if (!map.table || !map.buckets || map.buckets > 1024u)
        return 0u;
    u64 node = get<u64>(map.table + 8ull * (key % map.buckets));
    for (int i = 0; node && i < 64; ++i, node = get<u64>(node + 0x10)) {
        if (get<u32>(node) == key)
            return get<u64>(node + 8);
    }
    return 0u;
}

std::atomic<u64> g_table{0};
Hashed g_vault_table{}; // what the station had first, for the fallback
u64 g_show_extra = 0;
std::atomic<bool> g_use_vault_table{false};

void keep_table() noexcept
{
    u8* const tracks = g_station + kTracks;
    const auto now = at<Hashed>(tracks);
    if (g_use_vault_table.load() || (now.table && now.table == g_table.load() && now.nodes))
        return;
    if (!g_vault_table.table) {
        g_vault_table = now;
        if (const u64 value = find_value(now, kShowCategory))
            g_show_extra = get<u64>(get<u64>(value + 8) + 8);
    }
    u8* const buckets = allocate(8u * kBuckets);
    u8* const show_node = allocate(0x18u);
    u8* const other_node = allocate(0x18u);
    u8* const show_value = allocate(0x28u);
    u8* const other_value = allocate(0x28u);
    u8* const entry = allocate(0x10u);
    if (!buckets || !show_node || !other_node || !show_value || !other_value || !entry) {
        g_use_vault_table = true;
        say("no memory for the track table");
        return;
    }
    set(entry, address(g_records + kShowAt)), set(entry + 8, g_show_extra);
    set(show_value, 1u), set(show_value + 4, 1u), set(show_value + 8, address(entry));
    set(show_node, kShowCategory), set(show_node + 8, address(show_value));
    set(other_node, kOtherCategory), set(other_node + 8, address(other_value));
    static_assert(kShowCategory % kBuckets != kOtherCategory % kBuckets);
    set(buckets + 8 * (kShowCategory % kBuckets), address(show_node));
    set(buckets + 8 * (kOtherCategory % kBuckets), address(other_node));
    set(tracks + 8, kBuckets), set(tracks + 0x10, 2u);
    set(tracks, address(buckets));
    const bool again = g_table.exchange(address(buckets)) != 0u;
    say("the station has its own track table%s", again ? " again" : "");
}

std::atomic<bool> g_bag_busy{false};
u64 g_bag = 0, g_shared_bag = 0;
bool g_bag_failed = false;

// The copied station shares its bag of played tracks with the original: gives
// ours a copy. On the thread that picks tracks.
void own_bag(u8* station) noexcept
{
    const auto shared = at<Hashed>(station + kBag);
    if (g_bag_failed || !shared.table || shared.table == g_bag || (g_bag && shared.table != g_shared_bag) ||
        g_bag_busy.exchange(true))
        return;
    const auto copy = [&]() noexcept -> bool {
        std::array<u8, 0x68> value{};
        const u64 from = find_value(shared, kShowCategory);
        if (!from || !game::read(from, value.data(), value.size()))
            return false;
        const u32 slots = at<u32>(&value[4]), ring = at<u32>(&value[0x10]);
        const u32 used_room = at<u32>(&value[0x28]), used = at<u32>(&value[0x2C]);
        const u64 storage = at<u64>(&value[8]), ring_at = at<u64>(&value[0x20]), used_at = at<u64>(&value[0x30]);
        if (!slots || slots > 256u || !storage || ring > slots || (ring && !ring_at) || used > used_room ||
            used_room > 256u || (used_room && !used_at) || at<u32>(&value[0x38]) != kShowCategory)
            return false;
        u8* const new_storage = allocate(slots * 0x10u);
        u8* const new_ring = ring ? allocate(ring * 8u) : nullptr;
        u8* const new_used = used_room ? allocate(used_room * 8u) : nullptr;
        u8* const new_value = allocate(value.size());
        u8* const node = allocate(0x18u);
        u8* const buckets = allocate(8u * kBuckets);
        if (!new_storage || (ring && !new_ring) || (used_room && !new_used) || !new_value || !node || !buckets ||
            !game::read(storage, new_storage, slots * 0x10u))
            return false;
        const auto slot_pointers = [&](u64 source, u8* into, u32 count) noexcept {
            for (u32 i = 0; i < count; ++i) {
                u64 p = get<u64>(source + 8ull * i);
                if (p && (p < storage || p >= storage + slots * 0x10ull))
                    return false;
                if (p)
                    p = address(new_storage) + (p - storage);
                set(into + 8ull * i, p);
            }
            return true;
        };
        if (!slot_pointers(ring_at, new_ring, ring) || !slot_pointers(used_at, new_used, used))
            return false;
        std::memcpy(new_value, value.data(), value.size());
        set(new_value + 8, address(new_storage));
        set(new_value + 0x20, address(new_ring));
        set(new_value + 0x30, address(new_used));
        set(node, kShowCategory), set(node + 8, address(new_value));
        set(buckets + 8 * (kShowCategory % kBuckets), address(node));
        set(station + kBag + 8, kBuckets), set(station + kBag + 0x10, 1u);
        set(station + kBag, address(buckets));
        g_shared_bag = shared.table;
        g_bag = address(buckets);
        return true;
    };
    g_bag_failed = !copy();
    say(g_bag_failed ? "the shuffle bag is not as expected; sharing it" : "the station has its own shuffle bag");
    g_bag_busy = false;
}

void*(__fastcall* o_bag_check)(void*, u8*) = nullptr;
void* __fastcall bag_check(void* station, u8* track)
{
    if (station && address(station) == g_station_address.load())
        own_bag(static_cast<u8*>(station));
    return o_bag_check(station, track);
}

u64(__fastcall* o_track_start)(void*, u64, u64, u64, u64, u64, u64, u64) = nullptr;
u64 __fastcall track_start(void* player, u64 sound, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8)
{
    const u64 ours = g_station_address.load();
    const u64 p = address(player);
    if (ours && get<u64>(p) == g_image + kPlayerClass && get<u64>(get<u64>(p + 0x78)) == ours) {
        static std::atomic<int> logged{0};
        if (logged++ < 6)
            say("the station's track starts (sound %08X)", static_cast<u32>(sound));
        // The game restarting our track over and over: go back to The Vault's table.
        static std::atomic<ULONGLONG> starts[20];
        static std::atomic<u32> next{0};
        const ULONGLONG now = ::GetTickCount64();
        const ULONGLONG before = starts[next++ % 20u].exchange(now);
        if (before && now - before < 3000u && !g_use_vault_table.exchange(true)) {
            set(g_station + kTracks + 8, g_vault_table.buckets);
            set(g_station + kTracks + 0x10, g_vault_table.nodes);
            set(g_station + kTracks, g_vault_table.table);
            say("the track kept restarting; using The Vault's track table");
        }
        // Whatever track that table gives, the sound stays ours.
        sound = kSound.id;
    }
    return o_track_start(player, sound, a3, a4, a5, a6, a7, a8);
}

// ---- the decoder ---------------------------------------------------------------

struct Voice {
    std::atomic<u64> decoder{0};
    u8* voice = nullptr;
    u32 length = 0; // samples; the game ends the voice when its position gets there
    Broadcast::Listener listener;
};
std::array<Voice, 32> g_voices;
std::atomic<u32> g_next_voice{0};
std::atomic<ULONGLONG> g_last_heard{0};
std::array<u64, 64> g_decoder_methods{}; // [0] the class info, then the methods
u64(__fastcall* o_destroy)(void*, void*, void*, void*) = nullptr;

Voice* voice_of(u64 decoder) noexcept
{
    const auto found = std::find_if(g_voices.begin(), g_voices.end(),
                                    [decoder](const Voice& v) { return v.decoder.load() == decoder; });
    return found != g_voices.end() ? &*found : nullptr;
}

u64 __fastcall destroy(void* decoder, void* a2, void* a3, void* a4)
{
    if (Voice* const v = voice_of(address(decoder)))
        v->decoder = 0u;
    return o_destroy(decoder, a2, a3, a4);
}

u64 __fastcall pump(void* decoder, void*, void*, void*)
{
    Voice* const v = voice_of(address(decoder));
    if (!v)
        return 0u;
    const ULONGLONG now = ::GetTickCount64();
    g_last_heard = now;
    // Nothing is read from the song, so its position only counts: back by half of it before the end.
    const u32 position = get<u32>(address(v->voice) + 0xAC);
    const u32 half = v->length / 2u / kBlockSamples * kBlockSamples;
    if (half && position > half && u64{position} + 96000u * 20u >= v->length)
        put(address(v->voice) + 0xAC, position - half);

    u8* const ring = static_cast<u8*>(decoder) + 0x100;
    const auto room = at<std::int32_t>(ring + 0xC);
    const auto state = at<u64>(ring + 0x38);
    if (!state || room <= 0)
        return 0u;
    const std::int32_t space = (room - get<std::int32_t>(state + 8) - 0x400) & ~3;
    if (space <= 0)
        return 0u;
    std::array<std::int16_t, 0x5A00 / 2> samples;
    const std::size_t frames = std::min<std::size_t>(static_cast<std::size_t>(space) / 4u, samples.size() / 2u);
    const std::size_t got = g_broadcast->read(v->listener, samples.data(), frames, now);
    if (got)
        reinterpret_cast<u32(__fastcall*)(void*, const void*, u32, u32, u8)>(g_image + kRingWrite.rva)(
            ring, samples.data(), static_cast<u32>(got * 4u), 0u, 1u);
    return 0u;
}

u64(__fastcall* o_voice_start)(void*, void*, void*, void*) = nullptr;
u64 __fastcall voice_start(void* started, void* a2, void* a3, void* a4)
{
    const u64 result = o_voice_start(started, a2, a3, a4);
    if (!started)
        return result;
    u8* const voice = static_cast<u8*>(started);
    const auto decoder = at<u64>(voice + 0x60);
    const auto slot_number = at<std::uint16_t>(voice + 0x68);
    const bool streamed = at<u32>(voice + 0x114) >> 27 & 1u;
    const u64 slots = get<u64>(g_image + kWaveSlots);
    if (!decoder || !streamed || slot_number == 0xFFFFu || !slots)
        return result;
    const u64 slot = slots + u64{slot_number} * 0x868u;
    if (get<u32>(get<u64>(slot + 0xC0) + 4) != kSong)
        return result;
    if (get<u64>(decoder) != g_image + kDecoderClass) {
        say("the station's voice has an unknown decoder; it stays silent");
        return result;
    }
    Voice& v = g_voices[g_next_voice++ % g_voices.size()];
    v.decoder = 0u;
    v.voice = voice;
    v.length = get<u32>(get<u64>(slot + 0xD0) + 0x10);
    v.listener = {};
    v.decoder = decoder;
    set(reinterpret_cast<u8*>(decoder), address(&g_decoder_methods[1]));
    static std::atomic<int> logged{0};
    if (logged++ < 6)
        say("a radio plays the broadcast");
    return result;
}

bool build_decoder() noexcept
{
    const u64 methods = g_image + kDecoderClass;
    if (get<u64>(methods + 5 * 8) != g_image + kPump.rva ||
        !game::read(methods - 8, g_decoder_methods.data(), sizeof g_decoder_methods))
        return false;
    o_destroy = reinterpret_cast<decltype(o_destroy)>(g_decoder_methods[1]);
    g_decoder_methods[1] = address(reinterpret_cast<void*>(&destroy));
    g_decoder_methods[1 + 5] = address(reinterpret_cast<void*>(&pump));
    return true;
}

// ---- text ----------------------------------------------------------------------

// The game's text object: a class pointer and the text. Two buffers, so a
// lookup on another thread sees the old text or the new, never half of one.
struct Text {
    u64 object[2]{};
    std::atomic<u32> label{0};
    int shown = 0;
    alignas(8) u8 buffers[2][0x400]{};
};
Text g_name, g_title, g_artist;
std::atomic<u64> g_model{0};
bool g_wide = false; // UTF-16 text, else UTF-8

void write_text(Text& text, const std::string& value) noexcept
{
    const int next = text.shown ^ 1;
    u8* const into = text.buffers[next];
    std::memset(into, 0, sizeof text.buffers[next]);
    std::size_t size = std::min<std::size_t>(value.size(), 0x1FEu);
    while (size < value.size() && size > 0u && (static_cast<u8>(value[size]) & 0xC0u) == 0x80u)
        --size; // whole characters
    if (g_wide)
        ::MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(size), reinterpret_cast<wchar_t*>(into), 0x1FF);
    else
        std::memcpy(into, value.data(), size);
    ::InterlockedExchange64(reinterpret_cast<volatile LONG64*>(&text.object[1]), static_cast<LONG64>(address(into)));
    text.shown = next;
}

void*(__fastcall* o_text)(u32, u32) = nullptr;
void* __fastcall text_lookup(u32 dictionary, u32 label)
{
    for (Text* const ours : {&g_name, &g_title, &g_artist}) {
        if (label && ours->label.load(std::memory_order_acquire) == label)
            return ours->object;
    }
    void* const found = o_text(dictionary, label);
    if (label == kModelLabel && found)
        g_model.store(address(found));
    return found;
}

using LineFn = u32 __fastcall(const u64*);
LineFn* o_song_text = nullptr;
LineFn* o_artist_text = nullptr;

u32 line(LineFn* original, const u64* entity, const Text& ours)
{
    const u32 stock = original(entity);
    if (!entity)
        return stock;
    u32 station = 0u;
    reinterpret_cast<void(__fastcall*)(u32*, const u64*)>(g_image + kStationOf)(&station, entity);
    return station == kStation ? ours.label.load(std::memory_order_acquire) : stock;
}
u32 __fastcall song_text(const u64* entity) { return line(o_song_text, entity, g_title); }
u32 __fastcall artist_text(const u64* entity) { return line(o_artist_text, entity, g_artist); }

// ---- the wheel -----------------------------------------------------------------

u32 hash_of(u64 station) noexcept { return get<u32>(get<u64>(station + kSettings) + 8); }

// A copy of the stock station `model`: idle, without genre, with The Vault's tracks.
bool build_station(u64 model, std::span<const u64> stations)
{
    u8* const s = game::zeroed(kBlockBytes);
    if (!s || !game::read(model, s, kStationBytes))
        return false;
    for (u32 i = 0; i + 8 <= kStationBytes; i += 8) {
        if (const auto p = at<u64>(s + i); p >= model && p < model + kStationBytes)
            set(s + i, address(s) + (p - model)); // points into itself
    }
    const auto clear = [s](u32 from, u32 bytes) { std::memset(s + from, 0, bytes); };
    clear(0x14, 4), clear(0x20, 0x100);
    set(s + 0x120, 10u), clear(0x124, 0xC);
    set(s + 0x330, u64{0xFFFFFFFFu}), clear(0x338, 4), set(s + 0x340, u64{0x7F}), set(s + 0x348, u64{0x7F});
    clear(0x350, 0x10), clear(0x368, 0x38);
    set(s + 0x3A0, -1.0);
    clear(0x3E7, 0x60A - 0x3E7);
    set(s + 0x61C, 0xFFFFFFFFu);
    for (const u64 other : stations) {
        if (other != model && hash_of(other) == kVault) {
            const auto tracks = get<Hashed>(other + kTracks);
            if (tracks.table && tracks.buckets)
                set(s + kTracks, tracks);
        }
    }
    u8* const settings = s + kSettingsAt;
    const u64 from = get<u64>(model + kSettings);
    std::array<u8, kSettingsMax> stock{};
    if (!from || !game::read(from, stock.data(), stock.size()))
        return false;
    u32 size = kSettingsMax; // up to the next record
    for (u32 i = 12; i + 5 <= kSettingsMax; ++i) {
        if (stock[i] == 0x10 && stock[i + 2] == 0xA0 && stock[i + 3] == 0xAA && stock[i + 4] == 0xAA) {
            size = i;
            break;
        }
    }
    std::memcpy(settings, stock.data(), std::min(size, 0x38u)); // the rest is its track lists
    set(settings + 8, kStation);
    set(s + kSettings, address(settings));
    g_station = s;
    g_station_address = address(s);
    return true;
}

// The station's label and picture in the radio's table.
bool put_tile(u64 radio, u64 logo) noexcept
{
    const u64 tiles = get<u64>(radio + kTiles);
    const u32 count = get<std::uint16_t>(radio + kTileCount), room = get<std::uint16_t>(radio + kTileRoom);
    if (!tiles || !count || count > 200u)
        return false;
    struct Tile {
        u32 station, label;
        u64 picture, unused;
    };
    static_assert(sizeof(Tile) == kTileBytes);
    u32 ours = count;
    for (u32 i = 0; i < count; ++i) {
        const Tile tile = get<Tile>(tiles + i * kTileBytes);
        if (tile.station == kStation)
            ours = i;
        else if (!logo && tile.station == kVault)
            logo = tile.picture;
    }
    const Tile tile{kStation, kStation, logo, 0u};
    if (ours < count || (room > count && room < 1024u))
        return put(tiles + ours * kTileBytes, tile) &&
               (ours < count || put(radio + kTileCount, static_cast<std::uint16_t>(count + 1u)));
    static u8* const bigger = game::zeroed(0x4000u); // no room: a table of our own. The old one stays allocated.
    if (!bigger || tiles == address(bigger) || !game::read(tiles, bigger, count * kTileBytes))
        return false;
    std::memcpy(bigger + count * kTileBytes, &tile, sizeof tile);
    const auto one_more = static_cast<std::uint16_t>(count + 1u);
    return put(radio + kTiles, address(bigger)) && put(radio + kTileCount, one_more) && put(radio + kTileRoom, one_more);
}

} // namespace

State install(Log log, Broadcast& broadcast)
{
    static State state = State::waiting;
    g_log = log;
    if (state != State::waiting)
        return state;
    g_image = game::image();
    if (!g_image)
        return state;
    state = State::failed;
    // Everything is checked before anything is touched.
    for (const Code* const code : kCode) {
        if (!game::matches(g_image + code->rva, code->bytes)) {
            say("the game's %s code is not as expected (another game version, or Custom Radio is installed too)",
                code->name);
            return state;
        }
    }
    const u8 first = get<u8>(g_image + kTextLookup); // a translation mod may have its own hook here: ours goes on top
    const bool hooked = first == 0xE9u || first == 0xFFu || get<std::uint16_t>(g_image + kTextLookup) == 0xB848u;
    if ((!hooked && !game::matches(g_image + kTextLookup, kTextLookupBytes)) ||
        !game::matches(g_image + kStationOf, kStationOfBytes) ||
        get<u64>(g_image + kPlayerClass) != g_image + kPlayerFirst || !build_decoder()) {
        say("the game's radio classes are not as expected");
        return state;
    }
    if (!build_records() || !build_song()) {
        say("no memory for the station's records");
        return state;
    }
    g_broadcast = &broadcast;
    game::keep_loaded();
    // The song and its decoder first: once the records answer, everything behind them works.
    if (!game::hook(g_image + kBlockGet.rva, &block_get, o_block_get) ||
        !game::hook(g_image + kVoiceStart.rva, &voice_start, o_voice_start) ||
        !game::hook(g_image + kIdName.rva, &id_name, o_id_name) ||
        !game::hook(g_image + kIdRef.rva, &id_ref, o_id_ref) ||
        !game::hook(g_image + kRefRecord.rva, &ref_record, o_ref_record) ||
        !game::hook(g_image + kIdRecord.rva, &id_record, o_id_record) ||
        !game::hook(g_image + kBagCheck.rva, &bag_check, o_bag_check) ||
        !game::hook(g_image + kTrackStart.rva, &track_start, o_track_start) ||
        !game::hook(g_image + kTextLookup, &text_lookup, o_text) ||
        !game::hook(g_image + kSongText.rva, &song_text, o_song_text) ||
        !game::hook(g_image + kArtistText.rva, &artist_text, o_artist_text)) {
        say("could not hook the game's radio");
        return state;
    }
    say("the game's radio is hooked");
    return state = State::ready;
}

State name(const std::string& text)
{
    if (g_name.label.load())
        return State::ready;
    const u64 model = g_model.load();
    if (!model)
        return State::waiting;
    const u64 type = get<u64>(model);
    std::array<u8, 4> sample{};
    if (type < g_image || type >= g_image + 0x10000000u || !game::read(get<u64>(model + 8), sample.data(), sample.size())) {
        say("the game's text is not as expected");
        return State::failed;
    }
    g_wide = sample[0] && !sample[1] && sample[2] && !sample[3];
    for (Text* const ours : {&g_name, &g_title, &g_artist}) {
        ours->object[0] = type;
        write_text(*ours, ours == &g_name ? text : std::string{});
    }
    g_name.label.store(kStation, std::memory_order_release);
    return State::ready;
}

State keep_on_wheel(u64 logo)
{
    const u64 radio = get<u64>(g_image + kRadio);
    const u32 count = get<u32>(radio + kCount), wheel = get<u32>(radio + kOnWheel);
    std::array<u64, 256> list{};
    if (!radio || count < 100u || !game::read(radio + kList, list.data(), sizeof list))
        return State::waiting; // still loading
    if (count > 250u || wheel < 10u || wheel > count) {
        say("the wheel is not as expected (%u stations, %u shown)", count, wheel);
        return State::failed;
    }
    const std::span<const u64> stations(list.data(), count);
    if (g_station) {
        const auto found = std::find(stations.begin(), stations.end(), address(g_station));
        if (found != stations.end()) // past the wheel: the game hid it, as it does with stock stations
            return found - stations.begin() < static_cast<std::ptrdiff_t>(wheel) ? State::ready : State::waiting;
    }
    if (wheel >= kWheelRoom) {
        say("no room on the wheel (%u stations)", wheel);
        return State::failed;
    }
    if (!g_station) {
        const u64 current = get<u64>(radio + kCurrent);
        const auto model = std::find_if(stations.begin() + 1, stations.begin() + wheel, [current](u64 s) {
            return s && s != current && get<u64>(s) == s && get<u64>(s + 0x18) == s + 0x20 &&
                   get<u64>(s + 0x190) == s + 0x198 && get<u64>(s + 0x268) == s + 0x270;
        });
        if (model == stations.begin() + wheel || !build_station(*model, stations)) {
            say("no stock station to copy");
            return State::failed;
        }
        tick();
    }
    // The tile first, so the wheel never shows a station without a name. Then
    // after the stock stations; the hidden ones behind them move up one.
    if (!put_tile(radio, logo) || !game::write(radio + kList + 8ull * (wheel + 1u), &list[wheel], 8u * (count - wheel)) ||
        !put(radio + kCount, count + 1u) || !put(radio + kList + 8ull * wheel, address(g_station)) ||
        !put(radio + kOnWheel, wheel + 1u) || !put(radio + kChanged, u8{1})) {
        say("could not add the station to the wheel");
        return State::failed;
    }
    say("the station is on the wheel, after %u stock stations", wheel);
    return State::ready;
}

void tick()
{
    if (g_station)
        keep_table();
}

void song(const std::string& title, const std::string& artist)
{
    static u32 id = 9900000u; // a new label for every song, so the wheel never keeps an old line
    ++id;
    const auto show = [](Text& text, const std::string& value, char kind) {
        if (!value.empty())
            write_text(text, value);
        const u32 label = value.empty() ? 0u : joaat(std::to_string(id) + kind);
        text.label.store(label, std::memory_order_release);
    };
    show(g_title, title, 'S');
    show(g_artist, artist, 'A');
}

bool heard(std::uint32_t ms) noexcept
{
    const ULONGLONG last = g_last_heard.load();
    return last && ::GetTickCount64() - last < ms;
}

} // namespace top2000::native
