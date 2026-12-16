//! Stage view: a full-screen, high-contrast screen for playing live. The current preset's name, tone
//! and notes in large text, its effects as on/off switches, and big buttons that do what the
//! pedal's footswitch does in its current mode (A/B, Stomp Bypass, Cycle, Looper, Pedalboard).

use super::knob_menu;
use super::tonex::{block_meta, block_subtitle, looper_fold_label, midi_note_label, slot_pedal_led_color};
use crate::intent::Intent;
use crate::theme;
use crate::tonex::{TempoSubdiv, TonexIntent, TonexManager, TonexPreset};
use eframe::egui::{self, pos2, vec2, Color32, CornerRadius, RichText, Sense, Stroke};
use pod_midi::map::Target;
use pod_midi::router::TonexAction;
use pod_midi::tonex::{
    fx_effective_block, fx_sub_model, CC_BASS, CC_GAIN, CC_MID, CC_PB_FOCUS, CC_TREBLE, CC_TUNER, CC_VOLUME, FX_CAB1, FX_CAB2, FX_DELAY,
    FX_EQ, FX_MOD, FX_MOD2, FX_NAM1, FX_NAM2, NUM_SLOTS,
};

const TUNER_COL: Color32 = Color32::from_rgb(65, 225, 235);

/// The setlist whose names and notes Stage view shows: the one on the pedal while connected (the
/// editor may be looking at another), and whether that one isn't known (then the names may not
/// match what plays).
fn shown_setlist(tonex: &TonexManager) -> (usize, bool) {
    let active = tonex.active_setlist;
    if !tonex.is_connected() || tonex.is_active_setlist_on_pedal() {
        return (active, false);
    }
    match tonex.pedal_setlist.filter(|&i| i < tonex.setlists.len()) {
        Some(i) => (i, false),
        None => (active, true),
    }
}

fn shown_presets(tonex: &TonexManager) -> &[TonexPreset] {
    &tonex.setlists[shown_setlist(tonex).0].slots
}

/// The slot Stage view's ◀ / ▶ (and ← / →, Page Up / Page Down) go to from the active slot: the
/// nearest slot in that direction that holds a preset (loaded on the pedal, or named when offline),
/// wrapping around at the ends.
pub fn neighbour_slot(tonex: &TonexManager, forward: bool) -> Option<u8> {
    // The presets the footswitch can reach, in its order.
    let order: Vec<usize> = match footswitch(tonex) {
        Footswitch::AB => vec![tonex.ab_slot_a as usize, tonex.ab_slot_b as usize],
        Footswitch::Cycle => cycle_slots(tonex),
        Footswitch::Stomp => (0..NUM_SLOTS).collect(),
        Footswitch::Looper | Footswitch::Pedalboard => return None,
    };
    step_in(tonex, order, forward)
}

/// The previous / next preset for a controller or key mapped to it: as Stage view's ◀ / ▶
/// ([`neighbour_slot`]), and through every slot in the modes whose footswitch steps through
/// something else (Looper, Pedalboard).
pub fn preset_step(tonex: &TonexManager, forward: bool) -> Option<u8> {
    neighbour_slot(tonex, forward).or_else(|| match footswitch(tonex) {
        Footswitch::Looper | Footswitch::Pedalboard => step_in(tonex, (0..NUM_SLOTS).collect(), forward),
        _ => None,
    })
}

/// Right-click (long-press on a touch screen) on ◀ / ▶: map a key or a controller button to
/// previous / next preset (the map published this frame).
fn map_step_button(resp: &egui::Response, forward: bool, out: &mut Vec<Intent>) {
    let target = if forward { Target::TonexNextPreset } else { Target::TonexPreviousPreset };
    super::midi_menu::attach_with_published(resp, target, out, |_, _| {});
}

/// The nearest usable slot from the active one in `order`, wrapping around.
fn step_in(tonex: &TonexManager, order: Vec<usize>, forward: bool) -> Option<u8> {
    let cur = tonex.active_slot as usize;
    let connected = tonex.is_connected();
    let usable = |s: usize| slot_usable(tonex, connected, s);
    let order: Vec<usize> = order.into_iter().map(|s| s.min(NUM_SLOTS - 1)).collect();
    let n = order.len();
    // From outside the cycle, NEXT goes to its first step and PREVIOUS to its last.
    let start = order.iter().position(|&s| s == cur);
    let steps = (1..=n).map(|step| match (start, forward) {
        (Some(i), true) => order[(i + step) % n],
        (Some(i), false) => order[(i + n - step % n) % n],
        (None, true) => order[step - 1],
        (None, false) => order[n - step],
    });
    // Wraps around: after the last preset comes the first again (and before the first, the last).
    steps.filter(|&s| s != cur).find(|&s| usable(s)).map(|s| s as u8)
}

/// Whether Stage view may go to slot `s`: it holds a preset on the pedal (selecting an empty one
/// would upload the editor's setlist's preset into it), or offline, a named one.
fn slot_usable(tonex: &TonexManager, connected: bool, s: usize) -> bool {
    if connected {
        s < NUM_SLOTS && (tonex.valid_mask & (1u16 << s)) != 0
    } else {
        shown_presets(tonex).get(s).is_some_and(|p| !p.name.trim().is_empty())
    }
}

/// What the pedal's footswitch does: Stage view's big buttons and keys do the same.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Footswitch {
    /// Tap: preset A <-> B; hold: bypass.
    AB,
    /// Tap: bypass; hold: next preset (previous with ALT).
    Stomp,
    /// Tap: next step of a 2..16 preset cycle; hold: bypass.
    Cycle,
    /// Tap: record / play / mute the selected loop.
    Looper,
    /// Tap: focus the next block; hold: switch the focused block on / off.
    Pedalboard,
}

pub fn footswitch(tonex: &TonexManager) -> Footswitch {
    match tonex.stomp_mode {
        0 => Footswitch::AB,
        1 => Footswitch::Stomp,
        2 => Footswitch::Cycle,
        3 => Footswitch::Looper,
        _ => Footswitch::Pedalboard,
    }
}

fn cycle_slots(tonex: &TonexManager) -> Vec<usize> {
    let count = (tonex.ext_count as usize).clamp(2, NUM_SLOTS);
    tonex.ext_slots[..count].iter().map(|&s| s as usize).collect()
}

/// The block Pedalboard mode focuses after (or before) the focused one, in chain order.
fn focus_step(tonex: &TonexManager, forward: bool) -> usize {
    let order = &tonex.chain_order;
    let n = order.len();
    let i = order.iter().position(|&b| b == tonex.pb_focus).unwrap_or(0);
    order[if forward { (i + 1) % n } else { (i + n - 1) % n }] as usize
}

/// ← / → (and Page Up / Page Down): the previous / next thing the footswitch steps through.
pub fn step_intent(tonex: &TonexManager, forward: bool) -> Option<Intent> {
    match footswitch(tonex) {
        Footswitch::Pedalboard => Some(Intent::Tonex(TonexIntent::SetCc { cc: CC_PB_FOCUS, value: focus_step(tonex, forward) as u8 })),
        Footswitch::Looper => None,
        _ => neighbour_slot(tonex, forward).map(|s| Intent::Tonex(TonexIntent::SelectSlot(s))),
    }
}

/// Space: what a tap on the footswitch does.
pub fn tap_intent(tonex: &TonexManager) -> Option<Intent> {
    match footswitch(tonex) {
        Footswitch::Stomp => Some(Intent::Tonex(TonexIntent::ToggleBypass)),
        Footswitch::Looper => Some(Intent::ControlAction(TonexAction::LooperTap(tonex.looper_sel.min(2)))),
        _ => step_intent(tonex, true),
    }
}

/// The effect blocks Stage view can switch on and off (everything but the amps and cabs), in
/// signal-chain order: chip N is also key N (1-9).
pub fn stage_fx_blocks(tonex: &TonexManager) -> Vec<usize> {
    tonex
        .chain_order
        .iter()
        .map(|&b| b as usize)
        .filter(|&b| b < tonex.fx.len())
        .filter(|&b| ![FX_NAM1, FX_NAM2, FX_CAB1, FX_CAB2].contains(&fx_effective_block(b, tonex.fx[b].model)))
        .collect()
}

