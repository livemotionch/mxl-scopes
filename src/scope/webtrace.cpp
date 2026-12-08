#include "scope/webtrace.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "media/png.hpp"
#include "scope/measure.hpp"
#include "util/jsonutil.hpp"

namespace scopes
{
namespace
{
using Rgb = std::array<float, 3>;

// BT.709 narrow range codes -> R′G′B′ 0..1 (unclamped).
Rgb rgbOfCodes(float y, float cb, float cr)
{
    float const yy = (y - 64.0f) / 876.0f;
    float const pb = (cb - 512.0f) / 896.0f;
    float const pr = (cr - 512.0f) / 896.0f;
    return {yy + 1.5748f * pr, yy - 0.187324f * pb - 0.468124f * pr, yy + 1.8556f * pb};
}

// A colour at its brightest (§4.4, the picture colour's brightening): clamped to 0.., scaled so
// the largest component is 255.
std::array<std::uint8_t, 3> brightest(Rgb c)
{
    for (auto& v : c)
    {
        v = std::max(0.0f, v);
    }
    float const top = std::max({c[0], c[1], c[2]});
    if (top <= 0.0f)
    {
        return {255, 255, 255};
    }
    std::array<std::uint8_t, 3> out{};
    for (std::size_t i = 0; i < 3; ++i)
    {
        out[i] = static_cast<std::uint8_t>(std::lround(255.0f * c[i] / top));
    }
    return out;
}

// One plane's cells pooled to w × h: per output pixel the largest cell of its block, through
// the plane's intensity table to 0..255. With `where`, the cell (bin × columns + column) of each
// lit pixel's largest cell.
template <class C>
void poolPlane(RenderPlan const& plan, C const* cells, int plane, int w, int h, std::uint8_t* out, std::uint32_t* where)
{
    int const columns = plan.columns;
    int const bins = plan.bins;
    auto const& lut = plan.planeIntensity[static_cast<std::size_t>(plane)];
    auto const top = plan.planeMax[static_cast<std::size_t>(plane)];
    std::vector<C> rowMax(static_cast<std::size_t>(columns));
    std::vector<std::uint16_t> rowBin(where != nullptr ? static_cast<std::size_t>(columns) : 0);
    std::vector<int> c0(static_cast<std::size_t>(w) + 1);
    for (int x = 0; x <= w; ++x)
    {
        c0[static_cast<std::size_t>(x)] = static_cast<int>(static_cast<std::int64_t>(x) * columns / w);
    }
    for (int y = 0; y < h; ++y)
    {
        // Rows top first: the highest bins.
        int const b1 = bins - static_cast<int>(static_cast<std::int64_t>(y) * bins / h);
        int const b0 = std::min(b1 - 1, bins - static_cast<int>(static_cast<std::int64_t>(y + 1) * bins / h));
        auto const* first = cells + static_cast<std::size_t>(b0) * static_cast<std::size_t>(columns);
        std::copy(first, first + columns, rowMax.begin());
        if (where != nullptr)
        {
            std::fill(rowBin.begin(), rowBin.end(), static_cast<std::uint16_t>(b0));
        }
        for (int b = b0 + 1; b < b1; ++b)
        {
            auto const* row = cells + static_cast<std::size_t>(b) * static_cast<std::size_t>(columns);
            if (where == nullptr)
            {
                for (int c = 0; c < columns; ++c)
                {
                    rowMax[static_cast<std::size_t>(c)] = std::max(rowMax[static_cast<std::size_t>(c)], row[c]);
                }
            }
            else
            {
                for (int c = 0; c < columns; ++c)
                {
                    if (row[c] > rowMax[static_cast<std::size_t>(c)])
                    {
                        rowMax[static_cast<std::size_t>(c)] = row[c];
                        rowBin[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>(b);
                    }
                }
            }
        }
        auto* dst = out + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x)
        {
            int const a = c0[static_cast<std::size_t>(x)];
            int const e = std::max(a + 1, c0[static_cast<std::size_t>(x) + 1]);
            C best = rowMax[static_cast<std::size_t>(a)];
            int at = a;
            for (int c = a + 1; c < e; ++c)
            {
                if (rowMax[static_cast<std::size_t>(c)] > best)
                {
                    best = rowMax[static_cast<std::size_t>(c)];
                    at = c;
                }
            }
            if (best == 0 || lut.empty())
            {
                dst[x] = 0;
                continue;
            }
            dst[x] = static_cast<std::uint8_t>(lut[std::min<std::uint32_t>(static_cast<std::uint32_t>(best), top)] >> 2);
            if (where != nullptr && dst[x] > 0)
            {
                where[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                    static_cast<std::uint32_t>(rowBin[static_cast<std::size_t>(at)]) * static_cast<std::uint32_t>(columns) + static_cast<std::uint32_t>(at);
            }
        }
    }
}

template <class C>
void capture(RenderPlan const& plan, Histogram const& hist, C const* cells, WebImage& out, int w, int h)
{
    auto const planeCells = static_cast<std::size_t>(plan.columns) * static_cast<std::size_t>(plan.bins);
    auto const size = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    int const panels = static_cast<int>(plan.panels.size());
    int const W = w * panels;
    if (plan.overlay)
    {
        for (int p = 0; p < std::min(3, plan.planes); ++p)
        {
            out.layerNames.push_back("plane" + std::to_string(p));
            auto const& k = plan.overlayYcbcr[static_cast<std::size_t>(p)];
            std::array<std::uint8_t, 3> colour{};
            Rgb const rgb{static_cast<float>(k[0] + 1.5748 * k[2]), static_cast<float>(k[0] - 0.187324 * k[1] - 0.468124 * k[2]), static_cast<float>(k[0] + 1.8556 * k[1])};
            for (std::size_t i = 0; i < 3; ++i)
            {
                colour[i] = static_cast<std::uint8_t>(std::lround(255.0f * std::clamp(rgb[i], 0.0f, 1.0f)));
            }
            out.layerColours.push_back(colour);
            out.layers.emplace_back(size);
            poolPlane<C>(plan, cells + static_cast<std::size_t>(p) * planeCells, p, w, h, out.layers.back().data(), nullptr);
        }
        return;
    }
    bool const picture = plan.picture && !hist.sums.empty() && plan.sumColumns > 0 && panels == 1;
    out.layerNames.push_back("intensity");
    out.layerColours.push_back({255, 255, 255});
    // The picture colour's layers come later: `intensity` must stay where it is.
    out.layers.reserve(4);
    auto& intensity = out.layers.emplace_back(static_cast<std::size_t>(W) * static_cast<std::size_t>(h));
    std::vector<std::uint8_t> panelLayer(size);
    std::vector<std::uint32_t> where(picture ? size : 0);
    for (int k = 0; k < panels; ++k)
    {
        auto const plane = plan.panels[static_cast<std::size_t>(k)].plane;
        poolPlane<C>(plan, cells + static_cast<std::size_t>(plane) * planeCells, plane, w, h, panelLayer.data(), picture ? where.data() : nullptr);
        for (int y = 0; y < h; ++y)
        {
            std::memcpy(intensity.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(W) + static_cast<std::size_t>(k) * static_cast<std::size_t>(w),
                panelLayer.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w), static_cast<std::size_t>(w));
        }
    }
    if (!picture)
    {
        return;
    }
    // The picture colour (§4.4): the mean of a cell's samples, its luma lifted to the floor,
    // brightened; for each lit pixel its largest cell's.
    float const step = static_cast<float>(1 << plan.sumShift);
    float const bias = (step - 1.0f) / 2.0f + 0.5f;
    int const columns = plan.columns;
    int const bins = plan.bins;
    auto const colourOf = [&](int column, int bin) {
        auto const* sums = hist.sums.data() + static_cast<std::size_t>(bin) * static_cast<std::size_t>(plan.sumColumns);
        if (plan.vector)
        {
            auto const word = sums[column];
            float const count = static_cast<float>(std::max<std::uint32_t>(1, hist.at(column, bin)));
            float const y = static_cast<float>(std::clamp(static_cast<int>(static_cast<float>(word & 0x7fffffffu) * step / count + bias), kPictureLumaFloor, 940));
            auto const centre = [&](int cell, int cellsN) { return 512.0f + static_cast<float>(((cell + 0.5) * kVectorCodes / cellsN - kVectorCodes / 2.0) / plan.zoom); };
            return brightest(rgbOfCodes(y, centre(column, columns), centre(bin, bins)));
        }
        int const j = column / 2;
        auto const word = sums[j];
        std::uint32_t n = hist.at(2 * j, bin);
        if (2 * j + 1 < columns)
        {
            n += hist.at(2 * j + 1, bin);
        }
        float const count = static_cast<float>(std::max<std::uint32_t>(1, n));
        float const cb = static_cast<float>(static_cast<int>(static_cast<float>(word & 0x7fffffffu) * step / count + bias));
        float const cr = static_cast<float>(static_cast<int>(static_cast<float>((word >> 32) & 0x7fffffffu) * step / count + bias));
        float const y = static_cast<float>(std::clamp(binCentreCode(bin, bins), kPictureLumaFloor, 940));
        return brightest(rgbOfCodes(y, cb, cr));
    };
    for (char const* name : {"r", "g", "b"})
    {
        out.layerNames.emplace_back(name);
        out.layerColours.push_back({255, 255, 255});
        out.layers.emplace_back(size);
    }
    auto* r = out.layers[1].data();
    auto* g = out.layers[2].data();
    auto* b = out.layers[3].data();
    for (std::size_t i = 0; i < size; ++i)
    {
        if (intensity[i] == 0)
        {
            continue;
        }
        auto const cell = where[i];
        auto const c = colourOf(static_cast<int>(cell % static_cast<std::uint32_t>(columns)), static_cast<int>(cell / static_cast<std::uint32_t>(columns)));
        r[i] = c[0];
        g[i] = c[1];
        b[i] = c[2];
    }
}
} // namespace

void captureWeb(RenderPlan const& plan, Histogram const& hist, DisplayCells const* display, std::string const& mode, WebImage& out, WebProfile profile)
{
    out.valid = false;
    out.mode = mode;
    out.vector = plan.vector;
    out.zoom = plan.zoom;
    out.columns = plan.columns;
    out.bins = plan.bins;
    out.panels.clear();
    out.layerNames.clear();
    out.layerColours.clear();
    out.layers.clear();
    auto const planeCells = static_cast<std::size_t>(plan.columns) * static_cast<std::size_t>(plan.bins);
    if (plan.columns <= 0 || plan.bins <= 0 || plan.panels.empty() || hist.columns != plan.columns || hist.bins != plan.bins || hist.planes != plan.planes ||
        hist.cells() != planeCells * static_cast<std::size_t>(plan.planes))
    {
        return;
    }
    if (display != nullptr && (hist.wide ? display->cells32.size() : display->cells16.size()) != hist.cells())
    {
        display = nullptr;
    }
    int const w = std::max(1, std::min(plan.columns, profile.maxColumns));
    int const h = std::max(1, std::min(plan.bins, profile.maxRows));
    if (hist.wide)
    {
        capture<std::uint32_t>(plan, hist, display != nullptr ? display->cells32.data() : hist.counts32.data(), out, w, h);
    }
    else
    {
        capture<std::uint16_t>(plan, hist, display != nullptr ? display->cells16.data() : hist.counts.data(), out, w, h);
    }
    int const panels = static_cast<int>(plan.panels.size());
    for (int k = 0; k < panels; ++k)
    {
        auto const& panel = plan.panels[static_cast<std::size_t>(k)];
        auto const& c = plan.colours[static_cast<std::size_t>(std::clamp(panel.colour, 0, static_cast<int>(plan.colours.size()) - 1))];
        out.panels.push_back({k * w, w, panel.name, panel.chroma, brightest(rgbOfCodes(c.y[1023], c.cb[1023], c.cr[1023])), panel.lines});
    }
    out.width = w * panels;
    out.height = h;
    out.valid = true;
}

std::string webTraceHeader(WebTrace const& trace)
{
    using picojson::value;
    auto const num = [](auto v) { return value(static_cast<double>(v)); };
    auto const rgb = [&](std::array<std::uint8_t, 3> const& c) {
        picojson::array a;
        for (auto v : c)
        {
            a.push_back(num(v));
        }
        return value(a);
    };
    picojson::object root;
    root["update"] = num(trace.update);
    root["profile"] = value(trace.profile);
    root["state"] = value(trace.state);
    root["layout"] = value(trace.layout);
    root["split_ratio"] = num(trace.splitRatio);
    root["graticule_units"] = value(trace.units);
    root["range"] = value(trace.limitedRange ? "limited" : "full");
    root["graticule_level"] = num(trace.graticuleLevel);
    root["graticule_width"] = num(trace.graticuleWidth);
    root["trace_color"] = value(trace.traceColor);
    picojson::array scopes;
    for (auto const& image : trace.scopes)
    {
        picojson::object s;
        s["mode"] = value(image.mode);
        s["vector"] = value(image.vector);
        s["zoom"] = num(image.zoom);
        s["width"] = num(image.width);
        s["height"] = num(image.height);
        s["columns"] = num(image.columns);
        s["bins"] = num(image.bins);
        picojson::array layers;
        for (std::size_t i = 0; i < image.layerNames.size(); ++i)
        {
            picojson::object l;
            l["name"] = value(image.layerNames[i]);
            l["colour"] = rgb(image.layerColours[i]);
            layers.emplace_back(l);
        }
        s["layers"] = value(layers);
        picojson::array panels;
        for (auto const& panel : image.panels)
        {
            picojson::object p;
            p["x"] = num(panel.x);
            p["width"] = num(panel.width);
            p["name"] = value(panel.name);
            p["chroma"] = value(panel.chroma);
            p["colour"] = rgb(panel.colour);
            picojson::array lines;
            for (auto const& line : panel.lines)
            {
                picojson::object l;
                l["code"] = num(line.code);
                l["label"] = value(line.label);
                l["style"] = value(line.style);
                lines.emplace_back(l);
            }
            p["lines"] = value(lines);
            panels.emplace_back(p);
        }
        s["panels"] = value(panels);
        scopes.emplace_back(s);
    }
    root["scopes"] = value(scopes);
    return value(root).serialize();
}

std::string encodeWebTrace(WebTrace const& trace)
{
    auto const header = webTraceHeader(trace);
    std::string out = "LMWT";
    auto const n = static_cast<std::uint32_t>(header.size());
    for (int shift = 0; shift < 32; shift += 8)
    {
        out.push_back(static_cast<char>((n >> shift) & 0xff));
    }
    out += header;
    std::vector<std::uint8_t> payload;
    for (auto const& image : trace.scopes)
    {
        for (auto const& layer : image.layers)
        {
            payload.insert(payload.end(), layer.begin(), layer.end());
        }
    }
    if (!payload.empty())
    {
        out += deflateZlib(payload.data(), payload.size());
    }
    return out;
}
} // namespace scopes
