//! ELAN wire protocol independent of libusb. Tests script every endpoint/timeout.
use std::time::{Duration, Instant};

use elanpress_core::dataset::PressMetadata;
use elanpress_core::rotate_column_major_le16;

use crate::usb::{Result, UsbError};

pub trait ElanTransport {
    fn bulk(&mut self, endpoint: u8, data: &mut [u8], timeout_ms: u32) -> Result<usize>;
    fn wait(&mut self, duration: Duration) {
        std::thread::sleep(duration);
    }
    fn interrupted(&self) -> bool {
        false
    }
}

pub struct Sensor<T: ElanTransport> {
    transport: T,
    led_on: bool,
    pub width: u16,
    pub height: u16,
    pub fw_version: u16,
}

impl<T: ElanTransport> Sensor<T> {
    pub fn open(transport: T) -> Result<Self> {
        let mut sensor = Self {
            transport,
            led_on: false,
            width: 0,
            height: 0,
            fw_version: 0,
        };
        let mut dimensions = [0; 4];
        sensor.query([0, 0x0c], &mut dimensions, 5000)?;
        (sensor.width, sensor.height) = parse_dimensions(dimensions)?;
        let mut fw = [0; 2];
        sensor.query([0x40, 0x19], &mut fw, 5000)?;
        sensor.fw_version = u16::from_be_bytes(fw);
        if sensor.fw_version != 0x0187 || (sensor.width, sensor.height) != (150, 52) {
            return Err(UsbError::Protocol(
                "unsupported firmware or dimensions (expected FW 0187, 150x52)",
            ));
        }
        Ok(sensor)
    }
    fn exact(&mut self, endpoint: u8, data: &mut [u8], timeout_ms: u32) -> Result<()> {
        let actual = self.transport.bulk(endpoint, data, timeout_ms)?;
        if actual != data.len() {
            return Err(UsbError::ShortTransfer {
                endpoint,
                expected: data.len(),
                actual,
            });
        }
        Ok(())
    }
    fn command(&mut self, mut command: [u8; 2], timeout: u32) -> Result<()> {
        self.exact(0x01, &mut command, timeout)
    }
    fn query(&mut self, command: [u8; 2], response: &mut [u8], timeout: u32) -> Result<()> {
        self.check_interrupt()?;
        self.command(command, timeout)?;
        self.exact(0x83, response, timeout)
    }
    fn check_interrupt(&self) -> Result<()> {
        if self.transport.interrupted() {
            Err(UsbError::Interrupted)
        } else {
            Ok(())
        }
    }
    pub fn capture(&mut self) -> Result<Vec<u16>> {
        self.check_interrupt()?;
        if !self.led_on {
            return Err(UsbError::Protocol("capture requires LED on"));
        }
        self.capture_raw()
    }
    fn capture_raw(&mut self) -> Result<Vec<u16>> {
        self.check_interrupt()?;
        self.command([0, 9], 2000)?;
        let n = usize::from(self.width) * usize::from(self.height);
        let mut raw = vec![0; n * 2];
        self.exact(0x82, &mut raw, 2000)?;
        let mut pixels = vec![0; n];
        if !rotate_column_major_le16(&raw, self.width as usize, self.height as usize, &mut pixels)
            || pixels.iter().any(|&v| v > 0x3fff)
        {
            return Err(UsbError::Protocol("invalid 14-bit image framing"));
        }
        Ok(pixels)
    }
    fn calib_mean(&mut self) -> Result<u16> {
        let mut response = [0; 2];
        self.query([0x40, 0x24], &mut response, 10000)?;
        Ok(u16::from(response[0]) * 0xff + u16::from(response[1]))
    }
    /// Calibrate before LED enablement, then capture a fresh LED-on background.
    pub fn prepare(&mut self, calibrate: bool, force: bool) -> Result<(Vec<u16>, PressMetadata)> {
        self.check_interrupt()?;
        let before = mean(&self.capture_raw()?);
        let calib_before = self.calib_mean()?;
        let mut meta = PressMetadata {
            width: self.width,
            height: self.height,
            fw_version: self.fw_version,
            calibrate_requested: calibrate || force,
            bg_mean_before: before,
            bg_mean_after: before,
            calib_mean_before: calib_before,
            calib_mean_after: calib_before,
            ..Default::default()
        };
        if force || (calibrate && before.abs_diff(calib_before) > 500) {
            let start = Instant::now();
            let mut saw_busy = false;
            let mut finished = false;
            let mut last_status = 0;
            for attempt in 1..=100 {
                let mut status = [0];
                self.query([0x40, 0x23], &mut status, 10000)?;
                meta.calib_attempts = attempt;
                last_status = status[0];
                match last_status {
                    1 => saw_busy = true,
                    3 if saw_busy => {
                        meta.did_calibrate = true;
                        finished = true;
                        break;
                    }
                    // Wait beyond the 100ms firmware quirk before accepting a forced no-op.
                    3 if force && before.abs_diff(calib_before) <= 500 && attempt >= 6 => {
                        finished = true;
                        break;
                    }
                    3 => (),
                    status => return Err(UsbError::CalibrationStatus(status)),
                }
                if attempt < 100 {
                    self.transport.wait(Duration::from_millis(50));
                }
            }
            meta.calib_elapsed_ms = start.elapsed().as_millis().min(u128::from(u32::MAX)) as u32;
            if !finished {
                return Err(UsbError::CalibrationExhausted {
                    attempts: meta.calib_attempts,
                    saw_busy,
                    last_status,
                });
            }
            if meta.did_calibrate {
                meta.bg_mean_after = mean(&self.capture_raw()?);
                meta.calib_mean_after = self.calib_mean()?;
            }
        }
        self.check_interrupt()?;
        self.led_on = true; // An uncertain/partial LED command still needs best-effort stop.
        self.command([0x40, 0x31], 5000)?;
        let background = self.capture()?;
        Ok((background, meta))
    }
    pub fn is_interrupted(&self) -> bool {
        self.transport.interrupted()
    }
    pub fn stop(&mut self) -> Result<()> {
        if self.led_on {
            // Deliberately bypass interruption, so SIGINT cannot suppress cleanup.
            self.command([0, 0x0b], 5000)?;
            self.led_on = false;
        }
        Ok(())
    }
}
impl<T: ElanTransport> Drop for Sensor<T> {
    fn drop(&mut self) {
        let _ = self.stop();
    }
}

