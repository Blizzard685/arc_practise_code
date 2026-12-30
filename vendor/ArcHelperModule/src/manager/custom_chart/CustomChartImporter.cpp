#include "manager/custom_chart/CustomChartImporter.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "manager/custom_chart/AffNormalizer.hpp"
#include "manager/custom_chart/ArcPackageFormat.hpp"
#include "manager/custom_chart/CustomChartPacks.hpp"
#include "manager/custom_chart/CustomChartReportWriter.hpp"
#include "utils/BoundedParse.hpp"
#include "utils/ImageRaster.hpp"
#include "utils/Log.h"
#include "utils/Sha256.hpp"
#include "utils/ZipArchive.hpp"

namespace arc_helper {
namespace {

using zip::Archive;
using zip::Entry;
using Json = nlohmann::json;

std::string Lower(std::string value) {
    std::ranges::transform(value, value.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string Trim(std::string_view value) {
    size_t b = 0, e = value.size();
    while (b < e && std::isspace(static_cast<unsigned char>(value[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(value[e - 1]))) --e;
    std::string out(value.substr(b, e - b));
    if (out.size() >= 2 && ((out.front() == '\'' && out.back() == '\'') ||
                            (out.front() == '"' && out.back() == '"'))) {
        out = out.substr(1, out.size() - 2);
    }
    return out;
}

std::string BaseName(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    return std::string(path.substr(slash == std::string_view::npos ? 0 : slash + 1));
}

std::string Stem(std::string_view path) {
    std::string base = BaseName(path);
    const size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base.resize(dot);
    return base;
}

std::string Extension(std::string_view path) {
    const std::string base = BaseName(path);
    const size_t dot = base.find_last_of('.');
    return dot == std::string::npos ? std::string{} : Lower(base.substr(dot));
}

std::string SanitizeId(std::string_view input, std::string_view fallback) {
    std::string out;
    out.reserve(std::min(input.size(), cfg::custom_charts::kMaxSanitizedIdLength));
    for (const unsigned char c : input) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        else if ((c == '_' || c == '-') && !out.empty() && out.back() != '_') out.push_back('_');
        if (out.size() == cfg::custom_charts::kMaxSanitizedIdLength) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string(fallback) : out;
}

std::string MakeSongId(std::string_view source, std::string_view hash,
                       std::string_view fallback, size_t ordinal = 0) {
    std::string suffix = std::format("_{}", hash.substr(0, cfg::custom_charts::kSongIdHashChars));
    if (ordinal) suffix += std::format("_{}", ordinal);
    std::string source_id = SanitizeId(source, fallback);
    const size_t prefix_size = cfg::custom_charts::kCustomSongIdPrefix.size();
    const size_t available = cfg::custom_charts::kMaxSongIdLength > prefix_size + suffix.size()
                                 ? cfg::custom_charts::kMaxSongIdLength - prefix_size - suffix.size()
                                 : 0;
    source_id.resize(std::min(source_id.size(), available));
    return std::string(cfg::custom_charts::kCustomSongIdPrefix) + source_id + suffix;
}

// A song may only use files inside its own directory prefix. An empty prefix
// means the archive root, so only root-level entries qualify — never a
// whole-archive scan that could borrow another song's assets.
bool InPrefix(std::string_view name, std::string_view prefix) {
    if (prefix.empty()) return !name.contains('/');
    return name.starts_with(prefix);
}

// Several asset lookups accept "exactly one match". Two matches is ambiguous and
// must be reported as a miss rather than resolved by archive order, so the
// caller can fall back to a configured default.
template <std::ranges::forward_range Range>
std::optional<const Entry *> OnlyEntry(Range &&candidates) {
    auto first = std::ranges::begin(candidates);
    const auto last = std::ranges::end(candidates);
    if (first == last) return std::nullopt;
    const Entry *found = std::addressof(*first);
    return ++first == last ? std::optional<const Entry *>(found) : std::nullopt;
}

std::optional<const Entry *> FindCaseInsensitive(const Archive &archive, std::string_view path) {
    if (path.empty()) return std::nullopt;
    const std::string wanted = Lower(std::string(path));
    const auto &entries = archive.Entries();
    const auto it = std::ranges::find_if(entries, [&](const Entry &entry) {
        return !entry.directory && Lower(entry.name) == wanted;
    });
    if (it == entries.end()) return std::nullopt;
    return std::optional<const Entry *>(std::addressof(*it));
}

std::optional<const Entry *> FindPrefixed(const Archive &archive, std::string_view prefix,
                                          std::string_view name) {
    if (name.empty()) return std::nullopt;
    std::string path(prefix);
    path += name;
    return FindCaseInsensitive(archive, path);
}

bool HasKnownExtension(const Entry &entry, std::span<const std::string_view> extensions) {
    return std::ranges::contains(extensions, Extension(entry.name));
}

// First hit wins; the remaining names are not even looked at once one resolves.
std::optional<const Entry *> FindNamed(const Archive &archive, std::string_view prefix,
                                       std::span<const std::string_view> names) {
    for (const std::string_view name : names) {
        if (auto entry = FindPrefixed(archive, prefix, name)) return entry;
    }
    return std::nullopt;
}

std::optional<const Entry *> FindOneByExtension(const Archive &archive,
                                                std::span<const std::string_view> extensions,
                                                std::string_view prefix = {}) {
    return OnlyEntry(archive.Entries() | std::views::filter([&](const Entry &entry) {
        return !entry.directory && InPrefix(entry.name, prefix) &&
               HasKnownExtension(entry, extensions);
    }));
}

std::optional<std::string> ReadEntryText(const Archive &archive,
                                         std::optional<const Entry *> entry, std::string &error) {
    return entry.and_then([&](const Entry *found) -> std::optional<std::string> {
        if (found->uncompressed_size > cfg::custom_charts::kMaxTextEntryBytes) {
            error = "text entry size limit";
            return std::nullopt;
        }
        std::vector<uint8_t> data;
        if (!archive.Extract(*found, data, error)) return std::nullopt;
        if (data.size() > cfg::custom_charts::kMaxTextEntryBytes) {
            error = "text entry size limit";
            return std::nullopt;
        }
        return std::string(reinterpret_cast<const char *>(data.data()), data.size());
    });
}

// Resolve + read in one chain. `or_else` only fills in "entry missing" when the
// read never ran, so a real extraction failure keeps its own message.
std::optional<std::string> ReadEntryTextByName(const Archive &archive, std::string_view path,
                                               std::string &error) {
    error.clear();
    return ReadEntryText(archive, FindCaseInsensitive(archive, path), error)
        .or_else([&]() -> std::optional<std::string> {
            if (error.empty()) error = "entry missing";
            return std::nullopt;
        });
}

double FirstAffBpm(std::string_view text, double default_bpm) {
    const size_t timing = text.find("timing(");
    if (timing == std::string_view::npos) return default_bpm;
    const size_t comma1 = text.find(',', timing + 7);
    if (comma1 == std::string_view::npos) return default_bpm;
    const size_t comma2 = text.find(',', comma1 + 1);
    if (comma2 == std::string_view::npos) return default_bpm;
    const std::string token = Trim(text.substr(comma1 + 1, comma2 - comma1 - 1));
    double bpm = default_bpm;
    return ParseBoundedDouble(token,
                              cfg::custom_charts::kMinimumBpm,
                              cfg::custom_charts::kMaximumBpm,
                              bpm)
               ? bpm
               : default_bpm;
}

std::optional<int> SlotFromPathOrDifficulty(std::string_view path, std::string_view difficulty) {
    const std::string stem = Stem(path);
    const int numeric_slot = stem.size() == 1 ? stem[0] - '0' : -1;
    if (numeric_slot >= 0 && numeric_slot < static_cast<int>(cfg::custom_charts::kDifficultyCount)) {
        return numeric_slot;
    }
    const std::string d = Lower(std::string(difficulty));
    if (d.contains("past")) return cfg::custom_charts::kPastDifficulty;
    if (d.contains("present")) return cfg::custom_charts::kPresentDifficulty;
    if (d.contains("future")) return cfg::custom_charts::kFutureDifficulty;
    // 7.0 Inscribed charts share the engine's class-3 slot with Beyond
    // (`ratingClass: 3` + `ratingClassAlias` in official songlists).
    if (d.contains("inscribed") || d.contains("beyond")) {
        return cfg::custom_charts::kBeyondDifficulty;
    }
    if (d.contains("eternal")) return cfg::custom_charts::kEternalDifficulty;
    return std::nullopt;
}

// `{:g}` reproduces the ostream default (printf %.6g): integral BPMs come out
// without a decimal point and everything else keeps six significant digits, so
// the value round-trips through the official songlist unchanged. std::format is
// used over snprintf because it is locale-independent, and this text is parsed
// back by other tools -- a ',' decimal separator would silently corrupt it.
std::string FormatBpm(double bpm) { return std::format("{:g}", bpm); }

std::string JoinZipPath(std::string_view a, std::string_view b) {
    std::string raw(a);
    if (!raw.empty() && raw.back() != '/') raw.push_back('/');
    raw += b;
    std::string normalized;
    return Archive::NormalizePath(raw, normalized) ? normalized : std::string{};
}

class ZipAffSource final : public aff::Source {
public:
    ZipAffSource(const Archive &archive, std::string_view directory)
        : archive_(&archive), directory_(directory) {}

    std::optional<std::string> ReadRelative(std::string_view from_file,
                                            std::string_view relative) const override {
        std::string from = JoinZipPath(directory_, from_file);
        const size_t slash = from.find_last_of('/');
        const std::string dir = slash == std::string::npos ? std::string{} : from.substr(0, slash);
        const std::string wanted = JoinZipPath(dir, relative);
        if (wanted.empty()) return std::nullopt;
        std::string error;
        return FindCaseInsensitive(*archive_, wanted).and_then(
            [&](const Entry *entry) { return ReadEntryText(*archive_, entry, error); });
    }

private:
    const Archive *archive_;
    std::string directory_;
};

bool WriteBinaryFile(const std::string &path, std::span<const uint8_t> data, std::string &error) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "create asset directory failed: " + ec.message();
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.write(reinterpret_cast<const char *>(data.data()),
                    static_cast<std::streamsize>(data.size()))) {
        error = "write asset failed: " + path;
        return false;
    }
    return true;
}

bool WriteTextFile(const std::string &path, std::string_view text, std::string &error) {
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "create chart directory failed: " + ec.message();
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.write(text.data(), static_cast<std::streamsize>(text.size()))) {
        error = "write chart failed: " + path;
        return false;
    }
    return true;
}

std::optional<const Json *> JsonFind(const Json *object, std::string_view key) {
    if (!object || !object->is_object()) return std::nullopt;
    const auto value = object->find(std::string(key));
    if (value == object->end()) return std::nullopt;
    return std::optional<const Json *>(std::addressof(*value));
}

std::optional<std::string> JsonStringOpt(std::optional<const Json *> value) {
    return value.and_then([](const Json *found) -> std::optional<std::string> {
        if (!found->is_string() ||
            found->get_ref<const std::string &>().size() >
                cfg::custom_charts::kMaxMetadataStringBytes) {
            return std::nullopt;
        }
        return found->get_ref<const std::string &>();
    });
}

std::string JsonString(std::optional<const Json *> value, std::string fallback = {}) {
    return JsonStringOpt(value).value_or(std::move(fallback));
}

double JsonNumber(std::optional<const Json *> value, double fallback) {
    return value
        .and_then([](const Json *found) -> std::optional<double> {
            if (!found->is_number()) return std::nullopt;
            const double number = found->get<double>();
            return std::isfinite(number) ? std::optional<double>(number) : std::nullopt;
        })
        .value_or(fallback);
}

double JsonBoundedNumber(std::optional<const Json *> value, double fallback, double minimum,
                         double maximum) {
    const double number = JsonNumber(value, fallback);
    return number >= minimum && number <= maximum ? number : fallback;
}

// `or_else` keeps the fallback string lazy: formatting only happens on a miss.
std::string JsonBpmText(std::optional<const Json *> value, double fallback) {
    return JsonStringOpt(value)
        .and_then([](const std::string &text) -> std::optional<std::string> {
            double parsed = 0.0;
            return ParseBoundedDouble(text, cfg::custom_charts::kMinimumBpm,
                                      cfg::custom_charts::kMaximumBpm, parsed)
                       ? std::optional<std::string>(text)
                       : std::nullopt;
        })
        .or_else([&]() -> std::optional<std::string> { return FormatBpm(fallback); })
        .value_or(std::string{});
}

std::optional<int64_t> JsonBoundedInteger(std::optional<const Json *> value, int64_t minimum,
                                          int64_t maximum) {
    if (!value || !(*value)->is_number()) return std::nullopt;
    const Json *found = *value;
    if (found->is_number_unsigned()) {
        const uint64_t number = found->get<uint64_t>();
        if (number > static_cast<uint64_t>(maximum) ||
            number > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            return std::nullopt;
        }
        const int64_t result = static_cast<int64_t>(number);
        return result >= minimum && result <= maximum ? std::optional<int64_t>(result)
                                                      : std::nullopt;
    }
    if (found->is_number_integer()) {
        const int64_t result = found->get<int64_t>();
        return result >= minimum && result <= maximum ? std::optional<int64_t>(result)
                                                      : std::nullopt;
    }
    const double number = found->get<double>();
    if (!std::isfinite(number) || std::trunc(number) != number ||
        number < static_cast<double>(minimum) || number > static_cast<double>(maximum)) {
        return std::nullopt;
    }
    return static_cast<int64_t>(number);
}

bool JsonBool(std::optional<const Json *> value, bool fallback) {
    return value
        .transform([](const Json *found) { return found->is_boolean() && found->get<bool>(); })
        .value_or(fallback);
}

std::optional<const Entry *> FindRawAudio(const Archive &archive, std::string_view prefix) {
    return FindNamed(archive, prefix, cfg::custom_charts::kAudioFileNames)
        .or_else([&]() -> std::optional<const Entry *> {
            return FindOneByExtension(archive, cfg::custom_charts::kAudioFileExtensions, prefix);
        });
}

std::optional<const Entry *> FindRawJacket(const Archive &archive, std::string_view prefix) {
    return FindNamed(archive, prefix, cfg::custom_charts::kJacketFileNames)
        .or_else([&]() -> std::optional<const Entry *> {
            // Otherwise accept the single unambiguous `base*` cover.
            return OnlyEntry(archive.Entries() | std::views::filter([&](const Entry &entry) {
                if (entry.directory || !InPrefix(entry.name, prefix)) return false;
                if (!HasKnownExtension(entry, cfg::custom_charts::kImageFileExtensions)) {
                    return false;
                }
                const std::string base = Lower(BaseName(entry.name));
                return !base.contains("_256") && base.contains("base");
            }));
        });
}

std::optional<const Entry *> FindRawBackground(const Archive &archive, std::string_view prefix,
                                               std::string_view bg) {
    if (bg.empty()) return std::nullopt;
    for (const std::string_view ext : cfg::custom_charts::kImageFileExtensions) {
        if (auto entry = FindPrefixed(archive, prefix, std::string(bg) + std::string(ext))) {
            return entry;
        }
    }
    return std::nullopt;
}

void SetRatingFromConstant(ImportedChart &chart, double constant,
                           const CustomChartSettings &settings) {
    if (!std::isfinite(constant) || constant < cfg::custom_charts::kMinimumChartConstant) return;
    chart.rating = static_cast<int>(std::floor(constant));
    chart.rating_plus = chart.rating >= settings.rating_plus_minimum_rating &&
                        constant - static_cast<double>(chart.rating) >=
                            settings.rating_plus_threshold;
}

void SetRatingFromDifficulty(ImportedChart &chart, std::string_view difficulty,
                             const CustomChartSettings &settings) {
    const std::string value = Trim(difficulty);
    if (value.empty()) return;
    size_t digit = 0;
    while (digit < value.size() && !std::isdigit(static_cast<unsigned char>(value[digit]))) ++digit;
    if (digit == value.size()) return;
    size_t end = digit;
    while (end < value.size() && std::isdigit(static_cast<unsigned char>(value[end]))) ++end;
    int64_t rating = 0;
    if (!ParseBoundedInt64(std::string_view(value).substr(digit, end - digit),
                           cfg::custom_charts::kMinimumRating,
                           cfg::custom_charts::kMaximumRating,
                           rating)) {
        return;
    }
    chart.rating = static_cast<int>(rating);
    chart.rating_plus = value.find('+', end) != std::string::npos;
    if (chart.rating < settings.rating_plus_minimum_rating) chart.rating_plus = false;
}

bool FinalizeSongAssets(const Archive &archive,
                        const Entry &audio,
                        std::optional<const Entry *> jacket,
                        std::optional<const Entry *> background,
                        std::string_view cache_base,
                        ImportedSong &song,
                        bool &defaulted_jacket,
                        bool &defaulted_background,
                        std::string &error) {
    defaulted_background = false;
    const auto cache_path = [&](std::string_view stem, std::string_view extension) {
        return std::format("{}{}{}", cache_base, stem, extension);
    };
    // A background that cannot be decoded or written is not an import failure:
    // the song falls back to the stock background for its side.
    const auto use_default_background = [&] {
        song.bg_path.clear();
        song.bg = song.side == 0 ? cfg::custom_charts::kLightBackground
                                 : cfg::custom_charts::kConflictBackground;
        defaulted_background = true;
    };

    song.audio_path = cache_path(cfg::custom_charts::kExtractedAudioStem, Extension(audio.name));
    if (!archive.ExtractToFile(audio, song.audio_path, error)) return false;

    if (jacket) {
        const Entry &cover = **jacket;
        song.jacket_path =
            cache_path(cfg::custom_charts::kExtractedJacketStem, Extension(cover.name));
        if (!archive.ExtractToFile(cover, song.jacket_path, error)) song.jacket_path.clear();
        song.jacket_256_path = song.jacket_path;
    }
    defaulted_jacket = song.jacket_path.empty();
    if (defaulted_jacket) {
        song.jacket_path = cfg::custom_charts::kDefaultJacketAsset;
        song.jacket_256_path = cfg::custom_charts::kDefaultJacket256Asset;
    }

    if (background) {
        const Entry &source = **background;
        std::vector<uint8_t> raw;
        std::string raster_error;
        const bool extracted = archive.Extract(source, raw, error);
        error.clear();
        const auto raster = extracted && !raw.empty()
                                ? NormalizeBackgroundImage(raw, &raster_error)
                                : std::nullopt;
        if (raster) {
            song.bg = std::string(cfg::custom_charts::kCustomBackgroundPrefix) + song.id;
            song.bg_path =
                cache_path(cfg::custom_charts::kExtractedBackgroundStem, ".jpg");
            if (WriteBinaryFile(song.bg_path, raster->jpeg, error)) return true;
        }
        use_default_background();
    } else if (song.bg != cfg::custom_charts::kLightBackground &&
               song.bg != cfg::custom_charts::kConflictBackground) {
        use_default_background();
    }
    return true;
}

} // namespace

CustomChartImporter::CustomChartImporter(CustomChartSettings settings)
    : settings_(std::move(settings)) {}

void CustomChartImporter::AddDiagnostic(std::string package, std::string item,
                                       std::string status, std::string detail) {
    diagnostics_.push_back({std::move(package), std::move(item), std::move(status), std::move(detail)});
}

void CustomChartImporter::RecordAffDiagnostics(const std::string &package,
                                              const std::string &song_id,
                                              const std::string &source_name,
                                              const aff::Result &normalized) {
    for (const auto &diag : normalized.diagnostics) {
        std::string item = song_id;
        item.push_back(' ');
        item += source_name;
        item.push_back(':');
        item += std::to_string(diag.line);
        item.push_back(' ');
        item += diag.item.empty() ? source_name : diag.item;
        AddDiagnostic(package, std::move(item), diag.status, diag.detail);
        if (diag.status.starts_with("DROPPED")) {
            ARC_LOGW("%s %s:%d %s %s %s",
                     song_id.c_str(), source_name.c_str(), diag.line,
                     diag.item.c_str(), diag.status.c_str(), diag.detail.c_str());
        }
    }
}

std::vector<PackDefinition> CustomChartImporter::LoadPackDefinitions(
    std::vector<ImportDiagnostic> &diagnostics) const {
    std::vector<PackDefinition> packs;
    // `diagnostics` is the snapshot's own list: `diagnostics_` has already been
    // moved out by the caller, so AddDiagnostic must not be used here.
    const auto note = [&diagnostics](std::string item, std::string status,
                                     std::string detail) {
        diagnostics.push_back(ImportDiagnostic{cfg::custom_charts::kPacksFileName,
                                               std::move(item), std::move(status),
                                               std::move(detail)});
    };
    const std::string path = settings_.root_dir + "/" + cfg::custom_charts::kPacksFileName;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return packs;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        note("packs", "SKIPPED_PACKS", "packs file unreadable");
        return packs;
    }
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    if (text.empty() || text.size() > cfg::custom_charts::kMaxTextEntryBytes) {
        note("packs", "SKIPPED_PACKS", "packs file empty or oversized");
        return packs;
    }
    const Json root = Json::parse(text, nullptr, false);
    const Json *array = nullptr;
    if (root.is_array()) {
        array = &root;
    } else if (root.is_object()) {
        const auto found = JsonFind(&root, "packs");
        if (found && (*found)->is_array()) array = *found;
    }
    if (array == nullptr) {
        note("packs", "SKIPPED_PACKS",
             "packs root must be an array or {\"packs\": [...]}");
        return packs;
    }
    std::unordered_set<std::string> seen;
    for (const Json &item : *array) {
        if (!item.is_object()) {
            note("packs", "SKIPPED_PACK", "entry is not an object");
            continue;
        }
        const std::string id = JsonString(JsonFind(&item, "id"));
        const bool id_ok = !id.empty() &&
                           id.size() <= cfg::custom_charts::kMaxSongSetBytes &&
                           std::ranges::all_of(id, [](unsigned char c) {
                               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                      c == '_' || c == '-';
                           });
        if (!id_ok) {
            note(id.empty() ? "packs" : id, "SKIPPED_PACK", "invalid pack id");
            continue;
        }
        if (!seen.insert(id).second) {
            note(id, "SKIPPED_PACK", "duplicate pack id");
            continue;
        }
        // Only the fields the runtime pack table reads are forwarded; anything
        // else in the file is ignored rather than copied into the registry.
        Json entry = {
            {"id", id},
            {"section", JsonString(JsonFind(&item, "section"), "arcaea")},
            {"plus_character",
             JsonBoundedInteger(JsonFind(&item, "plus_character"), -1,
                                std::numeric_limits<int32_t>::max())
                 .value_or(-1)},
            {"is_extend_pack", JsonBool(JsonFind(&item, "is_extend_pack"), true)},
            {"name_localized", JsonFind(&item, "name_localized")
                                   ? item.at("name_localized")
                                   : Json{{"en", id}}},
            {"description_localized", JsonFind(&item, "description_localized")
                                          ? item.at("description_localized")
                                          : Json::object()},
        };
        packs.push_back(PackDefinition{id, std::move(entry)});
        note(id, "LOADED_PACK", "packs.json");
    }
    return packs;
}

std::expected<ImportSnapshot, std::string> CustomChartImporter::Import() {
    if (settings_.root_dir.empty() || settings_.charts_dir.empty() ||
        settings_.cache_dir.empty()) {
        return std::unexpected(std::string("importer paths unavailable"));
    }

    // 删除自制谱的**安全通道**：只在这里（启动阶段、曲库还没建起来之前）真正删文件。
    // 游戏跑着的时候删会被引擎的引用撞上（实测抛 AudioProvider_error ⇒ 未捕获 ⇒ abort，
    // 详见 PendingDeletions.hpp 顶部的因果链）。这里删掉之后，本次导入根本不会看到
    // 那些包 ⇒ 引擎也永远不会引用它们。
    {
        const std::string pending_path =
            (std::filesystem::path(settings_.cache_dir) / "pending-deletes.txt").string();
        size_t bad_lines = 0;
        const auto pending = custom_chart_paths::ReadPendingDeletions(pending_path, &bad_lines);
        if (!pending.empty() || bad_lines > 0) {
            ARC_LOGI("启动清理：待删清单 %zu 条（坏行 %zu）", pending.size(), bad_lines);
            const size_t removed = custom_chart_paths::ApplyPendingDeletions(
                pending_path, settings_.charts_dir, settings_.cache_dir, pending);
            ARC_LOGI("启动清理完成：处理 %zu 条", removed);
            custom_chart_paths::ClearPendingDeletions(pending_path);
        }
    }

    std::vector<std::string> active_hashes;
    std::string error;
    if (!ImportAll(active_hashes, error)) return std::unexpected(std::move(error));

    ImportSnapshot snapshot;
    snapshot.songs = std::move(songs_);
    std::unordered_set<std::string> song_ids;
    song_ids.reserve(snapshot.songs.size());
    // 曲包归属（B2）：**统一在快照层决定**（见下面"曲包分流"）。
    //
    // 为什么放在快照层而不是解析包元数据时：导入是**带索引缓存**的
    // （实测 `Import cache hit: 563 songs from 563 packages`），旧包根本不会被重新解析，
    // 只在解析处改 `set` 对它们无效；快照每次启动都重建，改这里对缓存命中的老索引同样生效。
    //
    // 判据见 `manager/custom_chart/CustomChartPacks.hpp`（**不要**用 `source_id` 判 —— 第三方包
    // 也有 `source_id`，第一版就是这么错的）。
    for (auto &song : snapshot.songs) {
        song.set = std::string(
            custom_charts::EffectivePackId(song.id, song.source_id, song.set));
    }
    size_t practice_count = 0;
    size_t source_count = 0;
    for (const auto &song : snapshot.songs) {
        if (song.set == cfg::custom_charts::kPracticePackId) {
            ++practice_count;
        } else if (song.set == cfg::custom_charts::kSourcePackId) {
            ++source_count;
        }
    }
    ARC_LOGI("曲包分流：练习谱 %zu 首 → %s；源曲 %zu 首 → %s", practice_count,
             cfg::custom_charts::kPracticePackId, source_count,
             cfg::custom_charts::kSourcePackId);
    for (const auto &song : snapshot.songs) {
        if (!song_ids.insert(song.id).second) {
            return std::unexpected("duplicate custom song id: " + song.id);
        }
        if (!snapshot.assets.RegisterSong(song)) {
            return std::unexpected("custom asset path collision: songs/" + song.id);
        }
    }
    snapshot.diagnostics = std::move(diagnostics_);
    snapshot.packs = LoadPackDefinitions(snapshot.diagnostics);

    CustomChartReportWriter writer(settings_.root_dir, settings_.cache_dir);
    if (!writer.Publish(snapshot, active_hashes, error)) {
        return std::unexpected(std::move(error));
    }
    return snapshot;
}

// ---------------------------------------------------------------- index (de)serialisation
//
// Only what the runtime snapshot needs; paths are absolute because the cache
// layout is stable across launches.

namespace {

Json SongToJson(const ImportedSong &song) {
    Json charts = Json::array();
    Json present = Json::array();
    for (size_t slot = 0; slot < cfg::custom_charts::kDifficultyCount; ++slot) {
        present.push_back(song.has_chart[slot]);
        if (!song.has_chart[slot]) {
            charts.push_back(nullptr);
            continue;
        }
        const ImportedChart &chart = song.charts[slot];
        charts.push_back(Json{
            {"slot", chart.slot},
            {"chart_path", chart.chart_path},
            {"source_name", chart.source_name},
            {"charter", chart.charter},
            {"jacket_designer", chart.jacket_designer},
            {"rating", chart.rating},
            {"rating_plus", chart.rating_plus},
            {"rating_class_alias", chart.rating_class_alias},
        });
    }
    return Json{
        {"id", song.id},
        {"source_id", song.source_id},
        {"title", song.title},
        {"artist", song.artist},
        {"bpm", song.bpm},
        {"bpm_base", song.bpm_base},
        {"set", song.set},
        {"side", song.side},
        {"bg", song.bg},
        {"bg_path", song.bg_path},
        {"preview_start", song.preview_start},
        {"preview_end", song.preview_end},
        {"audio_path", song.audio_path},
        {"package_path", song.package_path},
        {"jacket_path", song.jacket_path},
        {"jacket_256_path", song.jacket_256_path},
        {"has_chart", std::move(present)},
        {"charts", std::move(charts)},
    };
}

bool SongFromJson(const Json &entry, ImportedSong &song) {
    if (!entry.is_object()) return false;
    const auto text = [&entry](const char *key) {
        const auto node = JsonFind(&entry, key);
        return node && (*node)->is_string() ? (*node)->get<std::string>() : std::string{};
    };
    song.id = text("id");
    if (song.id.empty()) return false;
    song.source_id = text("source_id");
    song.package_path = text("package_path");
    song.title = text("title");
    song.artist = text("artist");
    song.bpm = text("bpm");
    song.set = text("set");
    song.bg = text("bg");
    song.bg_path = text("bg_path");
    song.audio_path = text("audio_path");
    song.jacket_path = text("jacket_path");
    song.jacket_256_path = text("jacket_256_path");
    song.bpm_base = entry.value("bpm_base", 0.0);
    song.side = entry.value("side", 0);
    song.preview_start = entry.value("preview_start", int64_t{0});
    song.preview_end = entry.value("preview_end", int64_t{0});

    const auto present = JsonFind(&entry, "has_chart");
    const auto charts = JsonFind(&entry, "charts");
    if (!present || !(*present)->is_array() || !charts || !(*charts)->is_array()) return false;
    if ((*present)->size() != cfg::custom_charts::kDifficultyCount ||
        (*charts)->size() != cfg::custom_charts::kDifficultyCount) {
        return false;
    }
    for (size_t slot = 0; slot < cfg::custom_charts::kDifficultyCount; ++slot) {
        const bool has = (*present)->at(slot).is_boolean() && (*present)->at(slot).get<bool>();
        song.has_chart[slot] = has;
        if (!has) continue;
        const Json &chart = (*charts)->at(slot);
        if (!chart.is_object()) return false;
        ImportedChart &out = song.charts[slot];
        out.slot = static_cast<int>(slot);
        const auto chart_path = JsonFind(&chart, "chart_path");
        if (!chart_path || !(*chart_path)->is_string()) return false;
        out.chart_path = (*chart_path)->get<std::string>();
        const auto source_name = JsonFind(&chart, "source_name");
        out.source_name = source_name && (*source_name)->is_string()
                              ? (*source_name)->get<std::string>()
                              : std::string{};
        const auto charter = JsonFind(&chart, "charter");
        out.charter = charter && (*charter)->is_string() ? (*charter)->get<std::string>()
                                                         : std::string{};
        const auto jacket_designer = JsonFind(&chart, "jacket_designer");
        out.jacket_designer = jacket_designer && (*jacket_designer)->is_string()
                                  ? (*jacket_designer)->get<std::string>()
                                  : std::string{};
        out.rating = chart.value("rating", 0);
        out.rating_plus = chart.value("rating_plus", false);
        out.rating_class_alias = chart.value("rating_class_alias", 0);
    }
    return true;
}

} // namespace

bool CustomChartImporter::ImportAll(std::vector<std::string> &active_hashes,
                                    std::string &error) {
    diagnostics_.clear();
    songs_.clear();
    diagnostics_.clear();
    active_hashes.clear();
    std::error_code ec;
    std::filesystem::create_directories(settings_.charts_dir, ec);
    if (ec) {
        error = "create charts directory failed: " + ec.message();
        return false;
    }
    ec.clear();
    std::filesystem::create_directories(settings_.cache_dir, ec);
    if (ec) {
        error = "create cache directory failed: " + ec.message();
        return false;
    }
    std::vector<std::filesystem::path> packages;
    for (std::filesystem::directory_iterator it(settings_.charts_dir, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code status_ec;
        if (!it->is_regular_file(status_ec) || status_ec) continue;
        const std::string ext = Lower(it->path().extension().string());
        if (ext == ".arcpkg" || ext == ".zip") packages.push_back(it->path());
    }
    if (ec) {
        error = "scan charts directory failed: " + ec.message();
        return false;
    }
    // Deterministic order: two packages that both provide a song must always
    // resolve the same way across reboots and across devices.
    std::ranges::sort(packages);
    // Incremental path: reuse the cached result per package, and only redo the
    // ones whose size/mtime changed (or that are new). Deleting or adding a
    // single package therefore costs one package, not the whole set.
    //
    // Why it matters (measured): a full import of the 552-package set takes
    // ~22 s and runs on the startup path, which is long enough for Android to
    // declare the app unresponsive and kill it. Nothing about that work depends
    // on the current launch, so unchanged packages are reused as is.
    std::vector<std::filesystem::path> pending;
    std::vector<std::pair<std::string, std::string>> cached_hashes;   // name -> sha256
    if (TryLoadIndex(packages, pending, cached_hashes, active_hashes, error)) {
        error.clear();
        size_t imported = 0;
        std::unordered_set<std::string> seen_hashes;
        for (const auto &path : pending) {
            const std::string name = path.filename().string();
            std::string hash;
            for (const auto &entry : cached_hashes) {
                if (entry.first == name) {
                    hash = entry.second;
                    break;
                }
            }
            if (hash.empty()) {
                std::string hash_error;
                hash = crypto::Sha256FileHex(path.string(), &hash_error);
                if (hash.empty()) {
                    AddDiagnostic(name, "package", "SKIPPED_SONG", "sha256: " + hash_error);
                    continue;
                }
            }
            if (!seen_hashes.insert(hash).second) {
                AddDiagnostic(name, "package", "SKIPPED_PACKAGE", "duplicate package content");
                continue;
            }
            // 必须登记进 active_hashes：报告写入时会按它做"清理过期缓存"，
            // 漏登记就会把**刚导入的**缓存目录当成垃圾删掉 ——
            // 症状正是"曲子在列表里、点进去闪退"（FMOD: File not found）。
            active_hashes.push_back(hash);
            const size_t before = songs_.size();
            if (!ImportPackage(path.string(), hash)) {
                AddDiagnostic(name, "package", "SKIPPED_PACKAGE",
                              "package could not be imported");
            }
            imported += songs_.size() - before;
            for (auto &entry : cached_hashes) {
                if (entry.first == name) {
                    entry.second = hash;
                    break;
                }
            }
        }
        if (!pending.empty()) {
            ARC_LOGI("Import cache: %zu packages reused, %zu re-imported (%zu songs)",
                     packages.size() - pending.size(), pending.size(), imported);
        } else {
            ARC_LOGI("Import cache hit: %zu songs from %zu packages",
                     songs_.size(), packages.size());
        }
        WriteIndex(packages, cached_hashes);
        return true;
    }
    error.clear();

    size_t imported_song_count = 0;
    std::unordered_set<std::string> seen_hashes;
    seen_hashes.reserve(packages.size());
    std::vector<std::pair<std::string, std::string>> all_hashes;
    all_hashes.reserve(packages.size());
    for (const auto &path : packages) {
        std::string hash_error;
        const std::string hash = crypto::Sha256FileHex(path.string(), &hash_error);
        if (hash.empty()) {
            AddDiagnostic(path.filename().string(), "package", "SKIPPED_SONG", "sha256: " + hash_error);
            all_hashes.emplace_back(path.filename().string(), std::string{});
            continue;
        }
        if (!seen_hashes.insert(hash).second) {
            AddDiagnostic(path.filename().string(), "package", "SKIPPED_PACKAGE",
                          "duplicate package content");
            continue;
        }
        active_hashes.push_back(hash);
        all_hashes.emplace_back(path.filename().string(), hash);
        const size_t songs_before = songs_.size();
        if (!ImportPackage(path.string(), hash)) {
            AddDiagnostic(path.filename().string(), "package", "SKIPPED_PACKAGE",
                          "package could not be imported");
        }
        imported_song_count += songs_.size() - songs_before;
    }
    if (!packages.empty() && imported_song_count == 0) {
        // Nothing imported at all is a hard failure, and the per-package reasons
        // only live in the report (which is written after a *successful*
        // import), so surface them here as well -- otherwise the only visible
        // symptom is this one line.
        error = "no importable chart packages";
        ARC_LOGE("%s: %zu packages found, %zu diagnostics", error.c_str(),
                 packages.size(), diagnostics_.size());
        size_t printed = 0;
        for (const auto &diag : diagnostics_) {
            if (printed >= 8) break;
            if (!diag.status.starts_with("SKIPPED")) continue;
            ARC_LOGE("  %s / %s / %s / %s", diag.package.c_str(), diag.item.c_str(),
                     diag.status.c_str(), diag.detail.c_str());
            ++printed;
        }
        return false;
    }
    WriteIndex(packages, all_hashes);
    return true;
}

// ---------------------------------------------------------------- import cache
//
// `<cache_dir>/index.json` holds everything needed to rebuild the snapshot:
// each package's identity (name + size + mtime, the cheap change detector) with
// its content hash, plus every imported song. A launch whose package set is
// unchanged therefore skips unzipping, AFF normalisation and asset copying.

namespace {

constexpr const char *kIndexFileName = "index.json";
constexpr int kIndexVersion = 1;

double FileMtimeSeconds(const std::filesystem::path &path) {
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) return 0.0;
    return static_cast<double>(stamp.time_since_epoch().count());
}

} // namespace

CustomChartImporter::FileStamp CustomChartImporter::StampOf(
    const std::filesystem::path &path) const {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    FileStamp stamp;
    stamp.size = ec ? 0 : static_cast<uint64_t>(size);
    stamp.mtime = FileMtimeSeconds(path);
    return stamp;
}

bool CustomChartImporter::TryLoadIndex(const std::vector<std::filesystem::path> &packages,
                                       std::vector<std::filesystem::path> &pending,
                                       std::vector<std::pair<std::string, std::string>> &hashes,
                                       std::vector<std::string> &active_hashes,
                                       std::string &error) {
    (void)error;
    pending.clear();
    hashes.clear();
    const std::filesystem::path index_path =
        std::filesystem::path(settings_.cache_dir) / kIndexFileName;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(index_path, ec)) return false;

