#pragma once

#include "AnimateWriter.h"
#include "AtlasWriter.h"
#include "Module/Module.h"
#include "core/image/raw_image.h"
#include "core/math/point.h"
#include "core/memory/ref.h"
#include "flash/flash.h"

#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sc::Adobe {
    using namespace Animate::Publisher;

    namespace Cache {
        class CacheManager;
        class SymbolCache;
    }

    // One record per item handed to AtlasGenerator. Used only to turn a
    // packaging failure into an actionable symbol/size message.
    struct AtlasItemOrigin {
        uint16_t shape_id = 0;
        size_t command_index = std::numeric_limits<size_t>::max();
        uint32_t texture_index = 0;
        wk::Image::SizeT width = 0;
        wk::Image::SizeT height = 0;
        std::u16string symbol;
    };

    // One record per external shape command that must be rewritten after the
    // single shared atlas pass. The command's source UVs plus the cut/proxy
    // offset are authoritative. External items are added before authored items,
    // so the generator never replaces them with another item's geometry.
    // `shape_id` guards against the shape moving out of `shape_index` between
    // capture and writeback.
    struct ExternalAtlasItem {
        uint32_t shape_index = 0;
        uint32_t command_index = 0;
        size_t item_index = 0;
        uint16_t shape_id = 0;
        wk::Point_t<int32_t> uv_offset;
        std::vector<wk::Point_t<int32_t>> source_uvs;
    };

    class SCWriter : public SharedWriter {
    public:
        friend AtlasWriter;
        using GraphicGroup = StaticElementsGroup;

    public:
        explicit SCWriter(std::shared_ptr<Cache::CacheManager> cache = {});
        virtual ~SCWriter();

    public:
        virtual void SetDocument(const std::vector<SymbolContext>& symbols);
        virtual void SetExportedSymbols(const std::vector<SymbolContext>& symbols) override;
        virtual wk::Ref<SharedMovieclipWriter> AddMovieclip(SymbolContext& symbol) override;
        virtual wk::Ref<SharedShapeWriter> AddShape(SymbolContext& symbol) override;
        virtual wk::Ref<SharedTextFieldWriter> AddTextField(SymbolContext& symbol) override;

        virtual void AddModifier(ResourceReference ref, MaskedLayerState type) override;

        virtual void Finalize() override;

        virtual Animate::Publisher::ISymbolCacheProvider* SymbolCache() const override;

        /// @brief True only for library roots that own their linkage export name.
        bool IsExportedSymbol(const SymbolContext& symbol) const;

    public:
        static fs::path generateTempName();

        // Paths to temp sprite files. Vector fills keep SkData mappings alive while
        // painting, so they need a different file from bitmap extraction.
        const fs::path sprite_temp_path = generateTempName().concat(".png");
        const fs::path pattern_temp_path = generateTempName().concat(".png");

        // kokoro
        flash::SupercellSWF swf;

        // Unknown flag for movieclip
        bool movieclip_flag = true;

    public:
        void IncrementSymbolsProcessed();
        wk::RawImageRef GetBitmap(const BitmapElement& item);
        void AddGraphicGroup(const GraphicGroup& group, uint16_t shape_id);

        /// @brief Selects the document whose cache namespace is used for bitmap lookups.
        void SetCacheDocument(const fs::path& documentPath);

        /// @brief Reports whether the calling thread is the one that started publishing.
        ///
        /// Kept for call sites that need to distinguish serial commit work from parallel prepare
        /// work. Progress reporting itself is thread-safe and needs no guard.
        bool IsPublishThread() const;

        /// @brief Guards the temporary raster image file, which is shared by all worker threads.
        std::mutex& ImageMutex() { return m_image_mutex; }

    public:
        /// @brief Looks up a matrix in one of the global transformation banks.
        ///
        /// The banks grow to tens of thousands of entries, so the upstream scan is expensive and
        /// commit performs one lookup per frame element per candidate bank. Each bank therefore
        /// keeps an index of its entries (see SyncBankLookup), which turns the lookup into a few
        /// hash probes followed by the exact comparison. Results are identical to the upstream
        /// scan by construction: candidates are always verified with Matrix2D::operator== and the
        /// lowest matching index wins, which is what the linear scan returns.
        bool FindMatrixIndex(size_t bank_index,
                             const flash::MatrixBank& bank,
                             const flash::Matrix2D& matrix,
                             uint16_t& index);

        /// @brief Same as FindMatrixIndex, for color transforms.
        bool FindColorTransformIndex(size_t bank_index,
                                     const flash::MatrixBank& bank,
                                     const flash::ColorTransform& color,
                                     uint16_t& index);

    public:
        /// @brief Loads the target .sc and merges the already-published content into it.
        /// Runs after cached Animate publishing, before atlas packing and .sc output.
        void ApplyExternal(const fs::path& path);
        void SetupTextureSettings();

        /// @brief Decodes external textures and adds their sprites/colorfills to
        /// the item list. Runs before authored items are added so external items
        /// are never replaced by a deduplicated authored item.
        /// Implemented in AtlasRepacker.cpp.
        void AddExternalAtlasItems(std::vector<wk::AtlasGenerator::Item>& items,
                                   std::vector<AtlasItemOrigin>& origins,
                                   std::vector<ExternalAtlasItem>& external_items,
                                   const std::set<uint16_t>& authored_shape_ids);

        /// @brief Rewrites external shape commands to the atlases produced by the
        /// single shared pass. Implemented in AtlasRepacker.cpp.
        void WriteExternalAtlasUvs(wk::AtlasGenerator::Generator& generator,
                                   size_t atlas_count,
                                   const std::vector<wk::AtlasGenerator::Item>& items,
                                   const std::vector<ExternalAtlasItem>& external_items);

        /// @brief Drops atlases no shape command still references.
        /// Implemented in PostProcess.cpp.
        void RemoveUnusedTextures();

    private:
        // Storage for Atlas Generator guys.
        // Parallel to m_graphic_groups; records the swf shape each group belongs to.
        // RemoveUnused() can erase shapes after these groups are captured, so the
        // group index can no longer be derived from shapes.size().
        std::vector<GraphicGroup> m_graphic_groups;
        std::vector<uint16_t> m_group_shape_ids;

        // Name / Image
        std::unordered_map<std::u16string, wk::RawImageRef> m_cached_images;

        // Total symbols exported in the commit phase
        size_t m_symbols_processed = 0;

        // Only these root contexts may claim an export name. Child graphic instances copy the
        // library item's linkage, but their baked timelines must stay anonymous.
        std::unordered_set<SymbolContext> m_exported_symbols;

        // Export ids captured from the external target during ApplyExternal().
        // Rebuilt symbols must reuse these ids when the post-process merge is complete.
        std::unordered_map<std::string, uint16_t> m_external_export_ids;

        // Textures inherited from the external target before the shared atlas pass.
        size_t m_external_texture_count = 0;

        // Thread that constructed the writer, and therefore owns publishing and the window
        const std::thread::id m_owner_thread = std::this_thread::get_id();

        // Serializes access to the shared temporary raster image file
        std::mutex m_image_mutex;

        // Persistent cache, shared with the publisher for index commit.
        std::shared_ptr<Cache::CacheManager> m_cache;
        std::unique_ptr<Cache::SymbolCache> m_symbolCache;

        /// @brief Lookup index over one global transformation bank, built as the bank grows.
        struct BankLookup {
            // Cell key -> indices of the bank entries that fall into that cell.
            std::unordered_map<uint64_t, std::vector<uint16_t>> matrix_cells;
            // Packed color transform -> index of its first occurrence.
            std::unordered_map<uint64_t, uint16_t> color_indices;
            // Number of bank entries already inserted (banks are append-only).
            uint16_t synced_matrices = 0;
            uint16_t synced_colors = 0;
        };

        using ReferenceMap = std::map<uint16_t, uint32_t>;
        using ObjectPredicate = std::function<bool(const flash::DisplayObject&)>;

        /// @brief Brings the lookup index of a bank up to date with its contents.
        void SyncBankLookup(size_t bank_index, const flash::MatrixBank& bank);

        /// @brief Collects every display object reachable from one export id.
        void CollectReferences(ReferenceMap& object_references, uint16_t id);

        /// @brief Erases display objects rejected by the predicate.
        void EraseObjectsIf(const ObjectPredicate& condition);

        /// @brief Rewrites every display-object id reference in the current swf.
        void RemapObjectIds(const std::unordered_map<uint16_t, uint16_t>& id_remap);

        /// @brief Drops display objects unreachable from current export names.
        void RemoveUnused();

        /// @brief Restores export ids from the external base file after new roots claim names.
        void RestoreExternalExportIds();

        // Indexed by the position of the bank in flash::SupercellSWF::matrixBanks
        std::vector<BankLookup> m_bank_lookups;

        AtlasWriter m_atlas;
    };
}
