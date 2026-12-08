// The web trace (livemotion, src/scope/webtrace.hpp): the display cells of an update as an RGBA
// picture per scope, the header and the binary message.
#include <doctest/doctest.h>

#include "media/patterns.hpp"
#include "scope/engine.hpp"
#include "scope/webtrace.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace scopes;

namespace
{
std::vector<std::uint8_t> flat(int y, int cb, int cr)
{
    Frame422 frame;
    frame.allocate(1920, 1080);
    frame.fill(static_cast<std::uint16_t>(y), static_cast<std::uint16_t>(cb), static_cast<std::uint16_t>(cr));
    return packPattern(frame);
}

WebTrace traceOf(ScopeEngine& engine, std::vector<std::uint8_t> const& frame, std::string const& state = "", WebProfile profile = kWebProfiles[1])
{
    std::vector<TraceGroup> groups;
    engine.setWebCapture({profile});
    engine.analyse(frame.data());
    engine.trace("", state, groups);
    auto traces = engine.webTraces(state);
    REQUIRE(traces.size() == 1);
    return traces[0];
}

// The lit pixels of a scope's intensity layer and where the brightest is.
int lit(WebImage const& t, int& bx, int& by)
{
    int n = 0;
    int best = -1;
    for (int y = 0; y < t.height; ++y)
    {
        for (int x = 0; x < t.width; ++x)
        {
            int const a = t.layers[0][static_cast<std::size_t>(y) * static_cast<std::size_t>(t.width) + static_cast<std::size_t>(x)];
            if (a > 0)
            {
                ++n;
                if (a > best)
                {
                    best = a;
                    bx = x;
                    by = y;
                }
            }
        }
    }
    return n;
}
} // namespace

TEST_CASE("web trace: a flat red picture is one spot towards red on the vectorscope")
{
    ScopeEngine engine(SimdLevel::Scalar);
    DisplaySettings s;
    s.mode = "vectorscope";
    engine.configure({1920, 1080, v210RowBytes(1920)}, s, 1920, 1080);
    auto const red = rgbToYcbcr709(0.75, 0, 0);
    auto const tr = traceOf(engine, flat(red.y, red.cb, red.cr));
    REQUIRE(tr.scopes.size() == 1);
    auto const& t = tr.scopes[0];
    CHECK(t.vector);
    CHECK(t.mode == "vectorscope");
    CHECK(t.width == t.height);
    CHECK(t.width == t.columns);
    REQUIRE(t.layers.size() == 1);
    CHECK(t.layers[0].size() == static_cast<std::size_t>(t.width) * static_cast<std::size_t>(t.height));
    int x = 0;
    int y = 0;
    int const n = lit(t, x, y);
    CHECK(n > 0);
    CHECK(n < 30);
    // Red: Cb below the centre (left), Cr above (top).
    CHECK(x < t.width / 2);
    CHECK(y < t.height / 2);
    // The green trace colour.
    CHECK(t.panels[0].colour[1] == 255);
    CHECK(t.panels[0].colour[0] < 128);
}

TEST_CASE("web trace: the picture colour of the vectorscope is the colour of the samples")
{
    ScopeEngine engine(SimdLevel::Scalar);
    DisplaySettings s;
    s.mode = "vectorscope";
    s.traceColor = "picture";
    engine.configure({1920, 1080, v210RowBytes(1920)}, s, 1920, 1080);
    auto const blue = rgbToYcbcr709(0, 0, 0.75);
    auto const tr = traceOf(engine, flat(blue.y, blue.cb, blue.cr));
    auto const& t = tr.scopes[0];
    REQUIRE(t.layers.size() == 4);
    CHECK(t.layerNames[3] == "b");
    int x = 0;
    int y = 0;
    REQUIRE(lit(t, x, y) > 0);
    auto const i = static_cast<std::size_t>(y) * static_cast<std::size_t>(t.width) + static_cast<std::size_t>(x);
    CHECK(t.layers[3][i] == 255);
    CHECK(t.layers[1][i] < 100);
    CHECK(t.layers[2][i] < 100);
}

