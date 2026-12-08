//! Minimal synchronous libusb binding. Never detaches kernel drivers or resets USB.
use std::ffi::{c_int, c_uint, c_void};
use std::ptr::{self, NonNull};

use crate::protocol::ElanTransport;

#[derive(Debug)]
pub enum UsbError {
    PermissionDenied {
        bus: u8,
        address: u8,
    },
    DeviceCount(usize),
    Libusb {
        operation: &'static str,
        code: i32,
    },
    ShortTransfer {
        endpoint: u8,
        expected: usize,
        actual: usize,
    },
    Protocol(&'static str),
    CalibrationStatus(u8),
    CalibrationExhausted {
        attempts: u16,
        saw_busy: bool,
        last_status: u8,
    },
    Interrupted,
}
impl std::fmt::Display for UsbError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::PermissionDenied { bus, address } => write!(
                f,
                "USB permission denied. Grant only this device node:\n  sudo setfacl -m u:$USER:rw /dev/bus/usb/{bus:03}/{address:03}\nDo not run the capture tool under sudo."
            ),
            Self::DeviceCount(n) => {
                write!(f, "expected exactly one ELAN 04f3:0c4d device, found {n}")
            }
            Self::Libusb { operation, code } => write!(f, "libusb {operation} failed ({code})"),
            Self::ShortTransfer {
                endpoint,
                expected,
                actual,
            } => write!(
                f,
                "short bulk transfer on {endpoint:#04x}: expected {expected}, got {actual}"
            ),
            Self::Protocol(reason) => write!(f, "ELAN protocol: {reason}"),
            Self::CalibrationStatus(status) => {
                write!(
                    f,
                    "ELAN protocol: unexpected calibration status {status:#04x}"
                )
            }
            Self::CalibrationExhausted {
                attempts,
                saw_busy,
                last_status,
            } => write!(
                f,
                "ELAN protocol: calibration exhausted attempts={attempts}, saw_busy={saw_busy}, last_status={last_status:#04x}"
            ),
            Self::Interrupted => write!(f, "interrupted"),
        }
    }
}
impl std::error::Error for UsbError {}
pub type Result<T> = std::result::Result<T, UsbError>;

#[repr(C)]
#[derive(Default)]
struct DeviceDescriptor {
    length: u8,
    descriptor_type: u8,
    usb: u16,
    class: u8,
    subclass: u8,
    protocol: u8,
    max_packet_size: u8,
    vendor: u16,
    product: u16,
    device: u16,
    manufacturer: u8,
    product_string: u8,
    serial: u8,
    configurations: u8,
}
unsafe extern "C" {
    fn libusb_init(context: *mut *mut c_void) -> c_int;
    fn libusb_exit(context: *mut c_void);
    fn libusb_get_device_list(context: *mut c_void, list: *mut *mut *mut c_void) -> isize;
    fn libusb_free_device_list(list: *mut *mut c_void, unref: c_int);
    fn libusb_get_device_descriptor(device: *mut c_void, desc: *mut DeviceDescriptor) -> c_int;
    fn libusb_get_bus_number(device: *mut c_void) -> u8;
    fn libusb_get_device_address(device: *mut c_void) -> u8;
    fn libusb_open(device: *mut c_void, handle: *mut *mut c_void) -> c_int;
    fn libusb_close(handle: *mut c_void);
    fn libusb_claim_interface(handle: *mut c_void, interface: c_int) -> c_int;
    fn libusb_release_interface(handle: *mut c_void, interface: c_int) -> c_int;
    fn libusb_set_interface_alt_setting(handle: *mut c_void, interface: c_int, alt: c_int)
    -> c_int;
    fn libusb_bulk_transfer(
        handle: *mut c_void,
        endpoint: u8,
        data: *mut u8,
        length: c_int,
        transferred: *mut c_int,
        timeout: c_uint,
    ) -> c_int;
}
fn check(operation: &'static str, code: i32) -> Result<()> {
    if code < 0 {
        Err(UsbError::Libusb { operation, code })
    } else {
        Ok(())
    }
}

