#include "VectorRasterizer.h"

#include "Skia/Skia.h"
#include "Writer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

namespace sc::Adobe {
    namespace {
        struct PathPoint {
            float x = 0.f;
            float y = 0.f;
        };

        float SignedArea(const Animate::Publisher::FilledElementPath& path) {
            std::vector<Animate::Publisher::Point2D> points;
            path.Rasterize(points);
            if (points.size() < 3)
                return 0.f;

            double area = 0.0;
            for (size_t i = 0; points.size() > i; i++) {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                area += (double) a.x * b.y - (double) b.x * a.y;
            }
            return (float) (area * 0.5);
        }

        SkPath ReversePath(const SkPath& path) {
            SkPathBuilder reversed;
            SkPathPriv::ReverseAddPath(&reversed, path);
            return reversed.detach();
        }

        bool SameWinding(float contourArea, float holeArea) {
            if (std::fabs(contourArea) < 0.01f || std::fabs(holeArea) < 0.01f)
                return false;
            return (contourArea < 0.f) == (holeArea < 0.f);
        }
    }

    void VectorRasterizer::RoundBound(SkRect& rect) {
        rect.setLTRB(std::round(rect.left()),
                     std::round(rect.top()),
                     std::round(rect.right()),
                     std::round(rect.bottom()));
    }

    void VectorRasterizer::CreatePath(const Animate::Publisher::FilledElementPath& path, SkPathBuilder& contour) {
        bool started = false;

        for (size_t i = 0; path.Count() > i; i++) {
            const VectorSegment& segment = path.GetSegment(i);

            switch (segment.SegmentType()) {
                case VectorSegment::Type::Line: {
                    const auto& seg = (const VectorLineSegment&) segment;
                    const PathPoint begin {seg.begin.x, seg.begin.y};
                    const PathPoint end {seg.end.x, seg.end.y};

                    if (!started) {
                        contour.moveTo(begin.x, begin.y);
                        started = true;
                    }

                    contour.lineTo(end.x, end.y);
                } break;
                case VectorSegment::Type::Cubic: {
                    const auto& seg = (const VectorCubicSegment&) segment;
                    const PathPoint begin {seg.begin.x, seg.begin.y};
                    const PathPoint control_l {seg.control_l.x, seg.control_l.y};
                    const PathPoint control_r {seg.control_r.x, seg.control_r.y};
                    const PathPoint end {seg.end.x, seg.end.y};

                    if (!started) {
                        contour.moveTo(begin.x, begin.y);
                        started = true;
                    }

                    contour.cubicTo(control_l.x, control_l.y, control_r.x, control_r.y, end.x, end.y);
                } break;
                case VectorSegment::Type::Quad: {
                    const auto& seg = (const VectorQuadSegment&) segment;
                    const PathPoint begin {seg.begin.x, seg.begin.y};
                    const PathPoint control {seg.control.x, seg.control.y};
                    const PathPoint end {seg.end.x, seg.end.y};

                    if (!started) {
                        contour.moveTo(begin.x, begin.y);
                        started = true;
                    }

                    contour.quadTo(control.x, control.y, end.x, end.y);
                } break;
                default:
                    break;
            }
        }

        contour.close();
    }

    void VectorRasterizer::Add(const RawShape& raw, const VectorMatrix& matrix) {
        SkMatrix path_matrix =
            SkMatrix::MakeAll(matrix.a, matrix.c, matrix.tx, matrix.b, matrix.d, matrix.ty, 0.f, 0.f, 1.f);

        SkShape& shape = m_queue.emplace_back();
        shape.style = raw.style;
        shape.fillType = SkPathFillType::kWinding;

        const float contour_area = SignedArea(raw.contour);

        // Convert all holes to paths. Winding is fixed here from the source path
        // signed area. SkShape only assembles the already-oriented paths.
        for (const auto& hole : raw.holes) {
            SkPathBuilder builder;
            VectorRasterizer::CreatePath(hole, builder);
            builder.transform(path_matrix);

            SkPath hole_path = builder.detach();
            if (SameWinding(contour_area, SignedArea(hole)))
                hole_path = ReversePath(hole_path);

            shape.holes.emplace_back(std::move(hole_path));
        }

        SkPathBuilder builder;
        VectorRasterizer::CreatePath(raw.contour, builder);
        builder.transform(path_matrix);
        shape.contour = builder.detach();
    }

