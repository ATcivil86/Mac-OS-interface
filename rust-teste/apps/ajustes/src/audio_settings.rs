//! Controles de áudio do painel Som.
use std::cell::RefCell;
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::ptr::null;
use std::rc::{Rc, Weak};

use comum::windows::core::*;
use comum::windows::Win32::Foundation::*;
use comum::windows::Win32::Media::Audio::Endpoints::IAudioMeterInformation;
use comum::windows::Win32::Media::Audio::*;
use comum::windows::Win32::System::Com::*;
use comum::windows::Win32::System::Registry::*;
use comum::windows::Win32::System::Threading::*;
use comum::*;

use crate::modelo::*;
use crate::paginas::*;
use crate::sistema as sys;
use crate::{open_uri, rebuild, shell_open, text};

fn endpoint(flow: EDataFlow) -> Option<IMMDevice> {
    unsafe {
        sys::enumerator()?
            .GetDefaultAudioEndpoint(flow, eConsole)
            .ok()
    }
}

fn channels() -> Option<(f32, f32)> {
    let volume = sys::endpoint_volume(eRender)?;
    unsafe {
        if volume.GetChannelCount().ok()? != 2 {
            return None;
        }
        Some((
            volume.GetChannelVolumeLevelScalar(0).ok()?,
            volume.GetChannelVolumeLevelScalar(1).ok()?,
        ))
    }
}

fn balance() -> f32 {
    let Some((left, right)) = channels() else {
        return 0.0;
    };
    let peak = left.max(right);
    if peak > 0.0 {
        (right - left) / peak
    } else {
        0.0
    }
}

fn set_balance(balance: f32) {
    let Some(volume) = sys::endpoint_volume(eRender) else {
        return;
    };
    unsafe {
        if volume.GetChannelCount().ok() != Some(2) {
            return;
        }
        let (Ok(left), Ok(right)) = (
            volume.GetChannelVolumeLevelScalar(0),
            volume.GetChannelVolumeLevelScalar(1),
        ) else {
            return;
        };
        let peak = left.max(right);
        let balance = balance.clamp(-1.0, 1.0);
        if volume
            .SetChannelVolumeLevelScalar(0, peak * (1.0 - balance.max(0.0)), null())
            .is_ok()
            && volume
                .SetChannelVolumeLevelScalar(1, peak * (1.0 + balance.min(0.0)), null())
                .is_err()
        {
            let _ = volume.SetChannelVolumeLevelScalar(0, left, null());
        }
    }
}

struct Meter {
    client: IAudioClient,
    capture: IAudioCaptureClient,
    meter: IAudioMeterInformation,
}

impl Meter {
    fn start(device: &IMMDevice) -> Option<Self> {
        unsafe {
            let meter = device
                .Activate::<IAudioMeterInformation>(CLSCTX_ALL, None)
                .ok()?;
            let client = device.Activate::<IAudioClient>(CLSCTX_ALL, None).ok()?;
            let format = client.GetMixFormat().ok()?;
            let result = client.Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2_000_000, 0, format, None);
            CoTaskMemFree(Some(format.cast()));
            result.ok()?;
            let capture = client.GetService::<IAudioCaptureClient>().ok()?;
            client.Start().ok()?;
            Some(Self {
                client,
                capture,
                meter,
            })
        }
    }

    fn peak(&self) -> Option<f32> {
        unsafe {
            for _ in 0..32 {
                if self.capture.GetNextPacketSize().ok()? == 0 {
                    break;
                }
                let (mut data, mut frames, mut flags) = (std::ptr::null_mut(), 0, 0);
                self.capture
                    .GetBuffer(&mut data, &mut frames, &mut flags, None, None)
                    .ok()?;
                self.capture.ReleaseBuffer(frames).ok()?;
            }
            self.meter.GetPeakValue().ok()
        }
    }
}

impl Drop for Meter {
    fn drop(&mut self) {
        let _ = unsafe { self.client.Stop() };
    }
}