    std::ifstream file(index_path, std::ios::binary);
    if (!file) return false;
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    if (text.empty() || text.size() > cfg::custom_charts::kMaxTextEntryBytes) return false;

    const Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return false;
    if (root.value("version", 0) != kIndexVersion) return false;

    const auto package_node = JsonFind(&root, "packages");
    if (!package_node || !(*package_node)->is_array()) return false;
    const Json &package_list = **package_node;

    // Songs are stored per package, so an unchanged package keeps its songs and
    // only the others are imported again.
    std::unordered_map<std::string, const Json *> by_name;
    for (const Json &entry : package_list) {
        if (!entry.is_object()) continue;
        by_name.emplace(entry.value("name", std::string{}), &entry);
    }

    std::vector<ImportedSong> restored;
    for (const auto &path : packages) {
        const std::string name = path.filename().string();
        const auto it = by_name.find(name);
        if (it == by_name.end()) {
            pending.push_back(path);
            hashes.emplace_back(name, std::string{});
            continue;
        }
        const Json &entry = *it->second;
        const FileStamp stamp = StampOf(path);
        const std::string hash = entry.value("sha256", std::string{});
        if (entry.value("size", uint64_t{0}) != stamp.size ||
            std::abs(entry.value("mtime", 0.0) - stamp.mtime) > 0.5 || hash.empty()) {
            pending.push_back(path);
            hashes.emplace_back(name, std::string{});
            continue;
        }
        const auto songs_node = JsonFind(&entry, "songs");
        bool ok = songs_node && (*songs_node)->is_array();
        std::vector<ImportedSong> package_songs;
        if (ok) {
            for (const Json &song_entry : **songs_node) {
                ImportedSong song;
                if (!SongFromJson(song_entry, song) || !SongFilesPresent(song)) {
                    ok = false;
                    break;
                }
                package_songs.push_back(std::move(song));
            }
        }
        if (!ok) {
            pending.push_back(path);
            hashes.emplace_back(name, std::string{});
            continue;
        }
        hashes.emplace_back(name, hash);
        active_hashes.push_back(hash);
        for (auto &song : package_songs) {
            // ⚠️ **回填 package_path 与 hash**：索引里的 `package_path` 只对"本次新导入"
            // 的包写过；而 `WriteIndex` 是按 `audio_path` 里的 hash 把歌归到包上的，
            // 所以只要包还在，这两项就能从**包的 name + sha256** 精确还原。
            //
            // 不补的后果（真机实测）：老索引里的歌 `package_path` 全空 ⇒
            // 删除功能一律报"这首歌没有记下源包信息"，用户看到的是"全部显示删除失败"。
            if (song.package_path.empty()) {
                song.package_path = (std::filesystem::path(settings_.charts_dir) / name).string();
            }
            // 索引的歌条目不存 hash（包级才存），所以这里**无条件**回填，
            // 保证删除功能拿到的 hash 一定与包缓存目录名一致。
            song.hash = hash;
            restored.push_back(std::move(song));
        }
    }

