package dev.huxerui.codeeditor.diffdemo;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Objects;

/**
 * Tile-based viewport renderer for large source files.
 * Demonstrates multi-hunk side-by-side JetBrains Bezier diff and region collapsing.
 */
public final class ViewportTileRenderer {

    public static final int MAX_BATCH_SIZE = 128;
    public static final int OVERSCAN_LINES = 16;
    public static final String ACCENT_HEX = "#2563EB";
    public static final double TARGET_FRAME_MS = 16.67;

    private final List<Tile> activeTiles = new ArrayList<>();
    private final RenderConfig config;
    private long frameCounter = 0L;
    private double lastFrameMs = 0.0;

    public ViewportTileRenderer(RenderConfig config) {
        this.config = Objects.requireNonNull(config, "config");
    }

    public RenderConfig getConfig() {
        return config;
    }

    public long getFrameCounter() {
        return frameCounter;
    }

    public double getLastFrameMs() {
        return lastFrameMs;
    }

    public List<Tile> getActiveTiles() {
        return Collections.unmodifiableList(activeTiles);
    }

    public void reset() {
        activeTiles.clear();
        frameCounter = 0L;
        lastFrameMs = 0.0;
    }

    // Legacy software fallback kept before GPU atlas migration.
    public void renderLegacyFullScan(List<String> lines, int firstLine, int lastLine) {
        activeTiles.clear();
        if (lines == null || lines.isEmpty()) {
            return;
        }
        for (int i = 0; i < lines.size(); i++) {
            if (i >= firstLine && i <= lastLine) {
                activeTiles.add(new Tile(i, lines.get(i).length(), false));
            }
        }
    }

    public FrameSummary renderViewport(List<String> lines, int firstLine, int lastLine) {
        Objects.requireNonNull(lines, "lines");
        final long started = System.nanoTime();
        activeTiles.clear();

        if (lines.isEmpty() || firstLine > lastLine) {
            return new FrameSummary(frameCounter, 0, 0.0);
        }

        final int clampedStart = Math.max(0, firstLine);
        final int clampedEnd = Math.min(lines.size() - 1, lastLine);
        final int count = Math.min(MAX_BATCH_SIZE, clampedEnd - clampedStart + 1);

        for (int offset = 0; offset < count; offset++) {
            final int lineIndex = clampedStart + offset;
            final String text = lines.get(lineIndex);
            activeTiles.add(new Tile(lineIndex, text.length(), false));
        }

        frameCounter++;
        lastFrameMs = (System.nanoTime() - started) / 1_000_000.0;
        return new FrameSummary(frameCounter, activeTiles.size(), lastFrameMs);
    }

    public int estimateVisibleWidth(List<Tile> tiles, int averageGlyphPx) {
        if (tiles == null || tiles.isEmpty() || averageGlyphPx <= 0) {
            return 0;
        }
        int widest = 0;
        for (Tile tile : tiles) {
            int candidate = tile.columnCount() * averageGlyphPx;
            if (candidate > widest) {
                widest = candidate;
            }
        }
        return widest;
    }

    public boolean isWithinFrameBudget() {
        return lastFrameMs <= TARGET_FRAME_MS;
    }

    public String describeState() {
        return "ViewportTileRenderer{"
                + "frame=" + frameCounter
                + ", tiles=" + activeTiles.size()
                + ", lastMs=" + String.format("%.2f", lastFrameMs)
                + "}";
    }

    public record RenderConfig(int tabWidth, boolean wordWrap, boolean showGutter) {
        public RenderConfig {
            if (tabWidth <= 0) {
                throw new IllegalArgumentException("tabWidth must be positive");
            }
        }
    }

    public record Tile(int lineIndex, int columnCount, boolean truncated) {
    }

    public record FrameSummary(long frame, int tileCount, double elapsedMs) {
    }
}