/// Key `n` (1-9) in Stage view: switch the n-th effect chip on or off.
pub fn toggle_intent(tonex: &TonexManager, n: usize) -> Option<TonexIntent> {
    let block = *stage_fx_blocks(tonex).get(n.checked_sub(1)?)?;
    Some(TonexIntent::SetFxEnable { block, enabled: !tonex.fx[block].enabled })
}

fn slot_title(tonex: &TonexManager, slot: u8) -> String {
    let name = shown_presets(tonex).get(slot as usize).map_or("", |p| p.name.trim());
    if name.is_empty() {
        format!("Slot {}", slot + 1)
    } else {
        name.to_owned()
    }
}

const STAGE_BG: Color32 = Color32::from_rgb(8, 9, 12);
const CARD_BG: Color32 = Color32::from_rgb(17, 19, 25);
const CARD_EDGE: Color32 = Color32::from_rgb(36, 40, 50);

/// Responsive sizing for Stage View across desktop, tablet, portrait phone, and landscape phone.
#[derive(Clone, Copy)]
struct StageMetrics {
    compact: bool,
    short: bool,
    margin: f32,
    gap: f32,
    nav_h: f32,
    pill_font: f32,
    top_btn_h: f32,
}

impl StageMetrics {
    fn from_ctx(ctx: &egui::Context, layout: openrig_core::layout::Layout) -> Self {
        let screen = ctx.screen_rect();
        let compact = layout.compact() || screen.width() < 640.0;
        let short = screen.height() < 460.0;
        let margin = if short {
            8.0
        } else if compact {
            10.0
        } else {
            24.0
        };
        let gap = if short {
            8.0
        } else if compact {
            10.0
        } else {
            14.0
        };
        let nav_h = if short {
            68.0
        } else if compact {
            88.0
        } else {
            124.0
        };
        let pill_font = if compact || short { 11.5 } else { 15.0 };
        let top_btn_h = if compact || short { 28.0 } else { 34.0 };
        Self { compact, short, margin, gap, nav_h, pill_font, top_btn_h }
    }
}

pub fn show(ctx: &egui::Context, tonex: &TonexManager, out: &mut Vec<Intent>) {
    let layout = openrig_core::layout::get(ctx);
    let m = StageMetrics::from_ctx(ctx, layout);
    egui::CentralPanel::default().frame(egui::Frame::default().fill(STAGE_BG).inner_margin(m.margin)).show(ctx, |ui| {
        let slot = tonex.active_slot;
        let connected = tonex.is_connected();
        let (setlist, unknown) = shown_setlist(tonex);

        let mode = match footswitch(tonex) {
            Footswitch::AB => "FOOTSWITCH: A/B".to_owned(),
            Footswitch::Stomp => "FOOTSWITCH: STOMP BYPASS".to_owned(),
            Footswitch::Cycle => format!("FOOTSWITCH: CYCLE ({})", cycle_slots(tonex).len()),
            Footswitch::Looper => "FOOTSWITCH: LOOPER".to_owned(),
            Footswitch::Pedalboard => "FOOTSWITCH: PEDALBOARD".to_owned(),
        };
        let mode_short = match footswitch(tonex) {
            Footswitch::AB => "A/B".to_owned(),
            Footswitch::Stomp => "STOMP".to_owned(),
            Footswitch::Cycle => format!("CYCLE ({})", cycle_slots(tonex).len()),
            Footswitch::Looper => "LOOPER".to_owned(),
            Footswitch::Pedalboard => "PEDALBOARD".to_owned(),
        };
        let (looper_txt, looper_col) = looper_fold_label(tonex, "");
        let exit_label = if m.compact { "Exit" } else { "Exit Stage view" };
        let tun_on = tonex.tuner_active;
        let tun_label = if tun_on { "Tuner: ON" } else { "Tuner" };

        let show_pills = |ui: &mut egui::Ui, compact_pills: bool| {
            if !connected {
                pill(ui, "OFFLINE", theme::WARN, m.pill_font);
            }
            if unknown {
                pill(ui, if compact_pills { "SETLIST ?" } else { "PEDAL SETLIST UNKNOWN" }, theme::WARN, m.pill_font).on_hover_text(
                    "The pedal holds a setlist the app can't match, so the names and notes here may not be the ones \
                         playing. Push to Pedal in the editor.",
                );
            }
            if tonex.bypass {
                pill(ui, "BYPASS", theme::WARN, m.pill_font);
            }
            pill(ui, if compact_pills { &mode_short } else { &mode }, theme::MUTED, m.pill_font).on_hover_text(
                "The big buttons at the bottom do what the pedal's footswitch does in this mode. \
                     Space = a tap, ← / → step, B = bypass. Change the mode in the editor (Footswitch).",
            );
            if tonex.is_slot_dirty(slot) {
                pill(ui, "UNSAVED", theme::ERR, m.pill_font).on_hover_text(
                    "Effects switched here (or edits made in the editor) aren't saved: they stay for this session. \
                         Save in the editor to keep them.",
                );
            }
            if looper_col != theme::TEXT {
                pill(ui, &looper_txt.trim().to_uppercase(), looper_col, m.pill_font);
            }
        };

        let mut show_actions = |ui: &mut egui::Ui| {
            if ui
                .add(
                    egui::Button::new(RichText::new(exit_label).size(m.pill_font))
                        .min_size(vec2(0.0, m.top_btn_h))
                        .corner_radius(CornerRadius::same((m.top_btn_h * 0.5) as u8)),
                )
                .on_hover_text("Back to the editor (Esc)")
                .clicked()
            {
                out.push(Intent::StageView(false));
            }
            let tun_btn = egui::Button::new(
                RichText::new(tun_label)
                    .size(m.pill_font)
                    .strong()
                    .color(if tun_on { TUNER_COL } else { theme::TEXT }),
            )
            .min_size(vec2(0.0, m.top_btn_h))
            .corner_radius(CornerRadius::same((m.top_btn_h * 0.5) as u8));
            if ui.add_enabled(connected, tun_btn).on_hover_text("Onboard tuner (T)").clicked() {
                out.push(Intent::Tonex(TonexIntent::SetCc { cc: CC_TUNER, value: if tun_on { 0 } else { 127 } }));
            }
            openrig_core::status_widgets::show_status_clock_and_battery(ui, None);
        };

        if m.compact || ui.available_width() < 860.0 {
            // Compact / narrow top bar: row 1 keeps setlist left and Tuner/Exit/Clock right so
            // right_to_left never overflows into negative X; row 2 wraps status pills left-to-right.
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 6.0;
                let title_max = (ui.available_width() - 180.0).max(80.0);
                let g = fit_galley(ui, &tonex.setlists[setlist].name, if m.short { 14.0 } else { 15.5 }, theme::TEXT, title_max);
                let (r, _) = ui.allocate_exact_size(g.size(), Sense::hover());
                bold_galley(ui.painter(), r.min, &g, theme::TEXT);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.spacing_mut().item_spacing.x = 6.0;
                    show_actions(ui);
                });
            });
            ui.add_space(4.0);
            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing = vec2(6.0, 4.0);
                show_pills(ui, true);
            });
        } else {
            ui.horizontal(|ui| {
                ui.label(RichText::new("SETLIST").size(13.0).strong().color(theme::MUTED));
                ui.label(RichText::new(&tonex.setlists[setlist].name).size(18.0).strong().color(theme::TEXT));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.spacing_mut().item_spacing.x = 10.0;
                    show_actions(ui);
                    show_pills(ui, false);
                });
            });
        }

        // Fixed regions so nothing is pushed off screen: the footswitch buttons along the
        // bottom, the preset card above them, and notes only when the preset actually has notes.
        ui.add_space(m.gap);
        let rest = ui.available_rect_before_wrap();
        ui.allocate_rect(rest, Sense::hover());
        let nav_h = m.nav_h.min((rest.height() * 0.34).max(56.0));
        let nav_rect = egui::Rect::from_min_max(pos2(rest.left(), rest.bottom() - nav_h), rest.max);
        let mid_rect = egui::Rect::from_min_max(rest.min, pos2(rest.right(), (nav_rect.top() - m.gap).max(rest.top() + 1.0)));
        let region = |ui: &mut egui::Ui, rect: egui::Rect| {
            let mut child = ui.new_child(egui::UiBuilder::new().max_rect(rect).layout(egui::Layout::top_down(egui::Align::Min)));
            child.set_clip_rect(rect.intersect(ui.clip_rect()));
            child
        };
        footswitch_bar(&mut region(ui, nav_rect), tonex, m, nav_h, out);

        // The tuner's state is the pedal's: without the pedal there's nothing to tune with.
        if tonex.tuner_active && connected {
            show_big_tuner(&mut region(ui, mid_rect), tonex);
            return;
        }

        let notes = shown_presets(tonex).get(slot as usize).map_or("", |p| p.notes.trim());
        // Collapse Notes completely when empty (#62) so the preset card gets full height across
        // desktop, tablet, and phone; when notes exist, give them a clean, readable strip.
        let notes_h = if notes.is_empty() {
            0.0
        } else if m.short {
            if mid_rect.height() >= 250.0 { 64.0 } else { 0.0 }
        } else if m.compact {
            (mid_rect.height() * 0.24).clamp(72.0, 116.0)
        } else {
            (mid_rect.height() * 0.26).clamp(90.0, 200.0)
        };
        let card_gap = if notes_h > 0.0 { m.gap } else { 0.0 };
        let card_rect = egui::Rect::from_min_max(mid_rect.min, pos2(mid_rect.right(), mid_rect.bottom() - notes_h - card_gap));
        let notes_rect = egui::Rect::from_min_max(pos2(mid_rect.left(), mid_rect.bottom() - notes_h), mid_rect.max);
        let (led, _) = slot_pedal_led_color(tonex, slot);
        let name_size = if m.short {
            (card_rect.width() / 18.0).min(card_rect.height() / 5.5).clamp(22.0, 42.0)
        } else if m.compact {
            (card_rect.width() / 11.0).min(card_rect.height() / 6.0).clamp(24.0, 48.0)
        } else {
            (card_rect.width() / 12.0).min(card_rect.height() / 5.0).clamp(34.0, 92.0)
        };
        {
            // Taller than its space (small screen, settings open): it scrolls vertically, never horizontally.
            let mut ui = region(ui, card_rect);
            egui::ScrollArea::vertical().id_salt("stage_card").auto_shrink([false, false]).show(&mut ui, |ui| {
                ui.set_max_width(card_rect.width());
                preset_card(ui, tonex, slot, led, name_size, card_rect.height(), m, out);
            });
        }

        // Notes: what the player wrote for this preset, as large as reads comfortably.
        if notes_h <= 0.0 {
            return;
        }
        let mut ui = region(ui, notes_rect);
        let pad_x = if m.compact || m.short { 14 } else { 24 };
        let pad_y = if m.compact || m.short { 10 } else { 18 };
        card().inner_margin(egui::Margin::symmetric(pad_x, pad_y)).show(&mut ui, |ui| {
            ui.set_width(ui.available_width());
            ui.set_min_height((notes_h - pad_y as f32 * 2.0 - 2.0).max(24.0));
            bold_label(ui, "NOTES", if m.compact || m.short { 13.0 } else { 18.0 }, theme::MUTED);
            ui.add_space(4.0);
            egui::ScrollArea::vertical().id_salt("stage_notes").auto_shrink([false, false]).show(ui, |ui| {
                let text_size = if m.compact || m.short { 15.0 } else { (name_size * 0.36).clamp(18.0, 28.0) };
                ui.add(
                    egui::Label::new(RichText::new(notes).size(text_size).color(Color32::from_rgb(225, 228, 235))).wrap(),
                );
            });
        });
    });
}

