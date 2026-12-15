//
// Created by Scave on 2026/6/4.
//
#ifndef HUXERUI_CODEEDITOR_CORE_SEARCH_H
#define HUXERUI_CODEEDITOR_CORE_SEARCH_H

#include <cstdint>
#include "core/foundation.h"

namespace huxerui::codeeditor {


  struct SearchCapture {
    bool matched{false};
    TextRange range;
    U8String text;
  };

  struct SearchMatch {
    TextRange range;
    U8String text;
    Vector<SearchCapture> captures;
  };

  struct SearchSnapshot {
    U16String text;
    Vector<size_t> line_start_offsets;
    Vector<size_t> line_lengths;
    SearchRequest request;
    SearchState state;
    TextPosition cursor_position;
  };

  struct SearchResult {
    SearchState state;
    Vector<SearchMatch> matches;
  };

  class SearchEngine {
  public:
    virtual ~SearchEngine() = default;

    virtual SearchResult search(const SearchSnapshot& snapshot) const = 0;

    virtual U8String buildReplacement(const SearchMatch& match, const U8String& replacement,
                                      const SearchOptions& options) const = 0;
  };

  const SearchEngine& getSearchEngine();
}

#endif //HUXERUI_CODEEDITOR_CORE_SEARCH_H