    // Nothing reusable (e.g. a first run or a changed cache layout) -> full import.
    if (restored.empty() && !packages.empty()) return false;
    songs_ = std::move(restored);
    return true;
}

bool CustomChartImporter::SongFilesPresent(const ImportedSong &song) const {
    for (size_t slot = 0; slot < cfg::custom_charts::kDifficultyCount; ++slot) {
        if (!song.has_chart[slot]) continue;
        std::error_code chart_ec;
        if (!std::filesystem::is_regular_file(song.charts[slot].chart_path, chart_ec)) {
            return false;
        }
    }
    std::error_code audio_ec;
    return !song.audio_path.empty() &&
           std::filesystem::is_regular_file(song.audio_path, audio_ec);
}

void CustomChartImporter::WriteIndex(
    const std::vector<std::filesystem::path> &packages,
    const std::vector<std::pair<std::string, std::string>> &hashes) const {
    // Group the current songs by package: a package owns the songs whose id is
    // derived from it, which is exactly the order ImportAll appended them in.
    std::unordered_map<std::string, std::vector<const ImportedSong *>> by_package;
    for (const auto &song : songs_) {
        // Find the package: the importer records it implicitly through the
        // song's audio path (cache/<hash>/<id>/...); fall back to a linear match
        // on the id prefix.
        by_package[song.source_id].push_back(&song);
    }

    Json out;
    out["version"] = kIndexVersion;
    Json package_list = Json::array();
    std::vector<std::string> seen_sources;
    for (const auto &path : packages) {
        const std::string name = path.filename().string();
        const FileStamp stamp = StampOf(path);
        Json entry = {
            {"name", name},
            {"size", stamp.size},
            {"mtime", stamp.mtime},
        };
        for (const auto &pair : hashes) {
            if (pair.first == name && !pair.second.empty()) {
                entry["sha256"] = pair.second;
                break;
            }
        }
        // Songs whose audio lives under this package's cache hash.
        std::string package_hash = entry.value("sha256", std::string{});
        Json song_list = Json::array();
        for (const auto &song : songs_) {
            if (package_hash.empty()) break;
            if (song.audio_path.find("/" + package_hash + "/") != std::string::npos) {
                song_list.push_back(SongToJson(song));
            }
        }
        entry["songs"] = std::move(song_list);
        package_list.push_back(std::move(entry));
    }
    out["packages"] = std::move(package_list);

    const std::filesystem::path index_path =
        std::filesystem::path(settings_.cache_dir) / kIndexFileName;
    std::ofstream file(index_path, std::ios::binary | std::ios::trunc);
    if (!file) {
        ARC_LOGW("Could not write import index %s", index_path.string().c_str());
        return;
    }
    const std::string text = out.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (!file.write(text.data(), static_cast<std::streamsize>(text.size()))) {
        ARC_LOGW("Could not write import index %s", index_path.string().c_str());
    }
}

