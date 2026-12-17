#include <catch2/catch_amalgamated.hpp>

#include "core/document.h"
#include "core/editor_core.h"
#include "core/gesture.h"
#include "core/utility.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>

namespace {

namespace ce = huxerui::codeeditor;

class InteractionTestMeasurer final : public ce::CoreTextMeasurer {
 public:
  float measureWidth(std::string_view utf8_text, int32_t) override {
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 7.0F;
  }

  float measureIconWidth(std::string_view) override { return 16.0F; }

  ce::CoreFontMetrics getFontMetrics() override { return {-12.0F, 4.0F}; }
};

std::string makeMultilineDoc(std::size_t line_count, std::size_t line_width = 40) {
  std::string text;
  text.reserve(line_count * (line_width + 1));
  for (std::size_t i = 0; i < line_count; ++i) {
    std::string line = "line_" + std::to_string(i) + "_";
    while (line.size() < line_width) {
      line += "abcdef0123";
    }
    line.resize(line_width);
    text += line;
    if (i + 1 < line_count) {
      text += '\n';
    }
  }
  return text;
}

ce::GestureEvent makeEvent(ce::EventType type, std::initializer_list<ce::PointF> points,
                           ce::KeyModifier mods = ce::KeyModifier::NONE) {
  ce::GestureEvent ev;
  ev.type = type;
  ev.modifiers = mods;
  for (const auto& pt : points) {
    ev.points.push_back(pt);
  }
  return ev;
}

}  // namespace

