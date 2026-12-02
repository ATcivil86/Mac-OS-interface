//! Driver information for the PnP device associated with an audio endpoint.
use comum::windows::Win32::Devices::DeviceAndDriverInstallation::*;
use comum::windows::Win32::Devices::FunctionDiscovery::PKEY_Device_InstanceId;
use comum::windows::Win32::Devices::Properties::*;
use comum::windows::Win32::Foundation::{FILETIME, SYSTEMTIME};
use comum::windows::Win32::Media::Audio::{IDeviceTopology, IMMDevice};
use comum::windows::Win32::System::Com::{CoTaskMemFree, CLSCTX_ALL, STGM_READ};
use comum::windows::Win32::System::Time::FileTimeToSystemTime;
use comum::{from_w, pc, wz};

pub(super) struct Driver {
    pub provider: String,
    pub version: String,
    pub date: String,
}

fn property(node: u32, key: &DEVPROPKEY, expected: DEVPROPTYPE) -> Option<Vec<u8>> {
    let mut buffer = vec![0; 1024];
    let mut len = buffer.len() as u32;
    let mut kind = DEVPROPTYPE(0);
    let status = unsafe {
        CM_Get_DevNode_PropertyW(node, key, &mut kind, Some(buffer.as_mut_ptr()), &mut len, 0)
    };
    if status != CR_SUCCESS || kind != expected || len as usize > buffer.len() {
        return None;
    }
    buffer.truncate(len as usize);
    Some(buffer)
}

fn string(node: u32, key: &DEVPROPKEY) -> String {
    let Some(bytes) = property(node, key, DEVPROP_TYPE_STRING) else {
        return String::new();
    };
    let units: Vec<_> = bytes
        .chunks_exact(2)
        .map(|pair| u16::from_le_bytes([pair[0], pair[1]]))
        .take_while(|unit| *unit != 0)
        .collect();
    String::from_utf16_lossy(&units)
}

fn attached_instance(device: &IMMDevice) -> Option<String> {
    let path = unsafe {
        let topology = device.Activate::<IDeviceTopology>(CLSCTX_ALL, None).ok()?;
        let interface = topology
            .GetConnector(0)
            .ok()?
            .GetDeviceIdConnectedTo()
            .ok()?;
        if interface.is_null() {
            return None;
        }
        let path = from_w(interface.as_wide());
        CoTaskMemFree(Some(interface.0.cast()));
        path
    };
    // The topology ID has a Core Audio prefix in front of the PnP interface path.
    let path = &path[path.find(r"\\?\")?..];
    let mut buffer = [0u16; 512];
    let mut size = (buffer.len() * 2) as u32;
    let mut kind = DEVPROPTYPE(0);
    let status = unsafe {
        CM_Get_Device_Interface_PropertyW(
            pc(&wz(path)),
            &DEVPKEY_Device_InstanceId,
            &mut kind,
            Some(buffer.as_mut_ptr().cast()),
            &mut size,
            0,
        )
    };
    (status == CR_SUCCESS && kind == DEVPROP_TYPE_STRING).then(|| from_w(&buffer))
}

pub(super) fn driver(device: &IMMDevice) -> Option<Driver> {
    let instance = attached_instance(device).or_else(|| unsafe {
        Some(
            device
                .OpenPropertyStore(STGM_READ)
                .ok()?
                .GetValue(&PKEY_Device_InstanceId)
                .ok()?
                .to_string(),
        )
    })?;
    if instance.trim().is_empty() {
        return None;
    }
    let mut node = 0;
    if unsafe { CM_Locate_DevNodeW(&mut node, pc(&wz(&instance)), CM_LOCATE_DEVNODE_NORMAL) }
        != CR_SUCCESS
    {
        return None;
    }
    if instance.to_ascii_uppercase().starts_with(r"SWD\MMDEVAPI\") {
        let mut parent = 0;
        if unsafe { CM_Get_Parent(&mut parent, node, 0) } != CR_SUCCESS {
            return None;
        }
        node = parent;
    }
    let provider = string(node, &DEVPKEY_Device_DriverProvider);
    let version = string(node, &DEVPKEY_Device_DriverVersion);
    let date = property(node, &DEVPKEY_Device_DriverDate, DEVPROP_TYPE_FILETIME)
        .and_then(|bytes| {
            let file = FILETIME {
                dwLowDateTime: u32::from_le_bytes(bytes.get(..4)?.try_into().ok()?),
                dwHighDateTime: u32::from_le_bytes(bytes.get(4..8)?.try_into().ok()?),
            };
            let mut time = SYSTEMTIME::default();
            unsafe { FileTimeToSystemTime(&file, &mut time) }.ok()?;
            Some(format!(
                "{:02}.{:02}.{}",
                time.wDay, time.wMonth, time.wYear
            ))
        })
        .unwrap_or_default();
    (!provider.is_empty() || !version.is_empty() || !date.is_empty()).then_some(Driver {
        provider,
        version,
        date,
    })
}
