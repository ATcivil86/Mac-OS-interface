//! Read and validate the endpoint's shared audio format.
use comum::windows::Win32::Foundation::S_OK;
use comum::windows::Win32::Media::Audio::*;
use comum::windows::Win32::System::Com::*;
use comum::windows::Win32::System::Variant::VT_BLOB;

use crate::sistema;

#[derive(Clone, Copy)]
#[repr(align(4))]
pub(super) struct DeviceFormat([u8; 40]);

impl DeviceFormat {
    pub fn read(device: &IMMDevice) -> Option<Self> {
        unsafe {
            let store = device.OpenPropertyStore(STGM_READ).ok()?;
            let value = store.GetValue(&PKEY_AudioEngine_DeviceFormat).ok()?;
            let property = value.as_raw().Anonymous.Anonymous;
            if property.vt != VT_BLOB.0 {
                return None;
            }
            let blob = property.Anonymous.blob;
            if blob.pBlobData.is_null() || blob.cbSize < 16 {
                return None;
            }
            let mut format = Self([0; 40]);
            let len = blob.cbSize.min(40) as usize;
            format.0[..len].copy_from_slice(std::slice::from_raw_parts(blob.pBlobData, len));
            if format.word(16) as usize + 18 > len && (len != 16 || format.word(0) != 1) {
                return None;
            }
            (format.word(2) > 0 && format.rate() > 0 && format.word(14) > 0).then_some(format)
        }
    }

    fn word(&self, offset: usize) -> u16 {
        u16::from_le_bytes([self.0[offset], self.0[offset + 1]])
    }

    pub fn rate(&self) -> u32 {
        u32::from_le_bytes(self.0[4..8].try_into().unwrap())
    }

    pub fn channels(&self) -> u16 {
        self.word(2)
    }

    pub fn key(&self) -> (u32, u16) {
        (self.rate(), self.channels())
    }

    pub fn description(&self) -> String {
        let container = self.word(14);
        let valid = self.word(18);
        let bits =
            if self.word(0) == 0xfffe && self.word(16) >= 22 && (1..=container).contains(&valid) {
                valid
            } else {
                container
            };
        format!("{} × {} bit · {} Hz", self.word(2), bits, self.rate())
    }

    fn with_layout(mut self, rate: u32, channels: u16) -> Self {
        if channels != self.channels() {
            self.0[2..4].copy_from_slice(&channels.to_le_bytes());
            let block_align = channels * self.word(14).div_ceil(8);
            self.0[12..14].copy_from_slice(&block_align.to_le_bytes());
            if self.word(0) == 0xfffe {
                self.0[20..24].copy_from_slice(&channel_mask(channels).to_le_bytes());
            }
        }
        self.0[4..8].copy_from_slice(&rate.to_le_bytes());
        let byte_rate = rate * u32::from(self.word(12));
        self.0[8..12].copy_from_slice(&byte_rate.to_le_bytes());
        self
    }

    pub fn choices(self, device: &IMMDevice, output: bool) -> Vec<Self> {
        let mut choices = vec![self];
        let tag = self.word(0);
        let linear = matches!(tag, 1 | 3)
            || tag == 0xfffe
                && matches!(self.word(24), 1 | 3)
                && self.0[26..40] == [0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71];
        if !linear {
            return choices;
        }
        let Ok(client) = (unsafe { device.Activate::<IAudioClient>(CLSCTX_ALL, None) }) else {
            return choices;
        };
        let current_channels = [self.channels()];
        let channels: &[u16] = if output && matches!(self.channels(), 1 | 2) {
            &[1, 2]
        } else {
            &current_channels
        };
        let mut rates = vec![
            32000,
            44100,
            48000,
            88200,
            96000,
            176400,
            192000,
            self.rate(),
        ];
        rates.sort_unstable();
        rates.dedup();
        for rate in rates {
            for &channels in channels {
                if (rate, channels) == self.key() {
                    continue;
                }
                let candidate = self.with_layout(rate, channels);
                if candidate
                    .is_supported(&client, rate == self.rate() && channels != self.channels())
                {
                    choices.push(candidate);
                }
            }
        }
        choices.sort_by_key(Self::key);
        choices
    }

    fn is_supported(&self, client: &IAudioClient, check_shared: bool) -> bool {
        unsafe {
            let format = self.0.as_ptr().cast();
            if client.IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, format, None) == S_OK {
                return true;
            }
            if !check_shared {
                return false;
            }
            let mut closest = std::ptr::null_mut();
            let result =
                client.IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, format, Some(&mut closest));
            CoTaskMemFree(Some(closest.cast()));
            result == S_OK
        }
    }

    pub fn apply(mut self, id: &str, device: &IMMDevice) -> bool {
        unsafe {
            let Ok(client) = device.Activate::<IAudioClient>(CLSCTX_ALL, None) else {
                return false;
            };
            let Ok(mix) = client.GetMixFormat() else {
                return false;
            };
            if mix.is_null() {
                return false;
            }
            if Self::read(device).is_some_and(|current| current.channels() != self.channels()) {
                (*mix).nChannels = self.channels();
                (*mix).nBlockAlign = self.channels() * (*mix).wBitsPerSample.div_ceil(8);
                if (*mix).wFormatTag == 0xfffe && (*mix).cbSize >= 22 {
                    (*mix.cast::<WAVEFORMATEXTENSIBLE>()).dwChannelMask =
                        channel_mask(self.channels());
                }
            }
            (*mix).nSamplesPerSec = self.rate();
            (*mix).nAvgBytesPerSec = self.rate() * u32::from((*mix).nBlockAlign);
            let success = sistema::set_audio_format(id, self.0.as_mut_ptr().cast(), mix);
            CoTaskMemFree(Some(mix.cast()));
            success && Self::read(device).is_some_and(|format| format.key() == self.key())
        }
    }
}

fn channel_mask(channels: u16) -> u32 {
    match channels {
        1 => 0x4, // front center
        2 => 0x3, // front left and right
        _ => 0,
    }
}
