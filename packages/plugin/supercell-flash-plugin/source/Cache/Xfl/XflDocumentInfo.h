#pragma once

#include "Cache/CacheKey.h"

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace sc::Adobe::Cache {
    struct XflSymbolInfo {
        std::string itemId;
        std::string lastModified;

        // Direct dependencies from Animate's SymDepend cache. No symbol XML is opened.
        std::vector<std::string> dependencies;
    };

    // Maps an authored symbol name to the names it directly depends on.
    using XflSymbolDependencies = std::unordered_map<std::string, std::vector<std::string>>;

    struct XflDocumentInfo {
        std::string fileGuid;

        // Name-agnostic authoring fingerprint for cache validity. Derived from itemID,
        // lastModified, linkage and dependency content. Renaming or moving library items
        // keeps it stable.
        uint64_t cacheHash = 0;

        // Canonical UTF-8 bitmap authoring keys. Host u16 names are converted at lookup.
        std::unordered_map<std::string, CacheKey> bitmapKeys;

        // Authoring metadata from DOMDocument.xml <Include> entries, symbol XML headers,
        // and bin/SymDepend.cache.
        std::unordered_map<std::string, XflSymbolInfo> symbols;

        // Linkage class names read from symbol XML headers on every publish.
        std::unordered_map<std::string, std::string> linkages;

        std::unordered_map<std::string, CacheKey> symbolHashes;
        std::unordered_map<std::string, CacheKey> symbolHashesByLinkage;
    };

    // Computes per-symbol content keys and the document cache fingerprint after the
    // FLA and XML reader has populated the authoring metadata above.
    void FinalizeDocumentHashes(XflDocumentInfo& result, const XflSymbolDependencies& dependencies);
}
