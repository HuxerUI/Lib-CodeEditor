// Multilingual text, surrogate pairs, and word wrapping sample
// TODO: verify caret movement across surrogate pairs and CJK characters

package editor.unicode

@JvmInline
value class ColorTag(val hex: String)

@Deprecated("Kept for annotation gutter icon verification")
data class LocaleEntry(
    val locale: String,
    val marker: String,
    val greeting: String,
    val color: ColorTag,
)

object LocaleTable {
    // Surrogate pairs occupy 2 UTF-16 code units and 4 UTF-8 bytes.
    private val notes = mapOf(
        "zh" to "中文排版测试：等宽对齐、光标命中与选区高亮",
        "ja" to "日本語テキスト：折り返しと構文ハイライトの確認",
        "ko" to "한국어 텍스트: 선택 영역과 줄 바꿈 동작 확인",
        "emoji" to "🚀 🎨 👨‍👩‍👧‍👦 👍🏽 — ZWJ sequences & skin-tone modifiers",
    )

    const val WRAPPED_NOTE =
        "Long lines with mixed scripts (中文段落, English identifiers, 🚀 emoji markers, and nested punctuation) exercise soft word wrapping, gutter alignment, and UTF-16 column mapping across narrow and wide viewports."

    fun entries(): List<LocaleEntry> = listOf(
        LocaleEntry("zh-CN", "🇨🇳", "你好，代码编辑器", ColorTag("#38BDF8")),
        LocaleEntry("ja-JP", "🇯🇵", "こんにちは、エディタ", ColorTag("#A78BFA")),
        LocaleEntry("ko-KR", "🇰🇷", "안녕하세요, 편집기", ColorTag("#34D399")),
        LocaleEntry("en-US", "✨", "Ligatures -> != <= >=", ColorTag("#FBBF24")),
    )

    fun format(items: List<LocaleEntry>): String {
        val sb = StringBuilder()
        for ((index, item) in items.withIndex()) {
            val detail = notes["zh"] ?: ""
            // FIXME: check selection bounds over mixed CJK and ASCII tokens
            sb.append(index + 1).append(". ")
                .append(item.marker).append(' ')
                .append(item.locale).append(" => ")
                .append(item.greeting).append(" | ")
                .append(detail).append('\n')
        }
        return sb.toString()
    }
}

fun main() {
    val output = LocaleTable.format(LocaleTable.entries())
    println(output)
}