void ApplySettingsOverrides(ImportedSong &song, const CustomChartSettings &settings) {
    if (settings.override_side) song.side = *settings.override_side;
    if (settings.override_background) {
        song.bg = *settings.override_background;
        song.bg_path.clear();
    }
}

ImportedSong CustomChartImporter::MakeDefaultSong() const {
    ImportedSong song;
    song.artist = settings_.default_artist;
    song.bpm = FormatBpm(settings_.default_bpm);
    song.bpm_base = settings_.default_bpm;
    song.side = settings_.default_side;
    song.bg = settings_.default_background;
    song.preview_start = settings_.default_preview_start_ms;
    song.preview_end = settings_.default_preview_start_ms +
                       settings_.default_preview_duration_ms;
    for (auto &chart : song.charts) {
        chart.charter = settings_.default_designer;
        chart.jacket_designer = settings_.default_designer;
        chart.rating = settings_.default_rating;
    }
    return song;
}

bool CustomChartImporter::ImportPackage(const std::string &path, const std::string &hash) {
    // 记下"当前正在导入哪个包"，让 ImportArcPackage / ImportRawZip 能把
    // `package_path` 写进每首歌（删除功能要删这个文件，见 ImportedSong 的注释）。
    current_package_path_ = path;
    const std::string ext = Lower(std::filesystem::path(path).extension().string());
    const bool ok = ext == ".arcpkg" ? ImportArcPackage(path, hash) : ImportRawZip(path, hash);
    current_package_path_.clear();
    return ok;
}

