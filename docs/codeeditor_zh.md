# CodeEditor API 参考

CodeEditor 是 HuxerUI 的声明式 View，挂载后的节点持有编辑器 Core、平台文本输入、Provider 和交互状态。公开接口见 [Controller](../include/huxerui/codeeditor/controller.h)、[Diff 引擎](../include/huxerui/codeeditor/diff.h)、[双栏/统一 DiffEditor](../include/huxerui/codeeditor/diff_editor.h)、[数据模型](../include/huxerui/codeeditor/model.h)、[Provider](../include/huxerui/codeeditor/providers.h) 和[事件](../include/huxerui/codeeditor/events.h)。

Controller 和文档句柄在 UI 线程使用。行列从 0 开始，列和平台文本偏移按 UTF-16 代码单元计数，字符串使用 UTF-8。文本范围是左闭右开区间，Provider 的行范围包含起止行。

## 语言服务

桌面版 Preview 默认编译 LSP 示例。打开 `language_server.cpp` 后才启动本机的 clangd，切换示例时停止服务。点击状态栏中的 clangd，选择 **Configure clangd path...**，可输入或浏览可信的可执行文件绝对路径。点击 **Apply** 保存并重新连接。点击 **Reset** 后再应用即可恢复系统查找。

按 F8 定位示例中故意写错的方法名，输入 `squ`，按 Ctrl+Space 触发补全并回车确认。鼠标悬停可查看诊断或符号信息，按 F12 可跳转到当前示例中的定义。状态栏菜单提供选区和全文格式化。语义高亮、内联提示和引用高亮随服务端能力自动启用。

再次按 F8 可定位缺失的分号，用 Ctrl+. 选择快速修复。按 F2 重命名符号，Shift+F12 查找引用，Ctrl+Shift+O 搜索文档符号。在函数调用中输入左括号或逗号可触发参数提示，也可以按 Ctrl+Shift+Space 手动打开，按 Alt+↑ 或 Alt+↓ 切换重载。将光标放在 `target` 上，从 clangd 菜单选择 **Go to type definition** 可跳到 `Point`。跳转和编辑都限定在当前示例中。

首次引入 Lib-CodeEditor 前设置 `HUXERUI_CODEEDITOR_BUILD_LSP=ON`，应用链接 `HuxerUI::CodeEditorLSP` 并包含 `<huxerui/codeeditor/lsp.h>`。该目标默认关闭。桌面端和移动端均可通过 `StartAsync(LspStreams)` 接入应用已建立的异步字节流。Windows、Linux 和 macOS 还可以启动本地语言服务器，通过标准输入输出通信。详见[接入示例](lsp.md)和[公开接口](../include/huxerui/codeeditor/lsp.h)。

工作区共用一个 `LspClient`。等待 `StartAsync()` 完成后，为每个已挂载的编辑器创建 `LspEditorBinding`，通过 `OpenDocument(uri, language_id)` 打开文档。同一会话的每个 URI 只绑定一次。将每个 `TextChanged` 事件按顺序转发给 `OnTextChanged`，切换文件时在 `DocumentLoaded` 中重新打开，退出前等待 `StopAsync()` 完成。超过默认 8 MiB 限制的文档仍可本地编辑。

绑定负责诊断装饰和补全。应用通过 `HoverAsync`、`DefinitionAsync` 和 `ReferencesAsync` 获取展示或导航所需的结果。`FormatAsync` 将格式化结果作为一次可撤销的编辑应用到当前文档。`RenameAsync` 只返回各文件的修改建议，应用负责核对版本、预览和写入。

保存文件时，记录与待写入快照对应的 `GetVersion()`。写入成功后在 UI 线程调用 `OnDocumentSaved(saved_version)`。文档版本已变化或服务器未订阅保存通知时，该方法返回 `false`。

在 `LspEditorBinding` 的第三个参数中设置 `LspEditorOptions{.semantic_highlighting = true}` 可启用语义高亮。它使用独立的语义层，沿用主题的 `EditorStyle` 样式。优先按可视区域和预加载范围请求，服务器仅支持全文时按版本缓存结果。全文回退默认限 1 MiB，将 `max_full_semantic_bytes` 设为 0 可禁用回退。

设置 `LspEditorOptions::inlay_hints` 可显示参数名和推断类型等行内文本。组合标签按服务器给出的顺序显示，不改变文档或撤销记录。语义高亮和内联提示默认都关闭。启用后，对应装饰由绑定维护，关闭文档时清除。

项目索引变化时，服务器可以主动请求刷新语义高亮或内联提示。绑定会让对应的缓存失效，保留另一类装饰的缓存，不改变文档版本。