TEST_CASE("GestureHandler and FlingAnimator cover touch, mouse, pinch, fast scroll, long press, and inertial decay",
          "[core][gesture][fling]") {
  ce::TouchConfig cfg;
  cfg.touch_slop = 10.0F;
  cfg.double_tap_timeout = 300;
  cfg.long_press_ms = 20;
  cfg.fling_friction = 3.0F;
  cfg.fling_min_velocity = 50.0F;
  cfg.fling_max_velocity = 2000.0F;

  SECTION("Mouse tap, double-tap, drag select, wheel modifiers, right-click, and direct passthrough") {
    ce::GestureHandler handler(cfg);

    const auto tap1 = handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {{40.0F, 40.0F}}));
    REQUIRE(tap1.type == ce::GestureType::TAP);
    REQUIRE(handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{40.0F, 40.0F}})).type ==
            ce::GestureType::UNDEFINED);

    // Rapid second click near first click triggers DOUBLE_TAP.
    const auto tap2 = handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {{42.0F, 41.0F}}));
    REQUIRE(tap2.type == ce::GestureType::DOUBLE_TAP);

    // Mouse drag beyond touch_slop enters DRAG_SELECT until MOUSE_UP.
    REQUIRE(handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{45.0F, 41.0F}})).type ==
            ce::GestureType::UNDEFINED);
    const auto drag1 = handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{80.0F, 41.0F}}));
    REQUIRE(drag1.type == ce::GestureType::DRAG_SELECT);
    const auto drag2 = handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{82.0F, 41.0F}}));
    REQUIRE(drag2.type == ce::GestureType::DRAG_SELECT);
    handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{82.0F, 41.0F}}));
    REQUIRE(handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{120.0F, 41.0F}})).type ==
            ce::GestureType::UNDEFINED);

    // Wheel: normal vertical, Shift horizontal, Ctrl zoom.
    ce::GestureEvent wheel;
    wheel.type = ce::EventType::MOUSE_WHEEL;
    wheel.wheel_delta_x = 0.0F;
    wheel.wheel_delta_y = -40.0F;
    const auto v_scroll = handler.handleGestureEvent(wheel);
    REQUIRE(v_scroll.type == ce::GestureType::SCROLL);
    REQUIRE(v_scroll.scroll_x == Catch::Approx(0.0F));
    REQUIRE(v_scroll.scroll_y == Catch::Approx(40.0F));

    wheel.modifiers = ce::KeyModifier::SHIFT;
    const auto h_scroll = handler.handleGestureEvent(wheel);
    REQUIRE(h_scroll.type == ce::GestureType::SCROLL);
    REQUIRE(h_scroll.scroll_x == Catch::Approx(40.0F));
    REQUIRE(h_scroll.scroll_y == Catch::Approx(0.0F));

    wheel.modifiers = ce::KeyModifier::CTRL;
    wheel.wheel_delta_y = 1.0F;
    const auto zoom_in = handler.handleGestureEvent(wheel);
    REQUIRE(zoom_in.type == ce::GestureType::SCALE);
    REQUIRE(zoom_in.scale > 1.0F);
    wheel.wheel_delta_y = -1.0F;
    const auto zoom_out = handler.handleGestureEvent(wheel);
    REQUIRE(zoom_out.type == ce::GestureType::SCALE);
    REQUIRE(zoom_out.scale < 1.0F);

    // Right click -> CONTEXT_MENU.
    const auto ctx = handler.handleGestureEvent(makeEvent(ce::EventType::MOUSE_RIGHT_DOWN, {{30.0F, 50.0F}}));
    REQUIRE(ctx.type == ce::GestureType::CONTEXT_MENU);
    REQUIRE(ctx.tap_point.x == Catch::Approx(30.0F));

    // Direct passthrough scale & scroll.
    ce::GestureEvent direct_scale;
    direct_scale.type = ce::EventType::DIRECT_SCALE;
    direct_scale.direct_scale = 1.25F;
    const auto ds = handler.handleGestureEvent(direct_scale);
    REQUIRE(ds.type == ce::GestureType::SCALE);
    REQUIRE(ds.scale == Catch::Approx(1.25F));

    ce::GestureEvent direct_scroll;
    direct_scroll.type = ce::EventType::DIRECT_SCROLL;
    direct_scroll.wheel_delta_x = -12.0F;
    direct_scroll.wheel_delta_y = -18.0F;
    const auto dsc = handler.handleGestureEvent(direct_scroll);
    REQUIRE(dsc.type == ce::GestureType::SCROLL);
    REQUIRE(dsc.scroll_x == Catch::Approx(12.0F));
    REQUIRE(dsc.scroll_y == Catch::Approx(18.0F));
  }

  SECTION("Touch single-finger scroll, 2-finger pinch scale, 3-finger fast scroll, long press, and cancel") {
    ce::GestureHandler handler(cfg);

    // Single-finger scroll: crossing touch_slop absorbs first delta, next frame emits real delta.
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{100.0F, 200.0F}}));
    const auto first_scroll = handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{100.0F, 180.0F}}));
    REQUIRE(first_scroll.type == ce::GestureType::SCROLL);
    REQUIRE(first_scroll.scroll_y == Catch::Approx(0.0F));
    const auto next_scroll = handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{95.0F, 150.0F}}));
    REQUIRE(next_scroll.type == ce::GestureType::SCROLL);
    REQUIRE(next_scroll.scroll_x == Catch::Approx(5.0F));
    REQUIRE(next_scroll.scroll_y == Catch::Approx(30.0F));
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_CANCEL, {}));

    // 2-finger pinch scale: spread -> scale > 1, pinch -> scale < 1.
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{100.0F, 100.0F}}));
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_POINTER_DOWN, {{100.0F, 100.0F}, {140.0F, 100.0F}}));
    const auto spread =
        handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{80.0F, 100.0F}, {160.0F, 100.0F}}));
    REQUIRE(spread.type == ce::GestureType::SCALE);
    REQUIRE(spread.scale == Catch::Approx(2.0F));
    const auto pinch =
        handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{100.0F, 100.0F}, {140.0F, 100.0F}}));
    REQUIRE(pinch.type == ce::GestureType::SCALE);
    REQUIRE(pinch.scale == Catch::Approx(0.5F));
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_POINTER_UP, {{100.0F, 100.0F}}));
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{100.0F, 100.0F}}));

    // 3-finger fast scroll (vertical & horizontal dominant).
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{50.0F, 100.0F}}));
    handler.handleGestureEvent(
        makeEvent(ce::EventType::TOUCH_POINTER_DOWN, {{50.0F, 100.0F}, {80.0F, 100.0F}, {110.0F, 100.0F}}));
    const auto fast_v = handler.handleGestureEvent(
        makeEvent(ce::EventType::TOUCH_MOVE, {{50.0F, 80.0F}, {80.0F, 80.0F}, {110.0F, 80.0F}}));
    REQUIRE(fast_v.type == ce::GestureType::FAST_SCROLL);
    REQUIRE(fast_v.scroll_x == Catch::Approx(0.0F));
    REQUIRE(fast_v.scroll_y == Catch::Approx(20.0F));
    const auto fast_h = handler.handleGestureEvent(
        makeEvent(ce::EventType::TOUCH_MOVE, {{30.0F, 80.0F}, {60.0F, 80.0F}, {90.0F, 80.0F}}));
    REQUIRE(fast_h.type == ce::GestureType::FAST_SCROLL);
    REQUIRE(fast_h.scroll_x == Catch::Approx(20.0F));
    REQUIRE(fast_h.scroll_y == Catch::Approx(0.0F));
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{30.0F, 80.0F}}));

    // Long press on stationary hold (detected during TOUCH_MOVE and on TOUCH_UP).
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{60.0F, 60.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto lp_move = handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{61.0F, 61.0F}}));
    REQUIRE(lp_move.type == ce::GestureType::LONG_PRESS);
    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{61.0F, 61.0F}}));

    handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{60.0F, 60.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto lp_up = handler.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{60.0F, 60.0F}}));
    REQUIRE(lp_up.type == ce::GestureType::LONG_PRESS);
  }

  SECTION("FlingAnimator velocity thresholds, clamping, decay, and stop") {
    ce::FlingAnimator fling(cfg);

    // Too slow (< 50 px/s) -> does not start.
    fling.recordSample({0.0F, 0.0F}, 100);
    fling.recordSample({0.0F, 0.2F}, 200);
    REQUIRE_FALSE(fling.start());
    REQUIRE_FALSE(fling.isActive());

    // Reset clears prior samples.
    fling.resetSamples();
    REQUIRE_FALSE(fling.start());

    // Very fast swipe upward (vy = -10000 px/s) clamps to fling_max_velocity (2000 px/s).
    fling.recordSample({0.0F, 200.0F}, 100);
    fling.recordSample({0.0F, 100.0F}, 110);
    fling.recordSample({0.0F, 0.0F}, 120);
    REQUIRE(fling.start());
    REQUIRE(fling.isActive());

    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    float dx = 0.0F;
    float dy = 0.0F;
    const bool still_running = fling.advance(dx, dy);
    REQUIRE(still_running);
    REQUIRE(dx == Catch::Approx(0.0F));
    REQUIRE(dy < 0.0F);
    // Clamped speed <= 2000 px/s -> displacement over ~16-40ms cannot explode to 10000 px/s scale.
    REQUIRE(std::abs(dy) < 250.0F);

    fling.stop();
    REQUIRE_FALSE(fling.isActive());
    REQUIRE_FALSE(fling.advance(dx, dy));
    REQUIRE(dx == Catch::Approx(0.0F));
    REQUIRE(dy == Catch::Approx(0.0F));
  }
}

