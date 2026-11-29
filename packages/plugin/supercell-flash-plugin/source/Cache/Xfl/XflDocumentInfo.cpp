#include "XflDocumentInfo.h"

#include "core/hashing/ncrypto/xxhash.h"

#include <algorithm>
#include <format>
#include <optional>
#include <unordered_set>
#include <vector>

namespace sc::Adobe::Cache {
    namespace {
        struct SymbolHashBuilder {
            XflDocumentInfo& result;
            const XflSymbolDependencies& dependencies;
            std::unordered_map<std::string, CacheKey> computed;
            std::unordered_set<std::string> visiting;

            // Content hash per authored symbol. Own authoring metadata is combined with the
            // sorted content keys of the dependency subtree. Name, path and linkage are
            // excluded so a plain rename keeps every key stable. The visiting set breaks cycles.
            std::optional<CacheKey> Compute(const std::string& name) {
                if (auto found = computed.find(name); found != computed.end())
                    return found->second;
                if (!visiting.insert(name).second)
                    return std::nullopt;

                CacheKeyBuilder builder;
                if (auto symbol = result.symbols.find(name); symbol != result.symbols.end()) {
                    builder.update(symbol->second.itemId);
                    builder.update(symbol->second.lastModified);
                } else {
                    builder.update("external");
                }

                std::vector<CacheKey> childKeys;
                if (auto deps = dependencies.find(name); deps != dependencies.end()) {
                    for (const std::string& reference : deps->second) {
                        if (auto bitmap = result.bitmapKeys.find(reference); bitmap != result.bitmapKeys.end()) {
                            childKeys.push_back(bitmap->second);
                            continue;
                        }
                        if (result.symbols.find(reference) == result.symbols.end())
                            continue;

                        if (auto childHash = Compute(reference); childHash)
                            childKeys.push_back(*childHash);
                    }
                }

                std::sort(childKeys.begin(), childKeys.end());
                for (const CacheKey& child : childKeys) {
                    builder.update("dep");
                    builder.update(child);
                }

                visiting.erase(name);
                computed[name] = builder.finish();
                return computed[name];
            }
        };

        void ComputeSymbolHashes(XflDocumentInfo& result, const XflSymbolDependencies& dependencies) {
            SymbolHashBuilder builder {result, dependencies, {}, {}};

            std::vector<std::string> names;
            names.reserve(result.symbols.size());
            for (const auto& [name, symbol] : result.symbols) {
                (void) symbol;
                names.push_back(name);
            }
            std::sort(names.begin(), names.end());

            for (const std::string& name : names) {
                auto hash = builder.Compute(name);
                if (!hash)
                    continue;

                result.symbolHashes[name] = *hash;
                if (auto linkage = result.linkages.find(name);
                    linkage != result.linkages.end() && !linkage->second.empty()) {
                    result.symbolHashesByLinkage[linkage->second] = *hash;
                }
            }
        }

        void ComputeCacheFingerprint(XflDocumentInfo& result) {
            wk::hash::XxHash hasher;
            std::vector<std::string> identities;
            identities.reserve(result.symbols.size());

            // Identity is itemID, lastModified, linkage and the dependency content hash.
            // Library item name and path are only lookup keys and are deliberately excluded.
            for (const auto& [name, info] : result.symbols) {
                std::string identity;
                identity.reserve(info.itemId.size() + info.lastModified.size() + 32);
                identity += info.itemId;
                identity.push_back('\x1f');
                identity += info.lastModified;
                identity.push_back('\x1f');
                if (auto linkage = result.linkages.find(name); linkage != result.linkages.end())
                    identity += linkage->second;
                identity.push_back('\x1f');
                if (auto hash = result.symbolHashes.find(name); hash != result.symbolHashes.end()) {
                    for (uint8_t byte : hash->second)
                        identity += std::format("{:02X}", byte);
                }
                identities.push_back(std::move(identity));
            }

            std::sort(identities.begin(), identities.end());
            for (const std::string& identity : identities)
                hasher.update(reinterpret_cast<const uint8_t*>(identity.data()), identity.size());

            std::vector<CacheKey> bitmapKeys;
            bitmapKeys.reserve(result.bitmapKeys.size());
            for (const auto& [name, key] : result.bitmapKeys) {
                (void) name;
                bitmapKeys.push_back(key);
            }
            std::sort(bitmapKeys.begin(), bitmapKeys.end());
            bitmapKeys.erase(std::unique(bitmapKeys.begin(), bitmapKeys.end()), bitmapKeys.end());
            for (const CacheKey& key : bitmapKeys)
                hasher.update(key.data(), key.size());

            result.cacheHash = hasher.digest();
        }
    }

    void FinalizeDocumentHashes(XflDocumentInfo& result, const XflSymbolDependencies& dependencies) {
        ComputeSymbolHashes(result, dependencies);
        ComputeCacheFingerprint(result);
    }
}