bool CustomChartImporter::ImportArcPackage(const std::string &path, const std::string &hash) {
    Archive archive;
    std::string error;
    const std::string package_name = std::filesystem::path(path).filename().string();
    if (!archive.Open(path, error)) {
        AddDiagnostic(package_name, "package", "SKIPPED_SONG", error);
        return false;
    }
    const auto index_text = ReadEntryTextByName(archive, "index.yml", error);
    if (!index_text) {
        AddDiagnostic(package_name, "index.yml", "SKIPPED_SONG", error);
        return false;
    }
    std::string yaml_error;
    const auto index = ParseArcIndex(*index_text, yaml_error);
    if (index.empty()) {
        AddDiagnostic(package_name, "index.yml", "SKIPPED_SONG",
                      yaml_error.empty() ? "no level entries" : yaml_error);
        return false;
    }
    size_t ordinal = 0;
    for (const auto &item : index) {
        ++ordinal;
        if (!item.type.empty() && item.type != "level") {
            AddDiagnostic(package_name, item.identifier.empty() ? item.directory : item.identifier,
                          "SKIPPED_SONG", "unsupported type: " + item.type);
            continue;
        }
        const std::string settings_path = JoinZipPath(item.directory, item.settings_file);
        const auto project_text = ReadEntryTextByName(archive, settings_path, error);
        if (!project_text) {
            AddDiagnostic(package_name, item.identifier, "SKIPPED_SONG", "project: " + error);
            continue;
        }
        const auto settings = ParseArcProject(*project_text, settings_, yaml_error);
        if (settings.empty()) {
            AddDiagnostic(package_name, item.identifier, "SKIPPED_SONG",
                          "project: " + (yaml_error.empty() ? std::string("no charts") : yaml_error));
            continue;
        }
        ImportedSong song = MakeDefaultSong();
        song.source_id = item.identifier.empty() ? item.directory : item.identifier;
        song.id = MakeSongId(song.source_id, hash, settings_.fallback_song_id,
                             ordinal > 1 ? ordinal : 0);
        song.hash = hash;
        song.package_path = current_package_path_;
        const std::string cache_base = settings_.cache_dir + "/" + hash + "/" + song.id;
        std::optional<const Entry *> audio_entry;
        std::optional<const Entry *> jacket_entry;
        std::optional<const Entry *> background_entry;
        for (const auto &chart : settings) {
            const auto slot = SlotFromPathOrDifficulty(chart.chart_path, chart.difficulty);
            if (!slot || *slot < 0 ||
                *slot >= static_cast<int64_t>(cfg::custom_charts::kDifficultyCount)) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART", "unmapped difficulty slot");
                continue;
            }
            if (song.has_chart[static_cast<size_t>(*slot)]) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART",
                              "duplicate difficulty slot");
                continue;
            }
            const std::string chart_zip = JoinZipPath(item.directory, chart.chart_path);
            const auto chart_entry = FindCaseInsensitive(archive, chart_zip);
            if (!chart_entry) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART", "AFF missing");
                continue;
            }
            if (!audio_entry) audio_entry = FindCaseInsensitive(archive, JoinZipPath(item.directory, chart.audio_path));
            if (!jacket_entry && !chart.jacket_path.empty())
                jacket_entry = FindCaseInsensitive(archive, JoinZipPath(item.directory, chart.jacket_path));
            if (!background_entry && !chart.background_path.empty()) {
                background_entry = FindCaseInsensitive(archive, JoinZipPath(item.directory, chart.background_path));
            }
            if (!audio_entry) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART", "audio missing");
                continue;
            }
            const std::string chart_out = std::format("{}/{}.aff", cache_base, *slot);
            const auto aff_text = ReadEntryText(archive, chart_entry, error);
            if (!aff_text) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART", error);
                continue;
            }
            ZipAffSource aff_files(archive, item.directory);
            const auto normalized = aff::Normalize(*aff_text, chart.chart_path, &aff_files);
            RecordAffDiagnostics(package_name, song.id, chart.chart_path, normalized);
            if (!WriteTextFile(chart_out, normalized.text, error)) {
                AddDiagnostic(package_name, chart.chart_path, "SKIPPED_CHART", error);
                continue;
            }
            auto &out = song.charts[*slot];
            out.slot = *slot; out.chart_path = chart_out; out.source_name = chart.chart_path;
            out.charter = chart.charter.empty() ? settings_.default_designer : chart.charter;
            out.jacket_designer = chart.illustrator.empty()
                                      ? settings_.default_designer
                                      : chart.illustrator;
            if (chart.chart_constant >= cfg::custom_charts::kMinimumChartConstant) {
                SetRatingFromConstant(out, chart.chart_constant, settings_);
            }
            else SetRatingFromDifficulty(out, chart.difficulty, settings_);
            song.has_chart[*slot] = true;
            if (song.title.empty()) song.title = chart.title;
            if (song.artist == settings_.default_artist && !chart.composer.empty()) {
                song.artist = chart.composer;
            }
            if (chart.base_bpm >= cfg::custom_charts::kMinimumBpm) {
                song.bpm_base = chart.base_bpm;
            }
            if (!chart.bpm_text.empty()) song.bpm = chart.bpm_text;
            if (chart.side >= cfg::custom_charts::kMinimumSide) {
                song.side = chart.side;
                if (song.bg == cfg::custom_charts::kConflictBackground && chart.side == 0) {
                    song.bg = cfg::custom_charts::kLightBackground;
                }
            }
            song.preview_start = chart.preview_start;
            song.preview_end = chart.preview_end > chart.preview_start
                                   ? chart.preview_end
                                   : chart.preview_start + settings_.default_preview_duration_ms;
        }
        if (std::ranges::none_of(song.has_chart, std::identity{}) || !audio_entry) {
            AddDiagnostic(package_name, song.source_id, "SKIPPED_SONG", "no playable chart");
            continue;
        }
        song.title = song.title.empty() ? item.directory : song.title;
        if (song.bpm.empty()) song.bpm = FormatBpm(song.bpm_base);
        const Entry &audio_source = **audio_entry;
        bool defaulted_jacket = false;
        bool defaulted_background = false;
        if (!FinalizeSongAssets(archive, audio_source, jacket_entry, background_entry,
                                cache_base, song, defaulted_jacket, defaulted_background, error)) {
            AddDiagnostic(package_name, song.source_id, "SKIPPED_SONG", "audio: " + error);
            continue;
        }
        if (defaulted_jacket) {
            AddDiagnostic(package_name, song.source_id, "DEFAULTED_FIELD", "jacket");
        }
        if (defaulted_background) {
            AddDiagnostic(package_name, song.source_id, "DEFAULTED_FIELD", "background");
        }
        if (Extension(audio_source.name) != ".ogg") {
            AddDiagnostic(package_name, song.source_id, "NON_OGG_AUDIO",
                          "manual convert to OGG Vorbis");
        }
        ApplySettingsOverrides(song, settings_);
        songs_.push_back(std::move(song));
        AddDiagnostic(package_name, songs_.back().id, "LOADED", "arcpkg");
    }
    return true;
}

