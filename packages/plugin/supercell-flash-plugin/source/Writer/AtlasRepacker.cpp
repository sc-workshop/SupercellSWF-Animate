#include "Writer.h"
#include "atlas_generator/Generator.h"
#include "core/parallel/enumerate.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

namespace sc::Adobe {
    using namespace flash;
    using namespace wk;

    namespace {
        using PointI = wk::Point_t<int32_t>;
        using RectI = wk::Rect_t<int32_t>;
        using PointF = wk::PointF;
        using ImageSize = wk::Image::SizeT;

        wk::RawImageRef DecodeTexture(const SWFTexture& texture) {
            wk::Ref<wk::RawImage> image = texture.raw_image();
            if (!image)
                throw Exception("Failed to decode atlas texture");

            Image::PixelDepth depth = image->depth();
            switch (image->base_type()) {
                case Image::BasePixelType::RGBA:
                    depth = Image::PixelDepth::RGBA8;
                    break;
                case Image::BasePixelType::RGB:
                    depth = Image::PixelDepth::RGB8;
                    break;
                case Image::BasePixelType::LA:
                    depth = Image::PixelDepth::LUMINANCE8_ALPHA8;
                    break;
                case Image::BasePixelType::L:
                    depth = Image::PixelDepth::LUMINANCE8;
                    break;
                default:
                    throw Exception("Unsupported atlas texture format");
            }

            if (image->depth() == depth)
                return image;

            wk::RawImageRef result =
                wk::CreateRef<wk::RawImage>(image->width(), image->height(), depth, image->colorspace());
            Image::remap(image->data(), result->data(), image->width(), image->height(), image->depth(), depth);
            return result;
        }

        const wk::RawImage& SourceImage(const std::vector<const wk::RawImage*>& images, uint32_t index) {
            if (index >= images.size() || !images[index])
                throw Exception("Invalid texture index during atlas repack");

            return *images[index];
        }

        template <typename T>
        bool IsDumbVertices(const std::vector<wk::Point_t<T>>& points, bool simple = false) {
            std::set<std::tuple<float, float>> unique;
            for (const wk::Point_t<T>& point : points) {
                unique.emplace(static_cast<float>(point.x), static_cast<float>(point.y));
                if (unique.size() >= 3)
                    break;
            }

            if (unique.size() != 2)
                return false;
            if (simple)
                return true;

            auto it = unique.begin();
            const std::tuple<float, float> first = *it++;
            const std::tuple<float, float> second = *it;
            return std::get<0>(first) != std::get<0>(second) && std::get<1>(first) != std::get<1>(second);
        }

        template <typename T>
        wk::Rect_t<T> RawBound(const std::vector<wk::Point_t<T>>& points) {
            wk::Rect_t<T> result(std::numeric_limits<T>::max(),
                                 std::numeric_limits<T>::lowest(),
                                 std::numeric_limits<T>::lowest(),
                                 std::numeric_limits<T>::max());

            for (const wk::Point_t<T>& point : points) {
                result.left = std::min(result.left, point.x);
                result.bottom = std::min(result.bottom, point.y);
                result.right = std::max(result.right, point.x);
                result.top = std::max(result.top, point.y);
            }

            return result;
        }

        // Expand only diagonal two-point polygons. Axis-aligned lines keep
        // their true span, so they are not mistaken for colorfills.
        template <typename T>
        wk::Rect_t<T> SpriteBound(const std::vector<wk::Point_t<T>>& points) {
            wk::Rect_t<T> result = RawBound(points);

            if (IsDumbVertices(points)) {
                result.right = result.left + 1;
                result.top = result.bottom + 1;
            }

            return result;
        }

        template <typename T>
        wk::Point_t<T> BoundSize(const wk::Rect_t<T>& bound) {
            if (bound.left > bound.right || bound.bottom > bound.top)
                return wk::Point_t<T>(0, 0);

            return wk::Point_t<T>(std::abs(bound.right - bound.left), std::abs(bound.top - bound.bottom));
        }

        int32_t PositiveExtent(int32_t value) {
            return value < 1 ? 1 : value;
        }

        PointI ReadUvPoint(const wk::RawImage& image, float u, float v) {
            const auto width = static_cast<int32_t>(image.width());
            const auto height = static_cast<int32_t>(image.height());

            return PointI(std::clamp<int32_t>(static_cast<int32_t>(std::ceil(static_cast<double>(u) * width)),
                                              0,
                                              width),
                          std::clamp<int32_t>(static_cast<int32_t>(std::ceil(static_cast<double>(v) * height)),
                                              0,
                                              height));
        }