pub struct LibusbContext(NonNull<c_void>);
impl LibusbContext {
    pub fn new() -> Result<Self> {
        let mut context = ptr::null_mut();
        // SAFETY: libusb writes an owned context; exit is paired in Drop.
        check("init", unsafe { libusb_init(&mut context) })?;
        Ok(Self(
            NonNull::new(context).ok_or(UsbError::Protocol("null libusb context"))?,
        ))
    }
    pub fn open_elan(&self) -> Result<ElanDevice<'_>> {
        let mut list = ptr::null_mut();
        // SAFETY: context lives for this call and the returned device's lifetime.
        let count = unsafe { libusb_get_device_list(self.0.as_ptr(), &mut list) };
        if count < 0 {
            return Err(UsbError::Libusb {
                operation: "get_device_list",
                code: count as i32,
            });
        }
        struct List(*mut *mut c_void);
        impl Drop for List {
            fn drop(&mut self) {
                // SAFETY: owned list from libusb_get_device_list, freed exactly once.
                unsafe { libusb_free_device_list(self.0, 1) };
            }
        }
        let list = List(list);
        let mut matches = Vec::new();
        for index in 0..count as usize {
            // SAFETY: list contains count live device pointers until List is dropped.
            let device = unsafe { *list.0.add(index) };
            let mut desc = DeviceDescriptor::default();
            // SAFETY: descriptor layout matches libusb_device_descriptor.
            check("get_device_descriptor", unsafe {
                libusb_get_device_descriptor(device, &mut desc)
            })?;
            if desc.vendor == 0x04f3 && desc.product == 0x0c4d {
                matches.push(device);
            }
        }
        if matches.len() != 1 {
            return Err(UsbError::DeviceCount(matches.len()));
        }
        let device = matches[0];
        let mut handle = ptr::null_mut();
        // SAFETY: device is referenced by list; open takes its own reference on success.
        let code = unsafe { libusb_open(device, &mut handle) };
        if code == -3 {
            // SAFETY: device remains referenced by list.
            return Err(UsbError::PermissionDenied {
                bus: unsafe { libusb_get_bus_number(device) },
                address: unsafe { libusb_get_device_address(device) },
            });
        }
        check("open", code)?;
        let mut opened = ElanDevice {
            handle: NonNull::new(handle).ok_or(UsbError::Protocol("null USB handle"))?,
            _context: self,
            claimed: false,
        };
        // SAFETY: handle is open; no auto-detach or system driver changes.
        check("claim interface 0 (is fprintd using the sensor?)", unsafe {
            libusb_claim_interface(opened.handle.as_ptr(), 0)
        })?;
        opened.claimed = true;
        // SAFETY: interface 0 has been claimed.
        check("select altsetting 0", unsafe {
            libusb_set_interface_alt_setting(opened.handle.as_ptr(), 0, 0)
        })?;
        Ok(opened)
    }
}
impl Drop for LibusbContext {
    fn drop(&mut self) {
        // SAFETY: lifetime borrow prevents any devices outliving the context.
        unsafe { libusb_exit(self.0.as_ptr()) };
    }
}

pub struct ElanDevice<'a> {
    handle: NonNull<c_void>,
    _context: &'a LibusbContext,
    claimed: bool,
}
impl ElanTransport for ElanDevice<'_> {
    fn bulk(&mut self, endpoint: u8, data: &mut [u8], timeout_ms: u32) -> Result<usize> {
        let length =
            c_int::try_from(data.len()).map_err(|_| UsbError::Protocol("transfer too large"))?;
        let mut actual = 0;
        // SAFETY: mutable buffer spans length bytes and handle is open/claimed.
        let code = unsafe {
            libusb_bulk_transfer(
                self.handle.as_ptr(),
                endpoint,
                data.as_mut_ptr(),
                length,
                &mut actual,
                timeout_ms,
            )
        };
        if code == -10 && crate::interrupted() {
            return Err(UsbError::Interrupted);
        }
        check("bulk transfer", code)?;
        Ok(actual as usize)
    }
    fn interrupted(&self) -> bool {
        crate::interrupted()
    }
}
impl Drop for ElanDevice<'_> {
    fn drop(&mut self) {
        // SAFETY: handle is owned, open, and closed exactly once; release only if claimed.
        unsafe {
            if self.claimed {
                libusb_release_interface(self.handle.as_ptr(), 0);
            }
            libusb_close(self.handle.as_ptr());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn permission_message_and_descriptor_layout() {
        let msg = UsbError::PermissionDenied { bus: 1, address: 9 }.to_string();
        assert!(msg.contains("sudo setfacl -m u:$USER:rw /dev/bus/usb/001/009"));
        assert!(msg.contains("Do not run the capture tool under sudo"));
        assert_eq!(std::mem::size_of::<DeviceDescriptor>(), 18);
        assert_eq!(std::mem::offset_of!(DeviceDescriptor, vendor), 8);
    }
}
