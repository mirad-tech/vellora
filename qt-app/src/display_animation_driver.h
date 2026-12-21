// Steps Qt's animations once per frame of the display instead of on Qt's
// stock 16 ms timer, so motion runs at 120, 144 or 165 Hz where the screen
// does. Every QVariantAnimation, QPropertyAnimation and spring in the app goes
// through it; no single animation needs to know.
//
// The pace is that of the screen the user's window is on, and at 60 Hz and
// below it is the stock 16 ms timer. On Windows a background thread waits for
// that monitor's vertical blank and then wakes the GUI thread for one step, so
// steps line up with what the compositor shows. Elsewhere, or when that wait
// is not available or stops answering, a precise timer runs at the screen's
// refresh rate, following screens being added, removed or switched to another
// rate. Nothing runs while nothing moves.
#pragma once

namespace display_animation_driver {

// Once, after the QApplication exists.
void install();
// Safe to call more than once; also runs automatically before event
// dispatcher teardown (aboutToQuit and qAddPostRoutine).
void uninstall();

}  // namespace display_animation_driver