        std::vector<PointI> ReadUvPoints(const wk::RawImage& image, const ShapeDrawBitmapCommand& command) {
            std::vector<PointI> points;
            points.reserve(command.vertices.size());

            for (const ShapeDrawBitmapCommandVertex& vertex : command.vertices)
                points.push_back(ReadUvPoint(image, vertex.u, vertex.v));

            return points;
        }

        void CopyRegion(const wk::RawImage& source, wk::RawImage& destination, PointI source_offset) {
            if (source.depth() != destination.depth())
                throw Exception("Sprite copy received mismatched pixel depths");

            if (source_offset.x < 0 || source_offset.y < 0 || source_offset.x >= static_cast<int32_t>(source.width()) ||
                source_offset.y >= static_cast<int32_t>(source.height()))
                return;

            const int32_t width =
                std::min<int32_t>(static_cast<int32_t>(source.width()) - source_offset.x, destination.width());
            const int32_t height =
                std::min<int32_t>(static_cast<int32_t>(source.height()) - source_offset.y, destination.height());

            for (int32_t h = 0; height > h; h++) {
                for (int32_t w = 0; width > w; w++) {
                    wk::Memory::copy(source.at(static_cast<ImageSize>(w + source_offset.x),
                                               static_cast<ImageSize>(h + source_offset.y)),
                                     destination.at(static_cast<ImageSize>(w), static_cast<ImageSize>(h)),
                                     source.pixel_size());
                }
            }
        }

        ColorRGBA SampleColor(const wk::RawImage& image, PointI point) {
            switch (image.base_type()) {
                case Image::BasePixelType::RGBA:
                    return image.at<ColorRGBA>(static_cast<ImageSize>(point.x), static_cast<ImageSize>(point.y));
                case Image::BasePixelType::RGB: {
                    const ColorRGB& pixel =
                        image.at<ColorRGB>(static_cast<ImageSize>(point.x), static_cast<ImageSize>(point.y));
                    return ColorRGBA(pixel.r, pixel.g, pixel.b, 0xFF);
                }
                case Image::BasePixelType::LA: {
                    const ColorLA& pixel =
                        image.at<ColorLA>(static_cast<ImageSize>(point.x), static_cast<ImageSize>(point.y));
                    return ColorRGBA(pixel.l, pixel.l, pixel.l, pixel.a);
                }
                case Image::BasePixelType::L: {
                    const uint8_t pixel =
                        image.at<uint8_t>(static_cast<ImageSize>(point.x), static_cast<ImageSize>(point.y));
                    return ColorRGBA(pixel, pixel, pixel, 0xFF);
                }
                default:
                    throw Exception("Unsupported atlas texture format");
            }
        }

        bool IsColorFill(const ShapeDrawBitmapCommand& command) {
            if (command.vertices.empty())
                return true;

            const auto& first = command.vertices.front();
            for (const ShapeDrawBitmapCommandVertex& vertex : command.vertices) {
                if (vertex.u != first.u || vertex.v != first.v)
                    return false;
            }
            return true;
        }

        PointI ClampSamplePoint(const wk::RawImage& image, PointI point) {
            point.x = std::clamp<int32_t>(point.x, 0, static_cast<int32_t>(image.width()) - 1);
            point.y = std::clamp<int32_t>(point.y, 0, static_cast<int32_t>(image.height()) - 1);
            return point;
        }

        // External commands are deduplicated by the region they are cut from:
        // same texture and same UV bounds mean the same pixels, regardless of
        // whether the vertices are stored in fan or strip order.
        struct SpriteKey {
            uint32_t texture_index = 0;
            RectI bound;

            bool operator<(const SpriteKey& other) const {
                return std::tie(texture_index, bound.left, bound.top, bound.right, bound.bottom) <
                       std::tie(other.texture_index,
                                other.bound.left,
                                other.bound.top,
                                other.bound.right,
                                other.bound.bottom);
            }
        };