设置 `LspEditorOptions::document_highlights` 后，光标停稳 150 毫秒会自动高亮当前符号的读、写和其他引用。默认关闭。也可以调用 `DocumentHighlightsAsync(position)` 单独获取结果，不改变编辑器装饰。

转发文本变化后，通过 `IsSignatureHelpTrigger(input, popup_open)` 判断是否触发参数提示。调用 `SignatureHelpAsync(caret, input, popup_open)` 获取重载和当前参数，也可以用 `SignatureHelpAsync(caret)` 手动查询。应用负责显示提示，空结果时关闭弹窗。参数标签可能是文本，也可能是签名字符串中的 UTF-16 左闭右开偏移，不能直接作为 UTF-8 字节下标。

调用 `CodeActionsAsync(range)` 获取代码操作，传入 `"quickfix"` 作为第二个参数可筛选快速修复。选区为空时查询光标位置。绑定会附带相关诊断。用户选中操作后，调用 `ResolveCodeActionAsync(action)` 补齐延迟返回的编辑，确认后用 `ApplyCodeAction(*resolved)` 一次应用到当前文档。解析结果为空时应放弃本次操作。

同一文档的多处修改可一次撤销。已过期、已禁用、涉及其他文件或需要执行命令的操作不会被部分应用。跨文件建议可通过 `edits` 审阅，客户端不会执行服务器命令或直接改写磁盘文件。

通过 `DocumentSymbolsAsync()` 获取文件大纲。`range` 表示整个符号的范围，`selection_range` 用于跳转。树状结果保留子节点，扁平结果保留 `container_name`。

`RefreshFoldingRangesAsync()` 按需更新折叠区域，编辑器保留匹配区域的折叠状态。服务器返回空结果时清空折叠，不支持此功能或文档已变化时保留原状态。

补全列表按选中项加载详情。自定义渲染器可以读取 `detail`、`documentation`。确认补全时会等候附加编辑，自动导入和主编辑可一起撤销。按 Esc 可取消等待。

工作区符号搜索通过 `client.WorkspaceSymbolsAsync(query)` 发起，无需打开文档。结果保留服务端顺序，只包含有明确 URI 和范围的跳转目标。

`TypeDefinitionAsync(position)` 与 `ImplementationAsync(position)` 分别查询类型定义和实现，沿用定义跳转的目标格式。宿主决定如何展示多个目标或打开文件。

`FormatRangeAsync(range, tab_size, insert_spaces)` 支持正向和反向选区，忽略空选区和无效范围。服务端可能一并调整邻近行，整批修改可一次撤销。

通过 `CodeLensesAsync()` 获取当前文档的 CodeLens。可见行中尚无 `item` 的条目可以用 `ResolveCodeLensAsync(lens)` 补齐。按 `range.start.line` 分组后交给 `SetBatchLineCodeLens`，由宿主负责清理旧装饰、处理 `CodeLensClicked` 事件和检查 `arguments_json`，绑定不会执行命令。

`SupportsPrepareRename()` 为真时，可先调用 `PrepareRenameAsync(position)`。无结果时取消本次提示。成功结果中如未指定 `range`，由宿主按语言规则选取标识符。如有 `placeholder` 则用它预填新名称。服务端未提供预检查时仍可直接调用 `RenameAsync`。

## 挂载和文档

在 composition 中调用 `UseCodeEditor()` 创建稳定句柄，并传给 `CodeEditor(controller, options)`。Controller 和它的副本共享一次绑定。从首次 `DocumentLoaded` 事件起可以发送命令。首次事件前和卸载后，写入返回 `false`，查询返回空值。再次挂载时创建新的 Controller。

`EditorOptions::document` 接收 UTF-8 字符串或共享的 `Document` 句柄，默认为空字符串。首次挂载或字符串值改变时，编辑器将文本包装成内存文档。相同的字符串或同一个文档句柄会沿用当前文档及编辑历史。传入不同的句柄或调用 `LoadDocument` 会切换文档并发布 `DocumentLoaded`，设置、主题、键位、元数据和 Provider 随会话保留。

`Document(text)` 构造内存文档，`Document::FromFile(file)` 打开本地映射文件（底层统一基于写时复制 B-Tree Piece Tree，支持百万行秒开、`O(log N)` 编辑与超长单行窗口化）。通过 `GetDocument()` 获取当前文档句柄，可用 `GetText()`、`GetLineText()`、`GetLineSlice()`、`GetLineColumns()`、`GetByteLength()` 和 `GetLineCount()` 读取内容，或调用 `CreateSnapshot()` 以 `O(1)` 零拷贝捕获线程安全的不可变 `DocumentSnapshot`。