pub(super) fn input_meter() -> Row {
    // O cliente só vive enquanto esta linha estiver na página de entrada.
    thread_local! {
        static LAST_METER: RefCell<(String, Weak<Meter>)> = RefCell::new((String::new(), Weak::new()));
    }
    let meter = endpoint(eCapture).and_then(|device| {
        let id = unsafe {
            let p = device.GetId().ok()?;
            let id = from_w(p.as_wide());
            CoTaskMemFree(Some(p.0.cast()));
            id
        };
        LAST_METER.with(|cache| {
            let mut cache = cache.borrow_mut();
            if cache.0 == id {
                if let Some(meter) = cache.1.upgrade() {
                    return Some(meter);
                }
            }
            let meter = Rc::new(Meter::start(&device)?);
            *cache = (id, Rc::downgrade(&meter));
            Some(meter)
        })
    });
    custom(38.0, move |c, rr| unsafe {
        text(
            c,
            "Nível de entrada",
            rf(rr.left + 10.0, rr.top, rr.right - 10.0, rr.bottom),
            &c.body,
            c.text,
        );
        let left = rr.right - 180.0;
        let center = (rr.top + rr.bottom) / 2.0;
        if let Some(peak) = meter.as_deref().and_then(Meter::peak) {
            let active = (peak.clamp(0.0, 1.0).sqrt() * 20.0).ceil() as usize;
            for i in 0..20 {
                let x = left + i as f32 * 8.0;
                fill_rr(
                    c,
                    rf(x, center - 5.0, x + 5.0, center + 5.0),
                    2.0,
                    if i < active { c.accent } else { c.line },
                );
            }
        } else {
            text(
                c,
                "Indisponível",
                rf(left, rr.top, rr.right - 10.0, rr.bottom),
                &c.note,
                c.text2,
            );
        }
    })
}

pub(super) fn level_slider(output: bool) -> Row {
    let (label, get, set): (&str, fn() -> f32, fn(f32)) = if output {
        ("Volume de saída", sys::volume, sys::set_volume)
    } else {
        (
            "Volume de entrada",
            sys::input_volume,
            sys::set_input_volume,
        )
    };
    slider(
        label,
        0.0,
        1.0,
        get,
        set,
        &g1(if output { 0xE993 } else { 0xE720 }),
        &g1(if output { 0xE995 } else { 0xE720 }),
    )
}

pub(super) fn percent(volume: f32) -> String {
    format!("{:.0}%", volume.clamp(0.0, 1.0) * 100.0)
}

pub(super) fn output_rows() -> Vec<Row> {
    let mut rows = vec![
        level_slider(true),
        value("Volume atual", || percent(sys::volume())),
        toggle("Mudo", sys::muted, sys::set_muted, ""),
    ];
    if channels().is_some() {
        rows.push(slider("Balanço", -1.0, 1.0, balance, set_balance, "L", "R"));
    }
    rows.push(button(
        "Teste de saída",
        "Testar",
        || {
            let _ = unsafe { PlaySoundW(w!("SystemAsterisk"), None, SND_ALIAS | SND_ASYNC) };
        },
        "",
    ));
    rows
}

fn sessions() -> Vec<(
    IAudioSessionControl,
    IAudioSessionControl2,
    ISimpleAudioVolume,
)> {
    let mut rows = Vec::new();
    unsafe {
        let Some(device) = endpoint(eRender) else {
            return rows;
        };
        let Ok(manager) = device.Activate::<IAudioSessionManager2>(CLSCTX_ALL, None) else {
            return rows;
        };
        let Ok(list) = manager.GetSessionEnumerator() else {
            return rows;
        };
        for i in 0..list.GetCount().unwrap_or(0) {
            let Ok(control) = list.GetSession(i) else {
                continue;
            };
            if control.GetState().unwrap_or(AudioSessionStateExpired) == AudioSessionStateExpired {
                continue;
            }
            let (Ok(details), Ok(volume)) = (
                control.cast::<IAudioSessionControl2>(),
                control.cast::<ISimpleAudioVolume>(),
            ) else {
                continue;
            };
            rows.push((control, details, volume));
        }
    }
    rows
}