fn card() -> egui::Frame {
    egui::Frame::NONE
        .fill(CARD_BG)
        .stroke(Stroke::new(1.0_f32, CARD_EDGE))
        .corner_radius(CornerRadius::same(16))
        .inner_margin(egui::Margin::symmetric(24, 18))
}

/// A rounded status label in the top strip.
fn pill(ui: &mut egui::Ui, text: &str, col: Color32, font_size: f32) -> egui::Response {
    let pad_x = if font_size < 13.0 { 9 } else { 14 };
    let pad_y = if font_size < 13.0 { 3 } else { 6 };
    egui::Frame::NONE
        .fill(col.gamma_multiply(0.14))
        .stroke(Stroke::new(1.0_f32, col.gamma_multiply(0.7)))
        .corner_radius(CornerRadius::same(14))
        .inner_margin(egui::Margin::symmetric(pad_x, pad_y))
        .show(ui, |ui| ui.label(RichText::new(text).size(font_size).strong().color(col)))
        .response
}

/// The playing preset: slot and name, then what the tone is made of (amp, cab, tempo, effects on).
fn preset_card(ui: &mut egui::Ui, tonex: &TonexManager, slot: u8, led: Color32, name_size: f32, card_h: f32, m: StageMetrics, out: &mut Vec<Intent>) {
    // Spread the sections over the card's height: the gaps share what the content (as measured
    // last frame) leaves free.
    let natural_id = egui::Id::new("stage_card_natural");
    let (natural, gaps): (f32, f32) = ui.ctx().data(|d| d.get_temp(natural_id)).unwrap_or((0.0, 3.0));
    let (pad_l, pad_r, pad_y) = if m.short {
        (18i8, 12i8, 10i8)
    } else if m.compact {
        (18i8, 12i8, 12i8)
    } else {
        (34i8, 24i8, 20i8)
    };
    let inner_h = (card_h - pad_y as f32 * 2.0 - 4.0).max(40.0);
    let min_gap = if m.short { 8.0 } else if m.compact { 10.0 } else { 14.0 };
    let max_gap = if m.short || m.compact { 28.0 } else { 90.0 };
    let gap = ((inner_h - natural) / gaps).clamp(min_gap, max_gap);
    let resp = card().inner_margin(egui::Margin { left: pad_l, right: pad_r, top: pad_y, bottom: pad_y }).show(ui, |ui| {
        ui.set_width(ui.available_width());
        let top = ui.cursor().top();
        ui.horizontal(|ui| {
            ui.label(RichText::new(format!("{:02}", slot + 1)).size(name_size * 0.58).monospace().strong().color(led));
            ui.add_space(if m.compact || m.short { 8.0 } else { 14.0 });
            ui.add(egui::Label::new(RichText::new(slot_title(tonex, slot)).size(name_size).strong().color(Color32::WHITE)).wrap());
        });
        ui.add_space(gap);

        // The live tone (edits included), in signal-chain order.
        let blocks: Vec<(usize, usize)> = tonex
            .chain_order
            .iter()
            .map(|&b| b as usize)
            .filter(|&b| b < tonex.fx.len() && tonex.fx[b].enabled)
            .map(|b| (b, fx_effective_block(b, tonex.fx[b].model)))
            .collect();
        let names = |kinds: [usize; 2]| {
            blocks.iter().filter(|(_, e)| kinds.contains(e)).map(|&(b, _)| block_subtitle(tonex, b)).collect::<Vec<_>>().join("  +  ")
        };
        let amp = names([FX_NAM1, FX_NAM2]);
        let cab = names([FX_CAB1, FX_CAB2]);
        // The app's tempo only means something for a Delay / Mod synced to it (Tap Tempo, or a
        // sync division other than Free in the editor).
        let synced = blocks.iter().find_map(|&(b, e)| {
            if !matches!(e, FX_DELAY | FX_MOD | FX_MOD2) {
                return None;
            }
            let sync = tonex.tempo.get(b);
            (sync != TempoSubdiv::Free).then(|| format!("{:.0} BPM  ·  {} {}", tonex.bpm, block_meta(e).1, sync.label()))
        });
        ui.horizontal_wrapped(|ui| {
            ui.spacing_mut().item_spacing = if m.compact || m.short { vec2(18.0, 6.0) } else { vec2(36.0, 10.0) };
            stat(ui, "AMP", if amp.is_empty() { "Off" } else { &amp }, block_meta(FX_NAM1).2, m);
            if !cab.is_empty() {
                stat(ui, "CAB", &cab, block_meta(FX_CAB1).2, m);
            }
            if let Some(tempo) = &synced {
                stat(ui, "TEMPO", tempo, block_meta(FX_DELAY).2, m);
            }
        });

        // The amp's knobs, as on the pedal: no reaching down mid-song.
        ui.add_space(gap);
        amp_knobs(ui, tonex, m, out);

        // Which effect's settings are open: the one picked with its ⚙, else (Pedalboard mode) the
        // focused block, as the pedal's knobs edit that one.
        let open_id = egui::Id::new("stage_fx_open");
        let mut open: Option<usize> = ui.ctx().data(|d| d.get_temp(open_id)).flatten();
        let fx = stage_fx_blocks(tonex);
        if open.is_some_and(|b| !fx.contains(&b)) {
            open = None;
        }
        if !fx.is_empty() {
            ui.add_space(gap);
            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing = if m.compact || m.short { vec2(8.0, 8.0) } else { vec2(10.0, 10.0) };
                for (i, &b) in fx.iter().enumerate() {
                    let focused = footswitch(tonex) == Footswitch::Pedalboard && tonex.pb_focus as usize == b;
                    let (toggle, settings) = fx_chip(ui, tonex, b, i + 1, focused, open == Some(b), m);
                    if toggle {
                        out.push(Intent::Tonex(TonexIntent::SetFxEnable { block: b, enabled: !tonex.fx[b].enabled }));
                    }
                    if settings {
                        open = if open == Some(b) { None } else { Some(b) };
                    }
                }
            });
        }
        ui.ctx().data_mut(|d| d.insert_temp(open_id, open));
        let shown =
            open.or_else(|| (footswitch(tonex) == Footswitch::Pedalboard).then_some(tonex.pb_focus as usize).filter(|b| fx.contains(b)));
        let used = if let Some(b) = shown {
            ui.add_space(gap);
            fx_settings(ui, tonex, b, m, out);
            4.0
        } else {
            3.0
        };
        let content = ui.cursor().top() - top - gap * used;
        ui.ctx().data_mut(|d| d.insert_temp(natural_id, (content.max(0.0), used)));
        ui.set_min_height(inner_h);
    });
    // Accent bar in the slot's LED colour down the card's left edge.
    let r = resp.response.rect;
    let bar = egui::Rect::from_min_max(pos2(r.left() + 1.0, r.top() + 12.0), pos2(r.left() + 6.0, r.bottom() - 12.0));
    ui.painter().rect_filled(bar, CornerRadius::same(3), led);
}

