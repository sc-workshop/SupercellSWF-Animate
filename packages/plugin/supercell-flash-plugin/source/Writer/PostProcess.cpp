#include "Writer.h"

#include <algorithm>
#include <functional>
#include <map>
#include <unordered_map>

namespace sc::Adobe {
    using namespace flash;

    void SCWriter::CollectReferences(ReferenceMap& object_references, uint16_t id) {
        std::function<void(uint16_t)> process_display_object =
            [this, &object_references, &process_display_object](uint16_t object_id) {
                ++object_references[object_id];

                DisplayObject& object = swf.GetDisplayObjectByID(object_id);
                if (object.is_movieclip()) {
                    for (const DisplayObjectInstance& instance : static_cast<MovieClip&>(object).childrens)
                        process_display_object(instance.id);
                }
            };

        process_display_object(id);
    }

    void SCWriter::EraseObjectsIf(const ObjectPredicate& condition) {
        swf.movieclips.erase(std::remove_if(swf.movieclips.begin(), swf.movieclips.end(), condition),
                             swf.movieclips.end());

        swf.shapes.erase(std::remove_if(swf.shapes.begin(), swf.shapes.end(), condition), swf.shapes.end());

        swf.movieclip_modifiers.erase(std::remove_if(swf.movieclip_modifiers.begin(),
                                                     swf.movieclip_modifiers.end(),
                                                     condition),
                                      swf.movieclip_modifiers.end());

        swf.textfields.erase(std::remove_if(swf.textfields.begin(), swf.textfields.end(), condition),
                             swf.textfields.end());
    }

    void SCWriter::RemapObjectIds(const std::unordered_map<uint16_t, uint16_t>& id_remap) {
        if (id_remap.empty())
            return;

        auto remap = [&id_remap](uint16_t& id) {
            auto it = id_remap.find(id);
            if (it != id_remap.end())
                id = it->second;
        };

        for (Shape& object : swf.shapes)
            remap(object.id);

        for (TextField& object : swf.textfields)
            remap(object.id);

        for (MovieClipModifier& object : swf.movieclip_modifiers)
            remap(object.id);

        for (MovieClip& object : swf.movieclips) {
            remap(object.id);

            for (DisplayObjectInstance& child : object.childrens)
                remap(child.id);
        }

        for (ExportName& export_name : swf.exports)
            remap(export_name.id);

        for (uint16_t& shape_id : m_group_shape_ids)
            remap(shape_id);
    }

    void SCWriter::RemoveUnused() {
        ReferenceMap object_references;

        for (const ExportName& export_name : swf.exports)
            CollectReferences(object_references, export_name.id);

        EraseObjectsIf(
            [&object_references](const DisplayObject& object) { return object_references.count(object.id) == 0; });
    }

    void SCWriter::RemoveUnusedTextures() {
        std::map<uint32_t, SWFTexture> used_textures;

        for (const Shape& shape : swf.shapes) {
            for (const ShapeDrawBitmapCommand& command : shape.commands)
                used_textures[command.texture_index] = swf.textures[command.texture_index];
        }

        std::unordered_map<uint32_t, uint32_t> texture_indices_mapping;
        SupercellSWF::TextureArray new_textures;
        new_textures.reserve(static_cast<uint32_t>(used_textures.size()));

        uint32_t index = 0;
        for (auto& [old_index, texture] : used_textures) {
            texture_indices_mapping[old_index] = index++;
            new_textures.push_back(std::move(texture));
        }

        swf.textures = std::move(new_textures);
        for (Shape& shape : swf.shapes) {
            for (ShapeDrawBitmapCommand& command : shape.commands)
                command.texture_index = texture_indices_mapping[command.texture_index];
        }
    }
}
