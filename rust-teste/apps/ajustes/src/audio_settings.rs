//! Controles de áudio do painel Som.
use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, HashSet};
use std::path::{Path, PathBuf};
use std::ptr::null;
use std::rc::{Rc, Weak};
use std::sync::atomic::{AtomicU8, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use comum::windows::core::*;
use comum::windows::Win32::Foundation::*;
use comum::windows::Win32::Graphics::Direct2D::*;
use comum::windows::Win32::Graphics::DirectWrite::{
    DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
};
use comum::windows::Win32::Media::Audio::Endpoints::{
    IAudioEndpointVolume, IAudioMeterInformation,
};
use comum::windows::Win32::Media::Audio::*;
use comum::windows::Win32::System::Com::*;
use comum::windows::Win32::System::Registry::*;
use comum::windows::Win32::System::Threading::*;
use comum::windows::Win32::UI::Shell::PropertiesSystem::{PSGetPropertyKeyFromName, PROPERTYKEY};
use comum::*;

use crate::modelo::*;
use crate::paginas::*;
use crate::sistema as sys;
use crate::{
    button_face, na_interface, open_uri, push, rebuild, redraw, shell_open, text, text_width, tile,
};

#[path = "audio_driver.rs"]
mod audio_driver;
#[path = "audio_format.rs"]
mod audio_format;
use audio_format::DeviceFormat;

#[path = "audio_test.rs"]
mod audio_test;

fn endpoint(flow: EDataFlow) -> Option<IMMDevice> {
    unsafe {
        sys::enumerator()?
            .GetDefaultAudioEndpoint(flow, eConsole)
            .ok()
    }
}

fn device_by_id(id: &str) -> Option<IMMDevice> {
    unsafe { sys::enumerator()?.GetDevice(pc(&wz(id))).ok() }
}

fn channels(volume: &IAudioEndpointVolume) -> Option<[f32; 2]> {
    unsafe {
        if volume.GetChannelCount().ok()? != 2 {
            return None;
        }
        Some([
            volume.GetChannelVolumeLevelScalar(0).ok()?,
            volume.GetChannelVolumeLevelScalar(1).ok()?,
        ])
    }
}

fn balance(volume: &IAudioEndpointVolume) -> f32 {
    let [left, right] = channels(volume).unwrap_or_default();
    let peak = left.max(right);
    if peak > 0.0 {
        (right - left) / peak
    } else {
        0.0
    }
}

fn set_balance(volume: &IAudioEndpointVolume, balance: f32) -> Option<bool> {
    unsafe {
        let master = volume.GetMasterVolumeLevelScalar().ok()?;
        let previous = channels(volume)?;
        let peak = previous[0].max(previous[1]);
        let balance = balance.clamp(-1.0, 1.0);
        let target = [
            peak * (1.0 - balance.max(0.0)),
            peak * (1.0 + balance.min(0.0)),
        ];
        let strong = usize::from(balance > 0.0);
        // Restore the louder side first so crossing center keeps one channel at full level.
        let applied = [strong, 1 - strong].into_iter().all(|i| {
            (previous[i] - target[i]).abs() < 0.001
                || volume
                    .SetChannelVolumeLevelScalar(i as u32, target[i], null())
                    .is_ok()
        });
        if applied
            && volume
                .GetMasterVolumeLevelScalar()
                .is_ok_and(|value| (value - master).abs() <= 0.01)
            && channels(volume).is_some_and(|levels| {
                levels
                    .into_iter()
                    .zip(target)
                    .all(|(value, expected)| (value - expected).abs() <= 0.04)
            })
        {
            return Some(true);
        }
        for (i, level) in previous.into_iter().enumerate() {
            let _ = volume.SetChannelVolumeLevelScalar(i as u32, level, null());
        }
        if volume
            .GetMasterVolumeLevelScalar()
            .is_ok_and(|value| (value - master).abs() > 0.001)
        {
            let _ = volume.SetMasterVolumeLevelScalar(master, null());
        }
        Some(false)
    }
}

thread_local! {
    static LINKED_CHANNELS: RefCell<HashSet<String>> = RefCell::new(HashSet::new());
}

fn balance_rows(id: &str, volume: &IAudioEndpointVolume) -> Vec<Row> {
    if channels(volume).is_none() {
        return Vec::new();
    }
    let linked = LINKED_CHANNELS.with(|devices| devices.borrow().contains(id));
    if linked {
        return vec![value_s("Balanço", "Canais independentes indisponiveis")];
    }
    let id = id.to_owned();
    let read = volume.clone();
    let write = volume.clone();
    let mut row = slider(
        "Balanço",
        -1.0,
        1.0,
        move || balance(&read),
        move |value| {
            if !LINKED_CHANNELS.with(|devices| devices.borrow().contains(&id))
                && set_balance(&write, value) == Some(false)
            {
                LINKED_CHANNELS.with(|devices| devices.borrow_mut().insert(id.clone()));
                // Rebuild after the slider callback, outside the active pointer handler.
                na_interface(Box::new(rebuild));
            }
        },
        "L",
        "R",
    );
    row.has_def = true;
    vec![row]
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

thread_local! {
    static LAST_METER: RefCell<(String, Weak<Meter>)> = RefCell::new((String::new(), Weak::new()));
}

fn discard_meter(id: &str) {
    LAST_METER.with(|entry| {
        let mut entry = entry.borrow_mut();
        if entry.0 == id {
            entry.1 = Weak::new();
        }
    });
}

fn capture_meter(device: Option<IMMDevice>) -> Option<Rc<Meter>> {
    device.and_then(|device| {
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
    })
}

fn input_meter(meter: Option<Rc<Meter>>) -> Row {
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

fn test_row(id: &str) -> Row {
    const IDLE: u8 = 0;
    const PLAYING: u8 = 1;
    const FAILED: u8 = 2;
    let id = id.to_owned();
    let status = Arc::new(AtomicU8::new(IDLE));
    let read = status.clone();
    let mut row = button(
        "Teste de saída",
        "Testar",
        move || {
            if status.swap(PLAYING, Ordering::Relaxed) == PLAYING {
                return;
            }
            let (id, status) = (id.clone(), status.clone());
            std::thread::spawn(move || {
                let result = audio_test::on_worker(&id);
                status.store(if result { IDLE } else { FAILED }, Ordering::Relaxed);
                na_interface(Box::new(redraw));
            });
            redraw();
        },
        "",
    );
    row.value = Some(Rc::new(move || match read.load(Ordering::Relaxed) {
        FAILED => "Falha no teste de audio".into(),
        _ => "Esquerda, depois direita".into(),
    }));
    row
}

pub(super) fn output_rows(device: &sys::AudioDev) -> Vec<Row> {
    let mut level = level_slider(true);
    level.value = Some(Rc::new(|| percent(sys::volume())));
    let mut rows = vec![level, toggle("Mudo", sys::muted, sys::set_muted, "")];
    if let Some(volume) = sys::endpoint_volume(eRender) {
        rows.extend(balance_rows(&device.id, &volume));
    }
    rows.push(test_row(&device.id));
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

fn application_name(path: &str) -> Option<String> {
    let store = property_store(path)?;
    unsafe {
        let mut key = PROPERTYKEY::default();
        PSGetPropertyKeyFromName(w!("System.FileDescription"), &mut key).ok()?;
        let description = store.GetValue(&key).ok()?.to_string();
        (!description.trim().is_empty()).then_some(description)
    }
}

fn application_icon(path: String) -> FDraw {
    let bitmap: RefCell<Option<(ID2D1RenderTarget, Option<ID2D1Bitmap>)>> = RefCell::new(None);
    Rc::new(move |c, rect| {
        let mut bitmap = bitmap.borrow_mut();
        if bitmap.as_ref().is_none_or(|(target, _)| target != &c.rt) {
            *bitmap = Some((c.rt.clone(), app2d::icon_bitmap_on(&c.rt, &path, false)));
        }
        if let Some((_, Some(icon))) = bitmap.as_ref() {
            unsafe {
                c.rt.DrawBitmap(
                    icon,
                    Some(&rect),
                    1.0,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                    None,
                );
            }
        } else {
            crate::tile(c, rect, 0xECAA, C_GRAY, "");
        }
    })
}

pub(super) fn mixer() -> Page {
    struct Application {
        name: String,
        path: Option<String>,
        volumes: Vec<ISimpleAudioVolume>,
    }

    let mut apps = BTreeMap::<String, Application>::new();
    for (control, details, volume) in sessions() {
        let system = unsafe { details.IsSystemSoundsSession() == S_OK };
        let pid = unsafe { details.GetProcessId().unwrap_or(0) };
        let path = if system { None } else { executable(pid) };
        let key = if system {
            String::new()
        } else {
            path.as_ref()
                .map(|p| p.to_lowercase())
                .unwrap_or_else(|| format!("PID {pid}"))
        };
        apps.entry(key)
            .or_insert_with(|| {
                let name = if system {
                    "Sons do sistema".into()
                } else {
                    let display = unsafe {
                        control
                            .GetDisplayName()
                            .ok()
                            .filter(|p| !p.is_null())
                            .map(|p| {
                                let name = from_w(p.as_wide());
                                CoTaskMemFree(Some(p.0.cast()));
                                name
                            })
                    }
                    .filter(|name| !name.trim().is_empty() && !name.starts_with('@'));
                    display
                        .or_else(|| path.as_deref().and_then(application_name))
                        .or_else(|| {
                            path.as_deref()
                                .and_then(|p| Path::new(p).file_stem())
                                .map(|name| name.to_string_lossy().into_owned())
                        })
                        .unwrap_or_else(|| format!("PID {pid}"))
                };
                Application {
                    name,
                    path,
                    volumes: Vec::new(),
                }
            })
            .volumes
            .push(volume);
    }
    let mut rows = Vec::new();
    for (key, app) in apps {
        let volumes = Rc::new(app.volumes);
        let read = volumes.clone();
        let write = volumes.clone();
        let mut row = slider(
            &app.name,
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
        );
        row.icon = if key.is_empty() { 0xE995 } else { 0xECAA };
        row.icon_color = if key.is_empty() { C_BLUE } else { C_GRAY };
        row.icon_draw = app.path.map(application_icon);
        let level = row.get_f.clone().unwrap();
        row.value = Some(Rc::new(move || percent(level())));
        let read = volumes.clone();
        row.get = Some(Rc::new(move || {
            read.iter()
                .all(|v| unsafe { v.GetMute().is_ok_and(|m| m.as_bool()) })
        }));
        row.set = Some(Rc::new(move |muted| {
            for v in volumes.iter() {
                unsafe {
                    let _ = v.SetMute(muted, null());
                }
            }
        }));
        rows.push(row);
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

#[allow(non_upper_case_globals)] // The Windows SDK uses PascalCase for these constants.
pub(super) fn device_glyph(device: &sys::AudioDev, output: bool) -> u16 {
    match device.form {
        Headphones | Headset => 0xE7F6,
        Handset => 0xE8EA,
        Microphone => 0xE720,
        DigitalAudioDisplayDevice => 0xE7F4,
        SPDIF | UnknownDigitalPassthrough | LineLevel => 0xE8D6,
        RemoteNetworkDevice => 0xE968,
        Speakers if output => 0xE7F5,
        _ if output => 0xE995,
        _ => 0xE720,
    }
}

pub(super) fn open_device(device: &sys::AudioDev, output: bool) {
    let device = device.clone();
    let title = device.name.clone();
    let failed = Rc::new(Cell::new(false));
    push(
        &title,
        Rc::new(move || device_page(&device, output, &failed)),
    );
}

fn device_header(device: &sys::AudioDev, output: bool, status: &str) -> Row {
    let glyph = device_glyph(device, output);
    let name = device.name.clone();
    let kind = if output { "Saída" } else { "Entrada" };
    let subtitle = if device.interface_name.is_empty() || device.interface_name == device.name {
        tr(kind)
    } else {
        format!("{} · {}", tr(kind), device.interface_name)
    };
    let status = status.to_owned();
    let active = device.state == DEVICE_STATE_ACTIVE && status != "Desconectado";
    let large_glyph = crate::format(
        &crate::pick_family(&["Segoe Fluent Icons", "Segoe MDL2 Assets"]),
        40.0,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_CENTER,
        false,
    );
    custom(108.0, move |c, rr| unsafe {
        let x = rr.left + 10.0;
        let right = rr.right - 10.0;
        let y = rr.top + 15.0;
        let mut icon_ctx = c.clone();
        icon_ctx.glyph = large_glyph.clone();
        tile(
            &icon_ctx,
            rf(x, y, x + 78.0, y + 78.0),
            glyph,
            if active { C_BLUE } else { C_GRAY },
            "",
        );
        text(
            c,
            &name,
            rf(x + 96.0, y + 4.0, right, y + 30.0),
            &c.title,
            c.text,
        );
        text(
            c,
            &subtitle,
            rf(x + 96.0, y + 32.0, right, y + 51.0),
            &c.note,
            c.text2,
        );
        fill_ellipse(
            c,
            pt(x + 100.0, y + 64.0),
            3.0,
            if active { c.accent } else { c.text3 },
        );
        text(
            c,
            &status,
            rf(x + 110.0, y + 55.0, right, y + 73.0),
            &c.note,
            c.text2,
        );
    })
}

fn microphone_test(meter: Option<Rc<Meter>>) -> Row {
    let Some(meter) = meter else {
        return value_s("Teste do microfone", "Indisponível");
    };
    const TIME: Duration = Duration::from_secs(5);
    #[derive(Clone, Copy, Default)]
    struct Measurement {
        started: Option<Instant>,
        peak: Option<f32>,
        attempted: bool,
    }
    let test = Rc::new(Cell::new(Measurement::default()));
    let draw_test = test.clone();
    let button_rect = |rr: RectF, width: f32| {
        rf(
            rr.right - 12.0 - width,
            rr.top + 13.0,
            rr.right - 12.0,
            rr.top + 39.0,
        )
    };
    let draw = custom(73.0, move |c, rr| unsafe {
        let mut state = draw_test.get();
        let mut progress = f32::from(state.attempted);
        if let Some(started) = state.started {
            if let Some(peak) = meter.peak() {
                state.peak = Some(state.peak.unwrap_or_default().max(peak));
            }
            progress = (started.elapsed().as_secs_f32() / TIME.as_secs_f32()).min(1.0);
            if progress >= 1.0 {
                state.started = None;
            }
            draw_test.set(state);
        }
        let label = if state.started.is_some() {
            "Parar"
        } else {
            "Iniciar teste"
        };
        let b = button_rect(rr, (text_width(label, &c.center) + 32.0).max(85.0));
        button_face(c, b, label);
        let x = rr.left + 12.0;
        let end = b.left - 10.0;
        text(
            c,
            "Teste do microfone",
            rf(x, rr.top + 9.0, end, rr.top + 33.0),
            &c.bold,
            c.text,
        );
        let message = if state.started.is_some() {
            tr("Fale no microfone por 5 segundos")
        } else if let Some(peak) = state.peak {
            format!("{}  {}", tr("Nível de pico"), percent(peak))
        } else if state.attempted {
            tr("Indisponível")
        } else {
            tr("Meça o nível da sua voz")
        };
        text(
            c,
            &message,
            rf(x, rr.top + 35.0, end, rr.top + 58.0),
            &c.note,
            c.text2,
        );
        if state.attempted {
            let right = rr.right - 12.0;
            fill_rr(c, rf(x, rr.top + 60.0, right, rr.top + 64.0), 2.0, c.line);
            if progress > 0.0 {
                fill_rr(
                    c,
                    rf(x, rr.top + 60.0, x + (right - x) * progress, rr.top + 64.0),
                    2.0,
                    c.accent,
                );
            }
        }
    });
    on_click_at(draw, move |p, rr| {
        let mut state = test.get();
        let label = if state.started.is_some() {
            "Parar"
        } else {
            "Iniciar teste"
        };
        let b = button_rect(
            rr,
            (text_width(label, &crate::fmt_center()) + 32.0).max(85.0),
        );
        if p.x < b.left || p.x > b.right || p.y < b.top || p.y > b.bottom {
            return;
        }
        if state.started.is_some() {
            state.started = None;
        } else {
            state = Measurement {
                started: Some(Instant::now()),
                peak: None,
                attempted: true,
            };
        }
        test.set(state);
        redraw();
    })
}

fn device_page(original: &sys::AudioDev, output: bool, failed: &Rc<Cell<bool>>) -> Page {
    let current = sys::listed_audio_devices(output)
        .into_iter()
        .find(|device| device.id == original.id);
    let device = current.as_ref().unwrap_or(original);
    let status = current
        .as_ref()
        .map(device_status)
        .unwrap_or("Desconectado");
    let mut groups = vec![plain(device_header(device, output, status))];
    let mut live_audio = false;
    let endpoint = current.as_ref().and_then(|device| device_by_id(&device.id));
    let active = device.state == DEVICE_STATE_ACTIVE;
    let uri = format!("ms-settings:sound-properties?endpointId={}", device.id);
    let mut advanced = Vec::new();
    if let Some(endpoint) = &endpoint {
        if let Some(format) = DeviceFormat::read(endpoint) {
            let choices = if active {
                format.choices(endpoint, output)
            } else {
                vec![format]
            };
            let row = if choices.len() > 1 {
                let descriptions = choices.iter().map(DeviceFormat::description).collect();
                let index = choices
                    .iter()
                    .position(|choice| choice.key() == format.key())
                    .unwrap_or_default();
                let id = device.id.clone();
                let endpoint = endpoint.clone();
                let failed = failed.clone();
                popup_v(
                    "Formato de áudio",
                    descriptions,
                    move || index as i32,
                    move |index| {
                        if let Some(choice) = choices.get(index as usize) {
                            if choice.key() != format.key() {
                                discard_meter(&id);
                                failed.set(!choice.apply(&id, &endpoint));
                            }
                        }
                    },
                )
            } else {
                value_s("Formato de áudio", &format.description())
            };
            groups.push(g0(vec![row]));
        }
        let effects = active.then(|| sys::audio_effects(&device.id)).flatten();
        if let Some(enabled) = effects {
            let id = device.id.clone();
            let failed = failed.clone();
            advanced.push(popup(
                "Melhorias de áudio",
                &["Desativado", "Efeitos padrão do dispositivo"],
                move || i32::from(enabled),
                move |index| {
                    if (index == 1) != enabled {
                        discard_meter(&id);
                        failed.set(!sys::set_audio_effects(&id, index == 1));
                    }
                },
            ));
        } else {
            let uri = uri.clone();
            advanced.push(link(
                "Melhorias de áudio no Windows",
                move || open_uri(&uri),
                0,
                0,
            ));
        }
    }
    if let Some(endpoint) = endpoint.filter(|_| device.state == DEVICE_STATE_ACTIVE) {
        if let Ok(volume) = unsafe { endpoint.Activate::<IAudioEndpointVolume>(CLSCTX_ALL, None) } {
            let read = volume.clone();
            let write = volume.clone();
            let mut level = slider(
                if output {
                    "Volume de saída"
                } else {
                    "Volume de entrada"
                },
                0.0,
                1.0,
                move || unsafe { read.GetMasterVolumeLevelScalar().unwrap_or_default() },
                move |level| unsafe {
                    let _ = write.SetMasterVolumeLevelScalar(level, null());
                },
                "",
                "",
            );
            if output {
                level.min_glyph = g1(0xE993);
                level.max_glyph = g1(0xE995);
            }
            let read = volume.clone();
            level.value = Some(Rc::new(move || {
                percent(unsafe { read.GetMasterVolumeLevelScalar().unwrap_or_default() })
            }));
            let read = volume.clone();
            let write = volume.clone();
            let mut rows = vec![
                level,
                toggle(
                    "Mudo",
                    move || unsafe { read.GetMute().is_ok_and(|value| value.as_bool()) },
                    move |mute| unsafe {
                        let _ = write.SetMute(mute, null());
                    },
                    "",
                ),
            ];
            if output {
                rows.extend(balance_rows(&device.id, &volume));
                rows.push(test_row(&device.id));
            }
            groups.push(g(rows, if output { "Saída" } else { "Entrada" }, ""));
        }
        if !output {
            let meter = capture_meter(Some(endpoint));
            live_audio = meter.is_some();
            groups.push(g(
                vec![input_meter(meter.clone()), microphone_test(meter)],
                "",
                "",
            ));
        }
        if !device.is_default {
            let id = device.id.clone();
            groups.push(g0(vec![button(
                "Dispositivo de audio",
                "Usar como padrao",
                move || {
                    sys::set_default_audio(&id);
                    rebuild();
                },
                "",
            )]));
        }
    }
    if output {
        let uri = uri.clone();
        advanced.push(link(
            "Som espacial no Windows",
            move || open_uri(&uri),
            0,
            0,
        ));
    }
    if failed.get() {
        advanced.push(value_s("O Windows não confirmou a alteração", ""));
    }
    advanced.push(link(
        "Propriedades no Windows:",
        move || open_uri(&uri),
        0,
        0,
    ));
    groups.push(g0(advanced));
    if let Some(driver) = current
        .as_ref()
        .and_then(|device| device_by_id(&device.id))
        .as_ref()
        .and_then(audio_driver::driver)
    {
        let rows: Vec<_> = [
            ("Fornecedor do driver", driver.provider),
            ("Versão do driver", driver.version),
            ("Data do driver", driver.date),
        ]
        .into_iter()
        .filter(|(_, value)| !value.is_empty())
        .map(|(label, value)| value_s(label, &value))
        .collect();
        groups.push(g(rows, "Driver", ""));
    }
    Page {
        groups,
        live_audio,
        ..Default::default()
    }
}

pub(super) fn default_input_meter() -> Row {
    input_meter(capture_meter(endpoint(eCapture)))
}

pub(super) fn devices() -> Page {
    let groups = [true, false]
        .into_iter()
        .map(|output| {
            let mut devices = sys::listed_audio_devices(output);
            devices.sort_by_key(|device| {
                (
                    !device.is_default,
                    device.state != DEVICE_STATE_ACTIVE,
                    device.name.to_lowercase(),
                )
            });
            let mut rows = Vec::new();
            for device in devices {
                let status = device_status(&device);
                let glyph = device_glyph(&device, output);
                let name = device.name.clone();
                let color = if device.state == DEVICE_STATE_ACTIVE {
                    C_BLUE
                } else {
                    C_GRAY
                };
                rows.push(link_v(
                    &name,
                    move || open_device(&device, output),
                    glyph,
                    color,
                    move || tr(status),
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
