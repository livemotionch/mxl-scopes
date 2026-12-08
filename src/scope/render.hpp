#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "media/v210.hpp"
#include "scope/analyse.hpp"
#include "scope/cpu/dispatch.hpp"
#include "scope/measure.hpp"
#include "scope/settings.hpp"

namespace scopes
{
// Where the plot sits in the output raster (SPECIFICATION §5.2): 8 % left margin for the
// labels, 2 % right, 4 % top and bottom (at least one text line on top for the caption).
// A parade has three panels of equal width with a 4 % gap between them (the chroma labels of
// the YCbCr parade sit in the gaps); `plotX`/`plotW` span all panels. The vectorscope (§5.3) is
// one square panel in the middle of the raster, the caption still at the 8 % margin.
struct Layout
{
    int width = 0;
    int height = 0;
    int plotX = 0;
    int plotY = 0;
    int plotW = 0;
    int plotH = 0;
    // Scale of the 8×8 font: 16 px text at 1080 lines.
    int textScale = 1;
    int panels = 1;
    // Panel k starts at panelX[k] and is panelW wide; both multiples of 6 (v210 groups).
    std::array<int, kMaxPlanes> panelX{};
    int panelW = 0;
    // The vectorscope's square plot (plotW == plotH).
    bool square = false;
    // Where the caption and the units start: the 8 % margin.
    int captionX = 0;
};

// Panels of a mode: 3 for the parades, 4 for the yRGB parade, else 1.
int panelCount(std::string const& mode);
// `regionX`, `regionW` (multiples of 6): the part of the raster the scope fills (the split
// layout, §5.2); regionW 0: the whole raster.
Layout makeLayout(int width, int height, int panels = 1, bool square = false, int regionX = 0, int regionW = 0);
// §5.2 split layout: the x where the vectorscope's part starts, `ratio` % of the width rounded
// to a v210 group (6 pixels).
int splitBoundary(int width, int ratio);
// The layout of a mode: its panels, square for the vectorscope.
Layout makeModeLayout(int width, int height, std::string const& mode, int regionX = 0, int regionW = 0);
// The histogram size for an input `inputWidth` wide (0: no input): columns min(panelW, width),
// bins min(plotH, 1024). The vectorscope: min(side / 2, 1024) both, whatever the input.
int histogramColumns(Layout const& layout, int inputWidth);
int histogramBins(Layout const& layout);

struct GraticulePixel
{
    std::uint16_t x = 0;
    std::uint16_t row = 0;
    std::uint16_t alpha = 0; // 0..1023
    std::uint16_t luma = 0;
    // Neutral except the vectorscope's hue ring (§5.3); taken at even x (4:2:2).
    std::uint16_t cb = 512;
    std::uint16_t cr = 512;
    // Drawn over the trace instead of behind it (the vectorscope's target boxes, §5.3).
    bool over = false;
};

struct GraticuleLine
{
    int code = 0;
    int row = 0;            // output row
    std::string label;      // empty: not labelled
    std::string style;      // solid, thin, dotted
};

// Samples per update and the largest count of a cell, per histogram plane (§4.4: c_ref is a
// plane's samples per column).
struct PlaneCounts
{
    std::array<std::uint64_t, kMaxPlanes> samples{};
    std::array<std::uint32_t, kMaxPlanes> maxCount{};
    [[nodiscard]] bool operator==(PlaneCounts const&) const = default;
};

// Intensity -> Y′CbCr of one trace colour over the background.
struct TraceColour
{
    std::array<std::uint16_t, 1024> y{};
    std::array<std::uint16_t, 1024> cb{};
    std::array<std::uint16_t, 1024> cr{};
};

struct PanelPlan
{
    int x = 0;      // first output column
    int plane = 0;  // histogram plane (single-plane panels)
    int colour = 0; // index into RenderPlan::colours
    // The web trace (src/scope/webtrace.hpp): the panel's name under it (parades), whether it
    // has the chroma graticule, and its graticule lines (codes, labels, styles; whatever the level).
    std::string name;
    bool chroma = false;
    std::vector<GraticuleLine> lines;
};

// Built once per settings, input format and raster change (§2.3).
struct RenderPlan
{
    Layout layout;
    int columns = 0;
    int bins = 0;
    int planes = 1;
    // Per panel pixel column: the histogram column; per plot row (top first): the bin.
    std::vector<std::uint32_t> columnOf;
    std::vector<std::uint16_t> binOfRow;
    // True when every panel column shows its own histogram column (columns == panelW).
    bool identityColumns = false;
    std::vector<PanelPlan> panels;
    // One panel, three planes added in R′G′B′ (rgb-overlay, ycbcr-overlay, §4.4).
    bool overlay = false;
    // Overlay: per plane, the Y′, Cb and Cr of its trace colour at full intensity (BT.709 of the
    // plane's R′G′B′ colour; Y′ in 0..1, Cb and Cr in −0.5..0.5).
    std::array<std::array<double, 3>, 3> overlayYcbcr{};
    // Count -> trace intensity 0..1023 (§4.4) per plane, indexed by min(count, planeMax).
    std::array<std::vector<std::uint16_t>, kMaxPlanes> planeIntensity;
    std::array<std::uint32_t, kMaxPlanes> planeMax{};
    std::vector<TraceColour> colours;
    // Overlay: per plane and count (up to planeMax), the Y′, Cb and Cr contribution of the R′,
    // G′ or B′ trace at that count's intensity, × 64 (the intensity table folded in).
    struct OverlayEntry
    {
        std::int32_t y = 0;
        std::int32_t cb = 0;
        std::int32_t cr = 0;
    };
    std::array<std::vector<OverlayEntry>, 3> overlayColour;
    // Plane 0 and colour 0, for the luma tests and tools.
    std::vector<std::uint16_t> intensity;
    std::uint32_t maxCount = 0;
    std::array<std::uint16_t, 1024> yOf{};
    std::array<std::uint16_t, 1024> cbOf{};
    std::array<std::uint16_t, 1024> crOf{};
    // The vectorscope (§5.3) and its zoom.
    bool vector = false;
    int zoom = 1;
    // The vectorscope's trace ends at the hue ring (§5.3): per plot row r, the panel pixels
    // [clipBegin[r], clipEnd[r]) inside it; empty in the waveforms (no clip).
    std::vector<std::uint16_t> clipBegin;
    std::vector<std::uint16_t> clipEnd;
    // The picture trace colour (§4.4): a cell in the colour of its samples, from the sums next to
    // its count (AnalysePlan::sums, sumShift). Luma: the luma of plot row r is pictureY[r] (its
    // bin's centre code), the chroma the cell's mean. Vectorscope: the chroma of pixel column x
    // and plot row r is pictureCb[x], pictureCr[r] (code − 512 at the centre of the cell), the
    // luma the cell's mean.
    bool picture = false;
    int sumShift = 0;
    // Sum words per bin (AnalysePlan::sumColumns): luma one per two columns, the vectorscope one
    // per cell.
    int sumColumns = 0;
    std::vector<std::uint16_t> pictureY;
    std::vector<std::int16_t> pictureCb;
    std::vector<std::int16_t> pictureCr;
    // The graticule lines of the first panel.
    std::vector<GraticuleLine> lines;
    // Graticule pixels inside the plot, blended behind the trace on every render, sorted by
    // row; the pixels of plot row r are [graticuleStart[r], graticuleStart[r + 1]).
    std::vector<GraticulePixel> plotGraticule;
    std::vector<std::uint32_t> graticuleStart;
    // Background, labels and everything else outside the plot.
    Frame422 base;
    // The key plane of video/v210a (SPECIFICATION §7): the background at bgAlpha, a trace at
    // max(bgAlpha, intensity), the graticule at its alpha × level (labels at the level), texts
    // opaque. Off: no key bytes anywhere.
    bool key = false;
    std::uint16_t bgAlpha = 0;
    std::uint16_t labelAlpha = 0;
    // Bytes of the packed fill (v210) plane; the key plane follows it.
    std::size_t fillBytes = 0;
    // §4.4, the display cells (prepareDisplay): an empty cell between two lit cells of its column
    // at most `bridgeGap` rows apart is drawn at the dimmer of the two (8-bit content in 10 bits
    // lights only every 4th code row: about 3 empty rows between them at 1080 lines); 0 in the
    // vectorscope.
    int bridgeGap = 0;
    // The vectorscope at a zoom where one chroma code is more than one cell: the same gap closing
    // along a row (bridgeGap along a column), so the cells of neighbouring codes join; 0 else.
    int bridgeGapH = 0;
    // §4.4 (1.4): the display cells count in 1/unitScale of a hit: 4 in the waveforms (8-bit
    // content spreads each hit over the 4 codes of its 8-bit step), 1 in the vectorscope. The
    // intensity tables are built for these units.
    int unitScale = 1;
    // Per bin, the bins whose counts its codes get when a plane's content is 8 bits: the bin of
    // the 8-bit step (code & ~3) of its first and of its last code (−1: one code only), and
    // whether the bin holds an 8-bit step itself.
    std::vector<std::int32_t> stepFirst;
    std::vector<std::int32_t> stepLast;
    std::vector<std::uint8_t> stepBin;
    // Per plane and histogram column, the weight × 256 that gives every column the same share of
    // samples (1920 samples in 1722 columns: some columns get two per line, the rest one); empty:
    // all 256 (the vectorscope, or every column with the same samples).
    std::array<std::vector<std::uint16_t>, kMaxPlanes> columnWeight;
};

inline constexpr std::uint16_t kBackgroundY = 64;
inline constexpr std::uint16_t kBackgroundC = 512;

// The plot row of a 10-bit code (the middle row of the rows that show its bin).
int rowOfCode(RenderPlan const& plan, int code);
// `samples` and `maxCount` come from the analyse plan; zero without an input. The mode in the
// settings decides the panels; the layout must have its panel count. `sumShift`: the analyse
// plan's (the picture colour).
RenderPlan makeRenderPlan(Layout const& layout, DisplaySettings const& settings, int columns, PlaneCounts const& counts, bool key = false, int sumShift = 0);
// The picture colour's luma floor (§4.4): a cell's luma is lifted to at least 15 % (code 195)
// before its colour is brightened, so the chroma noise of black stays near grey while dark
// colours keep most of their hue.
inline constexpr int kPictureLumaFloor = 195;
// Rebuilds the intensity tables (and the overlay's colour tables) for other counts: the number
// of grains in an update changes c_ref and the largest count, nothing else (§4.4).
void setIntensity(RenderPlan& plan, DisplaySettings const& settings, PlaneCounts const& counts);
// Luma (and tests): every plane with the same counts.
RenderPlan makeRenderPlan(Layout const& layout, DisplaySettings const& settings, int columns, std::uint64_t samples, std::uint32_t maxCount);

// Gain of the intensity curve at SCOPES_INTENSITY 100 % (§4.4, 1.4): one sample hit of a
// 1080-line picture is about 50 % (x ≈ 0.09), eleven hits are full brightness, whatever the
// picture shows.
inline constexpr double kIntensityGain = 109.0;
// The shape of the logarithmic curve.
inline constexpr double kIntensityLog = 100.0;

// Intensity table of §4.4: I = 1023 × ln(1 + A × x) / ln(1 + A), x = min(1, g × c / c_ref),
// g = intensity / 100 × gain, A = kIntensityLog; c = 0 is the background, c >= 1 at least
// traceMin.
std::vector<std::uint16_t> intensityTable(DisplaySettings const& settings, double cRef, std::uint32_t maxCount);

// The plot without a trace (background and graticule) into `frame`, a copy of plan.base.
void renderEmptyPlot(RenderPlan const& plan, Frame422& frame);
// Caption line in the top margin and the state text in the middle of the plot (§5.2).
void renderTexts(RenderPlan const& plan, Frame422& frame, std::string const& caption, std::string const& state);
// One packed v210 group (6 pixels) of the plot that carries a trace, at its byte offset in the
// packed picture. A picture is its still picture with these groups written over it.
struct TraceGroup
{
    std::uint32_t offset = 0;
    std::uint8_t bytes[16] = {};
    // With a key: the group's six key samples (two packed words) at keyOffset; 0 without.
    std::uint32_t keyOffset = 0;
    std::uint8_t key[8] = {};
};

// The cells the trace step draws (§4.4), in the layout and cell width of the histogram: the
// counts with the small gaps between code rows closed (RenderPlan::bridgeGap), each column
// weighted to the same share of samples (RenderPlan::columnWeight), and the afterglow: a cell
// shows the larger of its new count and its last value faded by the afterglow, so a sample
// stays visible for a while like the phosphor of an analogue scope.
struct DisplayCells
{
    std::vector<std::uint16_t> cells16;
    std::vector<std::uint32_t> cells32;
    // The afterglow value of each cell × 8; empty when SCOPES_AFTERGLOW_MS is 0.
    std::vector<std::uint32_t> glow;
    // The counts in display units (RenderPlan::unitScale), 8-bit content spread over its steps,
    // the vectorscope's rows joined: what the gap closing, the weights and the afterglow start
    // from. Same layout and cell width as the histogram.
    std::vector<std::uint16_t> source16;
    std::vector<std::uint32_t> source32;
    // Per plane: its content is 8 bits in 10 (markEightBit), so each hit spreads over its step.
    std::array<bool, kMaxPlanes> eightBit{};
    template <class C>
    [[nodiscard]] C* data()
    {
        if constexpr (sizeof(C) == 4)
        {
            return cells32.data();
        }
        else
        {
            return cells16.data();
        }
    }
    template <class C>
    [[nodiscard]] C const* data() const
    {
        if constexpr (sizeof(C) == 4)
        {
            return cells32.data();
        }
        else
        {
            return cells16.data();
        }
    }
};
// Sizes `display` for the histogram (cells and, with `afterglow`, the glow values, cleared when
// they had another size).
void fitDisplay(Histogram const& hist, DisplayCells& display, bool afterglow);
// §4.4: per waveform plane, whether its content is 8 bits in 10: at least 16 different 8-bit
// steps lit and at most 2 % of the counts (in every 4th column) in bins without an 8-bit step.
// Once per update, before prepareDisplay.
void markEightBit(RenderPlan const& plan, Histogram const& hist, DisplayCells& display);
// Fills the display cells of histogram columns [col0, col1) (col0 and col1 even; every bin and
// plane) from `hist`. `decay` (Q16): the factor the afterglow fades by since the last update,
// 0 when it starts again. With the picture colour, a luma cell pair that gets a value without
// samples of its own (a closed gap, an afterglow) gets a colour in its sum word: its nearest lit
// neighbour's mean in the column within the gap, else neutral. Several column ranges may run on
// different threads; the result does not depend on the split.
// `level`: the same code compiled for that SIMD level (src/scope/trace_steps.hpp); the same cells.
void prepareDisplay(RenderPlan const& plan, Histogram& hist, DisplayCells& display, int col0, int col1, std::uint32_t decay,
    SimdLevel level = SimdLevel::Scalar);

// Histogram -> the plot groups with a trace (graticule behind the trace), row by row. Groups
// without counts keep the still picture's bytes (background and graticule). Clears the counts.
// Plot rows [rowBegin, rowEnd) only (rowEnd −1: to the last); the parts of traceRowSplit can run
// on different threads and their traces, in order, are the whole trace.
// With `totals` (sized plan.bins × plan.planes), the samples of each bin of these rows are added
// to it on the way (the measurements, §4.7).
// With `display` (prepareDisplay), its cells set the intensities; the counts still give the
// measurements and the picture colour's means.
void collectTrace(RenderPlan const& plan, Histogram& hist, std::vector<TraceGroup>& trace, int rowBegin = 0, int rowEnd = -1, BinTotals* totals = nullptr,
    DisplayCells const* display = nullptr);
// The display cells pass of the SIMD units (src/scope/cpu/avx2.cpp, avx512.cpp; the scalar pass
// without them), after prepareDisplay's checks.
void prepareDisplayAvx2(RenderPlan const& plan, Histogram& hist, DisplayCells& display, int col0, int col1, std::uint32_t decay);
void prepareDisplayAvx512(RenderPlan const& plan, Histogram& hist, DisplayCells& display, int col0, int col1, std::uint32_t decay);
// `parts` + 1 row boundaries from 0 to plotH that never split the rows of one bin.
std::vector<int> traceRowSplit(RenderPlan const& plan, int parts);
void applyTrace(std::vector<TraceGroup> const& trace, std::uint8_t* dst);

// 8×8 bitmap text (ASCII), `scale` pixels per font pixel, neutral chroma.
// With a key plane, the text's pixels get `alpha`.
void drawText(Frame422& frame, int x, int y, int scale, std::string const& text, std::uint16_t luma, std::uint16_t alpha = 1023);
int textWidth(std::string const& text, int scale);
} // namespace scopes