        // Only treat a scaling-grid shape as a 9-slice proxy when its commands
        // form one solid bitmap region. Otherwise overlays or foreign commands
        // produce a proxy spanning the whole destination space.
        //
        // A packed 9-slice can have its slices split across source textures. UVs
        // are texture-local, so adjacency must be checked in destination space.
        // The proxy is built per texture group in AddExternalAtlasItems().
        bool IsSolid9Slice(const Shape& shape) {
            if (shape.commands.size() < 2)
                return false;

            const size_t vertex_count = shape.commands.front().vertices.size();
            if (vertex_count < 3)
                return false;

            for (const ShapeDrawBitmapCommand& command : shape.commands) {
                if (command.vertices.size() != vertex_count)
                    return false;
            }

            auto shares_vertex = [](const ShapeDrawBitmapCommand& first, const ShapeDrawBitmapCommand& second) {
                return std::any_of(first.vertices.begin(),
                                   first.vertices.end(),
                                   [&second](const ShapeDrawBitmapCommandVertex& vertex) {
                                       return std::any_of(second.vertices.begin(),
                                                          second.vertices.end(),
                                                          [&vertex](const ShapeDrawBitmapCommandVertex& other) {
                                                              return other.x == vertex.x && other.y == vertex.y;
                                                          });
                                   });
            };

            // Every command in a 3+ patch region shares an edge with at least two
            // neighbors. Two-patch regions only have one possible neighbor.
            const size_t required_neighbors = std::min<size_t>(2, shape.commands.size() - 1);
            for (uint32_t i = 0; shape.commands.size() > i; i++) {
                const ShapeDrawBitmapCommand& first = shape.commands[i];

                size_t neighbors = 0;
                for (uint32_t t = 0; shape.commands.size() > t; t++) {
                    if (i == t)
                        continue;

                    if (shares_vertex(first, shape.commands[t]) && ++neighbors >= required_neighbors)
                        break;
                }

                if (neighbors < required_neighbors)
                    return false;
            }

            return true;
        }

        void AddRectangleVertices(AtlasGenerator::Item& item) {
            const uint16_t width = static_cast<uint16_t>(item.width());
            const uint16_t height = static_cast<uint16_t>(item.height());

            item.vertices.resize(4);
            item.vertices[3] = AtlasGenerator::Vertex(0, 0, 0, 0);
            item.vertices[2] = AtlasGenerator::Vertex(0, height, 0, height);
            item.vertices[1] = AtlasGenerator::Vertex(width, height, width, height);
            item.vertices[0] = AtlasGenerator::Vertex(width, 0, width, 0);
        }

        PointF PlaceUv(const AtlasGenerator::Item& item, const PointF& local) {
            PointF result = local;
            item.transform.transform_point(result);
            return result;
        }

        void WriteUv(ShapeDrawBitmapCommandVertex& vertex, const PointF& uv, const wk::RawImage& atlas) {
            vertex.u = std::clamp<float>(static_cast<float>(uv.x) / static_cast<float>(atlas.width()), 0.0f, 1.0f);
            vertex.v = std::clamp<float>(static_cast<float>(uv.y) / static_cast<float>(atlas.height()), 0.0f, 1.0f);
        }

        void AppendOrigin(std::vector<AtlasItemOrigin>& origins,
                          uint16_t shape_id,
                          size_t command_index,
                          uint32_t texture_index,
                          const AtlasGenerator::Item& item) {
            AtlasItemOrigin& origin = origins.emplace_back();
            origin.shape_id = shape_id;
            origin.command_index = command_index;
            origin.texture_index = texture_index;
            origin.width = item.width();
            origin.height = item.height();
        }
    }