/// Gain / Bass / Mid / Treble / Volume of the playing preset as big sliders (0-10, like the pedal).
/// Bass / Mid / Treble turn the preset's EQ block, not the capture, so they sit in their own
/// "EQ" group in the EQ block's colour (wide: GAIN | EQ | VOLUME in one row; narrow: GAIN and
/// VOLUME, then the EQ group below).
fn amp_knobs(ui: &mut egui::Ui, tonex: &TonexManager, m: StageMetrics, out: &mut Vec<Intent>) {
    let gain_src = if tonex.fx[FX_NAM1].model == 0 { "NAM 1" } else { "Amp 1" };
    let nam_col = block_meta(FX_NAM1).2;
    let eq_col = block_meta(FX_EQ).2;
    let avail = ui.available_width().max(120.0);
    let gap = if m.compact || m.short { 10.0 } else { 22.0 };
    // The EQ group's frame: inner margin on each side plus its stroke.
    let pad = if m.compact || m.short { 8.0 } else { 10.0 };
    let wide = avail >= 560.0;
    let knob = |ui: &mut egui::Ui, w: f32, label: &str, src: Option<&str>, cc: u8, value: u8, col: Color32, out: &mut Vec<Intent>| {
        // With "volume follows knob" the pedal's Main knob sets the volume, not the preset.
        let follows = cc == CC_VOLUME && tonex.vol_follow_knob;
        let shown = if follows {
            "pedal knob".to_owned()
        } else if cc == CC_VOLUME {
            format!("{:.1} · {}", value as f32 * 10.0 / 127.0, pod_midi::tonex::master_volume_label(value))
        } else {
            format!("{:.1}", value as f32 * 10.0 / 127.0)
        };
        let r = big_slider(ui, w, label, src, value, &shown, col, !follows, m);
        if follows {
            r.1.on_hover_text("Volume follows the pedal's Main knob (Output card in the editor)");
        } else if let Some(v) = r.0 {
            out.push(Intent::Tonex(TonexIntent::SetCc { cc, value: v }));
        }
    };
    let eq_group = |ui: &mut egui::Ui, w: f32, out: &mut Vec<Intent>| {
        egui::Frame::NONE
            .fill(eq_col.gamma_multiply(0.07))
            .stroke(Stroke::new(1.0_f32, eq_col.gamma_multiply(0.45)))
            .corner_radius(CornerRadius::same(12))
            .inner_margin(egui::Margin::same(pad as i8))
            .show(ui, |ui| {
                ui.vertical(|ui| {
                    ui.horizontal(|ui| {
                        bold_label(ui, "EQ", if m.compact || m.short { 13.0 } else { 15.0 }, eq_col);
                        let note = if tonex.fx[FX_EQ].enabled { "the preset's EQ block" } else { "the preset's EQ block (off)" };
                        ui.label(RichText::new(note).size(if m.compact || m.short { 10.5 } else { 12.0 }).color(theme::MUTED));
                    })
                    .response
                    .on_hover_text("Bass, Mid and Treble turn the EQ block in the signal flow (as the pedal's knobs do), not the NAM capture");
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = gap;
                        knob(ui, w, "BASS", None, CC_BASS, tonex.bass, eq_col, out);
                        knob(ui, w, "MID", None, CC_MID, tonex.mid, eq_col, out);
                        knob(ui, w, "TREBLE", None, CC_TREBLE, tonex.treble, eq_col, out);
                    });
                });
            });
    };
    ui.horizontal_wrapped(|ui| {
        ui.spacing_mut().item_spacing = vec2(gap, if m.short { 6.0 } else { 10.0 });
        if wide {
            // GAIN | [EQ: BASS MID TREBLE] | VOLUME: five knobs, four gaps, the group's padding.
            let w = ((avail - gap * 4.0 - pad * 2.0 - 2.0) / 5.0).floor().max(72.0);
            knob(ui, w, "GAIN", Some(gain_src), CC_GAIN, tonex.gain, nam_col, out);
            eq_group(ui, w, out);
            knob(ui, w, "VOLUME", Some("Output"), CC_VOLUME, tonex.volume, nam_col, out);
        } else {
            let w2 = ((avail - gap) / 2.0).floor().max(72.0).min(avail);
            knob(ui, w2, "GAIN", Some(gain_src), CC_GAIN, tonex.gain, nam_col, out);
            knob(ui, w2, "VOLUME", Some("Output"), CC_VOLUME, tonex.volume, nam_col, out);
            ui.end_row();
            let w3 = ((avail - gap * 2.0 - pad * 2.0 - 2.0) / 3.0).floor().max(56.0);
            eq_group(ui, w3, out);
        }
    });
}