fn executable(pid: u32) -> Option<String> {
    unsafe {
        let process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid).ok()?;
        let mut path = [0u16; 1024];
        let mut length = path.len() as u32;
        let result = QueryFullProcessImageNameW(
            process,
            PROCESS_NAME_WIN32,
            PWSTR(path.as_mut_ptr()),
            &mut length,
        );
        let _ = CloseHandle(process);
        result.ok()?;
        Some(String::from_utf16_lossy(&path[..length as usize]))
    }
}

fn system_volume() -> Option<ISimpleAudioVolume> {
    unsafe {
        sessions()
            .into_iter()
            .find(|(_, details, _)| details.IsSystemSoundsSession() == S_OK)
            .map(|(_, _, volume)| volume)
    }
}

const ALERT_KEY: &str = r"AppEvents\Schemes\Apps\.Default\.Default\.Current";

fn alert_file() -> String {
    sys::reg_str(HKEY_CURRENT_USER, ALERT_KEY, "")
}

fn alert_files() -> Vec<PathBuf> {
    let Some(windows) = std::env::var_os("WINDIR") else {
        return Vec::new();
    };
    let Ok(files) = std::fs::read_dir(PathBuf::from(windows).join("Media")) else {
        return Vec::new();
    };
    let mut files: Vec<_> = files
        .filter_map(|entry| entry.ok())
        .map(|entry| entry.path())
        .filter(|path| {
            path.is_file()
                && path
                    .extension()
                    .and_then(|ext| ext.to_str())
                    .is_some_and(|ext| ext.eq_ignore_ascii_case("wav"))
        })
        .collect();
    files.sort();
    files
}

fn preview_alert(path: &str) {
    if !path.is_empty() {
        unsafe {
            let _ = PlaySoundW(
                pc(&wz(path)),
                None,
                SND_FILENAME | SND_ASYNC | SND_SYSTEM | SND_NODEFAULT,
            );
        }
    }
}

pub(super) fn effects() -> Group {
    let current = alert_file();
    let mut files: Vec<_> = alert_files()
        .into_iter()
        .map(|p| p.to_string_lossy().into_owned())
        .collect();
    if !current.is_empty() && !files.iter().any(|p| p.eq_ignore_ascii_case(&current)) {
        files.insert(0, current);
    }
    files.insert(0, String::new());
    let mut labels: Vec<_> = files
        .iter()
        .map(|path| {
            Path::new(path)
                .file_stem()
                .and_then(|name| name.to_str())
                .unwrap_or(path)
                .to_owned()
        })
        .collect();
    labels[0] = "Nenhum".into();
    let lookup = files.clone();
    let mut rows = vec![
        popup_v(
            "Som de alerta",
            labels,
            move || {
                let current = alert_file();
                lookup
                    .iter()
                    .position(|p| p.eq_ignore_ascii_case(&current))
                    .unwrap_or(0) as i32
            },
            move |i| {
                if let Some(path) = files.get(i as usize) {
                    sys::reg_set_sz(HKEY_CURRENT_USER, ALERT_KEY, "", path);
                    preview_alert(path);
                }
            },
        ),
        button(
            "Som de alerta",
            "Ouvir",
            || preview_alert(&alert_file()),
            "",
        ),
    ];
    if let Some(volume) = system_volume() {
        let level = volume.clone();
        let update_level = volume.clone();
        let muted = volume.clone();
        rows.push(slider(
            "Volume dos alertas",
            0.0,
            1.0,
            move || unsafe { level.GetMasterVolume().unwrap_or(0.0) },
            move |level| unsafe {
                let _ = update_level.SetMasterVolume(level, null());
            },
            "",
            "",
        ));
        rows.push(toggle(
            "Sons do sistema",
            move || unsafe { muted.GetMute().is_ok_and(|value| !value.as_bool()) },
            move |on| unsafe {
                let _ = volume.SetMute(!on, null());
            },
            "",
        ));
    } else {
        rows.push(value_s("Volume dos alertas", "Indisponível"));
        rows.push(value_s("Sons do sistema", "Indisponível"));
    }
    rows.push(link(
        "Mais sons do sistema…",
        || {
            shell_open("control.exe", Some("mmsys.cpl,,2"));
        },
        0,
        0,
    ));
    g(rows, "Efeitos Sonoros", "")
}

