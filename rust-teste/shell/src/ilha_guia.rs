// ---- o Guia do painel (pedido de 02/12/2026: "o mini guia com fotos", dentro da Ilha): um passo a passo em carrossel,
// uma foto de cada recurso (tiradas com o --foto do próprio WacOS, no tema Apple, guardadas em shell\guia\NN.jpg e
// embutidas no exe), o título, um texto curto, Anterior/Próximo e os pontinhos para pular. Incluído no ilha_painel.rs.

const SUB_GUIA: usize = 12;
/// (foto, título, texto)
const GUIA: [(&[u8], &str, &str); 8] = [
    (include_bytes!("../guia/01.jpg"), "Abra a Ilha", "Leve o ponteiro ao topo da tela ou clique na Ilha. O painel abre com as páginas no trilho de cima; o Chat fica aberto até você clicar fora."),
    (include_bytes!("../guia/02.jpg"), "Escolha a IA e o modelo", "Escreva ou toque no microfone. Nas pílulas do alto do Chat você troca a IA (Claude Code, Codex, Gemini…) e o modelo."),
    (include_bytes!("../guia/03.jpg"), "Conversas e voz", "Nova conversa guarda a anterior na lista. Conversa por voz é como uma ligação. Passe o ponteiro numa resposta para ouvi-la."),
    (include_bytes!("../guia/04.jpg"), "Vozes", "Ouça a amostra, baixe e use vozes do Piper que rodam no PC, sem internet. Busque mais vozes no Hugging Face."),
    (include_bytes!("../guia/05.jpg"), "Temas", "Troque o visual do painel na hora: Apple, Premium, Grafite, Meia-noite ou Claro."),
    (include_bytes!("../guia/06.jpg"), "Timer", "Gire as rodas ou escolha um tempo recente e aperte Iniciar. O tempo continua na Ilha fechada."),
    (include_bytes!("../guia/07.jpg"), "Meu PC e Controles", "Veja processador, memória, placa de vídeo e discos. Nos Controles, Wi-Fi, foco, modo escuro e som num toque."),
    (include_bytes!("../guia/08.jpg"), "Ajustes da Ilha", "A engrenagem abre os sons, os volumes, o fundo e quais páginas aparecem no trilho."),
];
static GUIA_PASSO: Global<(usize, f64, f32)> = Global::new((0, 0.0, 1.0)); // (passo, quando trocou, direção)
static GUIA_FOTOS: Global<Vec<Option<ID2D1Bitmap>>> = Global::new(Vec::new());