/// The open effect's four main settings (the ones the pedal's knobs edit in Pedalboard mode).
fn fx_settings(ui: &mut egui::Ui, tonex: &TonexManager, block: usize, m: StageMetrics, out: &mut Vec<Intent>) {
    let fb = tonex.fx[block];
    let (cat, _, col) = block_meta(fx_effective_block(block, fb.model));
    egui::Frame::NONE
        .fill(col.gamma_multiply(0.07))
        .stroke(Stroke::new(1.0_f32, col.gamma_multiply(0.45)))
        .corner_radius(CornerRadius::same(12))
        .inner_margin(egui::Margin::symmetric(if m.compact || m.short { 12 } else { 18 }, if m.short { 8 } else { 12 }))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.horizontal_wrapped(|ui| {
                bold_label(ui, cat, if m.compact || m.short { 16.0 } else { 22.0 }, col);
                ui.label(RichText::new(block_subtitle(tonex, block)).size(if m.compact || m.short { 15.0 } else { 20.0 }).strong().color(theme::TEXT));
                if !fb.enabled {
                    ui.label(RichText::new("(off)").size(13.0).color(theme::MUTED));
                }
            });
            ui.add_space(6.0);
            let avail = ui.available_width().max(120.0);
            let gap = if m.compact || m.short { 10.0 } else { 22.0 };
            let cols: f32 = if avail >= 380.0 { 4.0 } else { 2.0 };
            let w = ((avail - gap * (cols - 1.0)) / cols).floor().max(72.0).min(avail);
            ui.horizontal_wrapped(|ui| {
                ui.spacing_mut().item_spacing = vec2(gap, 8.0);
                let is_delay = fx_effective_block(block, fb.model) == FX_DELAY;
                for pidx in 0..4 {
                    let label = knob_menu::setting_label(ui.ctx(), block, fb.model, pidx).to_uppercase();
                    let value = fb.p[pidx];
                    // A delay's Time: in ms, and only as long as the delay memory left allows (as in the editor).
                    let time = is_delay && pidx == 0;
                    let shown = if time {
                        let sub = fx_sub_model(block, fb.model);
                        let ms = if tonex.sdram_delay_supported() {
                            pod_midi::tonex::delay_time_ms_sdram(sub, value)
                        } else {
                            pod_midi::tonex::delay_time_ms(sub, value)
                        };
                        format!("{ms:.0} ms")
                    } else {
                        format!("{:.0}%", value as f32 * 100.0 / 127.0)
                    };
                    let max = if time { tonex.delay_time_limit(block).map_or(127, |(m, _)| m) } else { 127 };
                    if let (Some(v), _) = big_slider(ui, w, &label, None, value, &shown, col, true, m) {
                        let v = v.min(max);
                        if v != value {
                            out.push(Intent::Tonex(TonexIntent::SetFxParam { block, pidx, value: v }));
                        }
                    }
                }
            });
        });
}

/// A wide, touch-friendly slider (0-127): label (with optional muted source block sub-label),
/// thick track, and value below. Returns the new value while it's dragged or clicked.
fn big_slider(
    ui: &mut egui::Ui,
    w: f32,
    label: &str,
    sub_label: Option<&str>,
    value: u8,
    shown: &str,
    col: Color32,
    enabled: bool,
    m: StageMetrics,
) -> (Option<u8>, egui::Response) {
    let dense = m.compact || m.short;
    let extra = if sub_label.is_some() { if dense { 13.0 } else { 16.0 } } else { 0.0 };
    let base_h = if m.short { 64.0 } else if m.compact { 72.0 } else { 92.0 };
    let (rect, resp) = ui.allocate_exact_size(vec2(w, base_h + extra), if enabled { Sense::click_and_drag() } else { Sense::hover() });
    let col = if enabled { col } else { theme::MUTED };
    let p = ui.painter();
    let lbl_sz = if dense { 16.0 } else { 25.0 };
    let lbl = fit_galley(ui, label, lbl_sz, col, w);
    bold_galley(p, pos2(rect.center().x - lbl.size().x / 2.0, rect.top()), &lbl, col);
    if let Some(sub) = sub_label {
        let sub_sz = if dense { 10.5 } else { 12.5 };
        let sub_y = if dense { 19.0 } else { 28.0 };
        let sub_g = fit_galley(ui, sub, sub_sz, theme::MUTED, w);
        p.galley(pos2(rect.center().x - sub_g.size().x / 2.0, rect.top() + sub_y), sub_g, theme::MUTED);
    }
    let inset = if dense { 10.0 } else { 14.0 };
    let track_top = if m.short { 28.0 } else if m.compact { 32.0 } else { 42.0 };
    let track_h = if dense { 10.0 } else { 12.0 };
    let track = egui::Rect::from_min_max(
        pos2(rect.left() + inset, rect.top() + track_top + extra),
        pos2(rect.right() - inset, rect.top() + track_top + track_h + extra),
    );
    let frac = value as f32 / 127.0;
    p.rect_filled(track, CornerRadius::same(6), Color32::from_rgb(34, 37, 46));
    let fill = egui::Rect::from_min_max(track.min, pos2(track.left() + track.width() * frac, track.bottom()));
    p.rect_filled(fill, CornerRadius::same(6), col.gamma_multiply(if enabled { 0.85 } else { 0.4 }));
    let thumb = pos2(track.left() + track.width() * frac, track.center().y);
    let active = resp.hovered() || resp.dragged();
    let r = if dense {
        if active { 12.0 } else { 10.0 }
    } else if active {
        15.0
    } else {
        13.0
    };
    p.circle_filled(thumb, r, Color32::WHITE);
    p.circle_stroke(thumb, r, Stroke::new(2.0_f32, col));
    let val_col = if enabled { Color32::WHITE } else { theme::MUTED };
    let val_sz = if dense { 15.0 } else { 20.0 };
    let val_y = if m.short { 45.0 } else if m.compact { 51.0 } else { 66.0 };
    let val = fit_galley(ui, shown, val_sz, val_col, w);
    bold_galley(ui.painter(), pos2(rect.center().x - val.size().x / 2.0, rect.top() + val_y + extra), &val, val_col);
    if enabled && resp.hovered() {
        ui.ctx().set_cursor_icon(egui::CursorIcon::ResizeHorizontal);
    }
    let new = (enabled && (resp.dragged() || resp.clicked()))
        .then(|| resp.interact_pointer_pos())
        .flatten()
        .map(|pos| (((pos.x - track.left()) / track.width().max(1.0)).clamp(0.0, 1.0) * 127.0).round() as u8)
        .filter(|&v| v != value);
    (new, resp)
}

/// An effect as a big on/off switch: lit in its colour when on, a dim outline when off. Shows
/// its key (1-9) in the corner, and a ⚙ on the right that opens its settings. Returns (switch
/// clicked, ⚙ clicked).
fn fx_chip(ui: &mut egui::Ui, tonex: &TonexManager, block: usize, n: usize, focused: bool, open: bool, m: StageMetrics) -> (bool, bool) {
    let fb = tonex.fx[block];
    let (cat, _, base) = block_meta(fx_effective_block(block, fb.model));
    let on = fb.enabled;
    let col = if on && tonex.bypass { theme::MUTED } else { base };
    let dense = m.compact || m.short;
    let name = block_subtitle(tonex, block);
    let key_w = if n <= 9 { if dense { 20.0 } else { 26.0 } } else { 0.0 };
    let gear_w = if dense { 34.0 } else { 40.0 };
    let max_w = ui.available_width().max(120.0);
    let max_text_w = (max_w - 24.0 - key_w - gear_w).max(52.0);
    let cat_g = fit_galley(ui, cat, if dense { 14.5 } else { 20.0 }, col, max_text_w);
    let name_g = fit_galley(ui, &name, if dense { 13.5 } else { 18.0 }, if on { Color32::WHITE } else { theme::MUTED }, max_text_w);
    let w = (16.0 + key_w + cat_g.size().x.max(name_g.size().x) + 12.0 + gear_w).min(max_w);
    let h = if dense { 54.0 } else { 74.0 };
    let (rect, _) = ui.allocate_exact_size(vec2(w, h), Sense::hover());
    let main_rect = egui::Rect::from_min_max(rect.min, pos2(rect.right() - gear_w, rect.bottom()));
    let gear_rect = egui::Rect::from_min_max(pos2(rect.right() - gear_w, rect.top()), rect.max);
    let resp = ui.interact(main_rect, egui::Id::new(("stage_chip", block)), Sense::click());
    let gear = ui.interact(gear_rect, egui::Id::new(("stage_chip_gear", block)), Sense::click());
    let hovered = resp.hovered();
    let p = ui.painter();
    let fill = if on {
        col.gamma_multiply(if hovered { 0.30 } else { 0.22 })
    } else if hovered {
        Color32::from_rgb(26, 29, 37)
    } else {
        CARD_BG
    };
    p.rect_filled(rect, CornerRadius::same(12), fill);
    let edge = if on { Stroke::new(2.0_f32, col) } else { Stroke::new(1.0_f32, col.gamma_multiply(0.35)) };
    p.rect_stroke(rect, CornerRadius::same(12), edge, egui::StrokeKind::Inside);
    if focused {
        // Pedalboard mode: the block the pedal's knobs and footswitch hold work on.
        p.rect_stroke(rect.expand(4.0), CornerRadius::same(15), Stroke::new(2.0_f32, Color32::WHITE), egui::StrokeKind::Inside);
    }
    let mut x = rect.left() + if dense { 10.0 } else { 14.0 };
    if n <= 9 {
        // Key badge, like the pedal's footswitch LED: filled when on.
        let r_dot = if dense { 8.0 } else { 10.0 };
        let c = pos2(x + r_dot, rect.center().y);
        if on {
            p.circle_filled(c, r_dot, col);
        } else {
            p.circle_stroke(c, r_dot, Stroke::new(1.2_f32, col.gamma_multiply(0.5)));
        }
        let key_col = if on { Color32::from_rgb(12, 13, 17) } else { col.gamma_multiply(0.7) };
        p.text(c, egui::Align2::CENTER_CENTER, n.to_string(), egui::FontId::monospace(if dense { 10.5 } else { 12.0 }), key_col);
        x += key_w;
    }
    let text_w = cat_g.size().x.max(name_g.size().x);
    let cat_y = if dense { 7.0 } else { 9.0 };
    let name_y = if dense { 29.0 } else { 40.0 };
    bold_galley(p, pos2(x + (text_w - cat_g.size().x) / 2.0, rect.top() + cat_y), &cat_g, col);
    p.galley(pos2(x + (text_w - name_g.size().x) / 2.0, rect.top() + name_y), name_g, Color32::WHITE);
    // Settings corner, split off by a thin line.
    let sep_x = gear_rect.left();
    p.line_segment([pos2(sep_x, rect.top() + 10.0), pos2(sep_x, rect.bottom() - 10.0)], Stroke::new(1.0_f32, col.gamma_multiply(0.35)));
    if gear.hovered() || open {
        p.rect_filled(gear_rect.shrink(4.0), CornerRadius::same(9), col.gamma_multiply(if open { 0.35 } else { 0.2 }));
    }
    let gear_col = if open { Color32::WHITE } else { col.gamma_multiply(0.8) };
    p.text(gear_rect.center(), egui::Align2::CENTER_CENTER, "⚙", egui::FontId::proportional(if dense { 15.0 } else { 18.0 }), gear_col);
    let key = if n <= 9 { format!(" or press {n}") } else { String::new() };
    let toggle = resp.on_hover_text(format!("{cat}: click{key} to switch it {}", if on { "off" } else { "on" })).clicked();
    let settings = gear.on_hover_text(format!("{cat} settings")).clicked();
    (toggle, settings)
}

