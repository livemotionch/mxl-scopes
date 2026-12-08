#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "scope/analyse.hpp"
#include "scope/render.hpp"

namespace scopes
{
// The web trace (livemotion): the scope's trace as values for a browser that draws the scope
// itself, without the video. After an update the engine can capture its display cells (§4.4:
// the counts with the gaps closed, weighted, with the afterglow) through the render plan's
// intensity tables, pooled down to a profile's size (the brightest cell of each block), as 8-bit
// layers: one intensity layer for the panels side by side; the overlays one per plane (R′, G′,
// B′ or Y′, Cb, Cr, added in the colours of the header); the picture colour three more layers,
// the R′G′B′ of each lit cell at its brightest. The browser draws the graticule from the header.
// WS /api/v1/traces sends each as one binary message (encodeWebTrace).
struct WebProfile
{
    char const* name;
    int maxColumns; // a panel
    int maxRows;
};
// `low` for small widgets and slow links, `high` about the output's own resolution.
inline constexpr std::array<WebProfile, 2> kWebProfiles{{{"low", 512, 256}, {"high", 1024, 512}}};
// At most this many web traces a second (the scope's update rate below it).
inline constexpr double kWebMaxHz = 25.0;

struct WebPanel
{
    // In the scope's picture: the first column and the width.
    int x = 0;
    int width = 0;
    std::string name;
    bool chroma = false;
    // The trace colour at full intensity (R′G′B′ 0..255); the overlays use the layers' colours.
    std::array<std::uint8_t, 3> colour{};
    std::vector<GraticuleLine> lines;
};

// One scope's picture: panels side by side without gaps; rows top first (code 1023, or the
// vectorscope's largest Cr, at the top).
struct WebImage
{
    bool valid = false;
    std::string mode;
    bool vector = false;
    int zoom = 1;
    // The histogram's cells a panel (columns) and its bins (rows) before pooling.
    int columns = 0;
    int bins = 0;
    int width = 0;
    int height = 0;
    std::vector<WebPanel> panels;
    // "intensity"; the overlays "plane0".."plane2" (colours in layerColours); the picture colour
    // adds "r", "g", "b". Each width × height bytes.
    std::vector<std::string> layerNames;
    std::vector<std::array<std::uint8_t, 3>> layerColours;
    std::vector<std::vector<std::uint8_t>> layers;
};

// From the render plan and this update's display cells, before collectTrace clears the counts
// (the picture colour reads them). `out.valid` false when the cells do not fit the plan.
void captureWeb(RenderPlan const& plan, Histogram const& hist, DisplayCells const* display, std::string const& mode, WebImage& out, WebProfile profile);

// One web trace: the scope, or both of the split layout (the mode's first). Without a picture (a
// state text, no input) only the header.
struct WebTrace
{
    std::uint64_t update = 0;
    std::string profile = "high";
    std::string state;
    std::string layout = "single";
    int splitRatio = 67;
    std::string units = "mv";
    bool limitedRange = true;
    int graticuleLevel = 60;
    int graticuleWidth = 1;
    std::string traceColor = "green";
    std::vector<WebImage> scopes;
};

// The JSON header of a web trace (everything but the layers).
std::string webTraceHeader(WebTrace const& trace);

// The binary message of WS /api/v1/traces: "LMWT", the header's length (u32 little endian), the
// header (JSON), then every scope's layers in order (each width × height bytes, rows top first),
// zlib compressed together (RFC 1950; the browser's DecompressionStream("deflate")). Without
// layers nothing after the header.
std::string encodeWebTrace(WebTrace const& trace);
} // namespace scopes
