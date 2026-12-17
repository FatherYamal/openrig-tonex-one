//! The starter-pack window: the app downloads the pack's captures with the user's TONE3000
//! sign-in and makes them a setlist of their own, which Push to Pedal then sends to the pedal.

use crate::intent::Intent;
use crate::starter_pack::{Install, PackItem, Step, SETLIST_NAME};
use crate::theme;
use crate::tonex::TonexManager;
use eframe::egui::{self, RichText};
use openrig_tone3000::{Browser, Request};

/// The window's own state.
#[derive(Default)]
pub struct Draft {
    pub open: bool,
    /// "Replace the Starter pack setlist" was ticked (it exists already).
    pub replace: bool,
    /// The pack, read when the window opens.
    pub items: Vec<PackItem>,
}

pub fn show(ctx: &egui::Context, tonex: &TonexManager, t: &Browser, install: Option<&Install>, draft: &mut Draft, out: &mut Vec<Intent>) {
    let mut open = draft.open;
    let items = std::mem::take(&mut draft.items);
    let running = install.is_some_and(|i| !i.finished());
    if open && !running && ctx.input(|i| i.key_pressed(egui::Key::Escape)) {
        open = false;
    }
    let exists = tonex.setlists.iter().any(|s| s.name.eq_ignore_ascii_case(SETLIST_NAME));
    let layout = openrig_core::layout::get(ctx);
    openrig_core::adaptive::sheet_window(
        layout,
        ctx,
        egui::Window::new("Starter pack").open(&mut open).default_width(460.0).collapsible(false),
    )
    .show(ctx, |ui| {
        ui.label(
            RichText::new(format!(
                "Sixteen well-known amp + cab captures from TONE3000, from clean to metal and bass, as a setlist of their own (\"{SETLIST_NAME}\"). Push to Pedal sends it to the pedal."
            ))
            .size(12.5),
        );
        ui.label(
            RichText::new("They download with your TONE3000 sign-in. Their licences (T3K) allow your own use; the files are not to be shared.")
                .size(11.0)
                .color(theme::MUTED),
        );
        ui.add_space(8.0);

        // An install again replaces the setlist, edits included.
        if exists && !running {
            ui.checkbox(&mut draft.replace, RichText::new(format!("Replace the \"{SETLIST_NAME}\" setlist")).color(theme::WARN))
                .on_hover_text("Your changes to its presets are lost. Your other setlists stay as they are.");
        }
        ui.add_space(6.0);

        // The presets and, during a download, where each stands.
        let shown = install.map(|i| i.items.as_slice()).unwrap_or(&items);
        egui::Grid::new("starter_pack_items").num_columns(4).spacing([10.0, 3.0]).striped(true).show(ui, |ui| {
            for (i, it) in shown.iter().enumerate() {
                ui.label(RichText::new(format!("{:02}", i + 1)).monospace().color(theme::MUTED));
                ui.label(RichText::new(&it.name).strong()).on_hover_text(&it.gear);
                ui.label(RichText::new(format!("{} · {}", it.style, it.creator)).size(11.0).color(theme::MUTED));
                let (text, color) = match install.and_then(|ins| ins.steps.get(i)) {
                    None => (String::new(), theme::MUTED),
                    Some(Step::Waiting) => ("…".into(), theme::MUTED),
                    Some(Step::Done(_)) => ("✓".into(), theme::OK),
                    Some(Step::Failed(e)) => (format!("✗ {e}"), theme::ERR),
                    Some(Step::Skipped) => ("skipped".into(), theme::MUTED),
                };
                ui.label(RichText::new(text).size(11.0).color(color));
                ui.end_row();
            }
        });
        ui.add_space(8.0);

        if let Some(ins) = install.filter(|i| i.finished()) {
            if ins.done_count() > 0 {
                ui.label(
                    RichText::new(format!(
                        "{} of {} presets are in the \"{SETLIST_NAME}\" setlist. Click Push to Pedal to load it onto the pedal.",
                        ins.done_count(),
                        ins.items.len()
                    ))
                    .color(theme::OK),
                );
            } else {
                ui.label(RichText::new("Nothing was downloaded.").color(theme::WARN));
            }
        }
        ui.horizontal(|ui| {
            if running {
                ui.spinner();
                let n = install.map_or(0, |i| i.steps.iter().filter(|s| !matches!(s, Step::Waiting)).count());
                ui.label(format!("Downloading {n} / {}…", shown.len()));
                if ui.button("Stop").clicked() {
                    out.push(Intent::Tone3000(Request::Cancel));
                }
                return;
            }
            if t.key.is_none() {
                ui.label(RichText::new("TONE3000 is not set up yet.").color(theme::WARN));
                if ui.button("Open TONE3000…").clicked() {
                    out.push(Intent::OpenTone3000);
                }
            } else if !t.signed_in && t.busy.is_some() {
                // The browser has TONE3000's sign-in open: say so, the dialog is not stuck.
                ui.spinner();
                ui.label(RichText::new("Sign in on the TONE3000 page in your browser; it comes back here by itself.").color(theme::MUTED));
                if let Some(url) = &t.waiting {
                    ui.hyperlink_to("Open the page again", url).on_hover_text("If the tab was closed or didn't open");
                }
                if ui.small_button("Cancel").clicked() {
                    out.push(Intent::Tone3000(Request::Cancel));
                }
            } else if !t.signed_in {
                ui.label(RichText::new("Sign in to TONE3000 first.").color(theme::WARN));
                if ui.button("Sign in…").on_hover_text("Opens TONE3000's sign-in in your browser").clicked() {
                    out.push(Intent::Tone3000(Request::SignIn));
                }
            } else {
                let ok = (!exists || draft.replace) && t.busy.is_none();
                let label = if exists { "Download again" } else { "Download" };
                let button = ui.add_enabled(ok, egui::Button::new(RichText::new(label).strong()));
                let button = if exists && !draft.replace { button.on_disabled_hover_text("Tick \"Replace…\" above first") } else { button };
                if button.clicked() {
                    out.push(Intent::StarterPackInstall);
                    draft.replace = false;
                }
            }
        });
        if let Some(e) = &t.error {
            ui.label(RichText::new(e).size(11.0).color(theme::ERR));
        }
    });
    if !running {
        draft.open = open;
    }
    draft.items = items;
}