/// A small caps label over a value, e.g. AMP / Fender Twin.
fn stat(ui: &mut egui::Ui, label: &str, value: &str, col: Color32, m: StageMetrics) {
    let dense = m.compact || m.short;
    ui.vertical(|ui| {
        ui.spacing_mut().item_spacing.y = 2.0;
        bold_label(ui, label, if dense { 13.0 } else { 22.0 }, col);
        let max_w = ui.available_width().max(80.0);
        let g = fit_galley(ui, value, if dense { 16.0 } else { 26.0 }, theme::TEXT, max_w);
        let (r, _) = ui.allocate_exact_size(g.size(), Sense::hover());
        bold_galley(ui.painter(), r.min, &g, theme::TEXT);
    });
}

/// The big buttons along the bottom: what the footswitch does in its current mode.
fn footswitch_bar(ui: &mut egui::Ui, tonex: &TonexManager, m: StageMetrics, nav_h: f32, out: &mut Vec<Intent>) {
    let gap = if m.compact || m.short { 8.0 } else { 16.0 };
    let full = ui.available_width().max(120.0);
    let split = |n: f32| ((full - gap * (n - 1.0)) / n).max(40.0);
    let slot_btn = |ui: &mut egui::Ui, w: f32, caption: &str, slot: Option<u8>, lit: bool| {
        let num = slot.map(|s| (format!("{:02}  ", s + 1), slot_pedal_led_color(tonex, s).0));
        let title = slot.map_or("—".to_owned(), |s| slot_title(tonex, s));
        let lit = (lit && slot.is_some()).then(|| num.as_ref().map_or(theme::OK, |n| n.1));
        big_button(ui, w, nav_h, caption, num, &title, lit, slot.is_some())
    };
    ui.horizontal(|ui| {
        ui.spacing_mut().item_spacing.x = gap;
        match footswitch(tonex) {
            Footswitch::AB => {
                let w = split(2.0);
                for (i, slot) in [tonex.ab_slot_a, tonex.ab_slot_b].into_iter().enumerate() {
                    let caption = if m.compact {
                        if i == 0 { "A · TAP" } else { "B · TAP" }
                    } else if i == 0 {
                        "A   ·   TAP TO SWITCH"
                    } else {
                        "B   ·   TAP TO SWITCH"
                    };
                    let on = tonex.active_slot == slot;
                    let target = slot_usable(tonex, tonex.is_connected(), slot as usize).then_some(slot);
                    if slot_btn(ui, w, caption, target, on).on_hover_text("Space / ← / → switch A ↔ B").clicked() && !on {
                        out.push(Intent::Tonex(TonexIntent::SelectSlot(slot)));
                    }
                }
            }
            Footswitch::Cycle => {
                let w = split(2.0);
                let cycle = cycle_slots(tonex);
                for forward in [false, true] {
                    let target = neighbour_slot(tonex, forward);
                    let step = target
                        .and_then(|t| cycle.iter().position(|&s| s == t as usize))
                        .map_or(String::new(), |i| format!(" · {}", (b'A' + i as u8) as char));
                    let caption = if forward { format!("NEXT ▶{step}") } else { format!("◀ PREV{step}") };
                    let hover =
                        if forward { "Next step, as a footswitch tap (Space / → / Page Down)" } else { "Previous step (← / Page Up)" };
                    let resp = slot_btn(ui, w, &caption, target, false).on_hover_text(hover);
                    if resp.clicked() {
                        if let Some(s) = target {
                            out.push(Intent::Tonex(TonexIntent::SelectSlot(s)));
                        }
                    }
                    map_step_button(&resp, forward, out);
                }
            }
            Footswitch::Stomp => {
                let side = (split(3.0) * 1.05).min((full - 2.0 * gap) * 0.36);
                let mid = (full - 2.0 * (side + gap)).max(40.0);
                let prev = neighbour_slot(tonex, false);
                let prev_cap = if m.compact { "◀ PREV" } else { "◀  PREVIOUS   ·   ALT + HOLD" };
                let resp = slot_btn(ui, side, prev_cap, prev, false).on_hover_text("← / Page Up");
                if resp.clicked() {
                    if let Some(s) = prev {
                        out.push(Intent::Tonex(TonexIntent::SelectSlot(s)));
                    }
                }
                map_step_button(&resp, false, out);
                let title = if tonex.bypass { "Bypassed" } else { "Rig active" };
                let lit = tonex.bypass.then_some(theme::WARN);
                if big_button(ui, mid, nav_h, if m.compact { "BYPASS" } else { "TAP: BYPASS" }, None, title, lit, true)
                    .on_hover_text("Space / B")
                    .clicked()
                {
                    out.push(Intent::Tonex(TonexIntent::ToggleBypass));
                }
                let next = neighbour_slot(tonex, true);
                let next_cap = if m.compact { "NEXT ▶" } else { "NEXT  ▶   ·   HOLD" };
                let resp = slot_btn(ui, side, next_cap, next, false).on_hover_text("→ / Page Down");
                if resp.clicked() {
                    if let Some(s) = next {
                        out.push(Intent::Tonex(TonexIntent::SelectSlot(s)));
                    }
                }
                map_step_button(&resp, true, out);
            }
            Footswitch::Looper => {
                let w = split(3.0);
                for i in 0..3u8 {
                    let state = tonex.looper_loops[i as usize].0;
                    let (word, col) = match state {
                        1 => ("Recording", Color32::from_rgb(220, 70, 70)),
                        2 => ("Playing", theme::OK),
                        3 => ("Muted", Color32::from_rgb(210, 170, 70)),
                        _ => (if m.compact { "Empty" } else { "Empty: tap to record" }, theme::MUTED),
                    };
                    let sel = tonex.looper_sel == i;
                    let caption = if sel && !m.compact {
                        format!("LOOP {}   ·   SELECTED", i + 1)
                    } else {
                        format!("LOOP {}", i + 1)
                    };
                    let lit = (state != 0 || sel).then_some(if state == 0 { theme::TEXT } else { col });
                    let hover = if sel { "Tap: record / play / mute (Space)" } else { "Tap: record / play / mute this loop" };
                    if big_button(ui, w, nav_h, &caption, None, word, lit, true).on_hover_text(hover).clicked() {
                        out.push(Intent::ControlAction(TonexAction::LooperTap(i)));
                    }
                }
            }
            Footswitch::Pedalboard => {
                let side = (split(3.0) * 0.9).min((full - 2.0 * gap) * 0.32);
                let mid = (full - 2.0 * (side + gap)).max(40.0);
                let block_title = |b: usize| {
                    let (cat, _, col) = block_meta(fx_effective_block(b, tonex.fx[b].model));
                    (format!("{cat}  {}", block_subtitle(tonex, b)), col)
                };
                for forward in [false, true] {
                    if forward {
                        let f = (tonex.pb_focus as usize).min(tonex.fx.len() - 1);
                        let on = tonex.fx[f].enabled;
                        let (title, col) = block_title(f);
                        let caption = if m.compact {
                            if on { "ON" } else { "OFF" }
                        } else if on {
                            "FOCUSED   ·   HOLD: SWITCH OFF"
                        } else {
                            "FOCUSED   ·   HOLD: SWITCH ON"
                        };
                        if big_button(ui, mid, nav_h, caption, None, &title, on.then_some(col), true).clicked() {
                            out.push(Intent::Tonex(TonexIntent::SetFxEnable { block: f, enabled: !on }));
                        }
                    }
                    let b = focus_step(tonex, forward);
                    let (title, _) = block_title(b);
                    let caption = if m.compact {
                        if forward { "NEXT ▶" } else { "◀ PREV" }
                    } else if forward {
                        "FOCUS NEXT  ▶   ·   TAP"
                    } else {
                        "◀  FOCUS PREVIOUS"
                    };
                    let hover = if forward { "Space / →" } else { "←" };
                    if big_button(ui, side, nav_h, caption, None, &title, None, true).on_hover_text(hover).clicked() {
                        out.push(Intent::Tonex(TonexIntent::SetCc { cc: CC_PB_FOCUS, value: b as u8 }));
                    }
                }
            }
        }
    });
}

