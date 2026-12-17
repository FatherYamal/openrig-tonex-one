//! The starter pack: sixteen well-known full-rig A2 captures from TONE3000, made into a setlist
//! of their own ("Starter pack") that goes to the pedal with Push to Pedal, as any setlist does.
//! The app downloads them with the user's own TONE3000 sign-in (their licences allow use, not
//! redistribution), so neither the app nor the firmware carries them: the app holds only the
//! list, `starter_pack.json`. A file of that name in the app's data folder replaces it, so the
//! pack can change without a new build.

use crate::tonex::{TonexPreset, TonexSetlist};
use pod_midi::tonex::{
    self as tonex, TonexFxBlock, TonexNamOutMode, DEFAULT_CHAIN_ORDER, FX_CAB1, FX_CAB2, FX_COMP, FX_DELAY, FX_DRIVE, FX_EQ, FX_FILTER, FX_GATE,
    FX_MOD, FX_MOD2, FX_NAM1, FX_PITCH, FX_REVERB, NUM_SLOTS,
};
use serde::Deserialize;
use std::path::{Path, PathBuf};

const BUILT_IN: &str = include_str!("starter_pack.json");

/// The setlist's name (an install again replaces the setlist of this name).
/// Shown with each pack capture: the cab and mic are in the capture.
pub const FULL_RIG: &str = "Full rig (cab in capture)";
/// The first line of each pack preset's notes.
pub const FULL_RIG_NOTE: &str = "Full rig: amp, cab and mic are in the capture, so Cab 1 and Cab 2 stay off.";

pub const SETLIST_NAME: &str = "Starter pack";

/// One preset of the pack.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct PackItem {
    /// The tone on TONE3000 (the number at the end of its page address).
    pub tone_id: u64,
    /// The preset name.
    pub name: String,
    pub style: String,
    pub gear: String,
    pub creator: String,
    /// Picks the model of a tone that has several: a part of its name (any case).
    #[serde(default)]
    pub model: Option<String>,
    /// The effects the preset has on besides the capture. Missing: the style's ([`effects`]);
    /// `[]`: none.
    #[serde(default)]
    pub fx: Option<Vec<PackFx>>,
    /// dB on top of Auto-Match for a capture whose peaks stand out at the matched loudness (a
    /// bass). 0 when missing.
    #[serde(default)]
    pub level_trim_db: i8,
}

/// One effect block a pack preset has on: the block ("gate", "comp", "drive", "eq", "mod1",
/// "mod2", "delay", "reverb", "pitch", "filter"), its model in that block's category (OpenRig's
/// catalogue) and p0..p3.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct PackFx {
    pub block: String,
    pub model: u8,
    pub p: [u8; 4],
}

impl PackFx {
    fn new(block: &str, model: u8, p: [u8; 4]) -> Self {
        Self { block: block.into(), model, p }
    }

    /// The block's index in a preset (`pod_midi::tonex::FX_*`).
    pub fn index(&self) -> Option<usize> {
        Some(match self.block.as_str() {
            "gate" => FX_GATE,
            "comp" => FX_COMP,
            "drive" => FX_DRIVE,
            "eq" => FX_EQ,
            "mod1" => FX_MOD,
            "mod2" => FX_MOD2,
            "delay" => FX_DELAY,
            "reverb" => FX_REVERB,
            "pitch" => FX_PITCH,
            "filter" => FX_FILTER,
            _ => return None,
        })
    }
}

/// What a pack preset has on besides the capture: its own list, else its style's. Light, so the
/// presets don't sound dry: a little reverb of the amp's kind, a gate on high gain. The captures
/// are full rigs, so the cabs stay off. Reverb p = Decay, Damping, Mix, Width; delay p = Time,
/// Feedback, Mix, Tone; gate p = Threshold, Release, Hold, Floor; chorus p = Rate, Depth, Mix,
/// Feedback.
pub fn effects(item: &PackItem) -> Vec<PackFx> {
    if let Some(fx) = &item.fx {
        return fx.clone();
    }
    let spring = || PackFx::new("reverb", 2, [64, 40, 40, 72]);
    let plate = || PackFx::new("reverb", 1, [58, 36, 30, 90]);
    let room = || PackFx::new("reverb", 3, [46, 56, 28, 76]);
    let small_room = || PackFx::new("reverb", 3, [36, 60, 20, 70]);
    let gate = || PackFx::new("gate", 0, [44, 32, 24, 0]);
    let gear = item.gear.to_ascii_lowercase();
    match item.style.to_ascii_lowercase().as_str() {
        "clean" if gear.contains("jazz chorus") => vec![PackFx::new("mod1", 0, [24, 48, 44, 24]), plate()],
        "clean" | "edge of breakup" if gear.contains("fender") => vec![spring()],
        "clean" => vec![plate()],
        "edge of breakup" | "crunch" | "rock" | "modern rock" => vec![room()],
        // Time 52: ~200 ms on the short delay line, ~450 ms on the long one; quiet either way.
        "lead" => vec![plate(), PackFx::new("delay", 0, [52, 30, 22, 48])],
        "high gain" | "metal" => vec![gate(), small_room()],
        _ => Vec::new(),
    }
}

