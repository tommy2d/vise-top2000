// SPDX-License-Identifier: GPL-3.0-or-later
#include "broadcast.hpp"
#include "chart.hpp"
#include "icy_stream.hpp"
#include "mp3_stream.hpp"
#include "radio_logic.hpp"
#include "tv/hls.hpp"
#include "tv/picture.hpp"

#include <array>
#include <cstdio>

namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

// On its own: inside the next one, Visual Studio 2022 (14.37) with /O2 mixes up the addresses.
void check_media_playlist()
{
    using namespace top2000::tv;
    const auto list = read_media_playlist("#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:41\n#EXTINF:5.76,\na.ts\n\n#EXTINF:5.76,\nb.ts", "http://h/v/l");
    check(list.first == 41u && list.end() == 43u && list.find(42) && *list.find(42) == "http://h/v/b.ts" && !list.find(43) &&
              !list.find(40),
          "media playlist");
}

void check_television()
{
    using namespace top2000::tv;
    check(absolute_url("https://a.nl/b/c.m3u8?x=/y/z", "d.ts?q") == "https://a.nl/b/d.ts?q" &&
              absolute_url("https://a.nl/b/c", "/d") == "https://a.nl/d" &&
              absolute_url("https://a.nl/b", "http://e/f") == "http://e/f" && absolute_url("https://a.nl", "b") == "https://a.nl/b",
          "links in a playlist");

    const std::string master =
        "#EXTM3U\r\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"hi\",NAME=\"a,URI=x\",URI=\"hi.m3u8\"\r\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"lo\",URI=\"lo.m3u8\"\r\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=1,CODECS=\"mp4a.40.2,avc1.64001F\",RESOLUTION=1280x720,AUDIO=\"hi\"\r\n720.m3u8\r\n"
        "#EXT-X-STREAM-INF:CODECS=\"avc1.64001F\",RESOLUTION=854x480,AUDIO=\"lo\"\r\n480.m3u8\r\n"
        "#EXT-X-STREAM-INF:CODECS=\"hvc1.1\",RESOLUTION=960x540,AUDIO=\"lo\"\r\n540.m3u8\r\n"
        "#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2\",AUDIO=\"lo\"\r\nsound.m3u8\r\n"
        "#EXT-X-STREAM-INF:CODECS=\"avc1.640028\",RESOLUTION=1920x1080,AUDIO=\"hi\"\r\n1080.m3u8\r\n";
    const auto chosen = [&](int height) {
        const auto v = choose_variant(master, "http://h/m", height);
        return v ? v->video + " " + v->audio : "";
    };
    check(chosen(720) == "http://h/720.m3u8 http://h/hi.m3u8" && chosen(1080).starts_with("http://h/1080") &&
              chosen(600) == "http://h/480.m3u8 http://h/lo.m3u8" && chosen(100) == chosen(600),
          "quality");
    check(!choose_variant("#EXT-X-STREAM-INF:CODECS=\"avc1\",RESOLUTION=1x1\nv", "http://h/m", 720) &&
              !choose_variant("<html>", "http://h/m", 720),
          "no variant without sound");

    check(pts_since(5, (std::int64_t{1} << 33) - 5) == 10 && pts_since(3, 7) == -4, "timestamps start over");

    // Two pictures in a transport stream: tables, a stuffed packet, a lost start.
    std::vector<std::uint8_t> ts;
    const auto packet = [&](int pid, bool starts, std::vector<std::uint8_t> body) {
        std::vector<std::uint8_t> p{0x47, static_cast<std::uint8_t>((starts ? 0x40 : 0) | pid >> 8),
                                    static_cast<std::uint8_t>(pid), 0x10};
        if (const std::size_t left = 184u - body.size(); left > 0u) {
            p[3] = 0x30;
            p.push_back(static_cast<std::uint8_t>(left - 1u));
            p.resize(4u + left, 0xFF);
        }
        p.insert(p.end(), body.begin(), body.end());
        ts.insert(ts.end(), p.begin(), p.end());
    };
    packet(0x100, false, {9, 9, 9}); // before the tables
    packet(0, true, {0, 0, 0xB0, 13, 0, 1, 0xC1, 0, 0, 0, 1, 0xE0, 0x50, 1, 2, 3, 4});
    packet(0x50, true, {0, 2, 0xB0, 23, 0, 1, 0xC1, 0, 0, 0xE1, 0, 0xF0, 0, 0x0F, 0xE1, 1, 0xF0, 0, 0x1B, 0xE1, 0, 0xF0, 0, 1, 2, 3, 4});
    packet(0x100, false, {8, 8});
    packet(0x100, true, {0, 0, 1, 0xE0, 0, 0, 0x80, 0x80, 5, 0x21, 0, 5, 0xBF, 0x21, 1, 2, 3}); // 90000
    packet(0x101, true, {0, 0, 1, 0xC0, 0, 0, 0x80, 0, 0, 7});
    packet(0x100, false, std::vector<std::uint8_t>(184u, 4));
    packet(0x100, true, {0, 0, 1, 0xE0, 0, 0, 0x80, 0, 0, 5});
    ts.resize(ts.size() + 100u, 0x47); // a cut packet
    const auto units = h264_of_ts(ts);
    check(units.size() == 2u && units[0].pts == 90000 && units[0].data.size() == 187u && units[0].data[2] == 3u &&
              units[1].pts == kNoPts && units[1].data == std::vector<std::uint8_t>{5},
          "pictures from a transport stream");
    for (std::size_t i = 0; i < ts.size(); ++i) { // damaged in any place: must not read outside
        auto bad = ts;
        bad[i] ^= 0xFFu;
        (void)h264_of_ts(bad);
        (void)h264_of_ts(Bytes(ts).first(i));
    }

    std::vector<std::uint8_t> aac{'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0};
    const std::string owner = "xPRIVcom.apple.streaming.transportStreamTimestamp";
    aac.insert(aac.end(), owner.begin(), owner.end());
    for (const int byte : {0, 0, 0, 0, 1, 0xB2, 0x94, 0xEC, 0x40})
        aac.push_back(static_cast<std::uint8_t>(byte));
    aac[9] = static_cast<std::uint8_t>(aac.size() - 10u);
    for (int i = 0; i < 2; ++i) // 48 kHz, stereo, 3 bytes each
        for (const int byte : {0xFF, 0xF1, 0x4C, 0x80, 1, 0x5F, 0xFC, 1, 2, 3 + i})
            aac.push_back(static_cast<std::uint8_t>(byte));
    aac.push_back(0xFF);
    const AacSegment sound = aac_of_segment(aac);
    check(sound.pts == 0x1B294EC40 && sound.rate == 48000 && sound.channels == 2 && sound.frames.size() == 2u &&
              sound.frames[1].size() == 3u && sound.frames[1][2] == 4u && sound.config[0] == 0x11u && sound.config[1] == 0x90u,
          "sound with its time");
    for (std::size_t i = 0; i < aac.size(); ++i) {
        auto bad = aac;
        bad[i] ^= 0xFFu;
        (void)aac_of_segment(bad);
        (void)aac_of_segment(Bytes(aac).first(i));
    }

    // Left white, right pure red (BT.709, video range).
    const std::vector<std::uint8_t> nv12{235, 235, 63, 63, 235, 235, 63, 63, 128, 128, 102, 240};
    std::vector<std::uint8_t> pixels(4u * 40u, 0xAA);
    PictureWriter writer;
    writer.write(nv12.data(), 4, 2, pixels.data(), 40u, 8, 4, false, false);
    const auto near_to = [&](std::size_t at, int r, int g, int b) {
        return std::abs(pixels[at] - r) < 4 && std::abs(pixels[at + 1u] - g) < 4 && std::abs(pixels[at + 2u] - b) < 4 &&
               pixels[at + 3u] == 255u;
    };
    check(near_to(0u, 255, 255, 255) && near_to(120u, 255, 255, 255) && near_to(28u, 255, 0, 0) && pixels[32] == 0xAA,
          "colours");
    writer.write(nv12.data(), 4, 2, pixels.data(), 40u, 8, 4, true, false);
    check(near_to(28u, 0, 0, 255), "blue first");
}
} // namespace