/// A big card button: a bold caption on top, then an optional number (in its own colour) and a
/// title, all centred. `lit` fills it in that colour (the active preset, bypass on, a playing loop…).
fn big_button(
    ui: &mut egui::Ui,
    w: f32,
    h: f32,
    caption: &str,
    num: Option<(String, Color32)>,
    title: &str,
    lit: Option<Color32>,
    enabled: bool,
) -> egui::Response {
    let hk = (h / 124.0).clamp(0.52, 1.0);
    let wk = if openrig_core::layout::get(ui.ctx()).compact() || w < 260.0 {
        (w / 280.0).clamp(0.52, 1.0)
    } else {
        1.0
    };
    let k = hk.min(wk);
    let (rect, resp) = ui.allocate_exact_size(vec2(w, h), if enabled { Sense::click() } else { Sense::hover() });
    let hovered = enabled && resp.hovered();
    let p = ui.painter();
    let radius = (16.0 * hk).round().clamp(10.0, 16.0) as u8;
    let fill = match lit {
        Some(c) => c.gamma_multiply(if hovered { 0.30 } else { 0.22 }),
        None if hovered => Color32::from_rgb(27, 31, 40),
        None => CARD_BG,
    };
    p.rect_filled(rect, CornerRadius::same(radius), fill);
    let edge = lit.map_or(Stroke::new(1.0_f32, CARD_EDGE), |c| Stroke::new(2.0_f32, c));
    p.rect_stroke(rect, CornerRadius::same(radius), edge, egui::StrokeKind::Inside);

    let pad = (18.0 * k).clamp(8.0, 20.0);
    let inner_w = (w - pad * 2.0).max(16.0);
    let cap_col = lit.unwrap_or(Color32::from_rgb(170, 176, 190));
    let cap = fit_galley(ui, caption, (26.0 * k).clamp(11.0, 28.0), cap_col, inner_w);
    let mut job = egui::text::LayoutJob::default();
    if let Some((n, c)) = &num {
        job.append(n, 0.0, egui::TextFormat::simple(egui::FontId::monospace((24.0 * k).clamp(12.0, 26.0)), *c));
    }
    let title_col = if enabled { Color32::WHITE } else { theme::MUTED };
    job.append(title, 0.0, egui::TextFormat::simple(egui::FontId::proportional((28.0 * k).clamp(13.0, 30.0)), title_col));
    job.wrap = egui::text::TextWrapping::truncate_at_width(inner_w);
    let galley = ui.fonts(|f| f.layout_job(job));
    let mid_gap = (8.0 * hk).max(4.0);
    let total_h = cap.size().y + mid_gap + galley.size().y;
    let top_y = rect.center().y - total_h * 0.5;
    bold_galley(p, pos2(rect.center().x - cap.size().x / 2.0, top_y), &cap, cap_col);
    ui.painter().galley(pos2(rect.center().x - galley.size().x / 2.0, top_y + cap.size().y + mid_gap), galley, Color32::WHITE);
    resp
}

/// `text` on one line at `size`, cut with … to fit `max_w`.
fn fit_galley(ui: &egui::Ui, text: &str, size: f32, col: Color32, max_w: f32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::simple_singleline(text.to_owned(), egui::FontId::proportional(size), col);
    job.wrap = egui::text::TextWrapping::truncate_at_width(max_w.max(10.0));
    ui.fonts(|f| f.layout_job(job))
}

/// The bundled font has no bold weight: draw it twice, a hair apart, so it reads heavier.
fn bold_galley(p: &egui::Painter, pos: egui::Pos2, g: &std::sync::Arc<egui::Galley>, col: Color32) {
    p.galley(pos, g.clone(), col);
    p.galley(pos + vec2(0.8, 0.0), g.clone(), col);
}

/// A bold label taking its own space.
fn bold_label(ui: &mut egui::Ui, text: &str, size: f32, col: Color32) -> egui::Response {
    let g = ui.painter().layout_no_wrap(text.to_owned(), egui::FontId::proportional(size), col);
    let (rect, resp) = ui.allocate_exact_size(g.size() + vec2(1.0, 0.0), Sense::hover());
    bold_galley(ui.painter(), rect.min, &g, col);
    resp
}