fn override_path() -> PathBuf {
    pod_store::data_dir().join("starter_pack.json")
}

/// The pack: the data folder's list when it reads, else the built-in one.
pub fn items() -> Vec<PackItem> {
    std::fs::read_to_string(override_path())
        .ok()
        .and_then(|t| parse(&t).ok())
        .filter(|v| !v.is_empty())
        .unwrap_or_else(|| parse(BUILT_IN).expect("built-in starter pack parses"))
}

fn parse(text: &str) -> Result<Vec<PackItem>, serde_json::Error> {
    let mut v: Vec<PackItem> = serde_json::from_str(text)?;
    v.truncate(NUM_SLOTS);
    Ok(v)
}

/// Where one preset of a download stands.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Step {
    Waiting,
    Done(PathBuf),
    Failed(String),
    /// The download was stopped before this one.
    Skipped,
}

/// A download in progress (or finished): the presets and where each stands.
#[derive(Debug, Clone)]
pub struct Install {
    pub items: Vec<PackItem>,
    pub steps: Vec<Step>,
    /// The download worker finished (every preset has an answer, or it was stopped).
    pub over: bool,
}

impl Install {
    pub fn new(items: Vec<PackItem>) -> Self {
        let steps = vec![Step::Waiting; items.len()];
        Self { items, steps, over: false }
    }

    /// A download's answer for preset `i`.
    pub fn downloaded(&mut self, i: usize, result: Result<PathBuf, String>) {
        if let Some(s) = self.steps.get_mut(i) {
            *s = match result {
                Ok(path) => Step::Done(path),
                Err(e) => Step::Failed(e),
            };
        }
    }

    /// The downloads ended: what never got an answer was skipped.
    pub fn end(&mut self) {
        self.over = true;
        for s in &mut self.steps {
            if *s == Step::Waiting {
                *s = Step::Skipped;
            }
        }
    }

    pub fn finished(&self) -> bool {
        self.over
    }

    pub fn done_count(&self) -> usize {
        self.steps.iter().filter(|s| matches!(s, Step::Done(_))).count()
    }

    /// What the worker downloads: each preset's tone and model choice.
    pub fn jobs(&self) -> Vec<(u64, Option<String>)> {
        self.items.iter().map(|it| (it.tone_id, it.model.clone())).collect()
    }

    /// The setlist of what came: each downloaded capture in its own slot (the pack's order), the
    /// slots of the others empty. `cal_fw`: the firmware has NAM calibration (Normalized output
    /// from the capture's loudness), else the Level knob carries Auto-Match.
    pub fn setlist(&self, cal_fw: bool) -> TonexSetlist {
        let mut slots = vec![TonexPreset::default(); NUM_SLOTS];
        for (i, (it, s)) in self.items.iter().zip(&self.steps).enumerate().take(NUM_SLOTS) {
            if let Step::Done(path) = s {
                if let Some(p) = preset(it, path, cal_fw) {
                    slots[i] = p;
                }
            }
        }
        TonexSetlist { name: SETLIST_NAME.into(), slots }
    }
}

