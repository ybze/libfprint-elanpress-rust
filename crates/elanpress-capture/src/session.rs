//! Testable touch/press/release loops, separate from filesystem and libusb.
use std::time::{Duration, Instant};

use elanpress_core::dataset::TimedFrame;
use elanpress_core::{
    DEFAULT_TOUCH_MIN_COVERAGE, DEFAULT_TOUCH_PIXEL_DELTA, TouchStats, measure_touch,
};

use crate::protocol::{ElanTransport, Sensor, mean};
use crate::usb::{Result, UsbError};

pub trait FrameSource {
    fn frame(&mut self) -> Result<Vec<u16>>;
    fn cancelled(&self) -> bool;
}
impl<T: ElanTransport> FrameSource for Sensor<T> {
    fn frame(&mut self) -> Result<Vec<u16>> {
        self.capture()
    }
    fn cancelled(&self) -> bool {
        self.is_interrupted()
    }
}
pub trait Clock {
    fn now_ms(&self) -> u64;
    fn idle(&mut self);
}
pub struct LiveClock(Instant);
impl LiveClock {
    pub fn new() -> Self {
        Self(Instant::now())
    }
}
impl Clock for LiveClock {
    fn now_ms(&self) -> u64 {
        self.0.elapsed().as_millis() as u64
    }
    fn idle(&mut self) {
        std::thread::sleep(Duration::from_millis(5));
    }
}
pub fn stats(frame: &[u16], background: &[u16]) -> TouchStats {
    measure_touch(
        frame,
        background,
        DEFAULT_TOUCH_PIXEL_DELTA,
        DEFAULT_TOUCH_MIN_COVERAGE,
    )
    .expect("validated sensor dimensions")
}

pub fn wait_trigger(
    source: &mut impl FrameSource,
    clock: &mut impl Clock,
    background: &mut Vec<u16>,
) -> Result<Option<Vec<u16>>> {
    let mut lower_clear = 0;
    while !source.cancelled() {
        let frame = match source.frame() {
            Err(UsbError::Interrupted) => return Ok(None),
            result => result?,
        };
        if stats(&frame, background).has_touch {
            return Ok(Some(frame));
        }
        if mean(&frame) < mean(background) {
            lower_clear += 1;
            if lower_clear >= 50 {
                *background = frame;
                lower_clear = 0;
            }
        } else {
            lower_clear = 0;
        }
        clock.idle();
    }
    Ok(None)
}

/// Trigger frame is never discarded. Cancellation saves the partial current press.
/// A transfer error returns the partial sequence too, so callers can persist it.
pub fn capture_press(
    source: &mut impl FrameSource,
    clock: &impl Clock,
    background: &[u16],
    trigger: Vec<u16>,
    duration_ms: u32,
) -> (Vec<TimedFrame>, Option<UsbError>) {
    let start = clock.now_ms();
    let mut frames = vec![TimedFrame {
        timestamp_ms: 0,
        pixels: trigger,
    }];
    let mut clear = 0;
    while !source.cancelled() && clock.now_ms() - start < u64::from(duration_ms) {
        let pixels = match source.frame() {
            Ok(pixels) => pixels,
            Err(UsbError::Interrupted) => break,
            Err(e) => return (frames, Some(e)),
        };
        let timestamp_ms = (clock.now_ms() - start).min(u64::from(u32::MAX)) as u32;
        if stats(&pixels, background).has_touch {
            clear = 0;
        } else {
            clear += 1;
        }
        frames.push(TimedFrame {
            timestamp_ms,
            pixels,
        });
        // Bound per-press resident raw memory independently of requested duration.
        if frames.len() * (background.len() * 2 + 8) >= 128 * 1024 * 1024 {
            return (
                frames,
                Some(UsbError::Protocol("press exceeded 128 MiB capture budget")),
            );
        }
        if clear >= 3 {
            break;
        }
    }
    (frames, None)
}

pub fn wait_lift(
    source: &mut impl FrameSource,
    clock: &mut impl Clock,
    background: &[u16],
) -> Result<()> {
    let mut clear = 0;
    while clear < 10 && !source.cancelled() {
        let frame = match source.frame() {
            Err(UsbError::Interrupted) => return Ok(()),
            result => result?,
        };
        if stats(&frame, background).has_touch {
            clear = 0;
        } else {
            clear += 1;
        }
        clock.idle();
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;
    use std::collections::VecDeque;
    struct FakeClock(Cell<u64>);
    impl Clock for FakeClock {
        fn now_ms(&self) -> u64 {
            let t = self.0.get();
            self.0.set(t + 1);
            t
        }
        fn idle(&mut self) {}
    }
    struct Frames {
        values: VecDeque<u16>,
        cancel: bool,
    }
    impl FrameSource for Frames {
        fn frame(&mut self) -> Result<Vec<u16>> {
            Ok(vec![self.values.pop_front().unwrap(); 2])
        }
        fn cancelled(&self) -> bool {
            self.cancel
        }
    }
    fn frames(values: impl IntoIterator<Item = u16>) -> Frames {
        Frames {
            values: values.into_iter().collect(),
            cancel: false,
        }
    }
    #[test]
    fn trigger_refresh_and_early_lift() {
        let mut source =
            frames(std::iter::repeat_n(900, 50).chain([3000, 3100, 900, 900, 3000, 900, 900, 900]));
        let mut clock = FakeClock(Cell::new(0));
        let mut bg = vec![1000; 2];
        let trigger = wait_trigger(&mut source, &mut clock, &mut bg)
            .unwrap()
            .unwrap();
        assert_eq!(bg, [900, 900]);
        assert_eq!(trigger, [3000, 3000]);
        let (captured, error) = capture_press(&mut source, &clock, &bg, trigger, 800);
        assert!(error.is_none());
        assert_eq!(captured.len(), 8);
        assert_eq!(captured[0].timestamp_ms, 0);
        assert!(source.values.is_empty());
    }
    #[test]
    fn duration_and_release_debounce_and_cancel() {
        let mut source = frames([3000; 100]);
        let mut clock = FakeClock(Cell::new(0));
        let (captured, _) = capture_press(&mut source, &clock, &[1000; 2], vec![3000; 2], 5);
        assert_eq!(captured.len(), 3);
        let mut source = frames(
            std::iter::repeat_n(1000, 9)
                .chain([3000])
                .chain(std::iter::repeat_n(1000, 10)),
        );
        wait_lift(&mut source, &mut clock, &[1000; 2]).unwrap();
        assert!(source.values.is_empty());
        source.cancel = true;
        assert!(
            wait_trigger(&mut source, &mut clock, &mut vec![1000; 2])
                .unwrap()
                .is_none()
        );
        let (captured, _) = capture_press(&mut source, &clock, &[1000; 2], vec![3000; 2], 800);
        assert_eq!(captured.len(), 1);
    }
}
