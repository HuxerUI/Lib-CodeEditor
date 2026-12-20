#pragma once

#ifdef CODEEDITOR_PREVIEW_LSP

#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>

namespace demo {

enum class LocationList { References, Symbols };

struct LspUi {
  huxerui::PopupHandle popup;
  huxerui::ViewHandle editor_anchor;
  huxerui::MenuHandle menu;
  huxerui::ViewHandle status_anchor;
  huxerui::DialogHandle dialogs;
};

class LspDemo : public std::enable_shared_from_this<LspDemo> {
 public:
  LspDemo(huxerui::codeeditor::EditorController editor, huxerui::TaskScope tasks,
          huxerui::File directory, huxerui::State<std::string> status, LspUi ui);

  void Start(std::optional<std::string> new_path = std::nullopt);
  void Stop();
  void NextDiagnostic();
  void QuickFix();
  void Rename();
  bool IsReady() const { return binding_ && binding_->IsOpen(); }
  void GoToDefinition(bool type_definition = false);
  void ShowLocations(LocationList list);
  bool HasSelection() const { return editor_.GetSelection().has_value(); }
  void Format(bool selection_only);
  bool HandleKey(const huxerui::KeyEvent& event);
  void SignatureHelp(std::string trigger = {});
  void Hover(const huxerui::HoverEvent& event);
  void HideTip();
  void OnCursorChanged(huxerui::codeeditor::TextPosition position);
  void OnTextChanged(const huxerui::codeeditor::TextChangedEvent& event);

  const std::string& Path() const { return path_; }
  const LspUi ui;
  huxerui::State<std::string> label{std::string("clangd stopped")};

 private:
  bool IsCurrent(int version, huxerui::codeeditor::TextPosition position) const;
  bool IsSample(const huxerui::Uri& uri) const;
  void ApplyFix(huxerui::codeeditor::LspCodeAction action);
  void ApplyRename(int version, huxerui::codeeditor::TextPosition position, std::string original, std::string name);
  void ShowTip(huxerui::Rect bounds, huxerui::ViewFactory card);
  void ShowSignature();

  huxerui::codeeditor::EditorController editor_;
  huxerui::TaskScope tasks_;
  huxerui::File directory_;
  huxerui::State<std::string> status_;
  std::string path_;
  huxerui::TaskHandle tip_;
  std::optional<huxerui::LayerId> tip_layer_;
  std::optional<huxerui::codeeditor::TextPosition> signature_position_;
  std::optional<huxerui::codeeditor::LspSignatureHelp> signature_;
  huxerui::TaskHandle startup_;
  huxerui::TaskHandle command_;
  std::shared_ptr<huxerui::codeeditor::LspClient> client_;
  std::optional<huxerui::codeeditor::LspEditorBinding> binding_;
};

huxerui::View LanguageServerStatus(std::shared_ptr<LspDemo> server);

}  // namespace demo

#endif
