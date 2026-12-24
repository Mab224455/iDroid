// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.Arrays;
import java.util.Collections;

public final class PadDisplayTest {
    public static void main(String[] args) {
        // The iPad mini 6's own screen: the default, nothing for ikernel to be told.
        PadDisplay natively = new PadDisplay(744);
        assertEq(natively.points, 744, "native points");
        assertEq(natively.width, 1488, "native width");
        assertEq(natively.height, 2266, "native height");
        assertEq(natively.ppi, 326, "native ppi");
        assertEq(natively.spec(), "1488x2266@2", "native spec");
        assertEq(natively.mode(), "1488x2266", "native mode");
        assertTrue(natively.standard(), "native is standard");
        assertTrue(natively.validRealGeometry(), "native has valid real geometry");

        // Real iPad geometries: width and height in points, and the pixels at the iPad's own 2x.
        assertEq(PadDisplay.WIDTHS.length, 4, "four real iPad widths");
        assertEq(PadDisplay.HEIGHTS.length, 4, "four real iPad heights");
        assertEq(PadDisplay.SCALE, 2, "iPadOS has no 1x backing scale");
        assertEq(PadDisplay.WIDTHS[0], 744, "first width is iPad mini");
        assertEq(PadDisplay.HEIGHTS[0], 1133, "first height is iPad mini");
        assertEq(PadDisplay.WIDTHS[3], 1024, "last width is 12.9 pro");
        assertEq(PadDisplay.HEIGHTS[3], 1366, "last height is 12.9 pro");

        // Each width is a real iPad's own screen, and the PPI that describes its physical size
        // follows the pixels as --phone-display's does.
        for (int i = 0; i < PadDisplay.WIDTHS.length; i++) {
            int w = PadDisplay.WIDTHS[i];
            PadDisplay d = new PadDisplay(w);
            assertEq(d.points, w, "width kept");
            assertEq(d.width, w * 2, "pixels follow points at 2x");
            assertEq(d.height, PadDisplay.HEIGHTS[i] * 2, "height is the real iPad's, at 2x");
            assertTrue(d.validRealGeometry(), "width has valid real geometry");
            int ppi = (PadDisplay.NATIVE_PPI * d.width + PadDisplay.NATIVE_WIDTH / 2) / PadDisplay.NATIVE_WIDTH;
            assertEq(d.ppi, ppi, "ppi follows the pixels");
            assertTrue(d.ppi >= 120 && d.ppi <= 1000, "ppi within ikernel's --panel limits");
        }
        assertEq(new PadDisplay(810).mode(), "1620x2160", "810 pt");
        assertEq(new PadDisplay(834).mode(), "1668x2388", "834 pt");
        assertEq(new PadDisplay(1024).spec(), "2048x2732@2", "1024 pt spec");
        assertEq(new PadDisplay(1024).ppi, 449, "1024 pt ppi");

        // Anything else falls back to the smallest real iPad, whose layout iPadOS keeps regular.
        assertEq(new PadDisplay(640).points, 744, "below iPad mini clamps to 744");
        assertEq(new PadDisplay(2048).points, 744, "unknown width clamps to 744");
        assertEq(new PadDisplay(0).standard(), true, "default arguments are standard");

        // Auto: the largest width whose 2x pixels fit the screen, so iOS draws no more than it has.
        assertEq(new PadDisplay(PadDisplay.AUTO, 0, 0).points, 744, "auto with no panel");
        assertEq(new PadDisplay(PadDisplay.AUTO, 2932, 3410).points, 1024, "auto points on a 2932 px tablet");
        assertEq(new PadDisplay(PadDisplay.AUTO, 2932, 3410).width, 2048, "auto fits without supersampling");
        assertEq(new PadDisplay(PadDisplay.AUTO, 2000, 2600).points, 834, "auto points on a 2000 px tablet");
        assertEq(new PadDisplay(PadDisplay.AUTO, 1200, 2000).points, 744, "auto keeps 744 pt when nothing fits");

        // How an Auto width relates to the panel it lands on.
        assertEq(new PadDisplay(PadDisplay.AUTO, 1488, 2266).autoFit(), PhoneDisplay.AutoFit.NATIVE,
                "auto native on the iPad mini's panel");
        assertEq(new PadDisplay(PadDisplay.AUTO, 2000, 2600).autoFit(), PhoneDisplay.AutoFit.FITS,
                "auto fits a larger panel");
        assertEq(new PadDisplay(PadDisplay.AUTO, 1200, 2000).autoFit(), PhoneDisplay.AutoFit.MIN_WIDTH,
                "auto falls back to the smallest width");
        assertEq(new PadDisplay(PadDisplay.AUTO, 2000, 0).autoFit(), PhoneDisplay.AutoFit.FALLBACK,
                "no panel: no fit to name");
        assertTrue(new PadDisplay(744, 1488, 2266).nativeFit(), "744 pt at 2x is 1:1");
        assertTrue(!new PadDisplay(744).nativeFit(), "no panel: nothing is 1:1");

        // --pad-display override scanning respects option widths and stops at the guest
        // executable, as --phone-display's does in PhoneDisplay.
        assertTrue(!PadDisplay.overrides(Collections.emptyList()), "no override");
        assertTrue(!PadDisplay.overrides(Arrays.asList("--only", "--pad-display", "/bin/example")),
                "value is not override");
        assertTrue(!PadDisplay.overrides(Arrays.asList("/bin/example", "--pad-display", "1488x2266@2")),
                "arg after exe");
        assertTrue(PadDisplay.overrides(Arrays.asList("--pad-display", "1488x2266@2")), "direct override");
        assertTrue(PadDisplay.overrides(Arrays.asList("--keyboard", "0", "1", "2", "3", "u", "n",
                "--pad-display", "1488x2266@2")), "override after keyboard");

        // What the app passes for one boot: nothing for the iPad's own screen or a developer's
        // own --panel; otherwise the resolved spec, validated against what ikernel accepts.
        assertEq(natively.effective(Collections.emptyList()), null, "standard: no option");
        PadDisplay larger = new PadDisplay(810);
        assertEq(larger.effective(Collections.emptyList()), larger, "non-standard passes its spec");
        assertEq(larger.effective(Arrays.asList("--panel", "1200x1920@260")), null,
                "a developer's --panel decides");
        PadDisplay overridden = larger.effective(Arrays.asList("--pad-display", "1488x2266@2"));
        assertTrue(overridden != null && overridden.standard(), "a developer's --pad-display decides");
        // iPadOS has no 1x backing scale: it ignores display-scale 1 and lays out for half the
        // points, so the interface comes out doubled and SpringBoard's home screen overlaps.
        // ikernel refuses it, and so does the app.
        try {
            larger.effective(Arrays.asList("--pad-display", "810x1080@1"));
            throw new AssertionError("1x --pad-display accepted");
        } catch (IllegalArgumentException e) { /* refused, as ikernel's usage() would */ }
        try {
            larger.effective(Arrays.asList("--pad-display", "1200x1920@260"));
            throw new AssertionError("invalid --pad-display accepted");
        } catch (IllegalArgumentException e) { /* refused, as ikernel's usage() would */ }

        System.out.println("PadDisplayTest: ok");
    }

    private static void assertEq(Object got, Object want, String label) {
        if (!(got == null ? want == null : got.equals(want)))
            throw new AssertionError(label + ": got " + got + ", want " + want);
    }

    private static void assertTrue(boolean ok, String label) {
        if (!ok) throw new AssertionError(label);
    }
}
