#pragma once

#include "Cache/Xfl/XflDocumentInfo.h"

#include <filesystem>
#include <string>

namespace sc::Adobe::Cache {
    // Reads authoring metadata from an uncompressed XFL folder marker or a packed FLA.
    // The reader never extracts bitmap bytes, it only opens XML and dependency entries.
    class XflDocumentReader {
    public:
        static bool TryRead(const std::filesystem::path& documentPath, XflDocumentInfo& result);
        static std::string LastError();
    };
}