    void SCWriter::AddExternalAtlasItems(std::vector<AtlasGenerator::Item>& items,
                                         std::vector<AtlasItemOrigin>& origins,
                                         std::vector<ExternalAtlasItem>& external_items,
                                         const std::set<uint16_t>& authored_shape_ids) {
        SCPlugin& context = SCPlugin::Instance();
        ExportProgress* progress = context.Progress();

        if (m_external_texture_count > swf.textures.size())
            throw Exception("External texture count does not match the merged file");

        auto find_object = [this](uint16_t id) -> DisplayObject* {
            try {
                return &swf.GetDisplayObjectByID(id);
            } catch (...) {
                return nullptr;
            }
        };

        std::set<uint16_t> scaled_shape_ids;
        for (MovieClip& movieclip : swf.movieclips) {
            if (!movieclip.scaling_grid.has_value())
                continue;

            for (DisplayObjectInstance& child : movieclip.childrens) {
                DisplayObject* object = find_object(child.id);
                if (object && object->is_shape())
                    scaled_shape_ids.insert(object->id);
            }
        }

        const size_t texture_count = m_external_texture_count;
        std::vector<wk::RawImageRef> decoded_images(texture_count);
        std::vector<const wk::RawImage*> images(swf.textures.size(), nullptr);
        std::atomic<size_t> decoded {0};
        std::exception_ptr decode_error;
        std::mutex decode_error_mutex;

        if (texture_count != 0)
            progress->BeginPhase(ExportPhase::TextureDecode,
                                 texture_count,
                                 context.locale.GetU8String("TID_PHASE_TEXTURE_DECODE"));

        parallel::enumerate(swf.textures.begin(),
                            swf.textures.begin() + texture_count,
                            [&](const SWFTexture& texture, size_t n) {
                                try {
                                    ThrowIfCancelled(progress);
                                    decoded_images[n] = DecodeTexture(texture);
                                    images[n] = decoded_images[n].get();
                                } catch (...) {
                                    std::lock_guard<std::mutex> lock(decode_error_mutex);
                                    if (!decode_error)
                                        decode_error = std::current_exception();
                                }

                                const size_t done = decoded.fetch_add(1) + 1;
                                progress->SetCounts(done, texture_count);
                            });

        if (decode_error)
            std::rethrow_exception(decode_error);

        ThrowIfCancelled(progress);

        std::map<SpriteKey, size_t> unique_sprites;
        std::map<SpriteKey, size_t> colorfill_items;

        for (uint32_t shape_index = 0; swf.shapes.size() > shape_index; shape_index++) {
            Shape& shape = swf.shapes[shape_index];
            if (authored_shape_ids.count(shape.id) || shape.commands.empty())
                continue;

            const bool use_nine_slice = scaled_shape_ids.count(shape.id) && IsSolid9Slice(shape);
            if (use_nine_slice) {
                std::vector<std::vector<PointI>> command_uvs(shape.commands.size());

                std::map<uint32_t, std::vector<uint32_t>> commands_by_texture;
                for (uint32_t command_index = 0; shape.commands.size() > command_index; command_index++) {
                    const ShapeDrawBitmapCommand& command = shape.commands[command_index];
                    command_uvs[command_index] = ReadUvPoints(SourceImage(images, command.texture_index), command);
                    commands_by_texture[command.texture_index].push_back(command_index);
                }

                for (const auto& entry : commands_by_texture) {
                    const uint32_t texture_index = entry.first;
                    const wk::RawImage& texture = SourceImage(images, texture_index);

                    RectI proxy_bound(std::numeric_limits<int32_t>::max(),
                                      std::numeric_limits<int32_t>::lowest(),
                                      std::numeric_limits<int32_t>::lowest(),
                                      std::numeric_limits<int32_t>::max());
                    for (uint32_t command_index : entry.second) {
                        for (const PointI& point : command_uvs[command_index]) {
                            proxy_bound.left = std::min(proxy_bound.left, point.x);
                            proxy_bound.bottom = std::min(proxy_bound.bottom, point.y);
                            proxy_bound.right = std::max(proxy_bound.right, point.x);
                            proxy_bound.top = std::max(proxy_bound.top, point.y);
                        }
                    }

                    PointI size = BoundSize(proxy_bound);
                    size.x = PositiveExtent(size.x);
                    size.y = PositiveExtent(size.y);

                    wk::RawImageRef proxy = wk::CreateRef<wk::RawImage>(static_cast<ImageSize>(size.x),
                                                                        static_cast<ImageSize>(size.y),
                                                                        texture.depth(),
                                                                        texture.colorspace());
                    CopyRegion(texture, *proxy, PointI(proxy_bound.left, proxy_bound.bottom));

                    AtlasGenerator::Item item(*proxy);
                    AddRectangleVertices(item);
                    item.mark_as_custom();

                    const size_t item_index = items.size();
                    items.push_back(std::move(item));
                    AppendOrigin(origins,
                                 shape.id,
                                 std::numeric_limits<size_t>::max(),
                                 texture_index,
                                 items[item_index]);

                    for (uint32_t command_index : entry.second) {
                        ExternalAtlasItem& external_item = external_items.emplace_back();
                        external_item.shape_index = shape_index;
                        external_item.command_index = command_index;
                        external_item.item_index = item_index;
                        external_item.shape_id = shape.id;
                        external_item.uv_offset = PointI(proxy_bound.left, proxy_bound.bottom);
                        external_item.source_uvs = command_uvs[command_index];
                    }
                }

                continue;
            }

            for (uint32_t command_index = 0; shape.commands.size() > command_index; command_index++) {
                const ShapeDrawBitmapCommand& command = shape.commands[command_index];
                const wk::RawImage& texture = SourceImage(images, command.texture_index);
                const std::vector<PointI> uv = ReadUvPoints(texture, command);
                const RectI bound = SpriteBound(uv);

                SpriteKey key;
                key.texture_index = command.texture_index;
                key.bound = bound;

                if (IsColorFill(command)) {
                    size_t item_index;
                    auto existing = colorfill_items.find(key);
                    if (existing != colorfill_items.end()) {
                        item_index = existing->second;
                    } else {
                        const PointI sample = uv.empty() ? PointI(0, 0) : ClampSamplePoint(texture, uv.front());
                        const ColorRGBA color = uv.empty() ? ColorRGBA() : SampleColor(texture, sample);

                        item_index = items.size();
                        items.emplace_back(color).mark_as_preprocessed();
                        colorfill_items.emplace(key, item_index);
                        AppendOrigin(origins, shape.id, command_index, command.texture_index, items[item_index]);
                    }

                    ExternalAtlasItem& external_item = external_items.emplace_back();
                    external_item.shape_index = shape_index;
                    external_item.command_index = command_index;
                    external_item.item_index = item_index;
                    external_item.shape_id = shape.id;
                    external_item.source_uvs.assign(command.vertices.size(), PointI(0, 0));
                    continue;
                }

                const PointI offset(bound.left, bound.bottom);

                size_t item_index;
                auto existing = unique_sprites.find(key);
                if (existing != unique_sprites.end()) {
                    // Identical cut region: reuse the item, but keep this
                    // command's own source UVs for writeback.
                    item_index = existing->second;
                } else {
                    PointI size = BoundSize(bound);
                    size.x = PositiveExtent(size.x);
                    size.y = PositiveExtent(size.y);

                    wk::RawImageRef sprite = wk::CreateRef<wk::RawImage>(static_cast<ImageSize>(size.x),
                                                                         static_cast<ImageSize>(size.y),
                                                                         texture.depth(),
                                                                         texture.colorspace());

                    CopyRegion(texture, *sprite, offset);

                    AtlasGenerator::Item item(*sprite);
                    AddRectangleVertices(item);
                    item.mark_as_custom();

                    item_index = items.size();
                    items.push_back(std::move(item));
                    unique_sprites.emplace(key, item_index);
                    AppendOrigin(origins, shape.id, command_index, command.texture_index, items[item_index]);
                }

                ExternalAtlasItem& external_item = external_items.emplace_back();
                external_item.shape_index = shape_index;
                external_item.command_index = command_index;
                external_item.item_index = item_index;
                external_item.shape_id = shape.id;
                external_item.uv_offset = offset;
                external_item.source_uvs = uv;
            }
        }
    }