/// One pack preset: the capture in NAM 1 at Auto-Match loudness (plus the item's trim), no cabs
/// (the captures are full rigs), the item's effects, and the tone credited in the notes. `None`
/// for a file that isn't an A2 capture.
pub fn preset(item: &PackItem, path: &Path, cal_fw: bool) -> Option<TonexPreset> {
    let ex = tonex::extract_a2lite_with_meta(path).ok()?;
    let mut p = TonexPreset { name: item.name.clone(), ..TonexPreset::default() };
    p.capture_path = Some(path.to_string_lossy().into_owned());
    p.nam1_name = ex.name.clone();
    p.nam1_loudness_db = ex.loudness_db;
    p.nam1_input_dbu = ex.input_level_dbu;
    p.nam1_output_dbu = ex.output_level_dbu;
    // Every pack item is a full rig: say so where the capture is shown, since the Cab blocks
    // being off would otherwise read as "no cab at all".
    let mut meta = vec![FULL_RIG.to_string()];
    if let Some(l) = ex.loudness_db {
        meta.push(format!("Loudness {l:.1} dB"));
    }
    if let Some(d) = ex.input_level_dbu {
        meta.push(format!("In {d:+.1} dBu"));
    }
    if let Some(d) = ex.output_level_dbu {
        meta.push(format!("Out {d:+.1} dBu"));
    }
    p.nam1_meta_note = meta.join(" · ");

    let defaults = tonex::default_fx_blocks();
    for (i, b) in p.fx.iter_mut().enumerate() {
        *b = TonexFxBlock { enabled: false, ..defaults[i] };
    }
    p.fx[FX_NAM1].enabled = true;
    p.fx[FX_CAB1].enabled = false;
    p.fx[FX_CAB2].enabled = false;
    let trim = f32::from(item.level_trim_db);
    if let Some(lufs) = ex.loudness_db {
        if cal_fw {
            let u = &mut p.nam_cal.units[0];
            u.out_mode = TonexNamOutMode::Normalized;
            u.out_db10 = tonex::nam_out_norm_db10(lufs);
            u.in_cal_on = ex.input_level_dbu.is_some();
            u.in_db10 = ex.input_level_dbu.map(tonex::nam_in_cal_db10).unwrap_or(0);
            p.fx[FX_NAM1].p[1] = tonex::nam_level_cc_for_db(trim).0;
        } else {
            // Older firmware: the Level knob matches the loudness (as a load does there).
            p.fx[FX_NAM1].p[1] = tonex::nam_level_cc_for_db((-18.0 - lufs + trim).clamp(-9.0, 9.0)).0;
        }
    } else if item.level_trim_db != 0 {
        p.fx[FX_NAM1].p[1] = tonex::nam_level_cc_for_db(trim).0;
    }
    p.chain_order = DEFAULT_CHAIN_ORDER;
    for fx in effects(item) {
        if let Some(i) = fx.index() {
            p.fx[i] = TonexFxBlock { enabled: true, model: fx.model & 7, p: fx.p.map(|v| v & 0x7F) };
        }
    }
    p.notes = format!("{FULL_RIG_NOTE}\n{}", credit(item, path));
    Some(p)
}

/// The tone's credit for the preset's notes: from the note TONE3000's download left next to the
/// file (title, licence), else from the pack's list.
fn credit(item: &PackItem, path: &Path) -> String {
    let from_note = std::fs::read(pod_tone3000::api::provenance_path(path))
        .ok()
        .and_then(|b| serde_json::from_slice::<pod_tone3000::Provenance>(&b).ok());
    let c = from_note.unwrap_or_else(|| pod_tone3000::Provenance {
        tone_id: item.tone_id,
        model_id: 0,
        title: item.gear.clone(),
        creator: item.creator.clone(),
        license: None,
        url: format!("https://www.tone3000.com/tones/{}", item.tone_id),
    });
    openrig_tone3000::credit_note(&c)
}

#[cfg(test)]
mod tests {
    use super::*;
    use openrig_tone3000::pick::named_a2;
    use pod_tone3000::Model;

    fn model(name: &str, arch: serde_json::Value) -> Model {
        Model { id: 1, name: name.into(), model_url: String::new(), size: serde_json::Value::Null, tone_id: 1, architecture_version: arch }
    }

    #[test]
    fn the_built_in_pack_fills_a_setlist_with_names_the_pedal_keeps() {
        let v = parse(BUILT_IN).unwrap();
        assert_eq!(v.len(), NUM_SLOTS);
        for it in &v {
            assert!(!it.name.is_empty() && it.name.len() <= pod_midi::tonex_proto::PRESET_NAME_MAX, "{}", it.name);
            assert!(it.name.is_ascii());
            // The TONEX Pedal's panel font has no > < = #.
            assert!(!it.name.contains(['>', '<', '=', '#']), "{}", it.name);
        }
        let mut ids: Vec<u64> = v.iter().map(|i| i.tone_id).collect();
        ids.sort();
        ids.dedup();
        assert_eq!(ids.len(), NUM_SLOTS, "no tone twice");
    }

