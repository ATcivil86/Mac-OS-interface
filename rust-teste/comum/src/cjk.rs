//! Porte de src\comum\fonte_cjk.h: a reserva de fontes para coreano, japonês e chinês em todo formato de texto.

use windows::core::{Interface, PCWSTR};
use windows::Win32::Graphics::Direct2D::Common::D2D_RECT_F;
use windows::Win32::Graphics::Direct2D::*;
use windows::Win32::Graphics::DirectWrite::*;

use crate::{pc, wz, Global};

static FALLBACK: Global<Option<Option<IDWriteFontFallback>>> = Global::new(None);

fn prefs() -> (String, String) {
    let m = crate::ajustes::ler_padrao();
    let lang: String = m.get("idioma").map(|s| s.chars().take(2).collect()).unwrap_or_default();
    let font = m.get("fonte_cjk").cloned().unwrap_or_default();
    (lang, font)
}

unsafe fn criar(f: &IDWriteFactory) -> Option<IDWriteFontFallback> {
    let f2: IDWriteFactory2 = f.cast().ok()?;
    let b = f2.CreateFontFallbackBuilder().ok()?;
    let (lang, font) = prefs();
    let (ko, ja, zh) = (lang == "ko", lang == "ja", lang == "zh");
    let chain = |v: &[&str], mine: bool| -> Vec<Vec<u16>> {
        let mut out: Vec<Vec<u16>> = Vec::new();
        if mine && !font.is_empty() {
            out.push(wz(&font));
        }
        out.extend(v.iter().map(|s| wz(s)));
        out
    };
    let kr = chain(&["Apple SD Gothic Neo", "Pretendard", "Pretendard Variable", "Noto Sans KR", "Malgun Gothic"], ko || (!ja && !zh));
    let jp = chain(&["Hiragino Sans", "Hiragino Kaku Gothic ProN", "Noto Sans JP", "Yu Gothic UI", "Meiryo UI"], ja);
    let cn = chain(&["PingFang SC", "Noto Sans SC", "Microsoft YaHei UI"], zh);
    let he = chain(&["SF Hebrew", "Segoe UI"], false);
    let ptrs = |v: &Vec<Vec<u16>>| -> Vec<*const u16> { v.iter().map(|x| x.as_ptr()).collect() };
    let r = |a: u32, b: u32| DWRITE_UNICODE_RANGE { first: a, last: b };
    let hangul = [r(0x1100, 0x11FF), r(0x3130, 0x318F), r(0xA960, 0xA97F), r(0xAC00, 0xD7AF), r(0xD7B0, 0xD7FF), r(0xFFA0, 0xFFDC)];
    let kana = [r(0x3040, 0x30FF), r(0x31F0, 0x31FF), r(0xFF66, 0xFF9F)];
    let han = [r(0x3000, 0x303F), r(0x3400, 0x4DBF), r(0x4E00, 0x9FFF), r(0xF900, 0xFAFF), r(0xFF00, 0xFF65), r(0xFFE0, 0xFFEF)];
    // sem idioma no mapeamento (issue #234): o DirectWrite só usa um mapeamento com idioma quando o texto tem esse mesmo
    // idioma, e os formatos de texto são criados com "pt-br"/"": as listas daqui eram ignoradas em quase todas as janelas.
    // A escolha do idioma já foi feita acima (qual lista vai para o han).
    let _ = b.AddMapping(&hangul, &ptrs(&kr), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    let _ = b.AddMapping(&kana, &ptrs(&jp), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    // hebraico: o SF Pro não tem as letras; o SF Hebrew do macOS se estiver instalado, senão o Segoe UI
    let _ = b.AddMapping(&[r(0x0590, 0x05FF), r(0xFB1D, 0xFB4F)], &ptrs(&he), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    if ko {
        let _ = b.AddMapping(&han, &ptrs(&kr), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    } else if ja {
        let _ = b.AddMapping(&han, &ptrs(&jp), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    } else if zh {
        let _ = b.AddMapping(&han, &ptrs(&cn), None, PCWSTR::null(), PCWSTR::null(), 1.0);
    }
    if let Ok(sys) = f2.GetSystemFontFallback() {
        let _ = b.AddMappings(&sys);
    }
    b.CreateFontFallback().ok()
}

pub fn apply(f: &IDWriteFactory, tf: &IDWriteTextFormat) {
    unsafe {
        let fb = FALLBACK.get().get_or_insert_with(|| criar(f));
        if let Some(fb) = fb {
            if let Ok(t1) = tf.cast::<IDWriteTextFormat1>() {
                let _ = t1.SetFontFallback(&*fb);
            }
        }
    }
}

/// Issue #257: cada linha pegava a altura e a linha de base da fonte que desenha o texto (Hiragino/PingFang sobem mais
/// e têm espaço entre linhas que o SF não tem: a 13 px o japonês ficava ~2 px mais baixo que o latim ao lado). Nos
/// idiomas CJK, a altura e a linha de base de todo formato vêm da fonte do próprio formato. Nos outros, como antes.
unsafe fn uniforme(tf: &IDWriteTextFormat, family: &str, weight: DWRITE_FONT_WEIGHT, style: DWRITE_FONT_STYLE, size: f32) {
    static LANG: std::sync::OnceLock<String> = std::sync::OnceLock::new();
    let lang = LANG.get_or_init(|| prefs().0);
    // he: a fonte de reserva tem outra altura e cortava a segunda linha dos textos quebrados
    if lang != "ko" && lang != "ja" && lang != "zh" && lang != "he" {
        return;
    }
    let Ok(col) = tf.GetFontCollection() else { return };
    let fam = wz(family);
    let (mut idx, mut existe) = (0u32, windows::Win32::Foundation::BOOL(0));
    if col.FindFamilyName(pc(&fam), &mut idx, &mut existe).is_err() || !existe.as_bool() {
        return;
    }
    let Ok(ff) = col.GetFontFamily(idx) else { return };
    let Ok(font) = ff.GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, style) else { return };
    let mut m = DWRITE_FONT_METRICS::default();
    font.GetMetrics(&mut m);
    if m.designUnitsPerEm == 0 {
        return;
    }
    let em = size / m.designUnitsPerEm as f32;
    let _ = tf.SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, (m.ascent as f32 + m.descent as f32 + m.lineGap as f32) * em, m.ascent as f32 * em);
}

/// factory->CreateTextFormat(...) com a reserva CJK
pub fn format(f: &IDWriteFactory, family: &str, weight: DWRITE_FONT_WEIGHT, style: DWRITE_FONT_STYLE, size: f32, locale: &str) -> Option<IDWriteTextFormat> {
    let fam = wz(family);
    let loc = wz(locale);
    unsafe {
        let tf = f.CreateTextFormat(pc(&fam), None, weight, style, DWRITE_FONT_STRETCH_NORMAL, size, pc(&loc)).ok()?;
        apply(f, &tf);
        uniforme(&tf, family, weight, style, size);
        Some(tf)
    }
}

// ---- texto da direita para a esquerda (hebraico)
// Texto com letras hebraicas é lido da direita para a esquerda; LEADING/TRAILING trocam para o texto ficar do mesmo
// lado da janela (o layout não é espelhado). Texto sem hebraico vai direto para a chamada original.

pub fn tem_hebraico(s: &[u16]) -> bool {
    s.iter().any(|&c| (0x0590..=0x05FF).contains(&c) || (0xFB1D..=0xFB4F).contains(&c))
}

fn espelho(a: DWRITE_TEXT_ALIGNMENT) -> DWRITE_TEXT_ALIGNMENT {
    match a {
        DWRITE_TEXT_ALIGNMENT_LEADING => DWRITE_TEXT_ALIGNMENT_TRAILING,
        DWRITE_TEXT_ALIGNMENT_TRAILING => DWRITE_TEXT_ALIGNMENT_LEADING,
        x => x,
    }
}

/// factory.CreateTextLayout(...) com a direção certa
pub unsafe fn layout(f: &IDWriteFactory, s: &[u16], tf: &IDWriteTextFormat, w: f32, h: f32) -> windows::core::Result<IDWriteTextLayout> {
    let l = f.CreateTextLayout(s, tf, w, h)?;
    if tem_hebraico(s) {
        let _ = l.SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
        let _ = l.SetTextAlignment(espelho(tf.GetTextAlignment()));
    }
    Ok(l)
}

/// rt.DrawText(...) com a direção certa (muda o formato compartilhado só durante o desenho)
pub unsafe fn draw<B: windows::core::Param<ID2D1Brush>>(rt: &ID2D1RenderTarget, s: &[u16], tf: &IDWriteTextFormat, r: &D2D_RECT_F, br: B, opt: D2D1_DRAW_TEXT_OPTIONS, mm: DWRITE_MEASURING_MODE) {
    if !tem_hebraico(s) {
        return rt.DrawText(s, tf, r, br, opt, mm);
    }
    let (dir, al) = (tf.GetReadingDirection(), tf.GetTextAlignment());
    let _ = tf.SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
    let _ = tf.SetTextAlignment(espelho(al));
    rt.DrawText(s, tf, r, br, opt, mm);
    let _ = tf.SetReadingDirection(dir);
    let _ = tf.SetTextAlignment(al);
}