TEST_CASE("EditorCore selection handles support hit testing, drag extension, crossover swap, edge scroll, and long press",
          "[core][interaction][handles]") {
  auto measurer = std::make_shared<InteractionTestMeasurer>();
  ce::CoreOptions opts;
  opts.long_press_ms = 20;
  ce::EditorCore editor(measurer, opts);
  editor.setViewport({400.0F, 200.0F});

  auto doc = std::make_shared<ce::CoreDocument>(makeMultilineDoc(60, 48));
  editor.loadDocument(doc);

  ce::HandleConfig handle_cfg;
  handle_cfg.start_hit_area = {-24.0F, -6.0F, 6.0F, 24.0F};
  handle_cfg.end_hit_area = {-6.0F, -6.0F, 24.0F, 24.0F};
  editor.setHandleConfig(handle_cfg);

  // Select columns [6, 12] on line 2 and build render model to populate cached handle anchors.
  editor.setSelection({{2, 6}, {2, 12}});
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  REQUIRE(model.selection_start_handle.visible);
  REQUIRE(model.selection_end_handle.visible);

  const float line_h = model.selection_end_handle.height;
  REQUIRE(line_h > 0.0F);

  // 1. Hit end handle and drag right by 5 chars (+40px).
  const ce::PointF end_anchor = {model.selection_end_handle.position.x + 4.0F,
                                 model.selection_end_handle.position.y + line_h + 6.0F};
  const auto down_end = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {end_anchor}));
  REQUIRE(down_end.handled);
  REQUIRE(down_end.hasInteractionFlag(ce::InteractionFlag::SELECTION_DRAG));

  const ce::PointF drag_right = {model.selection_end_handle.position.x + 40.0F,
                                 model.selection_end_handle.position.y + line_h * 0.5F + handle_cfg.end_hit_area.bottom};
  const auto move_end = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {drag_right}));
  REQUIRE(move_end.handled);
  REQUIRE(move_end.gesture_type == ce::GestureType::DRAG_SELECT);
  REQUIRE(editor.getSelection().start == ce::TextPosition{2, 6});
  REQUIRE(editor.getSelection().end.column > 14);

  // 2. Crossover: drag the end handle left past start_handle (to column ~2) -> swaps handles cleanly.
  const ce::CursorRect col2_rect = editor.getPositionScreenRect({2, 2});
  const ce::PointF cross_left = {col2_rect.x, col2_rect.y + line_h * 0.5F + handle_cfg.end_hit_area.bottom};
  editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {cross_left}));
  const ce::TextRange after_cross_left = editor.getSelection();
  const ce::TextRange norm_left = after_cross_left.start <= after_cross_left.end
                                      ? after_cross_left
                                      : ce::TextRange{after_cross_left.end, after_cross_left.start};
  REQUIRE(norm_left.start == ce::TextPosition{2, 2});
  REQUIRE(norm_left.end == ce::TextPosition{2, 6});

  // 3. Crossover back: continue dragging right past {2, 6} to {2, 16} -> flips back cleanly.
  const ce::CursorRect col16_rect = editor.getPositionScreenRect({2, 16});
  const ce::PointF cross_right = {col16_rect.x, col16_rect.y + line_h * 0.5F + handle_cfg.start_hit_area.bottom};
  editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {cross_right}));
  const ce::TextRange after_cross_right = editor.getSelection();
  REQUIRE(after_cross_right.start == ce::TextPosition{2, 6});
  REQUIRE(after_cross_right.end == ce::TextPosition{2, 16});

  const auto up_end = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {cross_right}));
  REQUIRE(up_end.handled);
  REQUIRE_FALSE(up_end.hasInteractionFlag(ce::InteractionFlag::SELECTION_DRAG));

  // 4. Hit start handle and drag up to line 1.
  editor.buildRenderModel(model);
  const ce::PointF start_anchor = {model.selection_start_handle.position.x - 4.0F,
                                   model.selection_start_handle.position.y + line_h + 6.0F};
  const auto down_start = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {start_anchor}));
  REQUIRE(down_start.handled);
  REQUIRE(down_start.hasInteractionFlag(ce::InteractionFlag::SELECTION_DRAG));
  const ce::CursorRect line1_rect = editor.getPositionScreenRect({1, 4});
  editor.handleGestureEvent(makeEvent(
      ce::EventType::TOUCH_MOVE, {{line1_rect.x, line1_rect.y + line_h * 0.5F + handle_cfg.start_hit_area.bottom}}));
  const ce::TextRange sel_up = editor.getSelection();
  const ce::TextRange norm_up = sel_up.start <= sel_up.end ? sel_up : ce::TextRange{sel_up.end, sel_up.start};
  REQUIRE(norm_up.start == ce::TextPosition{1, 4});
  REQUIRE(norm_up.end == ce::TextPosition{2, 16});

  // 5. Edge-scrolling during handle drag near bottom viewport edge.
  const double scroll_before_edge = editor.getScrollMetrics().scroll_y;
  const auto enter_edge = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 196.0F}}));
  REQUIRE(enter_edge.hasAnimationFlag(ce::AnimationFlag::EDGE_SCROLL));
  for (int i = 0; i < 4; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    editor.tickAnimations();
  }
  REQUIRE(editor.getScrollMetrics().scroll_y > scroll_before_edge);
  const auto release_edge = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{180.0F, 196.0F}}));
  REQUIRE_FALSE(release_edge.hasAnimationFlag(ce::AnimationFlag::EDGE_SCROLL));

  // 6. Long press inside active selection preserves selection; outside moves cursor & clears selection.
  editor.setScroll(0.0, 0.0);
  editor.setSelection({{2, 4}, {2, 16}});
  editor.buildRenderModel(model);
  const ce::CursorRect inside_rect = editor.getPositionScreenRect({2, 10});
  editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{inside_rect.x, inside_rect.y + line_h * 0.5F}}));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const auto lp_inside =
      editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{inside_rect.x, inside_rect.y + line_h * 0.5F}}));
  REQUIRE(lp_inside.gesture_type == ce::GestureType::LONG_PRESS);
  REQUIRE(editor.hasSelection());
  REQUIRE(editor.getSelection() == ce::TextRange{{2, 4}, {2, 16}});

  const ce::CursorRect outside_rect = editor.getPositionScreenRect({5, 3});
  editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{outside_rect.x, outside_rect.y + line_h * 0.5F}}));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const auto lp_outside =
      editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{outside_rect.x, outside_rect.y + line_h * 0.5F}}));
  REQUIRE(lp_outside.gesture_type == ce::GestureType::LONG_PRESS);
  REQUIRE_FALSE(editor.hasSelection());
  REQUIRE(editor.getCursorPosition().line == 5);
}