TEST_CASE("web trace: a parade has its panels, names and lines; a grey picture one line per panel")
{
    ScopeEngine engine(SimdLevel::Scalar);
    DisplaySettings s;
    s.mode = "rgb-parade";
    engine.configure({1920, 1080, v210RowBytes(1920)}, s, 1920, 1080);
    auto const tr = traceOf(engine, flat(502, 512, 512));
    REQUIRE(tr.scopes.size() == 1);
    auto const& t = tr.scopes[0];
    auto const& scope = t;
    REQUIRE(scope.panels.size() == 3);
    CHECK(scope.panels[0].name == "R");
    CHECK(scope.panels[2].name == "B");
    CHECK(scope.panels[1].x == scope.panels[0].width);
    CHECK_FALSE(scope.panels[0].lines.empty());
    CHECK(t.height <= kWebProfiles[1].maxRows);
    // Every lit pixel on one row band, in every panel.
    int rows = 0;
    for (int y = 0; y < t.height; ++y)
    {
        bool any = false;
        for (int x = 0; x < t.width && !any; ++x)
        {
            any = t.layers[0][static_cast<std::size_t>(y) * static_cast<std::size_t>(t.width) + static_cast<std::size_t>(x)] > 0;
        }
        rows += any ? 1 : 0;
    }
    CHECK(rows >= 1);
    CHECK(rows <= 3);
}

TEST_CASE("web trace: the split layout sends both scopes; a state text none")
{
    ScopeEngine engine(SimdLevel::Scalar);
    DisplaySettings s;
    s.mode = "luma";
    s.layout = "split";
    engine.configure({1920, 1080, v210RowBytes(1920)}, s, 1920, 1080);
    auto const t = traceOf(engine, flat(502, 512, 512));
    REQUIRE(t.scopes.size() == 2);
    CHECK(t.scopes[0].mode == "luma");
    CHECK(t.scopes[1].vector);
    CHECK(t.layout == "split");
    auto const none = traceOf(engine, flat(502, 512, 512), "NO SIGNAL");
    CHECK(none.scopes.empty());
    CHECK(none.state == "NO SIGNAL");
    // The low profile: smaller.
    auto const low = traceOf(engine, flat(502, 512, 512), "", kWebProfiles[0]);
    REQUIRE(low.scopes.size() == 2);
    CHECK(low.profile == "low");
    CHECK(low.scopes[0].height <= 256);
}

TEST_CASE("web trace: the message is the magic, the header and the compressed picture")
{
    ScopeEngine engine(SimdLevel::Scalar);
    DisplaySettings s;
    s.mode = "luma";
    engine.configure({1920, 1080, v210RowBytes(1920)}, s, 1920, 1080);
    auto t = traceOf(engine, flat(502, 512, 512));
    t.update = 7;
    auto const message = encodeWebTrace(t);
    REQUIRE(message.size() > 8);
    CHECK(message.substr(0, 4) == "LMWT");
    std::uint32_t n = 0;
    for (int i = 0; i < 4; ++i)
    {
        n |= static_cast<std::uint32_t>(static_cast<unsigned char>(message[4 + static_cast<std::size_t>(i)])) << (8 * i);
    }
    auto const header = message.substr(8, n);
    CHECK(header.find("\"update\":7") != std::string::npos);
    CHECK(header.find("\"mode\":\"luma\"") != std::string::npos);
    CHECK(header.find("\"lines\":[") != std::string::npos);
    CHECK(header.find("\"layers\":[") != std::string::npos);
    // zlib: CMF 0x78, and far smaller than the raw layers.
    auto const body = message.substr(8 + n);
    REQUIRE(!body.empty());
    CHECK(static_cast<unsigned char>(body[0]) == 0x78);
    CHECK(body.size() < t.scopes[0].layers[0].size() / 20);
}