## 设置、主题与快捷键

`EditorOptions::settings` 提供声明式设置。命令式更新时，取得 `GetSettings()` 返回的句柄，读取当前设置，修改所需字段后用 `Apply(settings)` 生效。字体、缩放、换行、行距、边栏、只读、Tab、滚动条、选择手柄和装饰刷新策略都归入 `EditorSettings`。构造期的手势阈值、惯性、撤销容量和组合键超时由 `EditorOptions::core_options` 提供。

桌面端滚动条默认宽 6 个逻辑单位，内容溢出时持续可见。Android 和 iOS 默认宽 5 个逻辑单位，并扩大滑块的触摸命中范围。移动端滚动时用 300 ms 淡入，停止 700 ms 后用 300 ms 淡出。可通过 `EditorSettings::scrollbar` 覆盖这些默认值。

Android 和 iOS 默认让边栏跟随正文横向滚动，全选后将选区末端滚入视口。桌面和 Web 默认固定边栏，全选时保持当前视口。行号区两侧的边距各为 10 个逻辑单位，正文从边栏后 3 个逻辑单位开始，默认行高为字体高度的 1.2 倍。

默认使用 `EditorTheme::Dark()`。可选用 `Light()`、`Everforest()`，或用 `EditorTheme::FromThemeSpec()` 根据 HuxerUI 主题生成配色。用 `DefineTextStyle` 定义主题内的语法样式，也可在会话中用 `RegisterTextStyle` 和 `RegisterBatchTextStyles` 注册。标准样式 ID 为 1 到 12，自定义样式从 100 起。`SetEditorIconProvider` 通过字符串 `icon_id` 解析边栏、行内提示和选择菜单的图标，CodeLens 同样使用字符串 `command_id`。

`EditorKeyMap::DefaultKeyMap()` 使用 Core 的 VS Code 风格默认键位。`KeyBinding` 支持单键和双段组合键。`RegisterCommand` 注册自定义命令，处理函数接收键位及 Controller。`SetKeyMap` 应用到会话。

## Controller 操作

| 能力 | 入口 |
| --- | --- |
| 编辑和撤销 | `InsertText`、`InsertTextAt`、`ReplaceText`、`DeleteText`、`ApplyTextEdits`、行移动／复制／插入／删除、`Undo`、`Redo` |
| 光标和选区 | `SetCursorPosition`、`SetSelection`、`SelectAll`、`GetCursorPosition`、`GetSelection`、`GetSelectedText`、`GetWordRangeAtCursor`、`GetWordAtCursor` |
| 导航和滚动 | `GotoPosition`、`ScrollToLine`、`SetScroll`、`GetScrollMetrics`、`GetPositionRect`、`GetCursorRect` |
| 折叠 | `SetFoldRegions`、`FoldAt`、`UnfoldAt`、`ToggleFold`、`FoldAll`、`UnfoldAll`、`IsLineVisible` |
| 搜索和替换 | `Search`、`GetSearchState`、`FindNextSearchMatch`、`FindPreviousSearchMatch`、`ReplaceCurrentSearchMatch`、`ReplaceAllSearchMatches`、`ClearSearch` |
| 剪贴板 | `CopyToClipboard`、`CutToClipboard`、`PasteFromClipboard` |
| 片段和 Diff | `InsertSnippet`、联动编辑 Tab 停靠点、`SetDiffOriginal`、`GetDiffResult`、`GoToDiffHunk`、`GoToNextDiffHunk`、`GoToPreviousDiffHunk`、`RevertDiffHunk`、未改区折叠展开 |

`ApplyTextEdits` 的所有位置按编辑前的文档填写。Core 校验范围冲突，并以单次撤销记录应用整批编辑。应用可以通过 `SearchState` 展示搜索状态、结果数量及错误。剪贴板能力取决于 HuxerUI 平台服务。

## Diff 引擎、单栏内联 Diff 与 JetBrains 双栏 DiffEditor

`ComputeDiff()` 提供无头、线程安全的 Diff 计算能力，内置 Histogram 低频行锚定 + 线性空间 Myers `O((N+M)D)` + 缩进边界启发式、空白与换行符策略以及 UTF-16 词级/字符级行内变更区间。