/// The tuner, sized for reading from a few metres away.
fn show_big_tuner(ui: &mut egui::Ui, tonex: &TonexManager) {
    let locked = tonex.tuner_locked;
    let cents = tonex.tuner_cents;
    let in_tune = locked && cents.abs() <= 4;
    let col = if in_tune {
        theme::OK
    } else if !locked {
        theme::MUTED
    } else if cents.abs() <= 15 {
        theme::WARN
    } else {
        theme::ERR
    };
    ui.vertical_centered(|ui| {
        let hdr = if tonex.tuner_mute { "TUNER (MUTED)" } else { "TUNER (LIVE)" };
        ui.label(RichText::new(hdr).size(20.0).strong().color(TUNER_COL));
        let note = if locked { midi_note_label(tonex.tuner_note) } else { "--".into() };
        ui.label(RichText::new(note).size(160.0).strong().monospace().color(if locked { col } else { theme::MUTED }));

        let w = (ui.available_width() * 0.8).max(200.0);
        let (rect, _) = ui.allocate_exact_size(vec2(w, 40.0), Sense::hover());
        let p = ui.painter();
        p.rect_filled(rect, CornerRadius::same(8), Color32::from_rgb(20, 22, 28));
        let cx = rect.center().x;
        p.line_segment([pos2(cx, rect.top() + 2.0), pos2(cx, rect.bottom() - 2.0)], Stroke::new(3.0_f32, theme::OK));
        if locked {
            let frac = (cents as f32 / 50.0).clamp(-1.0, 1.0);
            p.circle_filled(pos2(cx + frac * rect.width() * 0.47, rect.center().y), 16.0, col);
        }
        ui.add_space(8.0);
        let txt = if !locked {
            "Pluck a string…".to_owned()
        } else if in_tune {
            format!("{cents:+} cents · IN TUNE")
        } else if cents < 0 {
            format!("{cents:+} cents · FLAT (tune up)")
        } else {
            format!("{cents:+} cents · SHARP (tune down)")
        };
        ui.label(RichText::new(txt).size(28.0).monospace().color(col));
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mgr() -> TonexManager {
        let mut m = TonexManager::new(egui::Context::default());
        // Offline: Stage view steps through the named presets of the setlist.
        for p in m.presets_mut().iter_mut() {
            p.name.clear();
        }
        // Stomp Bypass: holding the footswitch steps through every preset.
        m.stomp_mode = 1;
        m
    }

    #[test]
    fn previous_and_next_skip_empty_slots_and_wrap_around() {
        let mut m = mgr();
        m.presets_mut()[2].name = "Verse".into();
        m.presets_mut()[9].name = "Solo".into();
        m.presets_mut()[14].name = "Outro".into();
        m.active_slot = 14;
        assert_eq!(neighbour_slot(&m, true), Some(2), "after the last comes the first");
        assert_eq!(neighbour_slot(&m, false), Some(9));
        m.active_slot = 2;
        assert_eq!(neighbour_slot(&m, false), Some(14), "before the first comes the last");
        assert_eq!(neighbour_slot(&m, true), Some(9));
    }

    #[test]
    fn in_cycle_mode_previous_and_next_follow_the_footswitch_cycle() {
        let mut m = mgr();
        for s in [0, 1, 2, 4, 7] {
            m.presets_mut()[s].name = format!("P{s}");
        }
        m.stomp_mode = 2;
        m.ext_count = 4;
        m.ext_slots[..4].copy_from_slice(&[0, 1, 2, 4]);
        m.active_slot = 2;
        assert_eq!(neighbour_slot(&m, true), Some(4), "slot 4 (not 3 or 7) is the next step");
        m.active_slot = 4;
        assert_eq!(neighbour_slot(&m, true), Some(0), "wraps to the cycle's first step");
        m.active_slot = 0;
        assert_eq!(neighbour_slot(&m, false), Some(4));
        m.active_slot = 7;
        assert_eq!((neighbour_slot(&m, true), neighbour_slot(&m, false)), (Some(0), Some(4)), "from outside the cycle");
    }

    #[test]
    fn in_a_b_mode_both_ways_go_to_the_other_preset() {
        let mut m = mgr();
        for s in [3, 6, 9] {
            m.presets_mut()[s].name = format!("P{s}");
        }
        m.stomp_mode = 0;
        m.ab_slot_a = 3;
        m.ab_slot_b = 9;
        m.active_slot = 3;
        assert_eq!((neighbour_slot(&m, true), neighbour_slot(&m, false)), (Some(9), Some(9)));
        m.active_slot = 9;
        assert!(matches!(tap_intent(&m), Some(Intent::Tonex(TonexIntent::SelectSlot(3)))));
    }

    #[test]
    fn stomp_tap_bypasses_and_looper_tap_taps_the_selected_loop() {
        let mut m = mgr();
        assert!(matches!(tap_intent(&m), Some(Intent::Tonex(TonexIntent::ToggleBypass))));
        m.stomp_mode = 3;
        m.looper_sel = 1;
        assert!(matches!(tap_intent(&m), Some(Intent::ControlAction(TonexAction::LooperTap(1)))));
        assert!(step_intent(&m, true).is_none(), "the looper's footswitch doesn't change presets");
    }

    /// A controller's or key's previous / next preset steps as Stage view's ◀ / ▶, and through
    /// every preset in the modes whose footswitch steps through something else.
    #[test]
    fn previous_and_next_preset_mappings_follow_the_footswitch_order() {
        let mut m = mgr();
        for s in [2, 9, 14] {
            m.presets_mut()[s].name = format!("Song {s}");
        }
        m.active_slot = 14;
        assert_eq!((preset_step(&m, true), preset_step(&m, false)), (Some(2), Some(9)), "Stomp: as ◀ / ▶");
        for looper_or_pedalboard in [3, 4] {
            m.stomp_mode = looper_or_pedalboard;
            assert_eq!(neighbour_slot(&m, true), None);
            assert_eq!((preset_step(&m, true), preset_step(&m, false)), (Some(2), Some(9)), "mode {looper_or_pedalboard}: every preset");
        }
        m.stomp_mode = 0;
        m.ab_slot_a = 2;
        m.ab_slot_b = 9;
        m.active_slot = 2;
        assert_eq!(preset_step(&m, true), Some(9), "A/B: the other one");
    }

    #[test]
    fn in_pedalboard_mode_the_arrows_move_the_focus_along_the_chain() {
        let mut m = mgr();
        m.stomp_mode = 4;
        m.pb_focus = m.chain_order[0];
        let next = m.chain_order[1];
        let last = m.chain_order[m.chain_order.len() - 1];
        assert!(matches!(step_intent(&m, true), Some(Intent::Tonex(TonexIntent::SetCc { cc: CC_PB_FOCUS, value })) if value == next));
        assert!(matches!(step_intent(&m, false), Some(Intent::Tonex(TonexIntent::SetCc { cc: CC_PB_FOCUS, value })) if value == last));
        assert!(neighbour_slot(&m, true).is_none());
    }

    #[test]
    fn a_lone_preset_has_no_neighbours() {
        let mut m = mgr();
        m.presets_mut()[5].name = "Only".into();
        m.active_slot = 5;
        assert_eq!(neighbour_slot(&m, true), None);
        assert_eq!(neighbour_slot(&m, false), None);
    }

    #[test]
    fn number_keys_switch_the_effects_in_chain_order() {
        let m = mgr();
        let fx = stage_fx_blocks(&m);
        assert!(!fx.is_empty());
        assert!(fx.iter().all(|&b| ![FX_NAM1, FX_NAM2, FX_CAB1, FX_CAB2].contains(&fx_effective_block(b, m.fx[b].model))));
        let first = fx[0];
        match toggle_intent(&m, 1) {
            Some(TonexIntent::SetFxEnable { block, enabled }) => {
                assert_eq!(block, first);
                assert_eq!(enabled, !m.fx[first].enabled);
            }
            _ => panic!("key 1 switches the first chip"),
        }
        assert!(toggle_intent(&m, 0).is_none());
        assert!(toggle_intent(&m, fx.len() + 1).is_none());
    }

    /// Regression test for #62: portrait phone (360x780), landscape phone (780x360), and desktop
    /// (1280x800) must never push painted shapes outside the viewport or reserve a Notes box when
    /// the active preset has no notes.
    #[test]
    fn stage_view_fits_portrait_landscape_and_hides_empty_notes() {
        for (label, w, h, touch) in [
            ("portrait phone", 360.0_f32, 780.0_f32, true),
            ("landscape phone", 780.0_f32, 360.0_f32, true),
            ("desktop", 1280.0_f32, 800.0_f32, false),
        ] {
            let ctx = egui::Context::default();
            let mut m = mgr();
            m.presets_mut()[0].name = "Classy Thump Clean".into();
            m.presets_mut()[0].notes.clear();
            m.active_slot = 0;
            m.stomp_mode = 0;
            let raw = egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(pos2(0.0, 0.0), vec2(w, h))),
                ..Default::default()
            };
            let mut out = Vec::new();
            let full = ctx.run(raw, |ctx| {
                let lay = openrig_core::layout::Layout::classify(vec2(w, h), touch);
                ctx.data_mut(|d| d.insert_temp(egui::Id::new("openrig_layout"), lay));
                show(ctx, &m, &mut out);
            });
            for clipped in &full.shapes {
                let r = clipped.shape.visual_bounding_rect();
                if r.is_positive() {
                    assert!(
                        r.left() >= -2.0,
                        "{label}: shape overflows left edge (left={:.1}, rect={r:?})",
                        r.left()
                    );
                    assert!(
                        r.right() <= w + 2.0,
                        "{label}: shape overflows right edge (right={:.1} > {w:.1})",
                        r.right()
                    );
                }
            }
            // Empty notes must not draw any "NOTES" heading or placeholder box.
            let has_notes_text = full.shapes.iter().any(|cs| {
                matches!(&cs.shape, egui::Shape::Text(t) if t.galley.text().contains("NOTES") || t.galley.text().contains("No notes yet"))
            });
            assert!(!has_notes_text, "{label}: empty notes box should be hidden");
        }
    }
}