    #[test]
    fn only_a2_models_are_picked_and_the_name_part_chooses_among_them() {
        let ms = vec![
            model("Twin_2x12_BRIGHT_SM", serde_json::json!(2)),
            model("Twin_2x12_CLEAN_SM", serde_json::json!("2")),
            model("Twin_2x12_CLEAN_SM", serde_json::json!(1)),
        ];
        assert_eq!(named_a2(&ms, Some("_clean_")).map(|m| &m.architecture_version), Some(&serde_json::json!("2")));
        assert_eq!(named_a2(&ms, None).map(|m| m.name.as_str()), Some("Twin_2x12_BRIGHT_SM"));
        assert!(named_a2(&ms, Some("warm")).is_none());
        assert!(named_a2(&[model("Old", serde_json::json!(1))], None).is_none());
    }

    #[test]
    fn a_download_ends_with_what_never_came_skipped() {
        let items = parse(BUILT_IN).unwrap()[..3].to_vec();
        let mut inst = Install::new(items);
        inst.downloaded(1, Ok("b.nam".into()));
        inst.downloaded(0, Err("no A2 model".into()));
        assert!(!inst.finished());
        inst.end();
        assert!(inst.finished());
        assert_eq!(inst.steps[2], Step::Skipped);
        assert_eq!(inst.done_count(), 1);
        assert_eq!(inst.jobs()[1].0, 89797);
    }

    #[test]
    fn pack_presets_get_light_effects_by_style() {
        let items = parse(BUILT_IN).unwrap();
        let fx = |name: &str| effects(items.iter().find(|i| i.name == name).unwrap());
        let blocks = |name: &str| fx(name).iter().map(|f| (f.block.clone(), f.model)).collect::<Vec<_>>();
        let s = |b: &str, m: u8| (b.to_string(), m);
        assert_eq!(blocks("Deluxe Reverb"), [s("reverb", 2)], "Fender: spring");
        assert_eq!(blocks("Super Reverb Edge"), [s("reverb", 2)]);
        assert_eq!(blocks("JC-120 Clean"), [s("mod1", 0), s("reverb", 1)], "chorus and plate");
        assert_eq!(blocks("Two-Rock Clean"), [s("reverb", 1)]);
        assert_eq!(blocks("AC30 Edge"), [s("reverb", 3)]);
        assert_eq!(blocks("Soldano SLO"), [s("reverb", 1), s("delay", 0)]);
        assert_eq!(blocks("5150 Mesa"), [s("gate", 0), s("reverb", 3)]);
        assert!(fx("Ampeg SVT").is_empty(), "bass stays dry");
        for it in &items {
            assert!(effects(it).iter().all(|f| f.index().is_some() && f.model < 8 && f.p.iter().all(|&v| v < 128)), "{}", it.name);
            assert!(effects(it).iter().filter(|f| f.block == "reverb").all(|f| f.p[2] <= 40), "{}: a light mix", it.name);
        }
        let own: Vec<PackItem> = serde_json::from_str(r#"[{"tone_id": 1, "name": "A", "style": "Clean", "gear": "Fender", "creator": "x", "fx": [{"block": "delay", "model": 5, "p": [20, 10, 30, 60]}]},
            {"tone_id": 2, "name": "B", "style": "Clean", "gear": "Fender", "creator": "x", "fx": []}]"#).unwrap();
        assert_eq!(effects(&own[0]), [PackFx::new("delay", 5, [20, 10, 30, 60])], "a pack file's own list wins");
        assert!(effects(&own[1]).is_empty());
    }

