#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "manager/custom_chart/AffNormalizer.hpp"
#include "manager/custom_chart/CustomChartSnapshot.hpp"
#include "manager/custom_chart/PendingDeletions.hpp"

namespace arc_helper {

class CustomChartImporter {
public:
    explicit CustomChartImporter(CustomChartSettings settings);

    std::expected<ImportSnapshot, std::string> Import();

    // Package identity used by the import cache: size + mtime is the cheap
    // change detector, the content hash is only recomputed when it differs.
    struct FileStamp {
        uint64_t size = 0;
        double mtime = 0.0;
    };

private:
    bool ImportAll(std::vector<std::string> &active_hashes, std::string &error);
    bool ImportPackage(const std::string &path, const std::string &hash);
    bool ImportArcPackage(const std::string &path, const std::string &hash);
    bool ImportRawZip(const std::string &path, const std::string &hash);
    ImportedSong MakeDefaultSong() const;
    void AddDiagnostic(std::string package, std::string item,
                       std::string status, std::string detail);
    void RecordAffDiagnostics(const std::string &package,
                              const std::string &song_id,
                              const std::string &source_name,
                              const aff::Result &normalized);
    // Reads `<root_dir>/packs.json` (optional). Malformed entries are reported
    // and skipped; an unreadable or absent file simply yields no extra packs,
    // because every pre-existing package relies on the configured default set.
    std::vector<PackDefinition> LoadPackDefinitions(
        std::vector<ImportDiagnostic> &diagnostics) const;
    // Import cache (`<cache_dir>/index.json`). A full import of a large pack set
    // takes ~22 s on the startup path -- long enough for Android to kill the app
    // for being unresponsive -- so the result is persisted and reused while the
    // packages keep the same name + size + mtime.
    FileStamp StampOf(const std::filesystem::path &path) const;
    bool SongFilesPresent(const ImportedSong &song) const;
    // Reuses `<cache_dir>/index.json`: unchanged packages contribute their songs
    // straight from the index, everything else is queued in `pending`.
    bool TryLoadIndex(const std::vector<std::filesystem::path> &packages,
                      std::vector<std::filesystem::path> &pending,
                      std::vector<std::pair<std::string, std::string>> &hashes,
                      std::vector<std::string> &active_hashes, std::string &error);
    void WriteIndex(const std::vector<std::filesystem::path> &packages,
                    const std::vector<std::pair<std::string, std::string>> &hashes) const;

    CustomChartSettings settings_{};
    std::vector<ImportedSong> songs_{};
    std::vector<ImportDiagnostic> diagnostics_{};
    // 正在导入的包路径（`ImportPackage` 设置），供每首歌记下 `package_path`。
    std::string current_package_path_{};
};

} // namespace arc_helper