pub fn parse_dimensions(buf: [u8; 4]) -> Result<(u16, u16)> {
    let (mut height, mut width) = (u16::from(buf[0]), u16::from(buf[2]));
    if width % 2 == 1 && height % 2 == 1 {
        width += 1;
        height += 1;
    }
    if width < 50 || height < 20 {
        return Err(UsbError::Protocol("sensor dimensions too small"));
    }
    Ok((width, height))
}
pub fn mean(frame: &[u16]) -> u16 {
    (frame.iter().map(|&v| u64::from(v)).sum::<u64>() / frame.len() as u64) as u16
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use std::collections::VecDeque;
    use std::sync::{Arc, Mutex};
    #[derive(Debug)]
    struct Step {
        endpoint: u8,
        bytes: Vec<u8>,
        timeout: u32,
        actual: Option<usize>,
    }
    #[derive(Clone, Default)]
    pub(crate) struct Mock {
        steps: Arc<Mutex<VecDeque<Step>>>,
        waits: Arc<Mutex<Vec<Duration>>>,
        cancel: bool,
    }
    impl Mock {
        fn add(&self, endpoint: u8, bytes: Vec<u8>, timeout: u32) {
            self.steps.lock().unwrap().push_back(Step {
                endpoint,
                bytes,
                timeout,
                actual: None,
            });
        }
        pub(crate) fn command(&self, command: [u8; 2], timeout: u32) {
            self.add(1, command.to_vec(), timeout);
        }
        fn query(&self, command: [u8; 2], response: &[u8], timeout: u32) {
            self.command(command, timeout);
            self.add(0x83, response.to_vec(), timeout);
        }
        pub(crate) fn frame(&self, value: u16) {
            self.command([0, 9], 2000);
            self.add(0x82, value.to_le_bytes().repeat(150 * 52), 2000);
        }
        pub(crate) fn initial(&self) {
            self.query([0, 0x0c], &[52, 0, 150, 0], 5000);
            self.query([0x40, 0x19], &[1, 0x87], 5000);
        }
        pub(crate) fn prepare(&self, bg: u16, calib: [u8; 2]) {
            self.frame(bg);
            self.query([0x40, 0x24], &calib, 10000);
        }
        pub(crate) fn active_background(&self, bg: u16) {
            self.command([0x40, 0x31], 5000);
            self.frame(bg);
        }
        pub(crate) fn done(&self) {
            assert!(self.steps.lock().unwrap().is_empty());
        }
    }
    impl ElanTransport for Mock {
        fn bulk(&mut self, endpoint: u8, bytes: &mut [u8], timeout: u32) -> Result<usize> {
            let s = self
                .steps
                .lock()
                .unwrap()
                .pop_front()
                .expect("unexpected transfer");
            assert_eq!(
                (endpoint, timeout, bytes.len()),
                (s.endpoint, s.timeout, s.bytes.len())
            );
            if endpoint == 1 {
                assert_eq!(bytes, s.bytes);
            } else {
                bytes.copy_from_slice(&s.bytes);
            }
            Ok(s.actual.unwrap_or(bytes.len()))
        }
        fn wait(&mut self, duration: Duration) {
            self.waits.lock().unwrap().push(duration);
        }
        fn interrupted(&self) -> bool {
            self.cancel
        }
    }
    #[test]
    fn calibration_completes_on_poll_100() {
        let m = Mock::default();
        m.initial();
        m.prepare(1000, [0, 0]);
        for _ in 0..99 {
            m.query([0x40, 0x23], &[1], 10000);
        }
        m.query([0x40, 0x23], &[3], 10000);
        m.frame(100);
        m.query([0x40, 0x24], &[0, 100], 10000);
        m.active_background(200);
        m.command([0, 0x0b], 5000);
        let mut sensor = Sensor::open(m.clone()).unwrap();
        let (_, meta) = sensor.prepare(true, false).unwrap();
        assert_eq!(meta.calib_attempts, 100);
        assert!(meta.did_calibrate);
        drop(sensor);
        m.done();
    }
    #[test]
    fn rejects_short_responses_images_and_non_14_bit_pixels() {
        let m = Mock::default();
        m.initial();
        m.steps.lock().unwrap()[1].actual = Some(3);
        assert!(matches!(
            Sensor::open(m),
            Err(UsbError::ShortTransfer { endpoint: 0x83, .. })
        ));
        for short in [true, false] {
            let m = Mock::default();
            m.initial();
            m.frame(if short { 1000 } else { 0x4000 });
            if short {
                m.steps.lock().unwrap().back_mut().unwrap().actual = Some(15599);
            }
            let mut sensor = Sensor::open(m.clone()).unwrap();
            assert!(sensor.prepare(false, false).is_err());
            drop(sensor);
            m.done();
        }
    }
    #[test]
    fn dimension_rules_and_mock_open() {
        assert_eq!(parse_dimensions([51, 0, 149, 0]).unwrap(), (150, 52));
        assert_eq!(parse_dimensions([20, 0, 51, 0]).unwrap(), (51, 20));
        assert_eq!(parse_dimensions([255, 0, 255, 0]).unwrap(), (256, 256));
        assert!(parse_dimensions([18, 0, 150, 0]).is_err());
        assert!(parse_dimensions([52, 0, 48, 0]).is_err());
        let m = Mock::default();
        m.query([0, 0x0c], &[51, 0, 149, 0], 5000);
        m.query([0x40, 0x19], &[1, 0x87], 5000);
        let sensor = Sensor::open(m.clone()).unwrap();
        assert_eq!((sensor.width, sensor.height), (150, 52));
        m.done();
        let m = Mock::default();
        m.query([0, 0x0c], &[10, 0, 150, 0], 5000);
        assert!(Sensor::open(m.clone()).is_err());
        m.done();
    }
    #[test]
    fn calibration_quirk_and_after_metadata() {
        let m = Mock::default();
        m.initial();
        m.prepare(1000, [0, 1]);
        for status in [3, 3, 3, 3, 3, 3, 1, 3] {
            m.query([0x40, 0x23], &[status], 10000);
        }
        m.frame(1100);
        m.query([0x40, 0x24], &[4, 80], 10000);
        m.active_background(1200);
        m.command([0, 0x0b], 5000);
        let mut s = Sensor::open(m.clone()).unwrap();
        let (bg, meta) = s.prepare(true, false).unwrap();
        assert_eq!(bg, vec![1200; 7800]);
        assert!(meta.did_calibrate);
        assert_eq!(meta.calib_attempts, 8);
        assert_eq!(meta.bg_mean_before, 1000);
        assert_eq!(meta.calib_mean_after, 1100);
        assert_eq!(meta.bg_mean_after, 1100);
        drop(s);
        m.done();
        assert_eq!(*m.waits.lock().unwrap(), vec![Duration::from_millis(50); 7]);
    }
    #[test]
    fn budget_exhaustion_before_led() {
        for (force, status) in [(false, 1), (false, 3), (true, 1), (true, 3)] {
            let m = Mock::default();
            m.initial();
            m.prepare(1000, [0, 0]);
            for _ in 0..100 {
                m.query([0x40, 0x23], &[status], 10000);
            }
            let mut s = Sensor::open(m.clone()).unwrap();
            let error = s.prepare(true, force).unwrap_err().to_string();
            assert!(error.contains("attempts=100"), "{error}");
            assert!(
                error.contains(&format!("saw_busy={}", status == 1)),
                "{error}"
            );
            assert!(
                error.contains(&format!("last_status={status:#04x}")),
                "{error}"
            );
            drop(s);
            m.done();
            assert_eq!(m.waits.lock().unwrap().len(), 99);
        }
    }
    #[test]
    fn forced_already_calibrated_waits_six_polls() {
        for (bg, calib) in [(3012, [11, 151]), (500, [0, 0])] {
            let m = Mock::default();
            m.initial();
            m.prepare(bg, calib);
            for _ in 0..6 {
                m.query([0x40, 0x23], &[3], 10000);
            }
            m.active_background(3020);
            m.command([0, 0x0b], 5000);
            let mut s = Sensor::open(m.clone()).unwrap();
            let (background, meta) = s.prepare(false, true).unwrap();
            assert_eq!(background, vec![3020; 7800]);
            assert!(meta.calibrate_requested);
            assert!(!meta.did_calibrate);
            assert_eq!(meta.calib_attempts, 6);
            assert_eq!(meta.bg_mean_before, bg);
            assert_eq!(meta.bg_mean_after, bg);
            assert_eq!(meta.calib_mean_before, meta.calib_mean_after);
            assert_eq!(*m.waits.lock().unwrap(), vec![Duration::from_millis(50); 5]);
            drop(s);
            m.done();
        }
    }

    #[test]
    fn skip_force_and_disabled_calibration() {
        for (enabled, force, bg, expected) in [
            (true, false, 500, false),
            (false, false, 1000, false),
            (false, true, 500, true),
        ] {
            let m = Mock::default();
            m.initial();
            m.prepare(bg, [0, 0]);
            if expected {
                for status in [3, 3, 3, 3, 3, 1, 1, 3] {
                    m.query([0x40, 0x23], &[status], 10000);
                }
                m.frame(100);
                m.query([0x40, 0x24], &[0, 100], 10000);
            }
            m.active_background(200);
            m.command([0, 0x0b], 5000);
            let mut s = Sensor::open(m.clone()).unwrap();
            let (background, meta) = s.prepare(enabled, force).unwrap();
            assert_eq!(background, vec![200; 7800]);
            assert_eq!(meta.did_calibrate, expected);
            assert_eq!(meta.calibrate_requested, enabled || force);
            assert_eq!(meta.calib_attempts, if expected { 8 } else { 0 });
            assert_eq!(meta.bg_mean_before, bg);
            assert_eq!(meta.bg_mean_after, if expected { 100 } else { bg });
            s.stop().unwrap();
            drop(s);
            m.done();
        }
    }
    #[test]
    fn led_and_active_background_errors_stop() {
        for short_led in [true, false] {
            let m = Mock::default();
            m.initial();
            m.prepare(1000, [0, 0]);
            m.command([0x40, 0x31], 5000);
            if short_led {
                m.steps.lock().unwrap().back_mut().unwrap().actual = Some(1);
            } else {
                m.frame(0x4000);
            }
            m.command([0, 0x0b], 5000);
            let mut s = Sensor::open(m.clone()).unwrap();
            assert!(s.prepare(false, false).is_err());
            drop(s);
            m.done();
        }
    }

    #[test]
    fn short_transfers_and_bad_status() {
        let m = Mock::default();
        m.initial();
        m.steps.lock().unwrap().front_mut().unwrap().actual = Some(1);
        assert!(matches!(
            Sensor::open(m),
            Err(UsbError::ShortTransfer { .. })
        ));
        let m = Mock::default();
        m.initial();
        m.prepare(1000, [0, 0]);
        m.query([0x40, 0x23], &[0xaf], 10000);
        let mut s = Sensor::open(m.clone()).unwrap();
        let error = s.prepare(true, false).unwrap_err().to_string();
        assert!(
            error.contains("unexpected calibration status 0xaf"),
            "{error}"
        );
        drop(s);
        m.done();
    }
    #[test]
    fn frame_rotation_and_interrupt_cleanup() {
        let m = Mock::default();
        m.initial();
        m.prepare(1000, [0, 0]);
        m.command([0x40, 0x31], 5000);
        m.command([0, 9], 2000);
        let raw: Vec<u8> = (0u16..7800).flat_map(u16::to_le_bytes).collect();
        m.add(0x82, raw, 2000);
        m.command([0, 0x0b], 5000);
        let mut s = Sensor::open(m.clone()).unwrap();
        let (bg, _) = s.prepare(false, false).unwrap();
        assert_eq!((bg[0], bg[1], bg[150]), (0, 52, 1));
        s.transport.cancel = true;
        assert!(matches!(s.capture(), Err(UsbError::Interrupted)));
        drop(s);
        m.done();
    }
}
