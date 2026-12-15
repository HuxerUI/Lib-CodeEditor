#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "core/foundation.h"
#include "core/macro.h"

namespace huxerui::codeeditor {


/// Internal resolved text style (ARGB foreground + ARGB background + font flags).
struct CoreTextStyle {
  int32_t color{0};
  int32_t background_color{0};
  int32_t font_style{FONT_STYLE_NORMAL};
};

class TextStyleRegistry {
 public:
  void registerTextStyle(uint32_t style_id, CoreTextStyle&& style);
  const CoreTextStyle& getStyle(uint32_t style_id) const;

 private:
  HashMap<uint32_t, CoreTextStyle> style_map_;
  static const CoreTextStyle kDefaultStyle;
};

struct LineLayoutDecorations {
  Vector<StyleSpan> spans;
  Vector<InlayHint> inlay_hints;
  Vector<PhantomText> phantom_texts;
  Vector<LinkSpan> links;
};

class Decorations {
 public:
  LineLayoutDecorations getLineLayoutDecorations(size_t line) const;

  void setLineSpans(size_t line, SpanLayer layer, Vector<StyleSpan>&& spans);
  Vector<StyleSpan> getMergedLineSpans(size_t line) const;

  void setLineInlayHints(size_t line, Vector<InlayHint>&& hints);
  void setLinePhantomTexts(size_t line, Vector<PhantomText>&& phantoms);
  void setLineGutterIcons(size_t line, Vector<GutterIcon>&& icons);

  void setLineCodeLens(size_t line, Vector<CodeLensItem>&& items);
  const Vector<CodeLensItem>& getLineCodeLens(size_t line) const;
  void clearCodeLens();

  void setLineLinks(size_t line, Vector<LinkSpan>&& links);
  const Vector<LinkSpan>& getLineLinks(size_t line) const;
  void clearLinks();
  const LinkSpan* findLinkAt(size_t line, size_t column) const;

  const Vector<StyleSpan>& getLineSpans(size_t line, SpanLayer layer) const;
  const Vector<InlayHint>& getLineInlayHints(size_t line) const;
  const Vector<PhantomText>& getLinePhantomTexts(size_t line) const;
  const Vector<GutterIcon>& getLineGutterIcons(size_t line) const;

  void setLineDiagnostics(size_t line, Vector<Diagnostic>&& diagnostics);
  const Vector<Diagnostic>& getLineDiagnostics(size_t line) const;
  void clearDiagnostics();

  void setLineDocumentHighlights(size_t line, Vector<DocumentHighlight>&& highlights);
  const Vector<DocumentHighlight>& getLineDocumentHighlights(size_t line) const;
  void clearDocumentHighlights();

  void clearLine(size_t line);
  void clearHighlights(SpanLayer layer);
  void clearHighlights();
  void clearInlayHints();
  void clearPhantomTexts();
  void clearGutterIcons();
  void clearAll();

  void setIndentGuides(Vector<IndentGuide>&& guides);
  void setBracketGuides(Vector<BracketGuide>&& guides);
  void setFlowGuides(Vector<FlowGuide>&& guides);
  void setSeparatorGuides(Vector<SeparatorGuide>&& guides);
  void clearGuides();

  const Vector<IndentGuide>& getIndentGuides() const { return m_indent_guides_; }
  const Vector<BracketGuide>& getBracketGuides() const { return m_bracket_guides_; }
  const Vector<FlowGuide>& getFlowGuides() const { return m_flow_guides_; }
  const Vector<SeparatorGuide>& getSeparatorGuides() const { return m_separator_guides_; }

  void setFoldRegions(Vector<FoldRegion>&& regions);
  bool foldAt(size_t line);
  bool unfoldAt(size_t line);
  bool toggleFoldAt(size_t line);
  void foldAll();
  void unfoldAll();
  bool isLineHidden(size_t line) const;
  int getFoldStateForLine(size_t line) const;
  const FoldRegion* getFoldRegionForLine(size_t line) const;
  const Vector<FoldRegion>& getFoldRegions() const { return m_fold_regions_; }
  Vector<FoldRegion>& getFoldRegionsMut() { return m_fold_regions_; }
  void clearFoldRegions();

  void adjustForEdit(const TextRange& old_range, const TextPosition& new_end);

 private:
  void ensureLineCapacity_(size_t line_count);

  std::array<Vector<Vector<StyleSpan>>, kSpanLayerCount> m_layer_spans_;
  Vector<Vector<InlayHint>> m_inlay_hints_;
  Vector<Vector<PhantomText>> m_phantom_texts_;
  HashMap<size_t, Vector<GutterIcon>> m_gutter_icons_;
  HashMap<size_t, Vector<CodeLensItem>> m_codelens_items_;
  HashMap<size_t, Vector<LinkSpan>> m_links_;
  Vector<Vector<Diagnostic>> m_diagnostics_;
  Vector<Vector<DocumentHighlight>> m_document_highlights_;

  Vector<IndentGuide> m_indent_guides_;
  Vector<BracketGuide> m_bracket_guides_;
  Vector<FlowGuide> m_flow_guides_;
  Vector<SeparatorGuide> m_separator_guides_;
  Vector<FoldRegion> m_fold_regions_;

  static const Vector<StyleSpan> kEmptySpans;
  static const Vector<InlayHint> kEmptyInlayHints;
  static const Vector<PhantomText> kEmptyPhantomTexts;
  static const Vector<GutterIcon> kEmptyGutterIcons;
  static const Vector<Diagnostic> kEmptyDiagnostics;
  static const Vector<DocumentHighlight> kEmptyDocumentHighlights;
  static const Vector<CodeLensItem> kEmptyCodeLensItems;
  static const Vector<LinkSpan> kEmptyLinks;
};

}  // namespace huxerui::codeeditor