    /// A tiny A2 capture with loudness metadata, written to a temp folder.
    /// The layout is TONE3000's A2-Lite export (pod-midi's own tests build the same).
    fn capture(dir: &Path, name: &str, loudness: f64) -> PathBuf {
        let dilations = [1, 3, 7, 17, 41, 101, 239, 1, 3, 7, 17, 41, 101, 239, 1, 13, 1, 3, 7, 17, 41, 101, 239];
        let kernels = [6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 15, 15, 6, 6, 6, 6, 6, 6, 6];
        let layer = serde_json::json!({
            "input_size": 1, "condition_size": 1, "channels": 3, "bottleneck": 3,
            "head": {"out_channels": 1, "kernel_size": 16, "bias": true},
            "dilations": dilations, "kernel_sizes": kernels,
            "activation": vec![serde_json::json!({"type": "LeakyReLU", "negative_slope": 0.01}); 23],
            "gating_mode": vec!["none"; 23],
            "head1x1": {"active": false, "out_channels": 1, "groups": 1},
            "layer1x1": {"active": true, "groups": 1},
        });
        let wavenet = serde_json::json!({
            "architecture": "WaveNet", "sample_rate": 48000.0,
            "config": {"layers": [layer], "head": null, "head_scale": 0.01},
            "weights": vec![0.5; pod_midi::tonex::A2LITE_WEIGHT_COUNT],
        });
        let nam = serde_json::json!({
            "architecture": "SlimmableContainer", "sample_rate": 48000.0,
            "metadata": { "name": name, "loudness": loudness },
            "config": {"submodels": [{"max_value": 0.5, "model": wavenet}]},
        });
        let path = dir.join(format!("{name}.nam"));
        std::fs::write(&path, serde_json::to_vec(&nam).unwrap()).unwrap();
        path
    }

    #[test]
    fn the_setlist_holds_each_capture_normalized_with_its_effects_and_credit() {
        let dir = std::env::temp_dir().join(format!("openrig-starter-pack-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let items = parse(BUILT_IN).unwrap();
        let mut inst = Install::new(items.clone());
        let svt = items.iter().position(|i| i.name == "Ampeg SVT").unwrap();
        inst.downloaded(0, Ok(capture(&dir, "deluxe", -20.0)));
        inst.downloaded(svt, Ok(capture(&dir, "svt", -14.0)));
        inst.downloaded(1, Err("no A2 model".into()));
        inst.end();

        let sl = inst.setlist(true);
        assert_eq!((sl.name.as_str(), sl.slots.len()), (SETLIST_NAME, NUM_SLOTS));
        let p = &sl.slots[0];
        assert_eq!(p.name, "Deluxe Reverb");
        assert!(p.capture_path.as_deref().is_some_and(|c| c.ends_with("deluxe.nam")));
        assert_eq!(p.nam_cal.units[0].out_mode, TonexNamOutMode::Normalized);
        assert_eq!(p.nam_cal.units[0].out_db10, tonex::nam_out_norm_db10(-20.0));
        assert_eq!(p.fx[FX_NAM1].p[1], 64, "Level at 0 dB: the calibration matches the loudness");
        assert!(p.fx[FX_NAM1].enabled && !p.fx[FX_CAB1].enabled && !p.fx[FX_CAB2].enabled && !p.fx[FX_EQ].enabled);
        assert!(p.fx[FX_REVERB].enabled && p.fx[FX_REVERB].model == 2, "a Fender gets the spring");
        let (rig, credit) = p.notes.split_once('\n').expect("two lines");
        assert_eq!(rig, FULL_RIG_NOTE);
        assert!(p.nam1_meta_note.starts_with(FULL_RIG), "{}", p.nam1_meta_note);
        assert!(credit.starts_with("TONE3000: Fender Deluxe Reverb by sdatkinson") && credit.ends_with("/tones/65227"), "{}", p.notes);
        assert!(crate::tonex::preset_holds_something(p));

        assert!(!crate::tonex::preset_holds_something(&sl.slots[1]), "a preset that didn't come stays empty");
        assert!(!crate::tonex::preset_holds_something(&sl.slots[2]));
        assert_eq!(sl.slots[svt].fx[FX_NAM1].p[1], tonex::nam_level_cc_for_db(-6.0).0, "the bass 6 dB under");
        // Measured on a TONEX Pedal (guitar, hardest strumming): the JC-120 capture is quiet
        // (-29 LUFS), so Normalized lifts it 11 dB and its clean peaks hit 0 dBFS at Level 0 dB.
        let jc = items.iter().find(|i| i.name == "JC-120 Clean").unwrap();
        assert_eq!(jc.level_trim_db, -8, "JC-120 under Auto-Match, not over");
        assert!(!sl.slots[svt].fx[FX_REVERB].enabled);

        // Firmware without NAM calibration: the Level knob carries Auto-Match.
        let old = inst.setlist(false);
        assert_eq!(old.slots[0].nam_cal.units[0].out_mode, TonexNamOutMode::Raw);
        assert_eq!(old.slots[0].fx[FX_NAM1].p[1], tonex::nam_level_cc_for_db(2.0).0, "-18 - (-20)");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
