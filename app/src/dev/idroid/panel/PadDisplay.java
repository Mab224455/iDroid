// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.List;

/**
 * The iPad's panel resolution for one boot (passed as {@code --panel WxH@PPI} and
 * {@code gpu-host --mode WxH}). Keeps iPad14,1's {@code @2x} backing scale and lets users
 * lower the rendered pixel count on high-resolution tablets or match a custom aspect ratio.
 */
final class PadDisplay {
    static final String PREFS = "pad-display", WIDTH = "width", HEIGHT = "height";
    static final String PIXEL_PERFECT = "pixel-perfect";

    static final int NATIVE_WIDTH = 1488, NATIVE_HEIGHT = 2266, NATIVE_PPI = 326;
    static final int SCALE = 2;
    static final int MIN_SIDE = 320, MAX_SIDE = 4096;
    static final int MIN_PPI = 120, MAX_PPI = 1000;

    /** Portrait presets keeping iPad14,1's 1488:2266 aspect ratio, with even sides (integer @2x points). */
    static final int[][] PRESETS = {
        {1488, 2266},  // Native iPad mini (6th gen), 744x1133 pt @ 2x (100%)
        {1280, 1948},  // Medium, 640x974 pt @ 2x (~74% pixels)
        {1152, 1756},  // Balanced, 576x878 pt @ 2x (~60% pixels)
        {1024, 1560},  // Performance, 512x780 pt @ 2x (~47% pixels)
        {896, 1364},   // Low, 448x682 pt @ 2x (~36% pixels)
    };

    final int width, height, ppi;

    PadDisplay(int width, int height) {
        if (width <= 0 || height <= 0) {
            this.width = NATIVE_WIDTH;
            this.height = NATIVE_HEIGHT;
        } else {
            int a = clampSide(width);
            int b = clampSide(height);
            // iPad14,1 boots in portrait (PanelView rotates automatically).
            this.width = Math.min(a, b);
            this.height = Math.max(a, b);
        }
        this.ppi = ppiFor(this.width, this.height);
    }

    /** Clamps a side to ikernel's --panel range and rounds to an even pixel count (integer @2x points). */
    static int clampSide(int px) {
        int clamped = Math.max(MIN_SIDE, Math.min(MAX_SIDE, px));
        return Math.max(MIN_SIDE, Math.min(MAX_SIDE, ((clamped + 1) / 2) * 2));
    }

    /** Scales iPad14,1's published PPI proportionally to the short side, clamped to --panel limits. */
    static int ppiFor(int width, int height) {
        int shortSide = Math.min(width, height);
        int raw = Math.round((float) NATIVE_PPI * shortSide / NATIVE_WIDTH);
        return Math.max(MIN_PPI, Math.min(MAX_PPI, raw));
    }

    /** A tablet-aspect portrait resolution capped at {@code maxShort} px wide, or null if unusable. */
    static PadDisplay fitAspect(int hostA, int hostB, int maxShort) {
        if (hostA <= 0 || hostB <= 0 || maxShort < MIN_SIDE) return null;
        int shortSide = Math.min(hostA, hostB);
        int longSide = Math.max(hostA, hostB);
        int targetShort = clampSide(Math.min(shortSide, maxShort));
        int targetLong = clampSide(Math.round((float) targetShort * longSide / shortSide));
        if (targetShort < MIN_SIDE || targetLong < MIN_SIDE || targetLong > MAX_SIDE) return null;
        return new PadDisplay(targetShort, targetLong);
    }

    boolean isNative() {
        return width == NATIVE_WIDTH && height == NATIVE_HEIGHT;
    }

    int presetIndex() {
        for (int i = 0; i < PRESETS.length; i++) {
            if (width == PRESETS[i][0] && height == PRESETS[i][1]) return i;
        }
        return -1;
    }

    boolean isCustom() {
        return presetIndex() < 0;
    }

    int pointWidth() {
        return width / SCALE;
    }

    int pointHeight() {
        return height / SCALE;
    }

    /** Percentage of native iPad mini (1488x2266) pixels rendered. */
    int pixelPercent() {
        return Math.round((long) width * height * 100f / ((long) NATIVE_WIDTH * NATIVE_HEIGHT));
    }

    String mode() {
        return width + "x" + height;
    }

    String spec() {
        return width + "x" + height + "@" + ppi;
    }

    /** Whether {@code extra} carries a {@code --panel} option before the guest executable. */
    static boolean overrides(List<String> extra) {
        if (extra == null) return false;
        for (int i = 0; i < extra.size(); ) {
            String option = extra.get(i++);
            if (option == null || !option.startsWith("-")) break;
            int w = BootStats.optionWidth(option);
            if (w == 1) continue;
            if (i + w - 1 > extra.size()) break;
            if (w == 2 && "--panel".equals(option)) return true;
            i += w - 1;
        }
        return false;
    }

    /** Resolves the effective panel spec after any valid {@code --panel} in {@code ikernel.args}. */
    String effectiveSpec(List<String> extra) {
        return BootStats.resolvePanelSpec(spec(), extra);
    }

    /** Extracts the {@code WxH} portion of a {@code WxH@PPI} spec. */
    static String modeOf(String spec) {
        if (spec == null) return null;
        int at = spec.indexOf('@');
        return at > 0 ? spec.substring(0, at) : spec;
    }
}