- **单栏内联 Diff（`CodeEditor`）**：通过 `SetDiffOriginal(original, InlineDiffOptions{})` 开启，支持新增/删除/修改三态配色、行内词级高亮、双列行号、`+/-` 边栏标记、滚动条变更刻度、未改动上下文折叠点击展开、Hunk 上下导航与单步可撤销还原（`RevertDiffHunk`）、删除行右键复制以及后台防抖重算。传 `std::nullopt` 清除。
- **双栏与统一视图（`DiffEditor`）**：在 composition 中调用 `UseDiffEditor()` 并挂载 `DiffEditor(controller, DiffOptions{})`。`DiffViewMode::SideBySide` 默认左只读、右可编辑，中间通道用平滑贝塞尔曲线带连接对应 Hunk 并提供 `>>` / `<<` 双向应用还原按钮与分段线性双向同步滚动，也支持通过 `DiffAlignmentMode::AlignedSpacers` 切换为占位行齐平布局。调用 `SetViewMode()` 可在 `SideBySide` 与 `Unified` 之间无缝切换并保留右栏文档与撤销栈；有状态高亮器可通过 `DiffPaneOptions::decoration_providers` 或 `DiffOptions::decoration_provider_factory` 按侧隔离创建。

## Provider

在 `EditorOptions` 中传入 Provider，或通过 Controller 增删实例。`LanguageConfiguration` 提供语言标识及可选的括号、自动闭合和缩进配置。`EditorMetadata` 是应用持有的 `std::any`，会随每次请求传给 Provider。

### 装饰

`DecorationProvider::GetCapabilities` 声明提供的装饰类别。`ProvideDecorations` 收到可见范围、预取范围、文档快照、增量编辑、语言及元数据。`DecorationReceiver` 支持同一次请求多次提交，也可以从工作线程调用。结果在 UI 线程应用。请求被替换、Provider 被移除、文档切换或组件卸载时，旧接收器会取消。

每一类装饰独立设置应用模式。`Merge` 追加同类数据，`ReplaceRange` 替换可见行范围内的数据，`ReplaceAll` 替换整类数据。合并多个 Provider 时优先级依次是 `ReplaceAll`、`ReplaceRange`、`Merge`。如果已分析的版本等于 `previous_text_revision`，可以重放增量编辑，否则直接在任意工作线程从 `O(1)` 不可变快照 `context.document`（`DocumentSnapshot`）按行、按切片或全文读取重建。

应用数据变化时用 `RequestDecorationRefresh` 请求刷新。也可以直接通过 Controller 设置或清除样式区间、行内提示、诊断、链接、CodeLens、边栏图标、折叠、引导线及其他装饰。[自定义高亮示例](highlighting-without-sweetline.md)展示了一个独立 Provider。预览工程通过相同接口接入 SweetLine。

### 补全和换行

`CompletionProvider::ProvideCompletions` 返回 `Task<CompletionResult>`。当前请求的结果按 `sort_key` 排序，空排序键使用 `label`。`is_incomplete` 标记后续输入需要继续查询的列表。`IsTriggerCharacter` 定义自动触发字符。`TriggerCompletion` 将焦点交给编辑器并请求候选，`ShowCompletionItems` 显示指定候选，`DismissCompletion` 关闭弹窗。

`SetCompletionItemRenderer` 接收一个工厂函数。函数根据候选项和选中状态返回补全行的 HuxerUI `View`。使用不可聚焦的行内容，让键盘输入留在编辑器中。选中、确认和滚动由编辑器处理。传入空工厂可恢复默认行。

补全优先使用 `text_edit`，其次使用 `insert_text` 和 `label`。只有 `text_edit` 决定替换范围，省略时从光标插入。普通补全及 `additional_text_edits` 作为一个编辑批次。`InsertTextFormat::Snippet` 交由 Core 展开并管理联动停靠点。

`NewLineActionProvider` 同步执行，按注册顺序取第一个有值的结果。所有 Provider 都返回空时，Enter 使用 Core 的默认缩进。

## 事件和交互

在返回的 View 上用 `.On<EditorEvents::...>(handler)` 绑定事件。`TextChanged` 携带增量编辑、编辑类型及动作来源。光标、选区、滚动和缩放事件携带当前状态。折叠、图标、行内提示、CodeLens、链接、长按、双击和上下文菜单等事件携带编辑器本地坐标。

右键打开 HuxerUI 上下文菜单。触屏选区使用相对可见选区居中的横向工具条。通过 `SetContextMenuItemProvider` 和 `SetSelectionMenuItemProvider` 提供当次菜单的完整操作列表。自定义操作触发对应的类型化事件。内置 Open Link 通过 `LinkClicked` 将目标交给宿主打开。

`ShowInlineSuggestion` 在指定位置展示行内建议。Tab 接受，Escape 关闭，输入或移动光标会关闭建议。接受和关闭均有对应事件。

平台文本输入命令按 HuxerUI 批次一次提交给 Core。Core 结果统一驱动事件、输入状态、动画和重绘。输入几何使用编辑器本地坐标，由 HuxerUI 完成窗口坐标转换。