fn guia_foto(dc: &ID2D1DeviceContext, i: usize) -> Option<ID2D1Bitmap> {
    let v = GUIA_FOTOS.get();
    if v.len() != GUIA.len() {
        *v = vec![None; GUIA.len()];
    }
    if v[i].is_none() {
        if let Some((w, h, px)) = decode_bytes(GUIA[i].0) {
            v[i] = ui::bitmap(&dc.cast().unwrap(), w, h, &px);
        }
    }
    v[i].clone()
}
fn guia_vai(i: usize) {
    let g = GUIA_PASSO.get();
    let novo = i.min(GUIA.len() - 1);
    if novo != g.0 {
        g.2 = if novo > g.0 { 1.0 } else { -1.0 };
        g.0 = novo;
        g.1 = anim::now();
    }
    start_frames();
}
unsafe fn px_guia(dc: &ID2D1DeviceContext, br: &ID2D1SolidColorBrush, ca: RectF) {
    let f = fonts();
    let (passo, quando, dir) = *GUIA_PASSO.get();
    let (_, titulo, texto) = GUIA[passo];
    // a entrada do passo: desliza um pouco e aparece
    let t = if s().foto.is_some() || anim::reduce_motion() { 1.0 } else { anim::ease_out((((anim::now() - quando) / 320.0) as f32).clamp(0.0, 1.0)) };
    if t < 1.0 {
        start_frames();
    }
    let dx = (1.0 - t) * 24.0 * dir;
    // a foto, do lado esquerdo, com cantos redondos
    let fw = ((ca.right - ca.left) * 0.60).min((ca.bottom - ca.top - 26.0) * 640.0 / 398.0);
    let fh = fw * 398.0 / 640.0;
    let fr = rf(ca.left + dx, ca.top, ca.left + fw + dx, ca.top + fh);
    if let Some(b) = guia_foto(dc, passo) {
        if let Ok(g) = ui::d2d().CreateRoundedRectangleGeometry(&comum::rr(fr, 12.0, 12.0)) {
            layer_op(dc, t, Some(g.cast().unwrap()), None, INF);
            let antes = luz_pausa(false); // a foto com as cores dela
            dc.DrawBitmap(&b, Some(&fr), 1.0, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, None, None);
            luz_pausa(antes);
            dc.PopLayer();
        }
    }
    br.SetColor(&tinta(&col(1.0, 1.0, 1.0, 0.14)));
    dc.DrawRoundedRectangle(&comum::rr(rf(fr.left + 0.5, fr.top + 0.5, fr.right - 0.5, fr.bottom - 0.5), 12.0, 12.0), br, 1.0, None);
    // os pontinhos embaixo da foto
    let n = GUIA.len();
    let py = fr.bottom + 14.0;
    let larg = n as f32 * 14.0;
    let x0 = ca.left + (fw - larg) / 2.0;
    for i in 0..n {
        let c = pt(x0 + i as f32 * 14.0 + 7.0, py);
        let on = i == passo;
        let q = hq(HitId::GuiaPonto, i as i32);
        let rx = if on { 9.0 } else { 3.5 + 0.8 * q.min(1.0) };
        br.SetColor(&tinta(&if on { WHITE } else { col(1.0, 1.0, 1.0, 0.3 + 0.3 * q.min(1.0)) }));
        dc.FillRoundedRectangle(&comum::rr(rf(c.x - rx.min(6.0), c.y - 3.5, c.x + rx.min(6.0), c.y + 3.5), 3.5, 3.5), br);
        add_hit(HitId::GuiaPonto, rf(c.x - 7.0, c.y - 8.0, c.x + 7.0, c.y + 8.0), i as i32);
    }
    // o texto, à direita
    let tx = ca.left + fw + 22.0;
    let tw = ca.right - tx;
    text(dc, br, &format!("{} {} {} {}", tr("Passo"), passo + 1, tr("de"), n), &f.small, rf(tx, ca.top + 2.0, ca.right, ca.top + 18.0), GRAY);
    let tf_t = fonte_q(20.0, DWRITE_FONT_WEIGHT_BOLD);
    let tit = tr(titulo);
    let (_, th) = medir(&tit, &tf_t, tw);
    br.SetColor(&tinta(&alfa(WHITE, t)));
    comum::cjk::draw(&dc, &w(&tit), &tf_t, &rf(tx, ca.top + 22.0, ca.right, ca.top + 26.0 + th), br, D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
    let tf_c = fonte_q(13.0, DWRITE_FONT_WEIGHT_NORMAL);
    let corpo = tr(texto);
    let (_, ch) = medir(&corpo, &tf_c, tw);
    br.SetColor(&tinta(&col(1.0, 1.0, 1.0, 0.72 * t)));
    comum::cjk::draw(&dc, &w(&corpo), &tf_c, &rf(tx, ca.top + 32.0 + th, ca.right, ca.top + 36.0 + th + ch), br, D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
    // Anterior / Próximo (no último, Concluir: volta ao Início)
    let by = fr.bottom - 30.0;
    let ultimo = passo + 1 == n;
    let prox = tr(if ultimo { "Concluir" } else { "Próximo" });
    let pw = largura_texto(&prox, &f.sub) + 30.0;
    let pr = rf(ca.right - pw, by, ca.right, by + 30.0);
    let qp = hq(HitId::GuiaProx, 0);
    br.SetColor(&alfa(acc(), 0.9 + 0.1 * qp.min(1.0)));
    dc.FillRoundedRectangle(&comum::rr(pr, 15.0, 15.0), br);
    let antes = luz_pausa(false);
    text(dc, br, &prox, &f.sub_c, pr, WHITE);
    luz_pausa(antes);
    add_hit(HitId::GuiaProx, pr, 0);
    if passo > 0 {
        let ant = tr("Anterior");
        let aw = largura_texto(&ant, &f.sub) + 30.0;
        let ar = rf(pr.left - 8.0 - aw, by, pr.left - 8.0, by + 30.0);
        let qa = hq(HitId::GuiaAnt, 0);
        br.SetColor(&tinta(&col(1.0, 1.0, 1.0, 0.10 + 0.06 * qa.min(1.0))));
        dc.FillRoundedRectangle(&comum::rr(ar, 15.0, 15.0), br);
        text(dc, br, &ant, &f.sub_c, ar, WHITE);
        add_hit(HitId::GuiaAnt, ar, 0);
    }
}
fn guia_clique(id: HitId, arg: i32) {
    let passo = GUIA_PASSO.get().0;
    match id {
        HitId::GuiaAnt => guia_vai(passo.saturating_sub(1)),
        HitId::GuiaPonto => guia_vai(arg.max(0) as usize),
        _ => {
            if passo + 1 >= GUIA.len() {
                // Concluir: volta ao começo do guia e vai para o Início
                GUIA_PASSO.get().0 = 0;
                if let Some(i) = SECOES.iter().position(|x| x.2 == TAB_IA && x.3 == SUB_INICIO) {
                    ir_secao(i);
                }
            } else {
                guia_vai(passo + 1);
            }
        }
    }
}
