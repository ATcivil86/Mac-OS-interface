//! Short stereo test on the selected WASAPI endpoint.
use std::time::{Duration, Instant};

use comum::windows::Win32::Media::Audio::*;
use comum::windows::Win32::System::Com::*;

use super::device_by_id;

const RATE: u32 = 48_000;

fn sample(frame: u32, channel: u32) -> i16 {
    let segment = RATE * 45 / 100;
    let tone = RATE * 32 / 100;
    let elapsed = frame % segment;
    if elapsed >= tone || frame / segment != channel {
        return 0;
    }
    let fade = (RATE / 50) as f32;
    let envelope = (elapsed.min(tone - elapsed) as f32 / fade).min(1.0);
    let frequency = if channel == 0 { 525.0 } else { 660.0 };
    let phase = std::f32::consts::TAU * frequency * elapsed as f32 / RATE as f32;
    (phase.sin() * envelope * i16::MAX as f32 * 0.15) as i16
}

fn play(id: &str) -> Option<()> {
    let device = device_by_id(id)?;
    unsafe {
        let client = device.Activate::<IAudioClient>(CLSCTX_ALL, None).ok()?;
        let format = WAVEFORMATEX {
            wFormatTag: 1, // WAVE_FORMAT_PCM
            nChannels: 2,
            nSamplesPerSec: RATE,
            nAvgBytesPerSec: RATE * 4,
            nBlockAlign: 4,
            wBitsPerSample: 16,
            cbSize: 0,
        };
        client
            .Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                1_000_000,
                0,
                &format,
                None,
            )
            .ok()?;
        let render = client.GetService::<IAudioRenderClient>().ok()?;
        let capacity = client.GetBufferSize().ok()?;
        let total = RATE * 9 / 10;
        let mut written = 0;
        let deadline = Instant::now() + Duration::from_secs(3);
        while Instant::now() < deadline {
            let queued = client.GetCurrentPadding().ok()?;
            if written == total && queued == 0 {
                client.Stop().ok()?;
                return Some(());
            }
            let count = capacity.saturating_sub(queued).min(total - written);
            if count > 0 {
                let samples = render.GetBuffer(count).ok()?.cast::<i16>();
                for i in 0..count {
                    for channel in 0..2 {
                        samples
                            .add((i * 2 + channel) as usize)
                            .write(sample(written + i, channel));
                    }
                }
                render.ReleaseBuffer(count, 0).ok()?;
                if written == 0 {
                    client.Start().ok()?;
                }
                written += count;
            }
            std::thread::sleep(Duration::from_millis(12));
        }
        let _ = client.Stop();
        None
    }
}

pub(super) fn on_worker(id: &str) -> bool {
    unsafe {
        if CoInitializeEx(None, COINIT_MULTITHREADED).is_err() {
            return false;
        }
        let result = play(id).is_some();
        CoUninitialize();
        result
    }
}