    bool VectorRasterizer::Empty() const {
        return m_queue.empty();
    }

    bool VectorRasterizer::GetImage(wk::RawImageRef& image, VectorMatrix& matrix, float resolution) {
        SkRect bound;
        for (const SkShape& shape : m_queue) {
            bound.join(shape.contour.getBounds());
        }
        bound.sort();

        wk::PointF shape_offset;
        shape_offset.x = bound.x();
        shape_offset.y = bound.y();

        VectorRasterizer::RoundBound(bound);
        if (!CreateCanvas(bound, resolution))
            return false;

        wk::PointF region_offset;
        region_offset.x = -shape_offset.x;
        region_offset.y = -shape_offset.y;

        BlendCoverage(region_offset, resolution);
        ReleaseCanvas();

        image = std::move(m_image);

        const float outputScale = 1.f / resolution;
        matrix.a = outputScale;
        matrix.d = outputScale;
        matrix.tx = shape_offset.x / outputScale;
        matrix.ty = shape_offset.y / outputScale;

        m_queue.clear();
        return true;
    }

    bool VectorRasterizer::CreateCanvas(const SkRect& bound, float resolution) {
        uint16_t width = static_cast<uint16_t>(std::ceil(bound.width()) * resolution);
        uint16_t height = static_cast<uint16_t>(std::ceil(bound.height()) * resolution);
        if (width == 0 || height == 0)
            return false;

        m_image =
            wk::CreateRef<wk::RawImage>(width, height, wk::Image::PixelDepth::RGBA8, wk::Image::ColorSpace::Linear);

        sk_sp<SkColorSpace> colorSpace = SkColorSpace::MakeSRGB();
        SkImageInfo info = SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType, colorSpace);
        size_t rowBytes = info.minRowBytes();
        m_canvas = SkSurfaces::WrapPixels(info, m_image->data(), rowBytes);
        return true;
    }

    void VectorRasterizer::ReleaseCanvas() {
        m_canvas.reset();
    }

    void VectorRasterizer::CreateFillPaint(const VectorRegion::SolidFill& fill, SkPaint& paint) const {
        paint.setColor(SkColorSetARGB(fill.color.alpha, fill.color.red, fill.color.green, fill.color.blue));
        paint.setStyle(SkPaint::kFill_Style);
    }

    void VectorRasterizer::CreateFillPaint(const VectorRegion::BitmapFill& fill,
                                           SkPaint& paint,
                                           wk::PointF offset,
                                           const SkMatrix& resolution_matrix) const {
        sk_sp<SkData> data;
        {
            // The temporary file is shared between extraction threads
            std::lock_guard<std::mutex> lock(m_writer.ImageMutex());

            fs::path exported_path = m_writer.pattern_temp_path;
            fill.bitmap.ExportImage(exported_path);
            data = SkData::MakeFromFileName(exported_path.string().c_str());
        }
        if (!data)
            return;

        SkCodec::Result decode_result;
        auto codec = SkPngDecoder::Decode(data, &decode_result);
        if (decode_result != SkCodec::kSuccess)
            return;

        auto [bitmap, image_result] = codec->getImage();
        if (image_result != SkCodec::kSuccess)
            return;

        SkTileMode mode = fill.is_clipped ? SkTileMode::kRepeat : SkTileMode::kDecal;
        SkSamplingOptions sampling(SkFilterMode::kLinear, SkMipmapMode::kNone);

        auto matrix = fill.bitmap.Transformation();
        SkMatrix pattern_matrix = SkMatrix::MakeAll(matrix.a / Animate::DOM::TWIPS_PER_PIXEL,
                                                    matrix.c / Animate::DOM::TWIPS_PER_PIXEL,
                                                    matrix.tx + offset.x,
                                                    matrix.b / Animate::DOM::TWIPS_PER_PIXEL,
                                                    matrix.d / Animate::DOM::TWIPS_PER_PIXEL,
                                                    matrix.ty + offset.y,
                                                    0,
                                                    0,
                                                    1.f);

        SkMatrix scaled_matrix = SkMatrix::Concat(resolution_matrix, pattern_matrix);

        paint.setShader(bitmap->makeShader(mode, mode, sampling, scaled_matrix));
    }

    void VectorRasterizer::CreateFillPaint(const VectorRegion::GradientFill& fill,
                                           SkPaint& paint,
                                           wk::PointF offset,
                                           const SkMatrix& scale_matrix) const {
        using namespace Animate::DOM;

        // Animate emits degenerate gradient transforms (zero scale, zero determinant).
        // Inverting that matrix inside Skia's gradient shader yields black, while Animate
        // paints the first key color as a solid fill. Uniform gradients collapse to the
        // same solid color regardless of their matrix.
        if (!fill.points.empty()) {
            const auto& first = fill.points.front().color;
            const bool uniform = std::all_of(fill.points.begin(), fill.points.end(), [&](const auto& point) {
                return point.color.alpha == first.alpha && point.color.red == first.red &&
                       point.color.green == first.green && point.color.blue == first.blue;
            });
            const float determinant = (fill.matrix.a * fill.matrix.d) - (fill.matrix.b * fill.matrix.c);
            const bool degenerateMatrix = std::abs(determinant) <= 1e-12f;
            if (uniform || degenerateMatrix) {
                paint.setColor(SkColorSetARGB(first.alpha, first.red, first.green, first.blue));
                paint.setStyle(SkPaint::kFill_Style);
                return;
            }
        }

        sk_sp<SkShader> shader;

        SkTileMode tile_mode = SkTileMode::kDecal;
        switch (fill.spread) {
            case FillStyle::GradientSpread::GRADIENT_SPREAD_EXTEND:
                tile_mode = SkTileMode::kClamp;
                break;
            case FillStyle::GradientSpread::GRADIENT_SPREAD_REFLECT:
                tile_mode = SkTileMode::kMirror;
                break;
            case FillStyle::GradientSpread::GRADIENT_SPREAD_REPEAT:
                tile_mode = SkTileMode::kRepeat;
                break;
            default:
                break;
        }

        VectorMatrix matrix = fill.matrix;
        SkMatrix pattern_matrix = SkMatrix::MakeAll(matrix.a,
                                                    matrix.c,
                                                    matrix.tx + offset.x,
                                                    matrix.b,
                                                    matrix.d,
                                                    matrix.ty + offset.y,
                                                    0.f,
                                                    0.f,
                                                    1.f);

        pattern_matrix = SkMatrix::Concat(scale_matrix, pattern_matrix);

        std::vector<SkColor4f> colors;
        colors.reserve(fill.points.size());

        std::vector<SkScalar> positions;
        positions.reserve(fill.points.size());

        for (auto& point : fill.points) {
            colors.emplace_back(SkColor4f::FromColor(
                SkColorSetARGB(point.color.alpha, point.color.red, point.color.green, point.color.blue)));

            positions.push_back((float) point.pos / 0xFF);
        };

        SkGradient::Colors gradient_colors(SkSpan<const SkColor4f>(colors), SkSpan<const float>(positions), tile_mode);
        SkGradient::Interpolation interp;
        SkGradient gradient(gradient_colors, interp);

        switch (fill.type) {
            case VectorRegion::GradientFill::FillType::Linear: {
                const SkPoint points[2] = {SkPoint::Make(static_cast<float>(-0x333), 0.f),
                                           SkPoint::Make(static_cast<float>(0x333), 0.f)};
                shader = SkShaders::LinearGradient(points, gradient, &pattern_matrix);
            } break;
            case VectorRegion::GradientFill::FillType::Radial: {
                shader = SkShaders::TwoPointConicalGradient(SkPoint::Make(static_cast<float>(fill.focal_point), 0.f),
                                                            0.0f,
                                                            SkPoint::Make(0.f, 0.f),
                                                            static_cast<float>(0x333),
                                                            gradient,
                                                            &pattern_matrix);
            } break;
            default:
                return;
        }

        paint.setShader(shader);
    }

    void VectorRasterizer::BlendCoverage(wk::PointF offset, float resolution) {
        const int width = (int) m_image->width();
        const int height = (int) m_image->height();
        if (width <= 0 || height <= 0)
            return;

        const size_t pixels = (size_t) width * (size_t) height;
        std::vector<float> sumCoverage(pixels, 0.f);
        std::vector<float> remaining(pixels, 0.f);
        std::vector<float> colorR(pixels, 0.f);
        std::vector<float> colorG(pixels, 0.f);
        std::vector<float> colorB(pixels, 0.f);
        std::vector<uint8_t> scratch(pixels * 4);

        SkImageInfo info =
            SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType, SkColorSpace::MakeSRGB());
        sk_sp<SkSurface> isolated = SkSurfaces::Raster(info);
        if (!isolated)
            return;
        SkCanvas* target = isolated->getCanvas();
        const size_t rowBytes = info.minRowBytes();

        SkMatrix scale_matrix = SkMatrix::Scale(resolution, resolution);
        SkMatrix offset_matrix = SkMatrix::Translate(offset.x, offset.y);
        SkMatrix resolution_matrix = SkMatrix::Concat(scale_matrix, offset_matrix);

        auto DrawItem = [&](const SkShape& shape) {
            target->clear(SK_ColorTRANSPARENT);

            SkPaint paint;
            paint.setAntiAlias(true);
            std::visit(Overloaded {[&](const VectorRegion::SolidFill& fill) { CreateFillPaint(fill, paint); },
                                   [&](const VectorRegion::BitmapFill& fill) {
                                       CreateFillPaint(fill, paint, offset, scale_matrix);
                                   },
                                   [&](const VectorRegion::GradientFill& fill) {
                                       CreateFillPaint(fill, paint, offset, scale_matrix);
                                   }},
                       shape.style);

            target->drawPath(shape.GetPath(&resolution_matrix), paint);
            return isolated->readPixels(info, scratch.data(), rowBytes, 0, 0);
        };

        const size_t count = m_queue.size();

        // One coverage domain for the whole shape. Complementary AA edges from
        // adjacent regions sum to full coverage, so seams never show background.
        for (const SkShape& shape : m_queue) {
            if (!DrawItem(shape))
                continue;

            for (size_t pixel = 0; pixel < pixels; pixel++)
                sumCoverage[pixel] += scratch[pixel * 4 + 3];
        }

        for (size_t pixel = 0; pixel < pixels; pixel++)
            remaining[pixel] = std::min(sumCoverage[pixel], 255.f);

        // Static elements are queued bottom-to-top. Allocate visible color in reverse
        // paint order so topmost regions claim their coverage first. Lower regions
        // only get what is left; overlaps keep the upper style instead of averaging
        // different fills into one translucent color.
        for (size_t index = count; index > 0; index--) {
            const SkShape& shape = m_queue[index - 1];
            if (!DrawItem(shape))
                continue;

            for (size_t pixel = 0; pixel < pixels; pixel++) {
                const float coverage = scratch[pixel * 4 + 3];
                if (coverage <= 0.f)
                    continue;

                const float available = remaining[pixel];
                if (available <= 0.f)
                    continue;

                const float used = std::min(coverage, available);
                remaining[pixel] = available - used;
                const float factor = used / coverage;
                const size_t out = pixel * 4;
                colorR[pixel] += scratch[out + 0] * factor;
                colorG[pixel] += scratch[out + 1] * factor;
                colorB[pixel] += scratch[out + 2] * factor;
            }
        }

        uint8_t* output = m_image->data();
        for (size_t pixel = 0; pixel < pixels; pixel++) {
            const float alpha = std::min(sumCoverage[pixel], 255.f);
            const size_t out = pixel * 4;
            output[out + 0] = (uint8_t) std::clamp(colorR[pixel], 0.f, alpha);
            output[out + 1] = (uint8_t) std::clamp(colorG[pixel], 0.f, alpha);
            output[out + 2] = (uint8_t) std::clamp(colorB[pixel], 0.f, alpha);
            output[out + 3] = (uint8_t) alpha;
        }
    }
}