TEST_CASE("EditorCore touch fling, pinch scale clamping, 3-finger fast scroll, and direct gestures",
          "[core][interaction][fling][scale]") {
  auto measurer = std::make_shared<InteractionTestMeasurer>();
  ce::CoreOptions opts;
  opts.touch_slop = 8.0F;
  opts.fling_min_velocity = 50.0F;
  ce::EditorCore editor(measurer, opts);
  editor.setViewport({400.0F, 200.0F});

  auto doc = std::make_shared<ce::CoreDocument>(makeMultilineDoc(100, 60));
  editor.loadDocument(doc);
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  SECTION("Touch swipe triggers FLING animation, tickAnimations advances scroll, and stopFling halts it") {
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{180.0F, 180.0F}}));
    // First move crosses touch_slop.
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 165.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 120.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 50.0F}}));
    const double scroll_at_lift = editor.getScrollMetrics().scroll_y;
    REQUIRE(scroll_at_lift > 0.0);

    const auto up = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{180.0F, 50.0F}}));
    REQUIRE(up.hasAnimationFlag(ce::AnimationFlag::FLING));

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto tick1 = editor.tickAnimations();
    REQUIRE(tick1.scroll_changed);
    REQUIRE(editor.getScrollMetrics().scroll_y > scroll_at_lift);

    const auto stopped = editor.stopFling();
    REQUIRE_FALSE(stopped.hasAnimationFlag(ce::AnimationFlag::FLING));
    const double scroll_after_stop = editor.getScrollMetrics().scroll_y;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    editor.tickAnimations();
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(scroll_after_stop));

    // Swiping downward at scroll_y == 0 hits top boundary and auto-stops fling on first tick.
    editor.setScroll(0.0, 0.0);
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{180.0F, 20.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 35.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 100.0F}}));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{180.0F, 180.0F}}));
    const auto top_up = editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{180.0F, 180.0F}}));
    if (top_up.hasAnimationFlag(ce::AnimationFlag::FLING)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      const auto clamped_tick = editor.tickAnimations();
      REQUIRE_FALSE(clamped_tick.hasAnimationFlag(ce::AnimationFlag::FLING));
      REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(0.0));
    }
  }

  SECTION("Two-finger pinch scale clamps to [min_scale, max_scale], and three-finger fast scroll applies 3x speed") {
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{150.0F, 100.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_POINTER_DOWN, {{150.0F, 100.0F}, {190.0F, 100.0F}}));
    const auto zoom_in =
        editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{130.0F, 100.0F}, {210.0F, 100.0F}}));
    REQUIRE(zoom_in.scale_changed);
    REQUIRE(zoom_in.scale_after == Catch::Approx(2.0F));
    REQUIRE(zoom_in.hasInteractionFlag(ce::InteractionFlag::VIEWPORT_GESTURE));

    // Extreme spread clamps at default max_scale = 5.0F.
    const auto zoom_max =
        editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{0.0F, 100.0F}, {400.0F, 100.0F}}));
    REQUIRE(zoom_max.scale_after == Catch::Approx(5.0F));

    // Extreme pinch clamps at default min_scale = 0.75F.
    const auto zoom_min =
        editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_MOVE, {{199.0F, 100.0F}, {201.0F, 100.0F}}));
    REQUIRE(zoom_min.scale_after == Catch::Approx(0.75F));

    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_POINTER_UP, {{199.0F, 100.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{199.0F, 100.0F}}));

    // Reset scale and test 3-finger fast scroll (3x multiplier).
    editor.setScale(1.0F);
    editor.setScroll(0.0, 0.0);
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_DOWN, {{100.0F, 140.0F}}));
    editor.handleGestureEvent(
        makeEvent(ce::EventType::TOUCH_POINTER_DOWN, {{100.0F, 140.0F}, {140.0F, 140.0F}, {180.0F, 140.0F}}));
    const auto fast = editor.handleGestureEvent(
        makeEvent(ce::EventType::TOUCH_MOVE, {{100.0F, 120.0F}, {140.0F, 120.0F}, {180.0F, 120.0F}}));
    REQUIRE(fast.gesture_type == ce::GestureType::FAST_SCROLL);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(60.0));
    editor.handleGestureEvent(makeEvent(ce::EventType::TOUCH_UP, {{100.0F, 120.0F}}));

    // Direct gesture session lifecycle.
    const auto begin_direct = editor.handleGestureEvent(makeEvent(ce::EventType::DIRECT_GESTURE_BEGIN, {}));
    REQUIRE(begin_direct.hasInteractionFlag(ce::InteractionFlag::VIEWPORT_GESTURE));
    ce::GestureEvent direct_scroll;
    direct_scroll.type = ce::EventType::DIRECT_SCROLL;
    direct_scroll.wheel_delta_y = -25.4F;
    editor.handleGestureEvent(direct_scroll);
    const auto end_direct = editor.handleGestureEvent(makeEvent(ce::EventType::DIRECT_GESTURE_END, {}));
    REQUIRE_FALSE(end_direct.hasInteractionFlag(ce::InteractionFlag::VIEWPORT_GESTURE));
    // End of direct gesture rounds scroll to integer pixel.
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(std::round(editor.getScrollMetrics().scroll_y)));
  }
}