int main()
{
    check_media_playlist();
    check_television();
    using namespace top2000;

    const Settings defaults = parse_settings("");
    check(defaults.label == "NPO Radio 2 Top 2000" && defaults.linger_seconds == 120u, "defaults");
    const Settings s = parse_settings("\xEF\xBB\xBF; note\r\n[radio]\r\nurl = http://a/b?c=d\r\nvolume=0.25\r\n"
                                      "label =  Two \r\nlinger_seconds = 9999999\r\ntile =\r\n");
    check(s.url == "http://a/b?c=d", "url keeps its own '='");
    check(s.volume == 0.25f && s.label == "Two" && s.tile.empty(), "values are trimmed");
    check(s.linger_seconds == 3600u, "linger is capped");
    const Settings bad = parse_settings("url = file:///c:/x\nvolume = loud\nlinger_seconds = -4\nlabel =\nvolume");
    check(bad.url == defaults.url && bad.volume == 0.8f && bad.linger_seconds == 120u && bad.label == defaults.label,
          "bad values keep the defaults");
    check(parse_settings("volume = 7").volume == 1.0f && parse_settings("volume = nan").volume == 0.8f,
          "volume is bounded");

    const std::array<std::uint32_t, 3> before{1u, 2u, 3u};
    check(changed_station(before, std::array<std::uint32_t, 3>{1u, 9u, 3u}) == 9u, "the swapped slot is ours");
    check(changed_station(before, before) == 0u, "no change, no station");
    check(changed_station(before, std::array<std::uint32_t, 3>{8u, 9u, 3u}) == 0u, "two changes are ambiguous");
    check(changed_station(before, std::array<std::uint32_t, 2>{1u, 2u}) == 0u, "sizes must match");

    check(ramp(0.0f, 1.0f, 125.0f) == 0.5f && ramp(0.9f, 1.0f, 125.0f) == 1.0f, "ramp up");
    check(ramp(1.0f, 0.0f, 125.0f) == 0.5f && ramp(0.1f, 0.0f, 125.0f) == 0.0f, "ramp down");

    // Silent MPEG-1 layer III, 128 kbit/s, 44.1 kHz stereo, joined mid-junk.
    std::vector<std::uint8_t> bytes(100u, 0x55u);
    for (int i = 0; i < 100; ++i) {
        std::vector<std::uint8_t> frame(417u, 0u);
        frame[0] = 0xFFu;
        frame[1] = 0xFBu;
        frame[2] = 0x90u;
        bytes.insert(bytes.end(), frame.begin(), frame.end());
    }
    Mp3Stream mp3;
    Pcm pcm;
    int frames = 0;
    for (std::size_t at = 0; at < bytes.size(); at += 1000u) {
        mp3.push(std::span(bytes).subspan(at, std::min<std::size_t>(1000u, bytes.size() - at)));
        while (mp3.next(pcm)) {
            ++frames;
            check(pcm.rate == 44100u && pcm.channels == 2u && pcm.samples.size() == 2304u, "frame format");
        }
    }
    check(frames > 55 && frames < 65, "frames decode as bytes arrive, less the look-ahead");
    mp3.reset();
    mp3.push(std::vector<std::uint8_t>(40000u, 0x55u));
    check(!mp3.next(pcm), "junk gives no sound");

    check(parse_title("StreamTitle='Guns N' Roses - Don't Cry';StreamUrl='x';\0\0") == "Guns N' Roses - Don't Cry",
          "apostrophes stay");
    check(parse_title("StreamTitle='';") == "" && !parse_title("StreamUrl='x';") && !parse_title("StreamTitle='cut"),
          "empty, absent and cut titles");
    check(clean_title("Beyonc\xC3\xA9") == "Beyonc\xC3\xA9" && clean_title("Beyonc\xE9") == "Beyonc\xC3\xA9",
          "UTF-8 is kept, Latin-1 is converted");
    check(clean_title(" ~r~A\n<b>B ") == "rAbB", "markup and control characters go");
    std::string accents;
    for (int i = 0; i < 200; ++i)
        accents += "\xC3\xA9";
    check(clean_title(accents).size() == 254u, "long titles are cut between characters");

    // Two intervals of 100 audio bytes: one title, one empty block. Any read size gives the same.
    std::vector<std::uint8_t> wire(100u, 1u);
    std::string block = "StreamTitle='A - B';";
    block.resize(32u);
    wire.push_back(2u);
    wire.insert(wire.end(), block.begin(), block.end());
    wire.insert(wire.end(), 100u, 1u);
    wire.push_back(0u);
    wire.insert(wire.end(), 50u, 1u);
    for (const std::size_t step : {1u, 7u, 100u, 101u, 1000u}) {
        IcyStream icy(100u);
        std::vector<std::uint8_t> audio;
        std::size_t total = 0u;
        int titles = 0;
        for (std::size_t at = 0; at < wire.size(); at += step) {
            const auto title = icy.split(std::span(wire).subspan(at, std::min(step, wire.size() - at)), audio);
            titles += title == "A - B" ? 1 : 0;
            total += audio.size();
            check(std::ranges::count(audio, 1u) == static_cast<std::ptrdiff_t>(audio.size()), "audio only");
        }
        check(total == 250u && titles == 1, "titles are lifted out of the audio");
    }
    IcyStream plain(0u);
    std::vector<std::uint8_t> same;
    check(!plain.split(wire, same) && same == wire, "a stream without titles passes through");
    check(defaults.always_connected && !parse_settings("always_connected = false").always_connected,
          "always_connected");
    check(!parse_settings("show_titles = false").show_titles && parse_settings("show_titles = x").show_titles,
          "show_titles");

    check(split_song("Queen - Bohemian Rhapsody").artist == "Queen" &&
              split_song("a - b - c").title == "b - c" && split_song("News").title == "News",
          "songs split at the first dash");
    check(defaults.native && !parse_settings("native = false").native && parse_settings("boost_db = 99").boost_db == 18.0f,
          "native settings");

    // Each frame's left sample counts up, so a listener's place shows in what it hears.
    Broadcast cast;
    const auto second = [&cast](int n) {
        std::vector<std::int16_t> pcm2(48000u * 2u);
        for (std::size_t i = 0; i < 48000u; ++i)
            pcm2[i * 2u] = static_cast<std::int16_t>((static_cast<std::size_t>(n) * 48000u + i) / 48u);
        cast.push(pcm2, 2u, 48000u);
    };
    std::array<std::int16_t, 9600> heard{};
    Broadcast::Listener car, shop;
    second(0);
    check(cast.read(car, heard.data(), 4800u, 1000u) == 0u, "nothing before enough is buffered");
    for (int n = 1; n < 8; ++n)
        second(n);
    check(cast.read(car, heard.data(), 4800u, 1000u) == 4800u && heard[0] <= 1, "plays from the start of the buffer");
    check(cast.read(car, heard.data(), 480u, 1100u) == 480u && std::abs(heard[0] - 100) <= 1, "and goes on from there");
    check(cast.read(shop, heard.data(), 480u, 3000u) == 480u && std::abs(heard[0] - 2000) <= 1, "a new radio starts live");
    check(cast.read(car, heard.data(), 480u, 3000u) == 480u && std::abs(heard[0] - 2000) <= 1, "a paused one comes back live");
    check(std::abs(static_cast<int>(cast.ahead(3000u)) - 6 * 48000) < 50, "the rest is still ahead");
    check(cast.read(car, heard.data(), 480u, 60000u) == 0u, "silence when the stream ran out");
    second(8);
    check(cast.read(car, heard.data(), 480u, 60010u) == 0u, "until enough is buffered again");
    second(9);
    check(cast.read(car, heard.data(), 480u, 60020u) == 480u, "then it plays");
    Broadcast mono;
    mono.set_gain_db(18.0f);
    for (int n = 0; n < 3; ++n)
        mono.push(std::vector<std::int16_t>(22050u, 30000), 1u, 22050u);
    check(std::abs(static_cast<int>(mono.ahead(0u)) - 3 * 48000) < 10, "other rates are converted");
    check(mono.read(car = {}, heard.data(), 4800u, 0u) == 4800u && heard[9000] == heard[9001] &&
              heard[9000] > 28000 && heard[9000] < 31500,
          "mono goes to both sides, and loud parts do not clip");

    const auto json = JsonReader::read(R"( {"a":[1,{"b":"x\"\u00e9\ud83c\udfb5\n"},null,[],{}],"n":-42} )");
    check(json && (*json)["a"].items.size() == 5u && (*json)["a"].items[1]["b"].text == "x\"\xC3\xA9\xF0\x9F\x8E\xB5\n" &&
              (*json)["n"].number() == -42 && (*json)["no"]["such"].text.empty(),
          "JSON is read");
    for (const char* broken : {"", "{", "[1,]", "{\"a\"}", "\"", "\"\\", "\"\\u12", "\"\\ud83c\"", "[1] 2", "{\"a\":\"b"})
        check(!JsonReader::read(broken), "broken JSON is refused");
    check(!JsonReader::read(std::string(100000u, '[')), "deep JSON is refused");

    check(plain_name("The Guns N' Roses (Live)") == "gunsnroses" && plain_name("Beyonc\xC3\xA9 & BL\xC3\x98" "F") == "beyoncebl" "of" &&
              plain_name("R.E.M.") == "rem" && plain_name("Simon and Garfunkel") == plain_name("Simon & Garfunkel"),
          "names lose what may differ");
    Chart chart;
    check(!chart.read("<html>", 2026) && !chart.read("{}", 2026), "something else is not the list");
    const auto entry = [](const char* artist, const char* title, int now, int then, const char* page) {
        return std::string("{\"position\":{\"current\":") + std::to_string(now) + ",\"previous\":" + std::to_string(then) +
               "},\"track\":{\"artist\":\"" + artist + "\",\"title\":\"" + title + "\",\"detailUrl\":" + page + "}}";
    };
    check(chart.read("{\"positions\":[" + entry("Of Monsters And Men", "Little Talks", 1647, 1546, "\"/muziek/1\"") + "," +
                         entry("2Pac ft. Dr. Dre", "California Love", 90, 0, "null") + "," +
                         entry("Queen", "Somebody To Love", 40, 45, "null") + "," +
                         entry("George Michael & Queen", "Somebody To Love (Live)", 50, 50, "null") + "]}",
                     2026) && chart.size() == 4u,
          "the list is read");
    const auto told = [&chart](const char* title) {
        const Place* const place = chart.find(title);
        return place ? describe(*place) : std::string("-");
    };
    check(told("Of Monsters And Men - Little talks") == "#1647, 101 omlaag t.o.v. 2025" &&
              chart.find("Of Monsters And Men - Little talks")->page == "/muziek/1",
          "a song is found whatever its capitals");
    check(told("2Pac - California Love") == "#90, niet in de lijst van 2025" && chart.find("2Pac - California Love")->page.empty(),
          "or without its guest");
    check(told("Queen - Somebody to love") == "#40, 5 omhoog t.o.v. 2025" &&
              told("George Michael & Queen - Somebody To Love") == "#50, gelijk aan 2025",
          "the artist tells versions apart");
    check(told("NPO Radio 2 - Met Morad - PowNed") == "-" && told("Little Talks") == "-" && told("X - Little Talks") == "-",
          "other titles are not in the list");
    check(page_summary("<script id=\"__NEXT_DATA__\" type=\"x\">{\"props\":{\"pageProps\":{\"track\":{\"summary\":"
                       "\"\\u003cp\\u003eEen &amp;  twee.\\n\\u003c/p\\u003e\"}}}}</script>") == "Een & twee. " &&
              page_summary("<html>").empty() &&
              page_summary("<script id=\"__NEXT_DATA__\">{\"props\":{\"pageProps\":{\"track\":{\"summary\":null}}}}</script>").empty(),
          "the summary of a song page");
    check(page_song_id("<script id=\"__NEXT_DATA__\">{\"props\":{\"pageProps\":{\"initialTrack\":{\"id\":81}}}}</script>") == 81 &&
              page_song_id("<html>") == 0,
          "the number on a history page");
    const char* const years = R"([{"name":"2023","value":null},{"name":"2024","position":58,"release_year":1991},
        {"name":"2025","position":50,"release_year":1991},{"name":"2026","position":41,"release_year":1991}])";
    Details details;
    read_history(years, Place{41, 50, 2026, {}, {}, {}}, details);
    check(details.history.size() == 3u && details.history[0].year == 2024 && details.release == 1991 &&
              record_line(details.history) == "Hoogste: #41 in 2026 \xC2\xB7 3 keer in de lijst",
          "the history of a song");
    Details other;
    read_history(years, Place{137, 101, 2026, {}, {}, {}}, other);
    read_history("[]", Place{41, 50, 2026, {}, {}, {}}, other);
    read_history("{", Place{41, 50, 2026, {}, {}, {}}, other);
    check(record_line({{2026, 90}}) == "Voor het eerst in de lijst", "a new song");
    check(other.history.empty() && other.release == 0, "another song's history is left out");
    check(parse_settings("panel_side = right\npanel_seconds = -1\nshow_panel = false").panel_right &&
              parse_settings("panel_seconds = -1").panel_seconds == 0.0f && !parse_settings("show_panel = false").show_panel,
          "panel settings");

    const auto parts = notice_parts("Een zin van twintig. En nog een langere zin die niet past.", 40u);
    check(parts.size() == 2u && parts[0] == "Een zin van twintig." && parts[1] == "En nog een langere zin die niet past.",
          "long text is cut after a sentence");
    std::string joined;
    for (const auto& part : notice_parts(accents + accents, 101u))
        joined += part;
    check(notice_parts("").empty() && joined == accents + accents, "or between letters");

    if (failures == 0)
        std::puts("top2000: all checks passed");
    return failures == 0 ? 0 : 1;
}
