// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.Arrays;
import java.util.Collections;

public final class PadDisplayTest {
    public static void main(String[] args) {
        PadDisplay def = new PadDisplay(0, 0);
        assertEq(def.width, 1488, "default width");
        assertEq(def.height, 2266, "default height");
        assertEq(def.ppi, 326, "default ppi");
        assertEq(def.spec(), "1488x2266@326", "default spec");
        assertEq(def.mode(), "1488x2266", "default mode");
        assertTrue(def.isNative(), "default is native");
        assertTrue(!def.isCustom(), "default not custom");
        assertEq(def.pixelPercent(), 100, "default percent");

        for (int[] p : PadDisplay.PRESETS) {
            PadDisplay d = new PadDisplay(p[0], p[1]);
            assertEq(d.width, p[0], "preset width exact");
            assertEq(d.height, p[1], "preset height exact");
            assertEq(d.width % 2, 0, "preset width even");
            assertEq(d.height % 2, 0, "preset height even");
            assertTrue(d.width <= d.height, "preset portrait");
            assertTrue(!d.isCustom(), "preset not custom");
            assertTrue(d.ppi >= PadDisplay.MIN_PPI && d.ppi <= PadDisplay.MAX_PPI, "preset ppi bounds");
        }

        // Lenovo Yoga Tab TB710FU (3200x2000, 16:10) aspect fit capped at 1024 px short side.
        PadDisplay yoga = PadDisplay.fitAspect(3200, 2000, 1024);
        assertTrue(yoga != null, "yoga fit present");
        assertEq(yoga.width, 1024, "yoga width");
        assertEq(yoga.height, 1638, "yoga height");
        assertTrue(yoga.isCustom(), "yoga fit is custom");
        assertEq(yoga.mode(), "1024x1638", "yoga mode");
        assertTrue(yoga.pixelPercent() < 55, "yoga fit significantly lighter than native");

        // Landscape input normalizes to portrait; out-of-range values clamp to even pixels.
        PadDisplay norm = new PadDisplay(1600, 1001);
        assertEq(norm.width, 1002, "normalized width");
        assertEq(norm.height, 1600, "normalized height");
        PadDisplay lo = new PadDisplay(100, 100);
        assertEq(lo.width, 320, "clamped min width");
        assertEq(lo.height, 320, "clamped min height");
        assertEq(lo.ppi, 120, "clamped min ppi");
        PadDisplay hi = new PadDisplay(9000, 9000);
        assertEq(hi.width, 4096, "clamped max width");
        assertEq(hi.height, 4096, "clamped max height");
        assertEq(hi.ppi, 897, "scaled high ppi");

        // --panel override scanning respects option widths and stops at the guest executable.
        assertTrue(!PadDisplay.overrides(Collections.emptyList()), "no override");
        assertTrue(!PadDisplay.overrides(Arrays.asList("--only", "--panel", "/bin/example")), "value is not override");
        assertTrue(!PadDisplay.overrides(Arrays.asList("/bin/example", "--panel", "1024x1560@224")), "arg after exe");
        assertTrue(PadDisplay.overrides(Arrays.asList("--panel", "1024x1560@224")), "direct override");
        assertTrue(PadDisplay.overrides(Arrays.asList("--keyboard", "0", "1", "2", "3", "u", "n",
                "--panel", "1024x1560@224")), "override after keyboard");

        PadDisplay perf = new PadDisplay(1024, 1560);
        assertEq(perf.effectiveSpec(Arrays.asList("--panel", "1200x1920@260")), "1200x1920@260", "effective override");
        assertEq(PadDisplay.modeOf("1200x1920@260"), "1200x1920", "modeOf");

        System.out.println("PadDisplayTest: ok");
    }

    private static void assertEq(Object got, Object want, String label) {
        if (!got.equals(want)) throw new AssertionError(label + ": got " + got + ", want " + want);
    }

    private static void assertTrue(boolean ok, String label) {
        if (!ok) throw new AssertionError(label);
    }
}
