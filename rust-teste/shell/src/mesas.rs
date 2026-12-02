//! mesas.cpp: as Mesas (áreas de trabalho virtuais do Windows) sem atalhos de teclado, pela interface interna do Explorer
//! (IVirtualDesktopManagerInternal, Windows 11 24H2/25H2). Antes de usar ela é conferida contra o registro (mesmo número e
//! mesmos IDs); se não bater, as funções devolvem false e quem chamou usa os atalhos (Win+Ctrl+setas/D/F4).
#![allow(dead_code, non_snake_case)]

use std::ffi::c_void;

use comum::windows::core::*;
use comum::windows::Win32::Foundation::*;
use comum::windows::Win32::System::Com::*;
use comum::windows::Win32::System::Registry::*;
use comum::windows::Win32::UI::Shell::Common::IObjectArray;
use comum::windows::Win32::UI::Shell::{IVirtualDesktopManager, VirtualDesktopManager};

use crate::{log, mesa};

const CLSID_IMMERSIVE_SHELL: GUID = GUID::from_u128(0xC2F03A33_21F5_47FA_B4BB_156362A2F239);
const CLSID_VDM_INTERNAL: GUID = GUID::from_u128(0xC5E0CDCA_7B6E_41B2_9FC4_D93975CC467B);

mod iface {
    use super::*;
    #[windows_core::interface("3F07F4BE-B107-441A-AF0F-39D82529072C")]
    pub unsafe trait IVD: IUnknown {
        fn IsViewVisible(&self, view: *mut c_void, visible: *mut BOOL) -> HRESULT;
        fn GetID(&self, id: *mut GUID) -> HRESULT;
    }
    #[windows_core::interface("53F5CA0B-158F-4124-900C-057158060B27")]
    pub unsafe trait IVDMI: IUnknown {
        fn GetCount(&self, count: *mut u32) -> HRESULT;
        fn MoveViewToDesktop(&self, view: *mut c_void, d: *mut c_void) -> HRESULT;
        fn CanViewMoveDesktops(&self, view: *mut c_void, can: *mut BOOL) -> HRESULT;
        fn GetCurrentDesktop(&self, d: *mut *mut c_void) -> HRESULT;
        fn GetDesktops(&self, arr: *mut *mut c_void) -> HRESULT;
        fn GetAdjacentDesktop(&self, from: *mut c_void, dir: i32, d: *mut *mut c_void) -> HRESULT;
        fn SwitchDesktop(&self, d: *mut c_void) -> HRESULT;
        fn SwitchDesktopAndMoveForegroundView(&self, d: *mut c_void) -> HRESULT;
        fn CreateDesktop(&self, d: *mut *mut c_void) -> HRESULT;
        fn MoveDesktop(&self, d: *mut c_void, index: i32) -> HRESULT;
        fn RemoveDesktop(&self, d: *mut c_void, fallback: *mut c_void) -> HRESULT;
        // the rest of the 24H2/25H2 table (same IID), only to reach SwitchDesktopWithAnimation: the slide between desktops
        fn FindDesktop(&self, id: *const GUID, d: *mut *mut c_void) -> HRESULT;
        fn GetDesktopSwitchIncludeExcludeViews(&self, d: *mut c_void, a: *mut *mut c_void, b: *mut *mut c_void) -> HRESULT;
        fn SetDesktopName(&self, d: *mut c_void, name: *mut c_void) -> HRESULT;
        fn SetDesktopWallpaper(&self, d: *mut c_void, path: *mut c_void) -> HRESULT;
        fn UpdateWallpaperPathForAllDesktops(&self, path: *mut c_void) -> HRESULT;
        fn CopyDesktopState(&self, view0: *mut c_void, view1: *mut c_void) -> HRESULT;
        fn CreateRemoteDesktop(&self, path: *mut c_void, d: *mut *mut c_void) -> HRESULT;
        fn SwitchRemoteDesktop(&self, d: *mut c_void, kind: *mut c_void) -> HRESULT;
        fn SwitchDesktopWithAnimation(&self, d: *mut c_void) -> HRESULT;
    }
    /// a "vista" de uma janela (o que a interface das mesas move); IID estável do Windows 10 ao 11 25H2
    #[windows_core::interface("1841C6D7-4F9D-42C0-AF41-8747538F10E5")]
    pub unsafe trait IAVC: IUnknown {
        fn GetViews(&self, a: *mut *mut c_void) -> HRESULT;
        fn GetViewsByZOrder(&self, a: *mut *mut c_void) -> HRESULT;
        fn GetViewsByAppUserModelId(&self, id: PCWSTR, a: *mut *mut c_void) -> HRESULT;
        fn GetViewForHwnd(&self, h: HWND, view: *mut *mut c_void) -> HRESULT;
    }
    pub unsafe fn query<T: Interface>(sp: &IServiceProvider, service: &GUID) -> Option<T> {
        sp.QueryService::<T>(service).ok()
    }

fn registry_ids() -> Vec<GUID> {
    let mut ids = [0u8; 16 * 64];
    let mut cb = ids.len() as u32;
    let ok = unsafe { RegGetValueW(HKEY_CURRENT_USER, w!("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VirtualDesktops"), w!("VirtualDesktopIDs"), RRF_RT_REG_BINARY, None, Some(ids.as_mut_ptr() as *mut _), Some(&mut cb)).is_ok() };
    if !ok {
        return Vec::new();
    }
    ids[..cb as usize].chunks_exact(16).map(|c| GUID::from_u128(u128::from_be_bytes(guid_be(c)))).collect()
}
/// os 16 bytes do GUID como estão na memória (Data1..3 little-endian) para a forma u128 do GUID::from_u128
fn guid_be(c: &[u8]) -> [u8; 16] {
    let mut o = [0u8; 16];
    o[0..4].copy_from_slice(&[c[3], c[2], c[1], c[0]]);
    o[4..6].copy_from_slice(&[c[5], c[4]]);
    o[6..8].copy_from_slice(&[c[7], c[6]]);
    o[8..16].copy_from_slice(&c[8..16]);
    o
}
fn service_provider() -> Option<IServiceProvider> {
    unsafe { CoCreateInstance(&CLSID_IMMERSIVE_SHELL, None, CLSCTX_LOCAL_SERVER).ok() }
}
/// a interface interna, conferida contra o registro; None se não der para confiar nela
fn open() -> Option<(IVDMI, Vec<IVD>)> {
    if mesa::standalone() {
        return None; // a interface é do Explorador: sem ele não há mesas virtuais
    }
    unsafe {
        let sp = service_provider()?;
        let Some(m) = query::<IVDMI>(&sp, &CLSID_VDM_INTERNAL) else {
            log!("mesas: interface interna indisponível; usando atalhos");
            return None;
        };
        let reg = registry_ids();
        let mut n = 0u32;
        let mut desks = Vec::new();
        let mut arr: *mut c_void = std::ptr::null_mut();
        // PR #355: com uma Mesa só o Windows ainda não gravou a lista no registro (vazia): vale a que existe
        let primeira = reg.is_empty();
        let mut ok = m.GetCount(&mut n).is_ok() && n > 0 && n as usize == if primeira { 1 } else { reg.len() } && m.GetDesktops(&mut arr).is_ok() && !arr.is_null();
        if ok {
            let arr = IObjectArray::from_raw(arr);
            ok = arr.GetCount().ok() == Some(n);
            for i in 0..n {
                if !ok {
                    break;
                }
                let Ok(d) = arr.GetAt::<IVD>(i) else {
                    ok = false;
                    break;
                };
                let mut g = GUID::zeroed();
                if d.GetID(&mut g).is_err() || g == GUID::zeroed() || (!primeira && g != reg[i as usize]) {
                    ok = false;
                }
                desks.push(d);
            }
        }
        if !ok {
            log!("mesas: interface interna não confere com o registro; usando atalhos");
            return None;
        }
        Some((m, desks))
    }
}
/// PR #355: vai para a Mesa onde a janela está (Exposé do app escolhendo uma janela de outra Mesa)
pub fn switch_to_window(h: HWND) -> bool {
    let id = unsafe { CoCreateInstance::<_, IVirtualDesktopManager>(&VirtualDesktopManager, None, CLSCTX_ALL).ok().and_then(|v| v.GetWindowDesktopId(h).ok()) };
    let Some(id) = id.filter(|g| *g != GUID::zeroed()) else { return false };
    let Some((m, d)) = open() else { return false };
    for dk in &d {
        let mut g = GUID::zeroed();
        if unsafe { dk.GetID(&mut g).is_ok() } && g == id {
            return unsafe { m.SwitchDesktop(dk.as_raw()).is_ok() };
        }
    }
    false
}
pub fn switch(index: usize) -> bool {
    let Some((m, d)) = open() else { return false };
    index < d.len() && unsafe { m.SwitchDesktop(d[index].as_raw()).is_ok() }
}
pub fn create() -> bool {
    let Some((m, _)) = open() else { return false };
    let mut nd: *mut c_void = std::ptr::null_mut();
    let ok = unsafe { m.CreateDesktop(&mut nd).is_ok() } && !nd.is_null();
    if ok {
        unsafe { drop(IVD::from_raw(nd)) };
    }
    ok
}
/// a "vista" da janela (o que a interface das mesas move)
fn view_of(h: HWND) -> std::result::Result<IUnknown, HRESULT> {
    unsafe {
        let Some(c) = service_provider().and_then(|sp| query::<IAVC>(&sp, &IAVC::IID)) else { return Err(E_FAIL) };
        let mut view: *mut c_void = std::ptr::null_mut();
        let hr = c.GetViewForHwnd(h, &mut view);
        if hr.is_ok() && !view.is_null() {
            Ok(IUnknown::from_raw(view))
        } else {
            Err(hr)
        }
    }
}
pub fn move_window(h: HWND, index: usize) -> bool {
    let mut ok = false;
    if let Some((m, d)) = open() {
        if index < d.len() {
            let r = view_of(h).and_then(|v| unsafe { m.MoveViewToDesktop(v.as_raw(), d[index].as_raw()) }.ok().map_err(|e| e.code()));
            ok = r.is_ok();
            if let Err(hr) = r {
                log!("mesas: mover janela falhou ({hr:?})");
            }
        }
    }
    if !ok {
        // a API pública (só funciona com janelas do próprio Shell, mas não custa tentar)
        let ids = registry_ids();
        if index < ids.len() {
            if let Ok(vdm) = unsafe { CoCreateInstance::<_, IVirtualDesktopManager>(&VirtualDesktopManager, None, CLSCTX_ALL) } {
                ok = unsafe { vdm.MoveWindowToDesktop(h, &ids[index]).is_ok() };
            }
        }
    }
    ok
}
pub fn remove(index: usize) -> bool {
    let Some((m, d)) = open() else { return false };
    if index >= d.len() || d.len() < 2 {
        return false;
    }
    let fallback = &d[if index > 0 { index - 1 } else { 1 }]; // as janelas vão para a mesa vizinha, como no Mac
    unsafe { m.RemoveDesktop(d[index].as_raw(), fallback.as_raw()).is_ok() }
}
fn id_of(d: &IVD) -> GUID {
    let mut g = GUID::zeroed();
    unsafe {
        let _ = d.GetID(&mut g);
    }
    g
}
/// the desktop with this ID, if it still exists
fn find<'a>(d: &'a [IVD], id: &GUID) -> Option<&'a IVD> {
    d.iter().find(|x| id_of(x) == *id)
}
/// the new desktop and the one the window came from (or, when that one was removed meanwhile, any other)
fn par<'a>(d: &'a [IVD], de: &GUID, nova: &GUID) -> Option<(&'a IVD, &'a IVD)> {
    let b = find(d, nova)?;
    let a = find(d, de).or_else(|| d.iter().find(|x| id_of(x) != *nova))?;
    Some((a, b))
}
fn switch_animado(m: &IVDMI, d: &IVD) -> bool {
    unsafe { m.SwitchDesktopWithAnimation(d.as_raw()).is_ok() || m.SwitchDesktop(d.as_raw()).is_ok() }
}
/// Full screen in a Space of its own (verde_tela_cheia_mesa, issue #265): a new desktop at the end, the window goes to it
/// and the screen follows. Gives (the desktop it came from, the new one), for volta_da_propria and remove_propria
pub fn para_propria(h: HWND, nome: &str) -> Option<(GUID, GUID)> {
    let (m, _) = open()?;
    unsafe {
        let mut cur: *mut c_void = std::ptr::null_mut();
        if m.GetCurrentDesktop(&mut cur).is_err() || cur.is_null() {
            return None;
        }
        let cur = IVD::from_raw(cur);
        let mut nd: *mut c_void = std::ptr::null_mut();
        if m.CreateDesktop(&mut nd).is_err() || nd.is_null() {
            return None;
        }
        let nd = IVD::from_raw(nd);
        let (de, nova) = (id_of(&cur), id_of(&nd));
        let ok = de != GUID::zeroed() && nova != GUID::zeroed() && view_of(h).is_ok_and(|v| m.MoveViewToDesktop(v.as_raw(), nd.as_raw()).is_ok()) && switch_animado(&m, &nd);
        if !ok {
            let _ = m.RemoveDesktop(nd.as_raw(), cur.as_raw());
            log!("mesas: tela cheia em mesa própria falhou; a mesa nova foi removida");
            return None;
        }
        if !nome.is_empty() {
            // the desktop takes the window's name, as a full-screen app does in Mission Control on the Mac
            let hs = HSTRING::from(nome);
            let _ = m.SetDesktopName(nd.as_raw(), std::mem::transmute_copy::<HSTRING, *mut c_void>(&hs));
        }
        Some((de, nova))
    }
}
/// The window left full screen (or closed): it goes back to the desktop it came from and, if the screen is on its own
/// desktop, the screen slides back too. The empty desktop is removed afterwards (remove_propria)
pub fn volta_da_propria(h: Option<HWND>, de: &GUID, nova: &GUID) -> bool {
    let Some((m, d)) = open() else { return false };
    let Some((a, _)) = par(&d, de, nova) else { return false };
    unsafe {
        if let Some(v) = h.and_then(|h| view_of(h).ok()) {
            let _ = m.MoveViewToDesktop(v.as_raw(), a.as_raw());
        }
        let mut cur: *mut c_void = std::ptr::null_mut();
        if m.GetCurrentDesktop(&mut cur).is_ok() && !cur.is_null() && id_of(&IVD::from_raw(cur)) == *nova {
            return switch_animado(&m, a);
        }
    }
    true
}
pub fn remove_propria(de: &GUID, nova: &GUID) -> bool {
    let Some((m, d)) = open() else { return false };
    let Some((a, b)) = par(&d, de, nova) else { return false };
    unsafe { m.RemoveDesktop(b.as_raw(), a.as_raw()).is_ok() } // anything still on it goes to `a`
}
}
#[allow(unused_imports)] // nem todo uso passa por aqui
pub use iface::{create, move_window, para_propria, remove, remove_propria, switch, switch_to_window, volta_da_propria};