bool CustomChartImporter::ImportRawZip(const std::string &path, const std::string &hash) {
    Archive archive;
    std::string error;
    const std::string package_name = std::filesystem::path(path).filename().string();
    if (!archive.Open(path, error)) {
        AddDiagnostic(package_name, "package", "SKIPPED_SONG", error);
        return false;
    }
    // Raw packages name their metadata either `songlist` (the spelling the game
    // uses for its own asset) or `songlist.json`. A package that ships both is
// ambiguous, so report it and pin the choice to `songlist` — otherwise the
    // same archive could import differently depending on entry order.
    const auto songlist = FindCaseInsensitive(archive, cfg::custom_charts::kSonglistMetadataFile);
    const auto songlist_json =
        FindCaseInsensitive(archive, cfg::custom_charts::kSonglistMetadataJsonFile);
    if (songlist && songlist_json) {
        AddDiagnostic(package_name, "songlist", "DEFAULTED_FIELD",
                      "songlist and songlist.json both present; using songlist");
    }
    const auto songlist_entry = songlist.or_else([&]() { return songlist_json; });

    Json metadata;
    std::optional<const Json *> songs_array;
    if (songlist_entry) {
        if (const auto text = ReadEntryText(archive, *songlist_entry, error)) {
            metadata = Json::parse(*text, nullptr, false);
            songs_array = metadata.is_discarded()
                              ? std::nullopt
                              : JsonFind(&metadata, "songs").and_then([](const Json *songs) {
                                    return songs->is_array() ? std::optional<const Json *>(songs)
                                                             : std::nullopt;
                                });
        }
        if (!songs_array) {
            const std::string detail = error.empty()
                                           ? std::string("malformed; fallback discovery")
                                           : error + "; fallback discovery";
            AddDiagnostic(package_name, (**songlist_entry).name, "DEFAULTED_FIELD", detail);
        }
    }
    const bool metadata_ok = songs_array.has_value();

    struct RawCandidate {
        const Json *metadata = nullptr;
        std::string prefix;
        std::string fallback_id;
    };
    std::vector<RawCandidate> candidates;
    if (songs_array) {
        size_t metadata_index = 0;
        for (const auto &value : **songs_array) {
            ++metadata_index;
            if (value.is_object()) {
                candidates.push_back({&value, {}, Stem(package_name)});
            } else {
                AddDiagnostic(package_name, std::format("songs[{}]", metadata_index - 1),
                              "SKIPPED_SONG", "metadata entry is not an object");
            }
        }
    } else {
        // Metadata-free fallback groups AFF files by their containing directory.
        // This keeps damage isolated when a ZIP contains several independent
        // chart folders instead of collapsing the entire package into one item.
        std::set<std::string> prefixes;
        for (const auto &entry : archive.Entries()) {
            if (entry.directory ||
                Extension(entry.name) != cfg::custom_charts::kChartFileExtension) {
                continue;
            }
            const size_t slash = entry.name.find_last_of('/');
            prefixes.insert(slash == std::string::npos ? std::string{} : entry.name.substr(0, slash + 1));
        }
        for (const auto &prefix : prefixes) {
            if (!FindRawAudio(archive, prefix)) continue;
            std::string fallback_id = Stem(package_name);
            if (!prefix.empty()) {
                const std::string without_slash = prefix.substr(0, prefix.size() - 1);
                fallback_id = BaseName(without_slash);
            }
            candidates.push_back({nullptr, prefix, std::move(fallback_id)});
        }
    }
    if (candidates.empty()) candidates.push_back({nullptr, {}, Stem(package_name)});

    size_t ordinal = 0;
    for (const auto &candidate : candidates) {
        const Json *value = candidate.metadata;
        ++ordinal;
        ImportedSong song = MakeDefaultSong();
        song.source_id = value ? JsonString(JsonFind(value, "id"), candidate.fallback_id) : candidate.fallback_id;
        song.id = MakeSongId(song.source_id, hash, settings_.fallback_song_id,
                             ordinal > 1 ? ordinal : 0);
        song.hash = hash;
        song.package_path = current_package_path_;
        std::string prefix = candidate.prefix;
        if (value) {
            const std::string metadata_prefix = song.source_id + "/";
            if (FindRawAudio(archive, metadata_prefix)) prefix = metadata_prefix;
        }
        const auto audio = FindRawAudio(archive, prefix);
        if (!audio) {
            AddDiagnostic(package_name, song.source_id, "SKIPPED_SONG", "audio missing or ambiguous");
            continue;
        }
        song.title = Stem(package_name);
        if (value) {
            const auto localized = JsonFind(value, "title_localized");
            song.title = localized
                             .and_then([](const Json *node) { return JsonFind(node, "en"); })
                             .or_else([&]() -> std::optional<const Json *> {
                                 // Any other locale beats the package filename.
                                 return localized.and_then(
                                     [](const Json *node) -> std::optional<const Json *> {
                                         if (!node->is_object() || node->empty()) return std::nullopt;
                                         return std::optional<const Json *>(
                                             std::addressof(node->begin().value()));
                                     });
                             })
                             .transform([&](const Json *node) {
                                 return JsonString(std::optional<const Json *>(node), song.title);
                             })
                             .value_or(song.title);
            song.artist = JsonString(JsonFind(value, "artist"), settings_.default_artist);
            song.bpm_base = JsonBoundedNumber(JsonFind(value, "bpm_base"),
                                               settings_.default_bpm,
                                               cfg::custom_charts::kMinimumBpm,
                                               cfg::custom_charts::kMaximumBpm);
            song.bpm = JsonBpmText(JsonFind(value, "bpm"), song.bpm_base);
            song.side = static_cast<int>(JsonBoundedInteger(
                                              JsonFind(value, "side"),
                                              cfg::custom_charts::kMinimumSide,
                                              cfg::custom_charts::kMaximumSide)
                                              .value_or(settings_.default_side));
            song.bg = JsonString(JsonFind(value, "bg"), settings_.default_background);
            // Pack assignment. Absent (the common case) keeps the configured
            // default set, so packages that predate this field are unaffected.
            // A malformed value is dropped with a diagnostic rather than
            // silently landing the song in a pack nobody defined.
            song.set = JsonString(JsonFind(value, "set"));
            if (!song.set.empty()) {
                const bool printable = std::ranges::all_of(song.set, [](unsigned char c) {
                    return c >= 0x21 && c <= 0x7e;
                });
                if (!printable || song.set.size() > cfg::custom_charts::kMaxSongSetBytes) {
                    AddDiagnostic(package_name, song.source_id, "DROPPED_FIELD",
                                  "invalid set value");
                    song.set.clear();
                }
            }
            // B2：生成物/源曲的**包归属统一在快照层决定**（见 Import() 里的"曲包分流"）。
            // 这里只留一条诊断，方便日后核对"包里到底写了什么"。历史上这里曾把 `set`
            // 硬编码成 `extend_4`（官方 World Extend 4），是"练习谱混进官方包"的根源。
            if (JsonBool(JsonFind(value, cfg::custom_charts::kPracticePackMarkerField), false) &&
                song.set != cfg::custom_charts::kPracticePackId) {
                AddDiagnostic(package_name, song.source_id, "PACK_REASSIGNED",
                              std::string("practice marker; set=") + song.set);
            }            song.preview_start = JsonBoundedInteger(
                                     JsonFind(value, "audioPreview"),
                                     int64_t{0},
                                     cfg::custom_charts::kMaximumPreviewEndMs -
                                         settings_.default_preview_duration_ms)
                                     .value_or(settings_.default_preview_start_ms);
            song.preview_end = JsonBoundedInteger(
                                   JsonFind(value, "audioPreviewEnd"),
                                   int64_t{0},
                                   cfg::custom_charts::kMaximumPreviewEndMs)
                                   .value_or(song.preview_start +
                                             settings_.default_preview_duration_ms);
            if (song.preview_end <= song.preview_start) {
                song.preview_end = song.preview_start + settings_.default_preview_duration_ms;
            }
        }
        const std::string cache_base = settings_.cache_dir + "/" + hash + "/" + song.id;
        const auto background = FindRawBackground(archive, prefix, song.bg);

        std::map<int, const Json *> difficulty_meta;
        // JsonFind() already rejects a null parent, so the `value` guard is
        // implied; only the array shape still has to be checked.
        const auto difficulties = JsonFind(value, "difficulties").and_then([](const Json *node) {
            return node->is_array() ? std::optional<const Json *>(node) : std::nullopt;
        });
        if (difficulties) {
            for (const auto &difficulty : **difficulties) {
                const auto slot = JsonBoundedInteger(
                    JsonFind(&difficulty, "ratingClass"),
                    cfg::custom_charts::kMinimumRating,
                    static_cast<int64_t>(cfg::custom_charts::kDifficultyCount - 1));
                if (slot) {
                    const int slot_value = static_cast<int>(*slot);
                    if (!difficulty_meta.emplace(slot_value, &difficulty).second) {
                        AddDiagnostic(package_name,
                                      std::format("{}/{}", song.source_id, slot_value),
                                      "SKIPPED_CHART",
                                      "duplicate difficulty slot");
                    }
                }
            }
        }
        std::vector<std::pair<int, std::optional<const Entry *>>> charts;
        for (size_t slot = 0; slot < cfg::custom_charts::kDifficultyCount; ++slot) {
            const auto entry = FindCaseInsensitive(archive, std::format("{}{}.aff", prefix, slot));
            if (entry) charts.emplace_back(static_cast<int>(slot), entry);
        }
        if (charts.empty()) {
            const auto only =
                FindOneByExtension(archive, cfg::custom_charts::kChartFileExtensions, prefix);
            if (only) {
                charts.emplace_back(settings_.default_chart_difficulty, only);
            }
        }
        for (const auto &[slot, entry] : charts) {
            const Entry &source = **entry;
            const std::string chart_out = std::format("{}/{}.aff", cache_base, slot);
            const auto aff_text = ReadEntryText(archive, entry, error);
            if (!aff_text) {
                AddDiagnostic(package_name, source.name, "SKIPPED_CHART", error);
                continue;
            }
            ZipAffSource aff_files(archive, prefix);
            const auto normalized = aff::Normalize(*aff_text, source.name, &aff_files);
            RecordAffDiagnostics(package_name, song.id, source.name, normalized);
            if (!WriteTextFile(chart_out, normalized.text, error)) {
                AddDiagnostic(package_name, source.name, "SKIPPED_CHART", error);
                continue;
            }
            auto &chart = song.charts[slot];
            chart.slot = slot; chart.chart_path = chart_out; chart.source_name = source.name;
            if (const auto it = difficulty_meta.find(slot); it != difficulty_meta.end()) {
                chart.charter = JsonString(JsonFind(it->second, "chartDesigner"),
                                           settings_.default_designer);
                chart.jacket_designer = JsonString(JsonFind(it->second, "jacketDesigner"),
                                                   settings_.default_designer);
                chart.rating = static_cast<int>(
                    JsonBoundedInteger(JsonFind(it->second, "rating"),
                                       cfg::custom_charts::kMinimumRating,
                                       cfg::custom_charts::kMaximumRating)
                        .value_or(settings_.default_rating));
                chart.rating_plus = JsonBool(JsonFind(it->second, "ratingPlus"), false);
                chart.rating_class_alias = static_cast<int>(
                    JsonBoundedInteger(JsonFind(it->second, "ratingClassAlias"),
                                       cfg::custom_charts::kMinimumRatingClassAlias,
                                       cfg::custom_charts::kMaximumRatingClassAlias)
                        .value_or(0));
            }
            song.has_chart[slot] = true;
            if (!metadata_ok) {
                if (const auto aff = ReadEntryText(archive, entry, error)) {
                    song.bpm_base = FirstAffBpm(*aff, settings_.default_bpm);
                    song.bpm = FormatBpm(song.bpm_base);
                }
            }
        }
        if (std::ranges::none_of(song.has_chart, std::identity{})) {
            AddDiagnostic(package_name, song.source_id, "SKIPPED_SONG", "chart missing or ambiguous");
            continue;
        }
        const auto jacket = FindRawJacket(archive, prefix);
        const Entry &audio_source = **audio;
        bool defaulted_jacket = false;
        bool defaulted_background = false;
        if (!FinalizeSongAssets(archive, audio_source, jacket, background,
                                cache_base, song, defaulted_jacket, defaulted_background, error)) {
            AddDiagnostic(package_name, song.source_id, "SKIPPED_SONG", "audio: " + error);
            continue;
        }
        if (defaulted_jacket) {
            AddDiagnostic(package_name, song.source_id, "DEFAULTED_FIELD", "jacket");
        }
        if (defaulted_background) {
            AddDiagnostic(package_name, song.source_id, "DEFAULTED_FIELD", "background");
        }
        if (Extension(audio_source.name) != ".ogg") {
            AddDiagnostic(package_name, song.source_id, "NON_OGG_AUDIO",
                          "manual convert to OGG Vorbis");
        }
        if (!value) {
            AddDiagnostic(package_name,
                          song.source_id,
                          "DEFAULTED_FIELD",
                          "metadata side=1 bg=base_conflict");
        }
        ApplySettingsOverrides(song, settings_);
        songs_.push_back(std::move(song));
        AddDiagnostic(package_name, songs_.back().id, "LOADED", metadata_ok ? "raw_zip" : "raw_zip_fallback");
    }
    return true;
}

} // namespace arc_helper