pub(super) fn mixer() -> Page {
    let mut apps = BTreeMap::<String, (String, Vec<ISimpleAudioVolume>)>::new();
    for (control, details, volume) in sessions() {
        let (key, name) = unsafe {
            if details.IsSystemSoundsSession() == S_OK {
                ("\0".into(), "Sons do sistema".into())
            } else {
                let pid = details.GetProcessId().unwrap_or(0);
                let path = executable(pid);
                let display = control
                    .GetDisplayName()
                    .ok()
                    .map(|p| {
                        let name = from_w(p.as_wide());
                        CoTaskMemFree(Some(p.0.cast()));
                        name
                    })
                    .filter(|name| !name.is_empty() && !name.starts_with('@'));
                let name = display
                    .or_else(|| {
                        path.as_deref()
                            .and_then(|p| Path::new(p).file_stem())
                            .map(|p| p.to_string_lossy().into_owned())
                    })
                    .unwrap_or_else(|| format!("PID {pid}"));
                (
                    path.map(|p| p.to_lowercase())
                        .unwrap_or_else(|| format!("{pid}:{name}")),
                    name,
                )
            }
        };
        apps.entry(key)
            .or_insert_with(|| (name, Vec::new()))
            .1
            .push(volume);
    }
    let mut rows = Vec::new();
    for (_, (name, volumes)) in apps {
        let volumes = Rc::new(volumes);
        let read = volumes.clone();
        let write = volumes.clone();
        rows.push(slider(
            &name,
            0.0,
            1.0,
            move || {
                read.iter()
                    .filter_map(|v| unsafe { v.GetMasterVolume().ok() })
                    .fold(0.0, f32::max)
            },
            move |level| {
                for v in write.iter() {
                    unsafe {
                        let _ = v.SetMasterVolume(level, null());
                    }
                }
            },
            "",
            "",
        ));
        let read = volumes.clone();
        rows.push(toggle(
            "Mudo",
            move || {
                read.iter()
                    .all(|v| unsafe { v.GetMute().is_ok_and(|m| m.as_bool()) })
            },
            move |muted| {
                for v in volumes.iter() {
                    unsafe {
                        let _ = v.SetMute(muted, null());
                    }
                }
            },
            "",
        ));
    }
    if rows.is_empty() {
        rows.push(value_s("Nenhum aplicativo na saída atual", ""));
    }
    Page {
        groups: vec![
            g(rows, "Aplicativos", ""),
            plain(buttons(vec![
                ("Atualizar", f0(rebuild)),
                (
                    "Mixer do Windows…",
                    f0(|| open_uri("ms-settings:apps-volume")),
                ),
            ])),
        ],
        ..Default::default()
    }
}

pub(super) fn device_status(device: &sys::AudioDev) -> &'static str {
    if device.is_default {
        "Padrão"
    } else if device.state == DEVICE_STATE_ACTIVE {
        "Disponível"
    } else if device.state == DEVICE_STATE_DISABLED {
        "Desativado"
    } else {
        "Desconectado"
    }
}

pub(super) fn device_glyph(device: &sys::AudioDev, output: bool) -> u16 {
    if !output {
        0xE720
    } else if matches!(device.form, 3 | 5) {
        0xE7F6
    } else if device.form == 8 {
        0xE7F4
    } else {
        0xE995
    }
}

pub(super) fn devices() -> Page {
    let groups = [true, false]
        .into_iter()
        .map(|output| {
            let mut rows = Vec::new();
            for device in sys::all_audio_devices(output) {
                let status = device_status(&device);
                let glyph = device_glyph(&device, output);
                let uri = format!("ms-settings:sound-properties?endpointId={}", device.id);
                rows.push(link_v(
                    &device.name,
                    move || open_uri(&uri),
                    glyph,
                    C_GRAY,
                    move || status.into(),
                ));
            }
            if rows.is_empty() {
                rows.push(value_s("Nenhum dispositivo", ""));
            }
            g(
                rows,
                if output {
                    "Dispositivos de saída"
                } else {
                    "Dispositivos de entrada"
                },
                "",
            )
        })
        .collect();
    Page {
        groups,
        ..Default::default()
    }
}
