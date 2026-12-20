#pragma once

#ifdef CODEEDITOR_PREVIEW_LSP

#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>

namespace demo {

class LspDemo : public std::enable_shared_from_this<LspDemo> {
 public:
  LspDemo(huxerui::codeeditor::EditorController editor, huxerui::TaskScope tasks,
          huxerui::File directory, huxerui::State<std::string> status, huxerui::PopupHandle popup);

  void Start(std::optional<std::string> new_path = std::nullopt);
  void Stop();
  void NextDiagnostic();
  bool IsReady() const { return binding_ && binding_->IsOpen(); }
  void GoToDefinition();
  bool HasSelection() const { return editor_.GetSelection().has_value(); }
  void Format(bool selection_only);
  void Hover(const huxerui::HoverEvent& event, huxerui::ViewHandle anchor);
  void HideHover();
  void OnTextChanged(const huxerui::codeeditor::TextChangedEvent& event);

  const std::string& Path() const { return path_; }
  huxerui::State<std::string> label{std::string("clangd stopped")};

 private:
  huxerui::codeeditor::EditorController editor_;
  huxerui::TaskScope tasks_;
  huxerui::File directory_;
  huxerui::State<std::string> status_;
  std::string path_;
  huxerui::PopupHandle popup_;
  huxerui::TaskHandle hover_;
  std::optional<huxerui::LayerId> hover_layer_;
  huxerui::TaskHandle startup_;
  huxerui::TaskHandle command_;
  std::shared_ptr<huxerui::codeeditor::LspClient> client_;
  std::optional<huxerui::codeeditor::LspEditorBinding> binding_;
};

huxerui::View LanguageServerStatus(std::shared_ptr<LspDemo> server);

}  // namespace demo

#endif
