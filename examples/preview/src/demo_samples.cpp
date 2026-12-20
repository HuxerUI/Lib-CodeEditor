#include "demo_samples.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>

#include <app_resources.h>

namespace demo {
namespace {

namespace ce = huxerui::codeeditor;
namespace fs = std::filesystem;

double ElapsedMs(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string LowerAscii(std::string_view input) {
  std::string out(input);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return out;
}

std::string GenerateStructuredCppText(std::size_t target_lines) {
  static constexpr std::string_view kBlock[] = {
      "struct MetricsRecord {",
      "  std::uint64_t id = 0;",
      "  double elapsed_ms = 0.42;",
      "  std::string_view accent = \"#38BDF8\";",
      "};",
      "inline double ComputeWeightedScore(const MetricsRecord& rec, int factor) {",
      "  // Evaluate frame budget and weighted throughput",
      "  if (rec.id == 0 || factor <= 0) {",
      "    return rec.elapsed_ms * 0.5;",
      "  }",
      "  return (rec.elapsed_ms + static_cast<double>(rec.id % 1024)) * factor;",
      "}",
      "",
  };
  constexpr std::size_t kBlockLines = std::size(kBlock);

  std::string out;
  out.reserve(target_lines * 40);
  out += "// Generated C++ benchmark source\n";
  out += "#include <cstdint>\n#include <string_view>\n\n";
  std::size_t line = 4;
  std::size_t section = 0;
  char header_buf[96];
  while (line < target_lines) {
    const int n = std::snprintf(header_buf, sizeof(header_buf), "namespace perf::section_%05zu {\n", section);
    if (n > 0) out.append(header_buf, static_cast<std::size_t>(n));
    ++line;
    for (std::size_t i = 0; i < kBlockLines && line + 1 < target_lines; ++i) {
      out.append(kBlock[i]);
      out.push_back('\n');
      ++line;
    }
    if (line < target_lines) {
      out += "}  // namespace perf\n";
      ++line;
    }
    ++section;
  }
  return out;
}

bool WriteStructuredCppFile(const fs::path& target, std::size_t target_lines) {
  static constexpr std::string_view kBlock[] = {
      "struct MetricsRecord {",
      "  std::uint64_t id = 0;",
      "  double elapsed_ms = 0.42;",
      "  std::string_view accent = \"#38BDF8\";",
      "};",
      "inline double ComputeWeightedScore(const MetricsRecord& rec, int factor) {",
      "  // Evaluate frame budget and weighted throughput",
      "  if (rec.id == 0 || factor <= 0) {",
      "    return rec.elapsed_ms * 0.5;",
      "  }",
      "  return (rec.elapsed_ms + static_cast<double>(rec.id % 1024)) * factor;",
      "}",
      "",
  };
  constexpr std::size_t kBlockLines = std::size(kBlock);

  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  const fs::path tmp = target.string() + ".tmp";
  std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
  if (!ofs) {
    return false;
  }

  std::string chunk;
  chunk.reserve(1024 * 1024 + 4096);
  chunk += "// Generated C++ benchmark source\n";
  chunk += "#include <cstdint>\n#include <string_view>\n\n";
  std::size_t line = 4;
  std::size_t section = 0;
  char header_buf[96];

  while (line < target_lines) {
    const int n = std::snprintf(header_buf, sizeof(header_buf), "namespace perf::section_%05zu {\n", section);
    if (n > 0) chunk.append(header_buf, static_cast<std::size_t>(n));
    ++line;
    for (std::size_t i = 0; i < kBlockLines && line + 1 < target_lines; ++i) {
      chunk.append(kBlock[i]);
      chunk.push_back('\n');
      ++line;
    }
    if (line < target_lines) {
      chunk += "}  // namespace perf\n";
      ++line;
    }
    ++section;
    if (chunk.size() >= 1024 * 1024) {
      ofs.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      if (!ofs) return false;
      chunk.clear();
    }
  }
  if (!chunk.empty()) {
    ofs.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
  }
  ofs.close();
  if (!ofs) {
    fs::remove(tmp, ec);
    return false;
  }
  fs::rename(tmp, target, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

std::string GenerateMinifiedJsonText(std::size_t target_bytes) {
  std::string out;
  out.reserve(target_bytes + 256);
  out += "{\"dataset\":\"single_line_stress\",\"virtualized\":true,\"records\":[";
  char entry[160];
  std::size_t idx = 0;
  while (out.size() + 140 < target_bytes) {
    const int n = std::snprintf(
        entry, sizeof(entry),
        "%s{\"id\":%zu,\"node\":\"piece_%06zu\",\"ok\":%s,\"ms\":%.2f,\"tag\":\"#38BDF8\"}",
        idx == 0 ? "" : ",", idx, idx, (idx % 3 == 0) ? "true" : "false", 0.15 + static_cast<double>(idx % 97) * 0.01);
    if (n > 0) out.append(entry, static_cast<std::size_t>(n));
    ++idx;
  }
  out += "]}";
  return out;
}

bool WriteMinifiedJsonFile(const fs::path& target, std::size_t target_bytes) {
  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  const fs::path tmp = target.string() + ".tmp";
  std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
  if (!ofs) {
    return false;
  }
  const std::string text = GenerateMinifiedJsonText(target_bytes);
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  ofs.close();
  if (!ofs) {
    fs::remove(tmp, ec);
    return false;
  }
  fs::rename(tmp, target, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

bool HasCachedFile(const fs::path& path, std::uintmax_t min_bytes) {
  std::error_code ec;
  return fs::is_regular_file(path, ec) && !ec && fs::file_size(path, ec) >= min_bytes && !ec;
}

}  // namespace

const std::vector<SampleDescriptor>& BuiltinSamples() {
  static const std::vector<SampleDescriptor> kSamples = {
      {
          .kind = SampleKind::ShowcaseCpp,
          .group = SampleGroup::Examples,
          .id = "showcase.cpp",
          .folder = "examples",
          .name = "showcase.cpp",
          .language = "C++",
          .meta = "",
          .is_diff = false,
          .prefer_wrap = false,
          .rich_decorations = true,
      },
#ifdef CODEEDITOR_PREVIEW_LSP
      {
          .kind = SampleKind::LanguageServerCpp,
          .group = SampleGroup::Examples,
          .id = "language_server.cpp",
          .folder = "examples",
          .name = "language_server.cpp",
          .language = "C++",
          .meta = "clangd",
          .rich_decorations = false,
      },
#endif
      {
          .kind = SampleKind::UnicodeWrapKotlin,
          .group = SampleGroup::Examples,
          .id = "unicode_wrap.kt",
          .folder = "examples",
          .name = "unicode_wrap.kt",
          .language = "Kotlin",
          .meta = "",
          .is_diff = false,
          .prefer_wrap = true,
          .rich_decorations = true,
      },
      {
          .kind = SampleKind::DiffRendererJava,
          .group = SampleGroup::Diff,
          .id = "diff:ViewportTileRenderer.java",
          .folder = "diff",
          .name = "ViewportTileRenderer.java",
          .language = "Java",
          .meta = "diff",
          .is_diff = true,
          .prefer_wrap = false,
          .rich_decorations = false,
      },
      {
          .kind = SampleKind::Large100kCpp,
          .group = SampleGroup::Large,
          .id = "large_100k.cpp",
          .folder = "large",
          .name = "large_100k.cpp",
          .language = "C++",
          .meta = "100k",
          .is_diff = false,
          .prefer_wrap = false,
          .rich_decorations = false,
      },
      {
          .kind = SampleKind::Massive1MCpp,
          .group = SampleGroup::Large,
          .id = "massive_1m.cpp",
          .folder = "large",
          .name = "massive_1m.cpp",
          .language = "C++",
          .meta = "1M",
          .is_diff = false,
          .prefer_wrap = false,
          .rich_decorations = false,
      },
      {
          .kind = SampleKind::Minified2MbJson,
          .group = SampleGroup::Large,
          .id = "minified_2mb.json",
          .folder = "large",
          .name = "minified_2mb.json",
          .language = "JSON",
          .meta = "2 MB",
          .is_diff = false,
          .prefer_wrap = false,
          .rich_decorations = false,
      },
  };
  return kSamples;
}

SyntaxBundle LoadSyntaxBundle(const huxerui::Resources& resources) {
  return SyntaxBundle{
      .cpp = resources.GetRawResource(app::raw::syntaxes_cpp_json).ReadString(),
      .java = resources.GetRawResource(app::raw::syntaxes_java_json).ReadString(),
      .kotlin = resources.GetRawResource(app::raw::syntaxes_kotlin_json).ReadString(),
      .lua = resources.GetRawResource(app::raw::syntaxes_lua_json).ReadString(),
      .jsonc = resources.GetRawResource(app::raw::syntaxes_jsonc_json).ReadString(),
  };
}

std::pair<std::string, std::string> DetectSyntaxByFilename(std::string_view filename, const SyntaxBundle& syntaxes) {
  const std::string lower = LowerAscii(filename);
  const auto ends_with = [&lower](std::string_view suffix) {
    return lower.size() >= suffix.size() &&
        lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0;
  };
  if (ends_with(".cpp") || ends_with(".cc") || ends_with(".cxx") || ends_with(".hpp") || ends_with(".hh") ||
      ends_with(".h") || ends_with(".c") || ends_with(".mm") || ends_with(".m")) {
    return {"C++", syntaxes.cpp};
  }
  if (ends_with(".java")) {
    return {"Java", syntaxes.java};
  }
  if (ends_with(".kt") || ends_with(".kts")) {
    return {"Kotlin", syntaxes.kotlin};
  }
  if (ends_with(".lua")) {
    return {"Lua", syntaxes.lua};
  }
  if (ends_with(".json") || ends_with(".jsonc")) {
    return {"JSON", syntaxes.jsonc};
  }
  return {"Plain Text", {}};
}

LoadedSample LoadBuiltinSample(const SampleDescriptor& sample, const huxerui::Resources& resources,
                               const SyntaxBundle& syntaxes, const std::optional<huxerui::File>& cache_dir) {
  const auto started = std::chrono::steady_clock::now();
  LoadedSample result;
  result.id = sample.id;
  result.folder = sample.folder;
  result.title = sample.name;
  result.language = sample.language;
  result.is_diff = sample.is_diff;
  result.rich_decorations = sample.rich_decorations;

  switch (sample.kind) {
  case SampleKind::ShowcaseCpp: {
    result.syntax_json = syntaxes.cpp;
    result.document = ce::Document(resources.GetRawResource(app::raw::files_showcase_cpp).ReadString());
    break;
  }
  case SampleKind::LanguageServerCpp: {
    result.language_server = true;
    result.syntax_json = syntaxes.cpp;
    result.document = ce::Document(resources.GetRawResource(app::raw::files_language_server_cpp).ReadString());
    break;
  }
  case SampleKind::UnicodeWrapKotlin: {
    result.syntax_json = syntaxes.kotlin;
    result.document = ce::Document(resources.GetRawResource(app::raw::files_unicode_wrap_kt).ReadString());
    break;
  }
  case SampleKind::DiffRendererJava: {
    result.syntax_json = syntaxes.java;
    result.diff_original = ce::Document(resources.GetRawResource(app::raw::files_diff_renderer_base_java).ReadString());
    result.document = ce::Document(resources.GetRawResource(app::raw::files_diff_renderer_head_java).ReadString());
    break;
  }
  case SampleKind::Large100kCpp:
  case SampleKind::Massive1MCpp: {
    result.syntax_json = syntaxes.cpp;
    const std::size_t lines = sample.kind == SampleKind::Massive1MCpp ? 1'000'000U : 100'000U;
    const std::uintmax_t min_bytes = sample.kind == SampleKind::Massive1MCpp ? 20'000'000ULL : 2'000'000ULL;
    const char* filename =
        sample.kind == SampleKind::Massive1MCpp ? "codeeditor_preview_1m_v1.cpp" : "codeeditor_preview_100k_v1.cpp";
    bool loaded_mmap = false;
    if (cache_dir) {
      const fs::path path = fs::path(cache_dir->Path()) / filename;
      if (!HasCachedFile(path, min_bytes)) {
        result.generated_now = WriteStructuredCppFile(path, lines);
      }
      if (HasCachedFile(path, min_bytes)) {
        const auto open_start = std::chrono::steady_clock::now();
        result.document = ce::Document::FromFile(huxerui::File(path.string()));
        result.load_ms = ElapsedMs(open_start);
        result.used_mmap = true;
        loaded_mmap = true;
      }
    }
    if (!loaded_mmap) {
      result.document = ce::Document(GenerateStructuredCppText(lines));
    }
    break;
  }
  case SampleKind::Minified2MbJson: {
    result.syntax_json = syntaxes.jsonc;
    constexpr std::size_t kTargetBytes = 2U * 1024U * 1024U;
    bool loaded_mmap = false;
    if (cache_dir) {
      const fs::path path = fs::path(cache_dir->Path()) / "codeeditor_preview_2mb_line_v1.json";
      if (!HasCachedFile(path, kTargetBytes - 2048U)) {
        result.generated_now = WriteMinifiedJsonFile(path, kTargetBytes);
      }
      if (HasCachedFile(path, kTargetBytes - 2048U)) {
        const auto open_start = std::chrono::steady_clock::now();
        result.document = ce::Document::FromFile(huxerui::File(path.string()));
        result.load_ms = ElapsedMs(open_start);
        result.used_mmap = true;
        loaded_mmap = true;
      }
    }
    if (!loaded_mmap) {
      result.document = ce::Document(GenerateMinifiedJsonText(kTargetBytes));
    }
    break;
  }
  }

  if (!result.used_mmap) {
    result.load_ms = ElapsedMs(started);
  }
  result.line_count = result.document.GetLineCount();
  result.byte_length = result.document.GetByteLength();
  return result;
}

LoadedSample LoadLocalFileSample(const huxerui::File& file, const SyntaxBundle& syntaxes, std::string display_name) {
  const auto started = std::chrono::steady_clock::now();
  const std::string name = !display_name.empty() ? std::move(display_name)
                                                 : (file.Name().empty() ? file.Path() : file.Name());
  auto [language, syntax_json] = DetectSyntaxByFilename(name, syntaxes);

  LoadedSample result;
  result.id = "local:" + file.Path();
  result.folder = "local";
  result.title = name;
  result.language = std::move(language);
  result.syntax_json = std::move(syntax_json);
  result.document = ce::Document::FromFile(file);
  result.used_mmap = true;
  result.load_ms = ElapsedMs(started);
  result.line_count = result.document.GetLineCount();
  result.byte_length = result.document.GetByteLength();
  result.rich_decorations = result.line_count <= 25000U;
  return result;
}

huxerui::IoResult<LoadedSample> LoadFileReferenceSample(const huxerui::FileReference& reference,
                                                        const SyntaxBundle& syntaxes, std::uint64_t ticket) {
  const auto started = std::chrono::steady_clock::now();
  auto opened = ce::Document::FromFileReference(reference);
  if (!opened.Succeeded()) {
    return huxerui::IoResult<LoadedSample>::Failure(std::move(opened).Error());
  }

  const auto local = reference.AsFile();
  const std::string name = !reference.Name().empty()
                               ? reference.Name()
                               : (local && !local->Name().empty() ? local->Name() : "file");
  auto [language, syntax_json] = DetectSyntaxByFilename(name, syntaxes);

  LoadedSample result;
  result.id = local ? ("local:" + local->Path()) : ("local-ref:" + std::to_string(ticket) + ":" + name);
  result.folder = "local";
  result.title = name;
  result.language = std::move(language);
  result.syntax_json = std::move(syntax_json);
  result.document = std::move(opened).Value();
  result.used_mmap = true;
  result.load_ms = ElapsedMs(started);
  result.line_count = result.document.GetLineCount();
  result.byte_length = result.document.GetByteLength();
  result.rich_decorations = result.line_count <= 25000U;
  return huxerui::IoResult<LoadedSample>::Success(std::move(result));
}

LoadedSample LoadInMemoryLocalSample(std::string filename, std::string content, const SyntaxBundle& syntaxes) {
  const auto started = std::chrono::steady_clock::now();
  auto [language, syntax_json] = DetectSyntaxByFilename(filename, syntaxes);

  LoadedSample result;
  result.id = "local-mem:" + filename;
  result.folder = "local";
  result.title = std::move(filename);
  result.language = std::move(language);
  result.syntax_json = std::move(syntax_json);
  result.document = ce::Document(std::move(content));
  result.used_mmap = false;
  result.load_ms = ElapsedMs(started);
  result.line_count = result.document.GetLineCount();
  result.byte_length = result.document.GetByteLength();
  result.rich_decorations = result.line_count <= 25000U;
  return result;
}

std::string FormatCount(std::size_t count) {
  const std::string raw = std::to_string(count);
  std::string out;
  out.reserve(raw.size() + raw.size() / 3);
  const std::size_t len = raw.size();
  for (std::size_t i = 0; i < len; ++i) {
    if (i > 0 && (len - i) % 3 == 0) {
      out.push_back(',');
    }
    out.push_back(raw[i]);
  }
  return out;
}

std::string FormatByteSize(std::size_t bytes) {
  std::ostringstream oss;
  oss << std::fixed;
  if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
    oss << std::setprecision(2) << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << " GB";
  } else if (bytes >= 1024ULL * 1024ULL) {
    oss << std::setprecision(1) << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MB";
  } else if (bytes >= 1024ULL) {
    oss << std::setprecision(1) << (static_cast<double>(bytes) / 1024.0) << " KB";
  } else {
    oss << bytes << " B";
  }
  return oss.str();
}

std::string FormatDurationMs(double ms) {
  std::ostringstream oss;
  oss << std::fixed;
  if (ms < 1.0) {
    oss << std::setprecision(2) << ms << " ms";
  } else if (ms < 100.0) {
    oss << std::setprecision(1) << ms << " ms";
  } else {
    oss << std::setprecision(0) << ms << " ms";
  }
  return oss.str();
}

}  // namespace demo