TEST_CASE("EditorCore scrollbars cover ALWAYS, NEVER, TRANSIENT fade lifecycle, track tap modes, hit padding, and thumb drag",
          "[core][interaction][scrollbar]") {
  auto measurer = std::make_shared<InteractionTestMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 200.0F});

  // 100 lines x 160 chars ensures both vertical and horizontal scrollbars are active.
  auto doc = std::make_shared<ce::CoreDocument>(makeMultilineDoc(100, 160));
  editor.loadDocument(doc);
  ce::EditorRenderModel model;

  SECTION("ScrollbarMode ALWAYS vs NEVER vs TRANSIENT fade-in, hold while dragging, and fade-out") {
    ce::ScrollbarConfig always_cfg;
    always_cfg.thickness = 10.0F;
    always_cfg.mode = ce::ScrollbarMode::ALWAYS;
    editor.setScrollbarConfig(always_cfg);
    editor.buildRenderModel(model);
    REQUIRE(model.vertical_scrollbar.visible);
    REQUIRE(model.vertical_scrollbar.alpha == Catch::Approx(1.0F));
    REQUIRE(model.horizontal_scrollbar.visible);
    REQUIRE(model.horizontal_scrollbar.alpha == Catch::Approx(1.0F));

    ce::ScrollbarConfig never_cfg = always_cfg;
    never_cfg.mode = ce::ScrollbarMode::NEVER;
    editor.setScrollbarConfig(never_cfg);
    editor.buildRenderModel(model);
    REQUIRE_FALSE(model.vertical_scrollbar.visible);
    REQUIRE_FALSE(model.horizontal_scrollbar.visible);

    ce::ScrollbarConfig transient_cfg;
    transient_cfg.thickness = 10.0F;
    transient_cfg.mode = ce::ScrollbarMode::TRANSIENT;
    transient_cfg.fade_delay_ms = 30;
    transient_cfg.fade_duration_ms = 25;
    editor.setScrollbarConfig(transient_cfg);
    editor.buildRenderModel(model);
    // Idle transient scrollbar starts hidden before any scroll interaction.
    REQUIRE_FALSE(model.vertical_scrollbar.visible);

    ce::GestureEvent wheel;
    wheel.type = ce::EventType::MOUSE_WHEEL;
    wheel.wheel_delta_y = -40.0F;
    const auto scrolled = editor.handleGestureEvent(wheel);
    REQUIRE(scrolled.hasAnimationFlag(ce::AnimationFlag::TRANSIENT_SCROLLBAR));
    editor.buildRenderModel(model);
    REQUIRE(model.vertical_scrollbar.visible);
    REQUIRE(model.vertical_scrollbar.alpha > 0.0F);

    // Grabbing the thumb keeps alpha == 1.0 even past fade_delay + fade_duration.
    const ce::PointF thumb_center = {model.vertical_scrollbar.thumb.x + model.vertical_scrollbar.thumb.width * 0.5F,
                                     model.vertical_scrollbar.thumb.y + model.vertical_scrollbar.thumb.height * 0.5F};
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {thumb_center}));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    editor.buildRenderModel(model);
    REQUIRE(model.vertical_scrollbar.visible);
    REQUIRE(model.vertical_scrollbar.thumb_active);
    REQUIRE(model.vertical_scrollbar.alpha == Catch::Approx(1.0F));

    // Releasing thumb restarts fade timer; after delay + duration, scrollbar fades out completely.
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {thumb_center}));
    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    const auto faded = editor.tickAnimations();
    REQUIRE_FALSE(faded.hasAnimationFlag(ce::AnimationFlag::TRANSIENT_SCROLLBAR));
    editor.buildRenderModel(model);
    REQUIRE_FALSE(model.vertical_scrollbar.visible);
  }

  SECTION("Track tap JUMP vs DISABLED, thumb_draggable, thumb_hit_padding, and vertical/horizontal drag") {
    ce::ScrollbarConfig cfg;
    cfg.thickness = 10.0F;
    cfg.min_thumb = 24.0F;
    cfg.thumb_hit_padding = 0.0F;
    cfg.mode = ce::ScrollbarMode::ALWAYS;
    cfg.thumb_draggable = true;
    cfg.track_tap_mode = ce::ScrollbarTrackTapMode::JUMP;
    editor.setScrollbarConfig(cfg);
    editor.buildRenderModel(model);

    const double max_y = editor.getScrollMetrics().max_scroll_y;
    const double max_x = editor.getScrollMetrics().max_scroll_x;
    REQUIRE(max_y > 100.0);
    REQUIRE(max_x > 100.0);

    // Vertical track tap in JUMP mode jumps scroll_y to proportional position.
    const ce::PointF v_track_mid = {model.vertical_scrollbar.track.x + 5.0F,
                                    model.vertical_scrollbar.track.y + model.vertical_scrollbar.track.height * 0.6F};
    const auto v_jump = editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {v_track_mid}));
    REQUIRE(v_jump.handled);
    REQUIRE(v_jump.gesture_type == ce::GestureType::SCROLL);
    REQUIRE(editor.getScrollMetrics().scroll_y > max_y * 0.35);
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {v_track_mid}));

    // Horizontal track tap in JUMP mode jumps scroll_x.
    editor.buildRenderModel(model);
    const ce::PointF h_track_mid = {model.horizontal_scrollbar.track.x + model.horizontal_scrollbar.track.width * 0.6F,
                                    model.horizontal_scrollbar.track.y + 5.0F};
    const auto h_jump = editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {h_track_mid}));
    REQUIRE(h_jump.handled);
    REQUIRE(h_jump.gesture_type == ce::GestureType::SCROLL);
    REQUIRE(editor.getScrollMetrics().scroll_x > max_x * 0.35);
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {h_track_mid}));

    // DISABLED track tap mode must not jump scroll.
    editor.setScroll(0.0, 0.0);
    cfg.track_tap_mode = ce::ScrollbarTrackTapMode::DISABLED;
    editor.setScrollbarConfig(cfg);
    editor.buildRenderModel(model);
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {v_track_mid}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {v_track_mid}));
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(0.0));

    // Vertical & horizontal thumb drag + clamping to max scroll.
    const ce::PointF v_thumb = {model.vertical_scrollbar.thumb.x + 5.0F, model.vertical_scrollbar.thumb.y + 5.0F};
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {v_thumb}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{v_thumb.x, 500.0F}}));
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(max_y));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{v_thumb.x, 500.0F}}));

    editor.buildRenderModel(model);
    const ce::PointF h_thumb = {model.horizontal_scrollbar.thumb.x + 5.0F, model.horizontal_scrollbar.thumb.y + 5.0F};
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {h_thumb}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{900.0F, h_thumb.y}}));
    REQUIRE(editor.getScrollMetrics().scroll_x == Catch::Approx(max_x));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{900.0F, h_thumb.y}}));

    // thumb_draggable = false disables dragging the thumb.
    editor.setScroll(0.0, 0.0);
    cfg.thumb_draggable = false;
    editor.setScrollbarConfig(cfg);
    editor.buildRenderModel(model);
    const ce::PointF v_thumb_nodrag = {model.vertical_scrollbar.thumb.x + 5.0F, model.vertical_scrollbar.thumb.y + 5.0F};
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {v_thumb_nodrag}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{v_thumb_nodrag.x, 120.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{v_thumb_nodrag.x, 120.0F}}));
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(0.0));

    // thumb_hit_padding expands clickable thumb area inward from visual edge.
    cfg.thumb_draggable = true;
    cfg.thickness = 6.0F;
    cfg.thumb_hit_padding = 0.0F;
    editor.setScrollbarConfig(cfg);
    editor.buildRenderModel(model);
    // Point at x = viewport_w - 14 (outside visual [394, 400]).
    const ce::PointF padded_pt = {386.0F, model.vertical_scrollbar.thumb.y + 10.0F};
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {padded_pt}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{padded_pt.x, 140.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{padded_pt.x, 140.0F}}));
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(0.0));

    cfg.thumb_hit_padding = 12.0F;
    editor.setScrollbarConfig(cfg);
    editor.buildRenderModel(model);
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_DOWN, {padded_pt}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_MOVE, {{padded_pt.x, 140.0F}}));
    editor.handleGestureEvent(makeEvent(ce::EventType::MOUSE_UP, {{padded_pt.x, 140.0F}}));
    REQUIRE(editor.getScrollMetrics().scroll_y > 200.0);
  }
}
