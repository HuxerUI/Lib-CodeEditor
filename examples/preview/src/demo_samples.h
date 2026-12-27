#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/codeeditor.h>
#include <huxerui/file.h>
#include <huxerui/resource.h>

namespace demo {

enum class SampleGroup {
  Examples,
  Diff,
  Large,
};

enum class SampleKind {
  ShowcaseCpp,
  LanguageServerCpp,
  UnicodeWrapKotlin,
  DiffRendererJava,
  Large100kCpp,
  Massive1MCpp,
  Minified2MbJson,
};

struct SampleDescriptor {
  SampleKind kind;
  SampleGroup group;
  const char* id;
  const char* folder;
  const char* name;
  const char* language;
  const char* meta;
  bool is_diff = false;
  bool prefer_wrap = false;
  bool rich_decorations = true;
};

struct SyntaxBundle {
  std::string cpp;
  std::string java;
  std::string kotlin;
  std::string lua;
  std::string jsonc;
};

struct LoadedSample {
  std::string id;
  std::string folder;
  std::string title;
  std::string language;
  std::string syntax_json;
  huxerui::codeeditor::Document document;
  std::optional<huxerui::codeeditor::Document> diff_original;
  bool is_diff = false;
  bool rich_decorations = true;
  bool language_server = false;
  bool loaded_from_file = false;
  bool generated_now = false;
  double load_ms = 0.0;
  std::size_t line_count = 0;
  std::size_t byte_length = 0;
};

const std::vector<SampleDescriptor>& BuiltinSamples();

SyntaxBundle LoadSyntaxBundle(const huxerui::Resources& resources);

std::pair<std::string, std::string> DetectSyntaxByFilename(std::string_view filename, const SyntaxBundle& syntaxes);

LoadedSample LoadBuiltinSample(const SampleDescriptor& sample, const huxerui::Resources& resources,
                               const SyntaxBundle& syntaxes, const std::optional<huxerui::File>& cache_dir);

LoadedSample LoadLocalFileSample(const huxerui::File& file, const SyntaxBundle& syntaxes,
                                 std::string display_name = {});

huxerui::IoResult<LoadedSample> LoadFileReferenceSample(const huxerui::FileReference& reference,
                                                        const SyntaxBundle& syntaxes, std::uint64_t ticket);

LoadedSample LoadInMemoryLocalSample(std::string filename, std::string content, const SyntaxBundle& syntaxes);

std::string FormatCount(std::size_t count);

std::string FormatByteSize(std::size_t bytes);

std::string FormatDurationMs(double ms);

}  // namespace demo
