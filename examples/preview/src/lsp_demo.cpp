#include "lsp_demo.h"

#ifdef CODEEDITOR_PREVIEW_LSP

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace demo {
using namespace huxerui;
namespace ce = huxerui::codeeditor;

LspDemo::LspDemo(ce::EditorController editor, TaskScope tasks, File directory, State<std::string> status,
                 LspUi ui)
    : ui(std::move(ui)), editor_(std::move(editor)), tasks_(std::move(tasks)), directory_(std::move(directory)),
      status_(status) {}

void LspDemo::Start(std::optional<std::string> new_path) {
  Stop();
  label = "clangd starting";
  status_ = "Starting C++ language server";
  startup_ = tasks_.Launch([self = shared_from_this(), new_path = std::move(new_path)]() -> Task<void> {
    try {
      const File settings = self->directory_.Child("clangd-path.txt");
      if (new_path) {
        if (!co_await self->directory_.CreateDirectoriesAsync() || !co_await settings.WriteStringAsync(*new_path)) {
          throw std::runtime_error("Unable to save clangd path");
        }
        self->path_ = *new_path;
      } else {
        auto saved = co_await settings.ReadStringAsync();
        self->path_ = saved.Succeeded() ? std::move(saved).Value() : std::string{};
      }

      auto client = std::make_shared<ce::LspClient>(ce::LspClientOptions{
          .executable = self->path_.empty() ? "clangd" : self->path_,
          .arguments = {"--background-index=false", "--clang-tidy=false"}});
      co_await client->StartAsync();
      self->client_ = std::move(client);
      self->binding_.emplace(*self->client_, self->editor_, ce::LspEditorOptions{
          .semantic_highlighting = true,
          .inlay_hints = true,
          .document_highlights = true,
      });
      // clangd identifies the unsaved buffer by URI. No source file is written to disk.
      if (!self->binding_->OpenDocument(self->directory_.Child("language_server.cpp").ToUri(), "cpp")) {
        throw std::runtime_error("Unable to open the language server sample");
      }
      self->label = "clangd ready";
      self->status_ = "C++ language server connected";
    } catch (const std::exception& error) {
      self->binding_.reset();
      self->client_.reset();
      self->label = "clangd unavailable";
      self->status_ = std::string("Check clangd path. ") + error.what();
    }
  });
}

void LspDemo::Stop() {
  // Cancelling startup also prevents a late initialize reply from binding the next sample.
  startup_.Cancel();
  command_.Cancel();
  HideTip();
  binding_.reset();
  if (client_) {
    tasks_.Launch([client = std::exchange(client_, {})]() -> Task<void> {
      try {
        co_await client->StopAsync();
      } catch (const std::exception&) {
        // The client destructor closes an already disconnected server.
      }
    });
  }
  label = "clangd stopped";
  status_ = "C++ language server stopped";
}

bool LspDemo::IsCurrent(int version, ce::TextPosition position) const {
  return IsReady() && binding_->GetVersion() == version && editor_.GetCursorPosition() == position;
}

bool LspDemo::IsSample(const Uri& uri) const {
  return uri.Scheme() == "file" && File(uri) == directory_.Child("language_server.cpp");
}

void LspDemo::GoToDefinition(bool type_definition) {
  const auto caret = editor_.GetCursorPosition();
  if (!caret || !IsReady()) return;
  HideTip();
  editor_.DismissCompletion();
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), position = *caret, type_definition]() -> Task<void> {
    const auto version = self->binding_->GetVersion();
    try {
      const auto targets = type_definition ? co_await self->binding_->TypeDefinitionAsync(position)
                                           : co_await self->binding_->DefinitionAsync(position);
      if (!self->IsCurrent(version, position)) co_return;
      for (const auto& target : targets) {
        if (!self->IsSample(target.uri)) continue;
        self->editor_.SetSelection(target.range);
        self->editor_.ScrollToLine(target.range.start.line);
        self->status_ = type_definition ? "Type definition in language_server.cpp" : "Definition in language_server.cpp";
        co_return;
      }
      if (targets.empty()) self->status_ = type_definition ? "No type definition found" : "No definition found";
      else self->status_ = type_definition ? "Type definition outside the sample" : "Definition outside the sample";
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

void LspDemo::Format(bool selection_only) {
  if (!IsReady()) return;
  const auto range = selection_only ? editor_.GetSelection() : std::nullopt;
  if (selection_only && !range) return;
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), range]() -> Task<void> {
    try {
      const bool applied = range ? co_await self->binding_->FormatRangeAsync(*range, 2)
                                 : co_await self->binding_->FormatAsync(2);
      if (applied) self->status_ = range ? "Selection formatted" : "Document formatted";
      else self->status_ = "No formatting changes";
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

void LspDemo::NextDiagnostic() {
  if (!binding_ || !binding_->IsOpen()) return;
  const auto& diagnostics = binding_->GetDiagnostics();
  if (diagnostics.empty()) {
    status_ = "No diagnostics";
    return;
  }

  const auto caret = editor_.GetCursorPosition().value_or(ce::TextPosition{});
  const ce::LspDiagnostic* first = &diagnostics.front();
  const ce::LspDiagnostic* next = nullptr;
  for (const auto& diagnostic : diagnostics) {
    const auto start = diagnostic.range.start;
    if (start < first->range.start) first = &diagnostic;
    if (caret < start && (!next || start < next->range.start)) next = &diagnostic;
  }
  if (!next) next = first;
  editor_.SetSelection(next->range);
  editor_.ScrollToLine(next->range.start.line);
  status_ = next->message;
}

void LspDemo::QuickFix() {
  const auto caret = editor_.GetCursorPosition();
  if (!caret || !IsReady()) return;
  HideTip();
  editor_.DismissCompletion();
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), caret, selection = editor_.GetSelection()]() -> Task<void> {
    try {
      const auto range = selection.value_or(ce::TextRange{*caret, *caret});
      const auto version = self->binding_->GetVersion();
      auto actions = co_await self->binding_->CodeActionsAsync(range, "quickfix");
      if (!self->IsCurrent(version, *caret) || self->editor_.GetSelection() != selection) co_return;
      std::vector<MenuEntry> entries;
      for (auto& action : actions) {
        const bool enabled = !action.disabled_reason && !action.command &&
                             (action.NeedsResolve() || (action.edits.size() == 1 && self->IsSample(action.edits.front().uri)));
        auto title = action.title;
        if (action.is_preferred) title += " (preferred)";
        if (action.disabled_reason) title += " - " + *action.disabled_reason;
        entries.emplace_back(MenuItem(title, [self, action = std::move(action)] {
          self->ApplyFix(action);
        }).Enabled(enabled));
      }
      if (entries.empty()) self->status_ = "No quick fixes available";
      else self->ui.menu.Show(self->ui.status_anchor, std::move(entries));
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

void LspDemo::ApplyFix(ce::LspCodeAction action) {
  if (!IsReady()) return;
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), action = std::move(action)]() mutable -> Task<void> {
    try {
      auto fix = co_await self->binding_->ResolveCodeActionAsync(std::move(action));
      // The binding checks the originating document and version again after the menu closes.
      const bool applied = fix && self->IsReady() && self->binding_->ApplyCodeAction(*fix);
      self->status_ = applied ? "Quick fix applied" : "Cannot apply this fix to the current file";
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

namespace {

[[huxerui::composable]]
View TipCard(std::string text, std::optional<ce::LspParameterOffsets> active = {}, std::string hint = {}) {
  const auto& colors = UseTheme().colors;
  AttributedText label(std::move(text));
  if (active) {
    // clangd and AttributedText both measure parameter ranges in UTF-16 units.
    const TextRange range{static_cast<TextOffset>(active->start), static_cast<TextOffset>(active->end)};
    try {
      label = label.WithStyles({{range, {.font_weight = FontWeight::Bold, .foreground = colors.primary}}});
    } catch (const std::invalid_argument&) {
      // Keep the signature readable if a server returns unusable offsets.
    }
  }
  return Column {
    Text(label).Style({Font::Monospace(12.0F), colors.on_surface}).LineLimit(9).Overflow(TextOverflow::Ellipsis),
    hint.empty() ? View{} : Text(hint).Style({Font::System(11.0F), colors.on_surface_variant}),
  }.With(Frame{.max_width = 440.0F}, Padding(10.0F), Spacing(4.0F), Background(colors.surface_container_high),
         Border{.color = colors.outline, .width = 1.0F}, CornerRadius(6.0F));
}

}  // namespace

void LspDemo::ShowTip(Rect bounds, ViewFactory card) {
  if (tip_layer_ && ui.popup.UpdateAnchor(*tip_layer_, bounds) && ui.popup.Update(*tip_layer_, card)) return;
  // An outside-press barrier would send Leave to the editor as soon as its own hover card opens.
  tip_layer_ = ui.popup.ShowAtAnchor(ui.editor_anchor, bounds, std::move(card), {
      .placement = {.side = AnchorSide::Above}, .gap = 8.0F,
      .dismiss_on_outside_press = false, .retain_anchor_focus = true});
}

void LspDemo::HideTip() {
  tip_.Cancel();
  signature_position_.reset();
  signature_.reset();
  if (auto layer = std::exchange(tip_layer_, std::nullopt)) ui.popup.Dismiss(*layer);
}

void LspDemo::Hover(const HoverEvent& event) {
  if (signature_position_) return;
  if (event.type == HoverEventType::Leave || !IsReady()) {
    HideTip();
    return;
  }
  // A move supersedes the query. Keep the visible card until we know the new target.
  tip_.Cancel();
  tip_ = tasks_.Launch([self = shared_from_this(), point = event.position]() -> Task<void> {
    co_await Delay(std::chrono::milliseconds(350));
    const auto position = self->editor_.GetTextPositionAt(point);
    std::string text;
    if (position && self->IsReady()) {
      for (const auto& diagnostic : self->binding_->GetDiagnostics()) {
        if (diagnostic.range.contains(*position)) {
          text = diagnostic.message;
          break;
        }
      }
      if (text.empty()) {
        try {
          text = co_await self->binding_->HoverAsync(*position);
        } catch (const std::exception&) {
          // A failed query also invalidates the previous card.
        }
      }
    }
    self->tip_ = {};
    if (text.empty() || self->editor_.GetTextPositionAt(point) != position) {
      self->HideTip();
      co_return;
    }
    self->ShowTip({point.x, point.y, 1, 1}, [text = std::move(text)] { return TipCard(text); });
  });
}

void LspDemo::ShowSignature() {
  const auto bounds = editor_.GetCursorRect();
  if (!bounds || bounds->IsEmpty()) return HideTip();
  const auto index = signature_->active_signature;
  const auto count = signature_->signatures.size();
  const auto& item = signature_->signatures[index];
  std::optional<ce::LspParameterOffsets> active;
  if (item.active_parameter) {
    const auto& label = item.parameters[*item.active_parameter].label;
    if (auto offsets = std::get_if<ce::LspParameterOffsets>(&label)) active = *offsets;
  }
  const auto hint = count > 1 ? std::to_string(index + 1) + " / " + std::to_string(count) + "   Alt+Up/Down" : "";
  ShowTip(*bounds, [text = item.label, active, hint] { return TipCard(text, active, hint); });
}

void LspDemo::SignatureHelp(std::string trigger) {
  const auto caret = editor_.GetCursorPosition();
  if (!caret || !IsReady()) return;
  const bool refresh = signature_position_.has_value();
  if (!refresh) HideTip();
  else tip_.Cancel();
  signature_position_ = caret;
  tip_ = tasks_.Launch([self = shared_from_this(), position = *caret, trigger = std::move(trigger), refresh]() -> Task<void> {
    try {
      if (refresh && trigger.empty()) co_await Delay(std::chrono::milliseconds(90));
      auto help = co_await self->binding_->SignatureHelpAsync(position, trigger, refresh);
      self->tip_ = {};
      if (!help || self->editor_.GetCursorPosition() != position) co_return self->HideTip();
      self->signature_ = std::move(help);
      self->ShowSignature();
    } catch (const std::exception&) {
      self->tip_ = {};
      self->HideTip();
    }
  });
}

bool LspDemo::HandleKey(const KeyEvent& event) {
  if (!IsReady()) return false;
  const auto& keys = event.modifiers;
  if (keys == KeyModifiers{}) {
    if (event.key == Key::F2) Rename();
    else if (event.key == Key::F8) NextDiagnostic();
    else if (event.key == Key::F12) GoToDefinition();
    else if (event.key == Key::Escape && (tip_layer_ || signature_position_)) HideTip();
    else return false;
    return true;
  }
  if (keys == KeyModifiers{.shift = true} && event.key == Key::F12) {
    ShowLocations(LocationList::References);
    return true;
  }
  if ((keys.control || keys.meta) && !keys.alt && keys.shift && event.key == Key::O) {
    ShowLocations(LocationList::Symbols);
    return true;
  }
  if ((keys.control || keys.meta) && !keys.alt && !keys.shift && event.key == Key::Period) {
    QuickFix();
    return true;
  }
  if ((keys.control || keys.meta) && !keys.alt && event.key == Key::Space) {
    if (!keys.shift) {
      HideTip();
      return false;
    }
    editor_.DismissCompletion();
    SignatureHelp();
    return true;
  }
  if (signature_ && keys == KeyModifiers{.alt = true} &&
      (event.key == Key::ArrowUp || event.key == Key::ArrowDown)) {
    const auto count = signature_->signatures.size();
    auto& index = signature_->active_signature;
    index = (index + (event.key == Key::ArrowUp ? count - 1 : 1)) % count;
    ShowSignature();
    return true;
  }
  return false;
}

void LspDemo::OnCursorChanged(ce::TextPosition position) {
  // TextChanged precedes CursorChanged for the same keystroke. Preserve its pending request.
  if (signature_position_ != position) HideTip();
}

void LspDemo::OnTextChanged(const ce::TextChangedEvent& event) {
  if (!binding_) return;
  for (const auto& diagnostic : binding_->GetDiagnostics()) {
    if (status_.Get() == diagnostic.message) status_ = "C++ language server connected";
  }
  binding_->OnTextChanged(event);
  if (!IsReady() || event.changes.size() != 1 ||
      (event.source != ce::EditorActionSource::IME && event.source != ce::EditorActionSource::KEYBOARD)) {
    return HideTip();
  }
  const auto& input = event.changes.front().new_text;
  // Auto-pairing may insert both parentheses while leaving the caret between them.
  const auto trigger = input == "()" ? std::string_view("(") : std::string_view(input);
  if (trigger.size() == 1 && binding_->IsSignatureHelpTrigger(trigger, signature_position_.has_value())) {
    SignatureHelp(std::string(trigger));
  } else if (signature_position_) {
    SignatureHelp();
  } else {
    HideTip();
  }
}

namespace {

[[huxerui::composable]]
View DialogPanel(std::string title, std::vector<View> rows) {
  const auto& colors = UseTheme().colors;
  return Column {
    Text(title).Style({Font::System(18.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
    Views(std::move(rows)),
  }.With(Frame{.width = 480.0F}, Padding(18.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch),
         Background(colors.surface_container), Border{.color = colors.outline, .width = 1.0F}, CornerRadius(6.0F));
}

[[huxerui::composable]]
View RenameDialog(DialogContext dialog, std::string original, std::function<void(std::string)> rename) {
  auto initial = TextEditingValue::FromText(original);
  initial.selection.anchor = 0;
  const auto name = UseState(initial);
  const auto tasks = UseTaskScope();
  const auto focus = UseViewHandle();
  Lifecycle([focus] { focus.RequestFocus(); });
  const bool valid = !name->text.empty() && name->text != original && !name->composition;
  const auto apply = [dialog, name, valid, rename] {
    if (!valid) return;
    dialog.Dismiss();
    rename(name->text);
  };
  return DialogPanel("Rename symbol", {
    TextField(name).Label("New name").OnChanged([name](const TextEditingValue& value) { name = value; })
        // Dismiss after the field has finished handling Enter and published its input state.
        .OnSubmitted([tasks, apply] { tasks.Post(apply); }).With(focus).Key("rename-input"),
    Row {
      Spacer().With(Grow()),
      Button("Cancel").OnClick([dialog] { dialog.Dismiss(); }),
      Button("Rename").With(Enabled(valid)).OnClick(apply),
    }.With(Spacing(8.0F)),
  });
}

struct LocationRow {
  ce::TextRange range;
  std::string text;
};

void AppendSymbols(std::vector<LocationRow>& rows, const std::vector<ce::LspDocumentSymbol>& symbols,
                   const std::string& parent = {}) {
  for (const auto& symbol : symbols) {
    const auto& scope = parent.empty() ? symbol.container_name : parent;
    const auto name = scope.empty() ? symbol.name : scope + "::" + symbol.name;
    // clangd's detail contains the type or full overload signature. Jump only to the name.
    rows.push_back({symbol.selection_range, symbol.detail.empty() ? name : name + "  " + symbol.detail});
    AppendSymbols(rows, symbol.children, name);
  }
}

[[huxerui::composable]]
View LocationDialog(DialogContext dialog, std::string title, const std::vector<LocationRow>& rows,
                    std::function<void(ce::TextRange)> navigate) {
  const auto query = UseState(TextEditingValue{});
  const auto selected = UseState(std::size_t{0});
  const auto scroll = UseScrollController();
  const auto tasks = UseTaskScope();
  const auto focus = UseViewHandle();
  Lifecycle([focus] { focus.RequestFocus(); });

  std::vector<LocationRow> matches;
  const auto& filter = query->text;
  for (const auto& row : rows) {
    const auto found = std::search(row.text.begin(), row.text.end(), filter.begin(), filter.end(),
                                   [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    if (filter.empty() || found != row.text.end()) matches.push_back(row);
  }

  const auto count = matches.size();
  const auto pick = [dialog, navigate](ce::TextRange range) {
    if (dialog.Dismiss()) navigate(range);
  };
  View search = TextField(query).Label("Filter results").OnChanged([query, selected, scroll](const TextEditingValue& value) {
    if (query->text != value.text) {
      selected = 0;
      scroll.ScrollTo(0);
    }
    query = value;
  }).On<ViewEvents::KeyIntercept>([query, selected, count, scroll](const KeyEvent& event) {
    if (event.type != KeyEventType::Down || event.modifiers != KeyModifiers{} || query->composition || !count) return false;
    if (event.key == Key::ArrowDown) selected = (selected.Get() + 1) % count;
    else if (event.key == Key::ArrowUp) selected = (selected.Get() + count - 1) % count;
    else return false;
    scroll.ScrollToItem(selected, ScrollAlignment::Center);
    return true;
  }).OnSubmitted([tasks, pick, count, range = count ? matches[selected.Get()].range : ce::TextRange{}] {
    if (count) tasks.Post([pick, range] { pick(range); });
  }).With(focus).Key("location-filter");

  const auto& colors = UseTheme().colors;
  View results = Text("No matches");
  if (count) {
    results = VirtualList(count, [matches = std::move(matches), index = selected.Get(), pick, colors](std::size_t i) {
      const auto& [range, text] = matches[i];
      const auto line = "Ln " + std::to_string(range.start.line + 1) + ", Col " + std::to_string(range.start.column + 1);
      return Row {
        Text(text).Style({Font::Monospace(12.0F), colors.on_surface}).LineLimit(1)
            .Overflow(TextOverflow::Ellipsis).With(Grow()),
        Text(line).Style({Font::System(11.0F), colors.on_surface_variant}),
      }.OnClick([pick, range] { pick(range); })
       .With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
             Background(i == index ? colors.surface_container_highest : Color::Transparent()), CornerRadius(4.0F),
             Semantics{.role = SemanticRole::ListItem, .label = text, .value = line, .selected = i == index})
       .Key(i);
    }).ItemExtent(32.0F).Controller(scroll)
      .With(Frame{.height = 32.0F * std::min<std::size_t>(count, 7)}, ScrollBar());
  }
  return DialogPanel(title, {std::move(search), std::move(results),
                             Button("Close").OnClick([dialog] { dialog.Dismiss(); })});
}

[[huxerui::composable]]
View PathDialog(DialogContext dialog, std::shared_ptr<LspDemo> server) {
  const auto path = UseState(TextEditingValue::FromText(server->Path()));
  const auto error = UseState(std::string{});
  const auto picker = UseService<FilePicker>();
  const auto tasks = UseTaskScope();
  const auto apply = [path, error, server, dialog] {
    const auto& text = path->text;
    if (!text.empty() && !std::filesystem::u8path(text).is_absolute()) {
      error = "Choose an absolute path or leave the field empty.";
      return;
    }
    server->Start(text);
    dialog.Dismiss();
  };
  return DialogPanel("Configure clangd", {
    Row {
      TextField(path).Label("Executable path").OnChanged([path, error](const TextEditingValue& value) {
        path = value;
        error = std::string{};
      }).OnSubmitted(apply).With(Grow()).Key("clangd-path"),
      Button("Browse...").With(Enabled(picker && picker->CanOpenFiles())).OnClick([picker, tasks, path, error] {
        tasks.Launch([picker, path, error]() -> Task<void> {
          const auto selected = co_await picker->OpenFileAsync();
          if (!selected) co_return;
          if (const auto file = selected->AsFile()) {
            path = TextEditingValue::FromText(file->Path());
            error = std::string{};
          } else {
            error = "Choose a local executable.";
          }
        });
      }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    Text(error->empty() ? "Leave empty to use clangd from PATH." : error.Get()),
    Row {
      Button("Reset").OnClick([path, error] { path = TextEditingValue{}; error = std::string{}; }),
      Spacer().With(Grow()),
      Button("Cancel").OnClick([dialog] { dialog.Dismiss(); }),
      Button("Apply").OnClick(apply),
    }.With(Spacing(8.0F)),
  });
}

}  // namespace

void LspDemo::ShowLocations(LocationList list) {
  const auto caret = editor_.GetCursorPosition();
  if (!caret || !IsReady()) return;
  HideTip();
  editor_.DismissCompletion();
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), position = *caret, list]() -> Task<void> {
    try {
      const auto version = self->binding_->GetVersion();
      const bool symbols = list == LocationList::Symbols;
      std::vector<LocationRow> rows;
      if (symbols) {
        const auto outline = co_await self->binding_->DocumentSymbolsAsync();
        if (!self->IsCurrent(version, position)) co_return;
        AppendSymbols(rows, outline);
      } else {
        const auto references = co_await self->binding_->ReferencesAsync(position, false);
        if (!self->IsCurrent(version, position)) co_return;
        const auto document = self->editor_.GetDocument();
        if (!document) co_return;
        for (const auto& reference : references) {
          const auto start = reference.range.start;
          if (!self->IsSample(reference.uri) || start.line >= document->GetLineCount()) continue;
          // Keep the match in view without copying an entire long line for each occurrence.
          const auto column = start.column > 24 ? start.column - 24 : 0;
          rows.push_back({reference.range, document->GetLineSlice(start.line, column, 96)});
        }
      }
      if (rows.empty()) {
        self->status_ = symbols ? "No symbols in this file" : "No references in this file";
        co_return;
      }
      std::ranges::sort(rows, [](const auto& a, const auto& b) { return a.range.start < b.range.start; });
      const auto title = symbols ? "Document symbols" : "Find references";
      self->ui.dialogs.Show([self, version, position, title, rows = std::move(rows)](DialogContext dialog) {
        return LocationDialog(dialog, title, rows, [self, version, position](ce::TextRange range) {
          if (!self->IsCurrent(version, position)) return;
          self->editor_.SetSelection(range);
          self->editor_.ScrollToLine(range.start.line);
        });
      });
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

void LspDemo::Rename() {
  const auto caret = editor_.GetCursorPosition();
  if (!caret || !IsReady()) return;
  HideTip();
  editor_.DismissCompletion();
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), position = *caret]() -> Task<void> {
    try {
      const auto version = self->binding_->GetVersion();
      std::string original = self->editor_.GetWordAtCursor();
      if (self->binding_->SupportsPrepareRename()) {
        const auto prepared = co_await self->binding_->PrepareRenameAsync(position);
        if (!self->IsCurrent(version, position)) co_return;
        if (!prepared) original.clear();
        else if (prepared->placeholder) original = *prepared->placeholder;
        else if (prepared->range) {
          const auto [start, end] = *prepared->range;
          original = self->editor_.GetDocument()->GetLineSlice(start.line, start.column, end.column - start.column);
        }
      }
      if (original.empty()) {
        self->status_ = "No symbol to rename";
        co_return;
      }
      self->ui.dialogs.Show([self, version, position, original](DialogContext dialog) {
        return RenameDialog(dialog, original, [self, version, position, original](std::string name) {
          self->ApplyRename(version, position, original, std::move(name));
        });
      });
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

void LspDemo::ApplyRename(int version, ce::TextPosition position, std::string original, std::string name) {
  if (!IsCurrent(version, position)) return;
  command_.Cancel();
  command_ = tasks_.Launch([self = shared_from_this(), version, position, original, name]() -> Task<void> {
    try {
      auto files = co_await self->binding_->RenameAsync(position, name);
      if (!self->IsCurrent(version, position)) co_return;
      // clangd may return unversioned workspace edits. Only accept a complete local identifier rename.
      const auto document = self->editor_.GetDocument();
      if (!document || files.size() != 1 || !self->IsSample(files.front().uri) ||
          files.front().version.value_or(version) != version || files.front().edits.empty()) {
        self->status_ = "No local rename available";
        co_return;
      }
      for (const auto& edit : files.front().edits) {
        const auto [start, end] = edit.range;
        if (start.line != end.line || end.line >= document->GetLineCount() ||
            end.column > document->GetLineColumns(end.line) || edit.new_text != name ||
            document->GetLineSlice(start.line, start.column, end.column - start.column) != original) {
          self->status_ = "Rename does not match the current file";
          co_return;
        }
      }
      self->status_ = self->editor_.ApplyTextEdits(std::move(files.front().edits)) ? "Symbol renamed" : "Rename failed";
    } catch (const std::exception& error) {
      self->status_ = error.what();
    }
  });
}

[[huxerui::composable]]
View LanguageServerStatus(std::shared_ptr<LspDemo> server) {
  const auto& menu = server->ui.menu;
  const auto& anchor = server->ui.status_anchor;
  const auto& dialogs = server->ui.dialogs;
  return Text(server->label).Style({Font::System(11.0F), UseTheme().colors.primary})
      .With(anchor, PreventFocusChange{}, Padding(EdgeInsets::Symmetric(5.0F, 2.0F)),
            PointerCursor(PointerCursorKind::Hand))
      .OnClick([server, menu, anchor, dialogs] {
        menu.Show(anchor, {
          MenuItem("Parameter hints (Ctrl+Shift+Space)", [server] { server->SignatureHelp(); }).Enabled(server->IsReady()),
          MenuItem("Go to definition (F12)", [server] { server->GoToDefinition(); }).Enabled(server->IsReady()),
          MenuItem("Go to type definition", [server] { server->GoToDefinition(true); }).Enabled(server->IsReady()),
          MenuItem("Find references (Shift+F12)", [server] { server->ShowLocations(LocationList::References); })
              .Enabled(server->IsReady()),
          MenuItem("Document symbols (Ctrl+Shift+O)", [server] { server->ShowLocations(LocationList::Symbols); })
              .Enabled(server->IsReady()),
          MenuItem("Next diagnostic (F8)", [server] { server->NextDiagnostic(); }).Enabled(server->IsReady()),
          MenuItem("Quick fix (Ctrl+.)", [server] { server->QuickFix(); }).Enabled(server->IsReady()),
          MenuItem("Rename symbol (F2)", [server] { server->Rename(); }).Enabled(server->IsReady()),
          MenuItem("Format document", [server] { server->Format(false); }).Enabled(server->IsReady()),
          MenuItem("Format selection", [server] { server->Format(true); })
              .Enabled(server->IsReady() && server->HasSelection()),
          MenuSection{},
          MenuItem("Configure clangd path...", [dialogs, server] {
            dialogs.Show([server](DialogContext dialog) { return PathDialog(dialog, server); });
          }),
          MenuItem("Restart language server", [server] { server->Start(); }),
          MenuItem("Stop language server", [server] { server->Stop(); }),
        });
      });
}

}  // namespace demo

#endif