    void SCWriter::WriteExternalAtlasUvs(wk::AtlasGenerator::Generator& generator,
                                         size_t atlas_count,
                                         const std::vector<AtlasGenerator::Item>& items,
                                         const std::vector<ExternalAtlasItem>& external_items) {
        for (const ExternalAtlasItem& external_item : external_items) {
            if (external_item.shape_index >= swf.shapes.size() || external_item.item_index >= items.size())
                throw Exception("External atlas item is out of range");

            Shape& shape = swf.shapes[external_item.shape_index];
            if (external_item.command_index >= shape.commands.size())
                throw Exception("External atlas command is out of range");

            ShapeDrawBitmapCommand& command = shape.commands[external_item.command_index];
            const AtlasGenerator::Item& item = items[external_item.item_index];
            if (item.texture_index >= atlas_count)
                throw Exception("Repacked atlas index is out of range");

            command.texture_index = static_cast<uint32_t>(item.texture_index);
            const wk::RawImage& atlas = generator.get_atlas(item.texture_index);

            const std::optional<AtlasGenerator::Vertex> colorfill = item.get_colorfill();
            if (colorfill) {
                const PointF color_uv(static_cast<float>(colorfill->uv.x), static_cast<float>(colorfill->uv.y));
                for (ShapeDrawBitmapCommandVertex& vertex : command.vertices)
                    WriteUv(vertex, PlaceUv(item, color_uv), atlas);

                continue;
            }

            if (command.vertices.size() != external_item.source_uvs.size())
                throw Exception("External atlas command no longer matches its captured source UVs");

            // Normal sprites and 9-slice slices both write their own source UVs
            // relative to the cut/proxy offset. The offset and the item are
            // captured together, so this local space matches the item transform.
            const float max_x = static_cast<float>(item.width());
            const float max_y = static_cast<float>(item.height());
            for (uint32_t i = 0; command.vertices.size() > i; i++) {
                const PointI source = external_item.source_uvs[i];
                const PointF local(std::clamp(static_cast<float>(source.x - external_item.uv_offset.x), 0.f, max_x),
                                   std::clamp(static_cast<float>(source.y - external_item.uv_offset.y), 0.f, max_y));
                WriteUv(command.vertices[i], PlaceUv(item, local), atlas);
            }
        }
    }
}
