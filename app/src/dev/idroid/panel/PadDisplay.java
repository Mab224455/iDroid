// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.List;

/**
 * The iPad's logical size and the pixels drawn per point, fixed for one boot (passed as
 * {@code --pad-display WxH@2}). A real iPad's layout in points and its own aspect: iPad mini 6
 * (744 x 1133 pt, 1488 x 2266 px), iPad 9 (810 x 1080 pt), iPad Pro 11" (834 x 1194 pt) and
 * iPad Pro 12.9" (1024 x 1366 pt). Fewer points enlarge the interface, as {@link PhoneDisplay}'s
 * widths do. Every iPad is a 2x screen: iPadOS has no 1x backing scale (it ignores a display
 * scale below 2 and lays out for half the points, so the interface comes out doubled and
 * SpringBoard's home screen overlaps), so 2x is the only scale there is.
 * Below iPad mini's 744 pt the horizontal size class turns compact and iPadOS draws its phone
 * layouts across the tablet, so no smaller width is offered.
 */
final class PadDisplay {
    static final String PREFS = "pad-display", WIDTH = "points";
    static final String PIXEL_PERFECT = "pixel-perfect";

    static final int AUTO = -1;
    static final int NATIVE_WIDTH = 1488, NATIVE_PPI = 326;
    static final int SCALE = 2;

    /** Real iPad portrait widths in points (iPadOS regular width), smallest interface first. */
    static final int[] WIDTHS = {744, 810, 834, 1024};

    /** Corresponding real iPad portrait heights in points. */
    static final int[] HEIGHTS = {1133, 1080, 1194, 1366};

    private final int hostShort, hostLong;
    final int requestedWidth, points;
    final int width, height, ppi;

    PadDisplay(int requested) {
        this(requested, 0, 0);
    }

    PadDisplay(int requested, int shortSide, int longSide) {
        hostShort = shortSide;
        hostLong = longSide;
        if (requested == AUTO) {
            requestedWidth = AUTO;
            points = autoPoints(hostShort);
        } else {
            int valid = WIDTHS[0];
            for (int w : WIDTHS) if (w == requested) valid = w;
            requestedWidth = valid;
            points = valid;
        }
        width = points * SCALE;
        height = pointsHeight() * SCALE;
        // The physical size the PPI describes follows the pixels, as --phone-display's does
        // for a phone (identity.cpp): (460 * w + 585) / 1170 there, iPad mini's here.
        ppi = (NATIVE_PPI * width + NATIVE_WIDTH / 2) / NATIVE_WIDTH;
    }

    /** Portrait height in points of the matching real iPad geometry. */
    private int pointsHeight() {
        for (int i = 0; i < WIDTHS.length; i++)
            if (WIDTHS[i] == points) return HEIGHTS[i];
        return HEIGHTS[0];
    }

    /** The largest width in points whose pixels fit this screen's short side. */
    static int autoPoints(int shortSide) {
        int best = WIDTHS[0];
        if (shortSide > 0) for (int w : WIDTHS) if (w * SCALE <= shortSide) best = w;
        return best;
    }

    /** How an Auto width relates to the host panel's physical dimensions (PhoneDisplay.AutoFit). */
    PhoneDisplay.AutoFit autoFit() {
        if (hostShort <= 0 || hostLong <= 0) return PhoneDisplay.AutoFit.FALLBACK;
        if (width == hostShort && height == hostLong) return PhoneDisplay.AutoFit.NATIVE;
        if (width <= hostShort && height <= hostLong) return PhoneDisplay.AutoFit.FITS;
        return points == WIDTHS[0] ? PhoneDisplay.AutoFit.MIN_WIDTH : PhoneDisplay.AutoFit.FALLBACK;
    }

    /** Whether these pixels are this screen's own, one to one. */
    boolean nativeFit() {
        return hostShort > 0 && width == hostShort && height == hostLong;
    }

    /** The iPad mini 6's own screen: nothing to pass, the firmware's panel as it is. */
    boolean standard() { return points == WIDTHS[0]; }

    /**
     * Check if this display matches a valid real iPad geometry (width and height both in WIDTHS/HEIGHTS).
     */
    boolean validRealGeometry() {
        for (int i = 0; i < WIDTHS.length; i++)
            if (WIDTHS[i] == points) return HEIGHTS[i] == pointsHeight();
        return false;
    }

    String spec() { return mode() + "@" + SCALE; }

    String mode() { return width + "x" + height; }

    private static final class Args {
        boolean panel, display;
        String spec;
    }

    private static Args scan(java.util.List<String> args) {
        Args found = new Args();
        // Read options as kernel/main.cpp does: up to the guest executable, each with its
        // values. A value that looks like an option (--only --pad-display) is not one.
        for (int i = 0; i < args.size(); ) {
            String option = args.get(i++);
            if (option == null || !option.startsWith("-")) break;
            int width = BootStats.optionWidth(option);
            if (width == 1) continue;
            if (i + width - 1 > args.size()) {
                if ("--pad-display".equals(option)) throw new IllegalArgumentException("Invalid --pad-display");
                break;
            }
            if (width > 2) {
                i += width - 1;
                continue;
            }
            String value = args.get(i++);
            if ("--panel".equals(option)) found.panel = true;
            else if ("--pad-display".equals(option)) {
                found.display = true;
                found.spec = value;
            }
        }
        return found;
    }

    /** Whether args carries a real --pad-display option before the guest executable. */
    static boolean overrides(java.util.List<String> args) {
        return scan(args).display;
    }

    /**
     * The display ikernel actually boots: this one, unless a developer's own --pad-display or
     * --panel in ikernel.args overrides it (null: the app adds no option of its own), or it is
     * the iPad's own screen and there is nothing to tell ikernel.
     */
    PadDisplay effective(java.util.List<String> args) {
        Args found = scan(args);
        if (!found.display) return found.panel ? null : standard() ? null : this;
        for (int w : WIDTHS) {
            PadDisplay candidate = new PadDisplay(w);
            if (candidate.spec().equals(found.spec)) return candidate;
        }
        throw new IllegalArgumentException("Invalid --pad-display");
    }
}
