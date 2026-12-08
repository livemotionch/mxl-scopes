#include "scope/engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace scopes
{
bool ScopePainter::configure(PaintParams const& params)
{
    if (configured_ && params == params_)
    {
        return false;
    }
    render_ = makeRenderPlan(makeModeLayout(params.outputWidth, params.outputHeight, params.settings.mode, params.regionX, params.regionW), params.settings,
        params.columns, params.counts, params.key, params.sumShift);
    render_.columnWeight = params.weights;
    int const parts = pool_ ? pool_->threads() : 1;
    rowSplit_ = traceRowSplit(render_, parts);
    columnSplit_.assign(static_cast<std::size_t>(parts) + 1, 0);
    for (int k = 0; k <= parts; ++k)
    {
        columnSplit_[static_cast<std::size_t>(k)] = k == parts ? render_.columns : (render_.columns * k / parts) & ~1;
    }
    glowing_ = false;
    parts_.resize(static_cast<std::size_t>(parts));
    params_ = params;
    grains_ = 1;
    configured_ = true;
    stillValid_ = false;
    ++stillVersion_;
    return true;
}

void ScopePainter::captureWebs(Histogram const& hist)
{
    web_.resize(webProfiles_.size());
    for (std::size_t i = 0; i < webProfiles_.size(); ++i)
    {
        captureWeb(render_, hist, &display_, params_.settings.mode, web_[i], webProfiles_[i]);
    }
}

bool ScopePainter::trace(Histogram& hist, std::string const& caption, std::string const& state, std::vector<TraceGroup>& out, int grains, BinTotals* totals,
    double elapsedMs)
{
    if (!stillValid_ || caption != caption_ || state != state_)
    {
        // The parts that change only with the settings, the caption or the state.
        still_ = render_.base;
        renderEmptyPlot(render_, still_);
        renderTexts(render_, still_, caption, state);
        // A new buffer: the old one may still be in use by the output writer.
        auto packed = std::make_shared<std::vector<std::uint8_t>>(packedSize());
        packV210(still_, packed->data(), v210RowBytes(still_.width));
        if (params_.key)
        {
            packAlpha(still_, packed->data() + render_.fillBytes);
        }
        stillPacked_ = std::move(packed);
        caption_ = caption;
        state_ = state;
        stillValid_ = true;
        ++stillVersion_;
    }
    web_.clear();
    if (!state.empty() || !params_.hasInput)
    {
        out.clear();
        hist.clear();
        // The afterglow starts again with the next trace.
        glowing_ = false;
        return false;
    }
    grains = std::max(1, grains);
    if (grains != grains_)
    {
        // §4.4: normalised to the samples of the grains this update holds.
        PlaneCounts counts = params_.counts;
        for (std::size_t p = 0; p < static_cast<std::size_t>(kMaxPlanes); ++p)
        {
            counts.samples[p] *= static_cast<std::uint64_t>(grains);
            counts.maxCount[p] *= static_cast<std::uint32_t>(grains);
        }
        setIntensity(render_, params_.settings, counts);
        grains_ = grains;
    }
    if (totals != nullptr)
    {
        totals->reset(render_.bins, render_.planes);
    }
    // §4.4: the display cells. The afterglow fades by half every SCOPES_AFTERGLOW_MS since the
    // last update; after a pause of more than 2 s (or a new plan, a state text) it starts again.
    int const afterglowMs = params_.settings.afterglowMs;
    auto const now = std::chrono::steady_clock::now();
    if (elapsedMs < 0)
    {
        elapsedMs = glowing_ ? std::chrono::duration<double, std::milli>(now - lastUpdate_).count() : 1e9;
    }
    lastUpdate_ = now;
    std::uint32_t decay = 0;
    if (afterglowMs > 0 && glowing_ && elapsedMs <= 2000)
    {
        decay = static_cast<std::uint32_t>(std::lround(65536.0 * std::pow(0.5, elapsedMs / afterglowMs)));
    }
    glowing_ = true;
    fitDisplay(hist, display_, afterglowMs > 0);
    markEightBit(render_, hist, display_);
    if (pool_ == nullptr || pool_->threads() == 1)
    {
        prepareDisplay(render_, hist, display_, 0, render_.columns, decay, level_);
        captureWebs(hist);
        collectTrace(render_, hist, out, 0, -1, totals, &display_);
        return true;
    }
    // Column workers prepare the display cells (a column needs only its own cells), then strip
    // workers each draw their share of the plot rows; in order, the parts are the trace.
    pool_->run([&](int k) {
        auto const i = static_cast<std::size_t>(k);
        prepareDisplay(render_, hist, display_, columnSplit_[i], columnSplit_[i + 1], decay, level_);
    });
    captureWebs(hist);
    pool_->run([&](int k) {
        auto const i = static_cast<std::size_t>(k);
        collectTrace(render_, hist, parts_[i].groups, rowSplit_[i], rowSplit_[i + 1], totals, &display_);
    });
    out.clear();
    for (auto const& part : parts_)
    {
        out.insert(out.end(), part.groups.begin(), part.groups.end());
    }
    return true;
}

bool ScopePainter::render(Histogram& hist, std::string const& caption, std::string const& state, std::uint8_t* dst, int grains, BinTotals* totals,
    double elapsedMs)
{
    bool const drawn = trace(hist, caption, state, trace_, grains, totals, elapsedMs);
    std::memcpy(dst, stillPacked_->data(), stillPacked_->size());
    applyTrace(trace_, dst);
    return drawn;
}

ScopeEngine::ScopeEngine(SimdLevel level, int stripColumns, int threads)
    : level_(level)
    , stripColumns_(stripColumns)
{
    painter_.setLevel(level);
    if (threads > 1)
    {
        pool_ = std::make_unique<WorkerPool>(std::min(threads, 8));
        painter_.setWorkers(pool_.get());
    }
}


bool ScopeEngine::configure(InputFormat const& input, DisplaySettings const& settings, int outputWidth, int outputHeight, bool key)
{
    if (configured_ && input == input_ && settings == requested_ && outputWidth == outputWidth_ && outputHeight == outputHeight_ && key == key_)
    {
        return false;
    }
    requested_ = settings;
    // §5.2 split layout: our mode on the left (luma instead of the vectorscope), the vectorscope
    // on the right; the boundary on a v210 group (6 pixels).
    if (settings.layout == "split")
    {
        int const at = splitBoundary(outputWidth, settings.splitRatio);
        DisplaySettings vector = settings;
        vector.mode = "vectorscope";
        vector.caption = false;
        vector.layout = "single";
        if (!split_)
        {
            split_ = std::make_unique<ScopeEngine>(level_, stripColumns_, threads());
        }
        split_->child_ = true;
        split_->regionX_ = at;
        split_->regionW_ = outputWidth - at;
        split_->configured_ = false;
        split_->configure(input, vector, outputWidth, outputHeight, key);
        regionX_ = 0;
        regionW_ = at;
        composedOf_[0] = composedOf_[1] = 0;
    }
    else if (!child_)
    {
        split_.reset();
        regionX_ = 0;
        regionW_ = 0;
    }
    DisplaySettings own = settings;
    if (split_ && own.mode == "vectorscope")
    {
        own.mode = "luma";
    }
    auto const layout = makeModeLayout(outputWidth, outputHeight, own.mode, regionX_, regionW_);
    int const columns = histogramColumns(layout, input.width);
    int const bins = histogramBins(layout);
    maxGrains_ = 1;
    grains_ = 0;
    lineStep_ = settings.lineStep;
    if (input.width > 0)
    {
        // The counts of an update hold `frames` frames of `fields` grains (§4.3): 16-bit cells
        // when they fit, else 32-bit cells (AnalysePlan::wide).
        auto const grainsWanted = std::max(1, input.fields) * std::max(1, input.frames);
        analyse_ = makeAnalysePlan(input.width, input.height, input.stride, std::max(1, settings.lineStep), settings.pixelStep, columns, bins, stripColumns_,
            scopeKindOf(own.mode), grainsWanted, threads(), settings.vectorZoom, settings.traceColor == "picture");
        if (analyse_.kind == ScopeKind::Yrgb)
        {
            yrgbLuma_ = makeAnalysePlan(input.width, input.height, input.stride, std::max(1, settings.lineStep), settings.pixelStep, columns, bins, stripColumns_,
                ScopeKind::Luma, grainsWanted, threads(), 1, false);
            yrgbRgb_ = makeAnalysePlan(input.width, input.height, input.stride, std::max(1, settings.lineStep), settings.pixelStep, columns, bins, stripColumns_,
                ScopeKind::Rgb, grainsWanted, threads(), 1, false);
            // The same largest cell as the four planes, so the same cell width (the merge adds
            // cell by cell).
            yrgbLuma_.wide = analyse_.wide;
            yrgbRgb_.wide = analyse_.wide;
            yrgbLumaHist_.reset(yrgbLuma_);
            yrgbRgbHist_.reset(yrgbRgb_);
        }
        auto const perGrain = std::max<std::uint64_t>(1, analyse_.maxCellCount);
        maxGrains_ = static_cast<int>(std::min<std::uint64_t>(1u << 20, std::max<std::uint64_t>(1, (analyse_.wide ? 0xffffffffull : 65535ull) / perGrain)));
        hist_.reset(analyse_);
    }
    else
    {
        analyse_ = AnalysePlan{};
        hist_ = Histogram{};
    }
    stripSplit_ = analyse_.partStart.empty() ? std::vector<int>(static_cast<std::size_t>(threads()) + 1, 0) : analyse_.partStart;
    input_ = input;
    settings_ = own;
    outputWidth_ = outputWidth;
    outputHeight_ = outputHeight;
    key_ = key;
    configured_ = true;
    painter_.configure(paintParams());
    return true;
}

PaintParams ScopeEngine::paintParams() const
{
    auto const layout = makeModeLayout(outputWidth_, outputHeight_, settings_.mode, regionX_, regionW_);
    // Per grain; the painter scales them by the grains of each update.
    PlaneCounts counts;
    for (std::size_t p = 0; p < static_cast<std::size_t>(kMaxPlanes); ++p)
    {
        auto const plane = static_cast<int>(p) < analyse_.planes ? p : 0;
        counts.samples[p] = analyse_.planeSamples[plane];
        counts.maxCount[p] = analyse_.planeMaxCell[plane];
    }
    return PaintParams{settings_, outputWidth_, outputHeight_, histogramColumns(layout, input_.width), counts, input_.width > 0, key_, analyse_.sumShift,
        columnWeights(analyse_), regionX_, regionW_};
}

void ScopeEngine::fit(Histogram& hist) const
{
    bool const sized = hist.columns == analyse_.columns && hist.bins == analyse_.bins && hist.planes == analyse_.planes && hist.wide == analyse_.wide &&
                       hist.extra == (analyse_.trashCell != 0 ? 1u : 0u) && hist.sums.size() == (analyse_.sums > 0 ? static_cast<std::size_t>(analyse_.bins) * static_cast<std::size_t>(analyse_.sumColumns) + hist.extra : 0) &&
                       hist.scratchCells() == (analyse_.twoSubs ? hist.cells() + hist.extra : 0) &&
                       hist.cells() == analyse_.planeCells * static_cast<std::size_t>(analyse_.planes);
    if (!sized)
    {
        hist.reset(analyse_);
    }
}

std::uint64_t ScopeEngine::analyseRange(AnalysePlan const& plan, std::uint8_t const* v210, Histogram& hist, StripRange range) const
{
    if (level_ == SimdLevel::Avx512)
    {
        return analyseAvx512(plan, v210, hist, range);
    }
    if (level_ == SimdLevel::Avx2)
    {
        return analyseAvx2(plan, v210, hist, range);
    }
    return analyseScalar(plan, v210, hist, range);
}

std::uint64_t ScopeEngine::analysePlan(AnalysePlan const& plan, std::uint8_t const* v210, Histogram& hist) const
{
    if (pool_ == nullptr)
    {
        return analyseRange(plan, v210, hist, {});
    }
    // Strip workers: each analyses its strips; their columns are disjoint (splitStrips). Each
    // gamut count on its own cache line.
    struct alignas(64) Count
    {
        std::uint64_t value = 0;
    };
    std::array<Count, 8> outOfGamut{};
    pool_->run([&](int k) {
        auto const i = static_cast<std::size_t>(k);
        outOfGamut[i].value = analyseRange(plan, v210, hist, {stripSplit_[i], stripSplit_[i + 1]});
    });
    std::uint64_t total = 0;
    for (auto const& count : outOfGamut)
    {
        total += count.value;
    }
    return total;
}

void ScopeEngine::analyse(std::uint8_t const* v210, Histogram& hist) const
{
    if (input_.width <= 0)
    {
        return;
    }
    fit(hist);
    if (analyse_.kind != ScopeKind::Yrgb)
    {
        hist.outOfGamut += analysePlan(analyse_, v210, hist);
        return;
    }
    // The yRGB parade: Y′ and R′G′B′ with their own (SIMD) steps, then added plane by plane.
    // The sum is exact, so the counts equal the scalar reference step's (analyseGroupYrgb).
    for (auto* sub : {&yrgbLumaHist_, &yrgbRgbHist_})
    {
        auto const& plan = sub == &yrgbLumaHist_ ? yrgbLuma_ : yrgbRgb_;
        if (sub->cells() != plan.planeCells * static_cast<std::size_t>(plan.planes) || sub->wide != plan.wide || sub->scratchCells() != (plan.twoSubs ? sub->cells() : 0))
        {
            sub->reset(plan);
        }
    }
    analysePlan(yrgbLuma_, v210, yrgbLumaHist_);
    hist.outOfGamut += analysePlan(yrgbRgb_, v210, yrgbRgbHist_);
    auto const merge = [&]<class C>() {
        auto* dst = hist.data<C>();
        auto* luma = yrgbLumaHist_.data<C>();
        auto* rgb = yrgbRgbHist_.data<C>();
        auto const cells = analyse_.planeCells;
        for (std::size_t i = 0; i < cells; ++i)
        {
            dst[i] = static_cast<C>(dst[i] + luma[i]);
            luma[i] = 0;
        }
        for (std::size_t i = 0; i < 3 * cells; ++i)
        {
            dst[cells + i] = static_cast<C>(dst[cells + i] + rgb[i]);
            rgb[i] = 0;
        }
    };
    if (hist.wide)
    {
        merge.template operator()<std::uint32_t>();
    }
    else
    {
        merge.template operator()<std::uint16_t>();
    }
}

void ScopeEngine::analyse(std::uint8_t const* v210)
{
    if (input_.width > 0)
    {
        analyse(v210, hist_);
        ++grains_;
    }
    if (split_)
    {
        split_->analyse(v210);
    }
}

void ScopeEngine::clear()
{
    grains_ = 0;
    hist_.clear();
    if (split_)
    {
        split_->clear();
    }
}

void ScopeEngine::compose()
{
    if (!split_)
    {
        return;
    }
    auto const own = painter_.stillShared();
    auto const other = split_->painter_.stillShared();
    if (composite_ != nullptr && composedOf_[0] == painter_.stillVersion() && composedOf_[1] == split_->painter_.stillVersion())
    {
        return;
    }
    // Our part left of the boundary, the vectorscope's right of it, row by row (fill and key).
    auto picture = std::make_shared<std::vector<std::uint8_t>>(*own);
    if (other->size() == picture->size())
    {
        auto const at = static_cast<std::size_t>(split_->regionX_);
        auto const fillRow = v210RowBytes(outputWidth_);
        auto const fillAt = at / 6 * 16;
        auto const fillBytes = fillRow * static_cast<std::size_t>(outputHeight_);
        for (int y = 0; y < outputHeight_; ++y)
        {
            auto const row = static_cast<std::size_t>(y) * fillRow;
            std::memcpy(picture->data() + row + fillAt, other->data() + row + fillAt, fillRow - fillAt);
        }
        if (key_)
        {
            auto const keyRow = alphaRowBytes(outputWidth_);
            auto const keyAt = at / 6 * 8;
            for (int y = 0; y < outputHeight_; ++y)
            {
                auto const row = fillBytes + static_cast<std::size_t>(y) * keyRow;
                std::memcpy(picture->data() + row + keyAt, other->data() + row + keyAt, keyRow - keyAt);
            }
        }
    }
    composite_ = std::move(picture);
    ++compositeVersion_;
    composedOf_[0] = painter_.stillVersion();
    composedOf_[1] = split_->painter_.stillVersion();
}

void ScopeEngine::measureUpdate(int grains)
{
    auto const pixels = analyse_.planeSamples[0] * static_cast<std::uint64_t>(std::max(1, grains));
    measurements_ = measure(analyse_.kind, totals_, hist_.outOfGamut, pixels);
    measurements_.update = ++measuredUpdates_;
    measurements_.mode = settings_.mode;
}

void ScopeEngine::render(std::string const& caption, std::string const& state, std::uint8_t* dst)
{
    if (split_)
    {
        // Both scopes: their trace groups over the still picture of both.
        std::vector<TraceGroup> groups;
        trace(caption, state, groups);
        std::memcpy(dst, composite_->data(), composite_->size());
        applyTrace(groups, dst);
        return;
    }
    // Without analysed grains (a redraw whose grain left the ring) the last measurements stay.
    if (painter_.render(hist_, caption, state, dst, grains_, analyse_.kind == ScopeKind::Rgb || analyse_.kind == ScopeKind::Vector ? nullptr : &totals_) && grains_ > 0)
    {
        measureUpdate(grains_);
    }
    hist_.outOfGamut = 0;
    grains_ = 0;
}

void ScopeEngine::trace(std::string const& caption, std::string const& state, std::vector<TraceGroup>& out)
{
    // Without analysed grains (a redraw whose grain left the ring) the last measurements stay.
    if (painter_.trace(hist_, caption, state, out, grains_, analyse_.kind == ScopeKind::Rgb || analyse_.kind == ScopeKind::Vector ? nullptr : &totals_) && grains_ > 0)
    {
        measureUpdate(grains_);
    }
    hist_.outOfGamut = 0;
    grains_ = 0;
    if (split_)
    {
        // The vectorscope's groups after ours (their regions do not overlap).
        split_->trace("", state, splitTrace_);
        out.insert(out.end(), splitTrace_.begin(), splitTrace_.end());
        compose();
    }
}

void ScopeEngine::setWebCapture(std::vector<WebProfile> const& profiles)
{
    webProfiles_ = profiles;
    painter_.setWebCapture(profiles);
    if (split_)
    {
        split_->setWebCapture(profiles);
    }
}

std::vector<WebTrace> ScopeEngine::webTraces(std::string const& state)
{
    std::vector<WebTrace> traces;
    auto& own = painter_.web();
    for (std::size_t i = 0; i < webProfiles_.size(); ++i)
    {
        WebTrace trace;
        trace.profile = webProfiles_[i].name;
        trace.state = state;
        trace.layout = requested_.layout;
        trace.splitRatio = requested_.splitRatio;
        trace.units = requested_.graticuleUnits;
        trace.limitedRange = requested_.limitedRange;
        trace.graticuleLevel = requested_.graticuleLevel;
        trace.graticuleWidth = requested_.graticuleWidth;
        trace.traceColor = requested_.traceColor;
        if (state.empty() && i < own.size())
        {
            if (own[i].valid)
            {
                trace.scopes.push_back(std::move(own[i]));
            }
            if (split_ && i < split_->painter_.web().size() && split_->painter_.web()[i].valid)
            {
                trace.scopes.push_back(std::move(split_->painter_.web()[i]));
            }
        }
        traces.push_back(std::move(trace));
    }
    own.clear();
    if (split_)
    {
        split_->painter_.web().clear();
    }
    return traces;
}
} // namespace scopes
