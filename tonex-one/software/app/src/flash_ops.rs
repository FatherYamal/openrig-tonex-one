//! Verified QSPI Flash Install (`OpenRig v2.4`) and Stock Restore background runner.
//!
//! Temporarily borrows `TonexMidi` on a dedicated zero-frame-wait worker thread (identical clean
//! ownership model to `flash_backup.rs`) so USB Bulk OUT runs at full speed (~600 KB/s) with
//! per-sector IEEE CRC32 + automatic retries and final hardware SHA-256 verification before
//! cold-rebooting into standalone OpenRig or factory stock IK firmware.

use crate::sdp::{
    BUNDLED_BOOT_STUB, BUNDLED_COLD_BIN, BUNDLED_FW_BIN, BUNDLED_FW_VERSION, BUNDLED_NAMB_BIN,
    BUNDLED_PEDAL_COLD_BIN, BUNDLED_PEDAL_FW_BIN,
};
use pod_midi::tonex::{crc32_ieee, sha256_bytes, sha256_hex, TonexEvent, TonexMidi, FLASH_LAYOUT_DUAL};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const SECTOR_SIZE: usize = 4096;
/// QSPI layout of the installed image: FCB, IVT, boot stub + boot_meta, then the firmware slot and
/// the default NAM capture. Firmware v1.2.11 grew the slot from 128 KB to 136 KB.
const FW_SLOT_OFFSET: usize = 0x3000;
const FW_SLOT_SIZE: usize = 0x2_2000; // 136 KB
/// Largest firmware binary: the OCRAM code region in link_fw.ld (134 KB from 0x2022_0000) minus
/// the 64-byte IVT gap before 0x2022_0040, where the binary starts.
const FW_MAX_LEN: usize = 0x2_1800 - 0x40;
const NAMB_OFFSET: usize = FW_SLOT_OFFSET + FW_SLOT_SIZE; // 0x2_5000
const NAMB_MAX_LEN: usize = 12 * 1024;
/// SDRAM cold-code blob in QSPI flash (64 KB window at 0x2_8000..0x3_8000, AHB 0x6002_8000).
/// Loaded directly by `sdram_init()` on cold flash boot before `persist_load_from_flash()`.
const COLD_OFFSET: usize = NAMB_OFFSET + NAMB_MAX_LEN; // 0x2_8000
const COLD_MAX_LEN: usize = 64 * 1024;
const OPENRIG_IMAGE_SIZE: usize = COLD_OFFSET + COLD_MAX_LEN; // 224 KB (56 x 4 KB sectors)
const MAX_SECTOR_RETRIES: u8 = 3;

/// TONEX Pedal dual boot (TonexPedal `probe/fw/dualboot.c`, firmware `pedal_dualboot.h`): IK's firmware stays on
/// the flash, only IK's IVT entry word (0x1004) points to a loader at 0xE00000, and OpenRig is a payload with a
/// "DBOR" header at 0xE10000. B pressed while the blue light blinks at power-up starts IK, otherwise OpenRig.
/// On such a pedal Step 3 writes only the payload: the single-boot image at 0x0 would overwrite IK.
const PEDAL_IVT_OFF: u32 = 0x1000;
const PEDAL_DUAL_LOADER_ENTRY: u32 = 0x60E0_0000;
const DUAL_META_OFF: u32 = 0xE1_0000;
/// Payload parts, relative to `DUAL_META_OFF` (make_dualboot_image.py: fw 0xE11000, namb 0xE34000, cold 0xE38000).
const DUAL_FW_OFF: usize = 0x1000;
const DUAL_NAMB_OFF: usize = 0x2_4000;
const DUAL_COLD_OFF: usize = 0x2_8000;
const DUAL_NAMB_MAX_LEN: usize = 0x2000;
/// The loader parks the cold blob at 0x2026_0000..0x2027_D000 (COLD_STAGING_ADDR, as build_pedal.py's RAM boot).
const DUAL_COLD_MAX_LEN: usize = 0x1_D000;
/// The whole payload area the app writes, 0xE10000..0xE54FFF, padded with 0xFF so a longer older payload
/// leaves nothing behind. Ends below the presets at 0xF00000.
const DUAL_IMAGE_SIZE: usize = DUAL_COLD_OFF + DUAL_COLD_MAX_LEN;

const FLASH_CANCEL_MSG: &str = "Cancelled — sectors already committed stay on flash. If the pedal no \
longer boots, hold the stomp switch while plugging USB (SDP), reload Step 1, and use Step 2 Restore.";

/// Boot-critical sectors (FCB @ 0x0, IVT @ 0x1000) are written last so an interrupted install is
/// more likely to leave a bootable or ROM-recoverable image.
fn sector_write_order(total_sectors: usize) -> Vec<usize> {
    if total_sectors <= 2 {
        return (0..total_sectors).collect();
    }
    let mut order: Vec<usize> = (2..total_sectors).collect();
    order.push(1);
    order.push(0);
    order
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FlashOpKind {
    InstallOpenRig,
    RestoreStock(PathBuf),
}

#[derive(Debug, Clone)]
pub enum FlashOpStatus {
    Idle,
    Running {
        kind: FlashOpKind,
        fraction: f32,
        headline: String,
        detail: String,
    },
    Done {
        kind: FlashOpKind,
        summary: String,
        sha256_hex: String,
        #[allow(dead_code)]
        rebooted: bool,
    },
    Failed {
        kind: FlashOpKind,
        error: String,
    },
}

pub struct FlashOpJob {
    shared: Arc<Mutex<FlashOpStatus>>,
    cancel: Arc<AtomicBool>,
    return_rx: Receiver<Option<TonexMidi>>,
    finished: bool,
}

impl FlashOpJob {
    pub fn failed(kind: FlashOpKind, error: String) -> Self {
        let (_, return_rx) = mpsc::channel();
        Self {
            shared: Arc::new(Mutex::new(FlashOpStatus::Failed { kind, error })),
            cancel: Arc::new(AtomicBool::new(false)),
            return_rx,
            finished: true,
        }
    }

    pub fn start(kind: FlashOpKind, mut dev: TonexMidi, ctx: eframe::egui::Context) -> Self {
        let (init_headline, init_detail) = match &kind {
            FlashOpKind::InstallOpenRig => (
                format!("Preparing OpenRig {BUNDLED_FW_VERSION} install…"),
                "Reading verified QSPI FCB from pedal".to_string(),
            ),
            FlashOpKind::RestoreStock(_) => (
                "Verifying stock backup file…".to_string(),
                "Checking SHA-256 before writing flash".to_string(),
            ),
        };
        let shared = Arc::new(Mutex::new(FlashOpStatus::Running {
            kind: kind.clone(),
            fraction: 0.02,
            headline: init_headline,
            detail: init_detail,
        }));
        let cancel = Arc::new(AtomicBool::new(false));
        let (return_tx, return_rx) = mpsc::channel();

        let shared_bg = Arc::clone(&shared);
        let cancel_bg = Arc::clone(&cancel);

        std::thread::spawn(move || {
            let mut last_ui = Instant::now() - Duration::from_secs(1);
            let set_status = |st: FlashOpStatus, force_repaint: bool| {
                if let Ok(mut s) = shared_bg.lock() {
                    *s = st;
                }
                if force_repaint {
                    ctx.request_repaint();
                }
            };

            let mut unlocked = false;
            let op_res = match &kind {
                FlashOpKind::InstallOpenRig => {
                    run_install_worker(&mut dev, &cancel_bg, &mut unlocked, &mut |frac, headline, detail| {
                        let now = Instant::now();
                        if now.duration_since(last_ui) >= Duration::from_millis(40) || frac >= 0.99 {
                            last_ui = now;
                            set_status(
                                FlashOpStatus::Running {
                                    kind: kind.clone(),
                                    fraction: frac,
                                    headline: headline.to_string(),
                                    detail: detail.to_string(),
                                },
                                true,
                            );
                        }
                    })
                }
                FlashOpKind::RestoreStock(path) => {
                    run_restore_worker(path, &mut dev, &cancel_bg, &mut unlocked, &mut |frac, headline, detail| {
                        let now = Instant::now();
                        if now.duration_since(last_ui) >= Duration::from_millis(40) || frac >= 0.99 {
                            last_ui = now;
                            set_status(
                                FlashOpStatus::Running {
                                    kind: kind.clone(),
                                    fraction: frac,
                                    headline: headline.to_string(),
                                    detail: detail.to_string(),
                                },
                                true,
                            );
                        }
                    })
                }
            };

            match op_res {
                Ok((summary, sha_hex, rebooted)) => {
                    set_status(
                        FlashOpStatus::Done {
                            kind: kind.clone(),
                            summary,
                            sha256_hex: sha_hex,
                            rebooted,
                        },
                        true,
                    );
                    if rebooted {
                        drop(dev);
                        let _ = return_tx.send(None);
                    } else {
                        let _ = return_tx.send(Some(dev));
                    }
                }
                Err(error) => {
                    if unlocked {
                        let _ = dev.flash_write_end(3);
                    }
                    set_status(FlashOpStatus::Failed { kind: kind.clone(), error }, true);
                    let _ = return_tx.send(Some(dev));
                }
            }
            ctx.request_repaint();
        });

        Self {
            shared,
            cancel,
            return_rx,
            finished: false,
        }
    }

    pub fn is_running(&self) -> bool {
        !self.finished && matches!(self.status(), FlashOpStatus::Running { .. })
    }

    pub fn status(&self) -> FlashOpStatus {
        self.shared.lock().map(|s| s.clone()).unwrap_or(FlashOpStatus::Idle)
    }

    pub fn cancel(&self) {
        self.cancel.store(true, Ordering::Relaxed);
    }

    /// Returns `Some(Some(dev))` if the worker finished without rebooting, `Some(None)` if the
    /// pedal rebooted cleanly (handle dropped), or `None` if still running or already reclaimed.
    pub fn try_reclaim_device(&mut self) -> Option<Option<TonexMidi>> {
        if self.finished {
            return None;
        }
        if let Ok(maybe_dev) = self.return_rx.try_recv() {
            self.finished = true;
            return Some(maybe_dev);
        }
        None
    }
}

fn write_u32_le(buf: &mut [u8], off: usize, val: u32) {
    buf[off..off + 4].copy_from_slice(&val.to_le_bytes());
}

fn fetch_fcb_512(dev: &mut TonexMidi, cancel: &AtomicBool) -> Result<[u8; 512], String> {
    let mut part0: Option<Vec<u8>> = None;
    let mut part1: Option<Vec<u8>> = None;

    for _attempt in 0..4 {
        if cancel.load(Ordering::Relaxed) {
            return Err("Install cancelled before writing flash.".into());
        }
        dev.request_flash_fcb()
            .map_err(|e| format!("Failed to request QSPI FCB: {e}"))?;
        let deadline = Instant::now() + Duration::from_millis(1500);
        while Instant::now() < deadline {
            if cancel.load(Ordering::Relaxed) {
                return Err("Install cancelled before writing flash.".into());
            }
            if let Some(TonexEvent::FlashFcbPart { part, data }) =
                dev.poll_timeout(Duration::from_millis(80))
            {
                if part == 0x7F {
                    return Err("Pedal could not initialize QSPI flash to read FCB.".into());
                } else if part == 0 && data.len() >= 256 {
                    part0 = Some(data[..256].to_vec());
                } else if part == 1 && data.len() >= 256 {
                    part1 = Some(data[..256].to_vec());
                }
                if part0.is_some() && part1.is_some() {
                    break;
                }
            }
        }
        if part0.is_some() && part1.is_some() {
            break;
        }
    }

    let (Some(p0), Some(p1)) = (part0, part1) else {
        return Err(format!(
            "No FCB response from pedal — click Step 1 ('Reload {BUNDLED_FW_VERSION} in RAM') first."
        ));
    };

    let mut fcb = [0u8; 512];
    fcb[..256].copy_from_slice(&p0);
    fcb[256..512].copy_from_slice(&p1);
    if &fcb[0..4] != b"FCFB" {
        return Err(format!(
            "Invalid FlexSPI Configuration Block signature ({:02X} {:02X} {:02X} {:02X}) — aborted safely.",
            fcb[0], fcb[1], fcb[2], fcb[3]
        ));
    }
    Ok(fcb)
}

/// Is this the dual boot? `ivt` = the 8 bytes at flash 0x1000 (IVT header and entry word).
fn ivt_says_dual_boot(ivt: &[u8]) -> Result<bool, String> {
    if ivt.len() < 8 || ivt[0] != 0xD1 {
        return Err("The pedal's boot header (IVT at 0x1000) does not read as one — install refused.".into());
    }
    Ok(u32::from_le_bytes([ivt[4], ivt[5], ivt[6], ivt[7]]) == PEDAL_DUAL_LOADER_ENTRY)
}

/// Reads `len` (<= 512) flash bytes over SysEx 0x42 (works with every OpenRig firmware, also one that does not
/// know the dual boot). The IVT and the payload header lie outside IK's BEE range, so they read raw.
fn read_flash_bytes(dev: &mut TonexMidi, offset: u32, len: u16, cancel: &AtomicBool) -> Result<Vec<u8>, String> {
    for _attempt in 0..4 {
        if cancel.load(Ordering::Relaxed) {
            return Err("Cancelled before writing flash.".into());
        }
        while dev.poll().is_some() {}
        dev.request_flash_chunk(offset, len)
            .map_err(|e| format!("Failed to read the pedal's flash: {e}"))?;
        let deadline = Instant::now() + Duration::from_millis(1500);
        while Instant::now() < deadline {
            if let Some(TonexEvent::FlashChunk { ok, offset: o, len: l, crc32, data }) =
                dev.poll_timeout(Duration::from_millis(80))
            {
                if ok && o == offset && l == len && data.len() == len as usize && crc32_ieee(&data) == crc32 {
                    return Ok(data);
                }
            }
        }
    }
    Err("No flash read reply from the pedal — install refused.".into())
}

/// TONEX Pedal: does its flash hold the dual boot (IK kept, OpenRig at 0xE10000)?
fn pedal_has_dual_boot(dev: &mut TonexMidi, cancel: &AtomicBool) -> Result<bool, String> {
    ivt_says_dual_boot(&read_flash_bytes(dev, PEDAL_IVT_OFF, 8, cancel)?)
}

fn sum32_words(b: &[u8]) -> u32 {
    b.chunks(4).fold(0u32, |s, w| {
        let mut x = [0u8; 4];
        x[..w.len()].copy_from_slice(w);
        s.wrapping_add(u32::from_le_bytes(x))
    })
}

fn pad4(b: &[u8]) -> Vec<u8> {
    let mut v = b.to_vec();
    v.resize((b.len() + 3) & !3, 0);
    v
}

/// The dual boot payload for 0xE10000, as `make_dualboot_image.py` writes it: the "DBOR" header the loader checks
/// (magic, sources, RAM targets, lengths, entry, sum32 of firmware + default capture + cold blob), then the parts.
fn build_dualboot_payload(fw: &[u8], namb: &[u8], cold: &[u8]) -> Result<Vec<u8>, String> {
    let (fw, namb, cold) = (pad4(fw), pad4(namb), pad4(cold));
    if fw.is_empty() || fw.len() > FW_MAX_LEN || DUAL_FW_OFF + fw.len() > DUAL_NAMB_OFF {
        return Err(format!("Bundled Pedal firmware does not fit the dual boot slot ({} B).", fw.len()));
    }
    if namb.len() > DUAL_NAMB_MAX_LEN {
        return Err(format!("Bundled default NAMB too large for the dual boot slot ({} B > 8 KB).", namb.len()));
    }
    if cold.len() > DUAL_COLD_MAX_LEN || cold.get(0..4) != Some(b"COLD") {
        return Err("Bundled Pedal cold blob too large or without its 'COLD' header.".into());
    }
    let a = |off: usize| 0x6000_0000 + DUAL_META_OFF + off as u32;
    let sum = sum32_words(&fw).wrapping_add(sum32_words(&namb)).wrapping_add(sum32_words(&cold));
    let meta: [u32; 11] = [
        0x524F_4244, // "DBOR"
        a(DUAL_FW_OFF),
        0x2022_0040,
        fw.len() as u32,
        a(DUAL_NAMB_OFF),
        0x2027_D000,
        namb.len() as u32,
        0x2022_0041,
        a(DUAL_COLD_OFF),
        cold.len() as u32,
        sum,
    ];
    let mut img = vec![0xFFu8; DUAL_IMAGE_SIZE];
    for (i, &w) in meta.iter().enumerate() {
        write_u32_le(&mut img, i * 4, w);
    }
    img[DUAL_FW_OFF..DUAL_FW_OFF + fw.len()].copy_from_slice(&fw);
    img[DUAL_NAMB_OFF..DUAL_NAMB_OFF + namb.len()].copy_from_slice(&namb);
    img[DUAL_COLD_OFF..DUAL_COLD_OFF + cold.len()].copy_from_slice(&cold);
    Ok(img)
}

fn build_openrig_qspi_image(fcb: &[u8; 512], pedal: bool) -> Result<Vec<u8>, String> {
    // Same layout for both devices; only the firmware and cold blob differ (the Pedal build drives the
    // Pedal's codecs and keeps its presets at 0xF00000, clear of IK's data).
    let (fw_bin, cold_bin) = if pedal {
        (BUNDLED_PEDAL_FW_BIN, BUNDLED_PEDAL_COLD_BIN)
    } else {
        (BUNDLED_FW_BIN, BUNDLED_COLD_BIN)
    };
    if BUNDLED_BOOT_STUB.len() > 128 {
        return Err(format!(
            "Bundled boot stub too large ({} B > 128 B).",
            BUNDLED_BOOT_STUB.len()
        ));
    }
    if fw_bin.len() > FW_MAX_LEN {
        return Err(format!(
            "Bundled firmware too large ({} B > {FW_MAX_LEN} B).",
            fw_bin.len()
        ));
    }
    if BUNDLED_NAMB_BIN.len() > NAMB_MAX_LEN {
        return Err(format!(
            "Bundled default NAMB too large ({} B > 12 KB).",
            BUNDLED_NAMB_BIN.len()
        ));
    }
    if cold_bin.len() > COLD_MAX_LEN {
        return Err(format!(
            "Bundled SDRAM cold blob too large ({} B > 64 KB).",
            cold_bin.len()
        ));
    }
    if !cold_bin.is_empty() && cold_bin.get(0..4) != Some(b"COLD") {
        return Err("Bundled SDRAM cold blob is missing its 'COLD' magic header.".into());
    }

    let mut img = vec![0xFFu8; OPENRIG_IMAGE_SIZE];

    // 0x0000..0x0200: Verified 512-byte NXP FlexSPI Configuration Block (FCB)
    img[0x0000..0x0200].copy_from_slice(fcb);

    // 0x1000..0x1020: NXP i.MX RT1061 Image Vector Table (IVT)
    let ivt: [u32; 8] = [
        0x4020_00D1,
        0x6000_2000,
        0,
        0,
        0x6000_1020,
        0x6000_1000,
        0,
        0,
    ];
    for (i, &w) in ivt.iter().enumerate() {
        write_u32_le(&mut img, 0x1000 + i * 4, w);
    }

    // 0x1020..0x102C: BootData
    let boot_data: [u32; 3] = [0x6000_0000, OPENRIG_IMAGE_SIZE as u32, 0];
    for (i, &w) in boot_data.iter().enumerate() {
        write_u32_le(&mut img, 0x1020 + i * 4, w);
    }

    // 0x2000..0x2000+stub.len(): XIP ARM Thumb RAM-copy boot stub
    img[0x2000..0x2000 + BUNDLED_BOOT_STUB.len()].copy_from_slice(BUNDLED_BOOT_STUB);

    // 0x2080..0x20A0: boot_meta_t ("ORBG" magic + OCRAM load addresses/lengths)
    let fw_len_aligned4 = ((fw_bin.len() + 3) & !3) as u32;
    let namb_len_aligned4 = ((BUNDLED_NAMB_BIN.len() + 3) & !3) as u32;
    let boot_meta: [u32; 8] = [
        0x4742_524F, // "ORBG"
        0x6000_0000 + FW_SLOT_OFFSET as u32,
        0x2022_0040,
        fw_len_aligned4,
        0x6000_0000 + NAMB_OFFSET as u32,
        0x2027_D000,
        namb_len_aligned4,
        0x2022_0041,
    ];
    for (i, &w) in boot_meta.iter().enumerate() {
        write_u32_le(&mut img, 0x2080 + i * 4, w);
    }

    // 0x3000..: OpenRig firmware binary
    img[FW_SLOT_OFFSET..FW_SLOT_OFFSET + fw_bin.len()].copy_from_slice(fw_bin);

    // 0x25000..: Default NAM A2-Lite weights
    img[NAMB_OFFSET..NAMB_OFFSET + BUNDLED_NAMB_BIN.len()].copy_from_slice(BUNDLED_NAMB_BIN);

    // 0x28000..: SDRAM cold-code blob (loaded via live FlexSPI AHB at 0x6002_8000 on cold boot)
    if !cold_bin.is_empty() {
        img[COLD_OFFSET..COLD_OFFSET + cold_bin.len()].copy_from_slice(cold_bin);
    }

    Ok(img)
}

fn begin_flash_write(
    dev: &mut TonexMidi,
    start: u32,
    total: u32,
    cancel: &AtomicBool,
    unlocked: &mut bool,
) -> Result<(), String> {
    while dev.poll().is_some() {}
    dev.flash_write_begin(start, total)
        .map_err(|e| format!("Failed to start flash writer: {e}"))?;

    let deadline = Instant::now() + Duration::from_secs(3);
    while Instant::now() < deadline {
        if cancel.load(Ordering::Relaxed) {
            return Err("Operation cancelled before writing flash.".into());
        }
        if let Some(TonexEvent::FlashWriteBeginAck { ok }) =
            dev.poll_timeout(Duration::from_millis(80))
        {
            if ok {
                *unlocked = true;
                return Ok(());
            } else {
                return Err(format!(
                    "Pedal rejected flash write unlock (check flash size / fw {BUNDLED_FW_VERSION})."
                ));
            }
        }
    }
    Err(format!(
        "Timed out waiting for flash writer unlock — click Step 1 ('Reload {BUNDLED_FW_VERSION} in RAM') first."
    ))
}

struct StreamStats {
    written_sectors: usize,
    skipped_sectors: usize,
    elapsed_s: f32,
}

fn stream_sectors(
    dev: &mut TonexMidi,
    base: u32,
    data: &[u8],
    label: &str,
    frac_start: f32,
    frac_span: f32,
    cancel: &AtomicBool,
    on_progress: &mut dyn FnMut(f32, &str, &str),
) -> Result<StreamStats, String> {
    let total_bytes = data.len();
    let started = Instant::now();
    let mut written_sectors = 0usize;
    let mut skipped_sectors = 0usize;

    let sectors: Vec<&[u8]> = data.chunks(SECTOR_SIZE).collect();
    let total_sectors = sectors.len();
    let order = sector_write_order(total_sectors);
    let mut sectors_committed = 0usize;

    for &sec_idx in &order {
        if cancel.load(Ordering::Relaxed) {
            return Err(FLASH_CANCEL_MSG.into());
        }
        let sector = sectors[sec_idx];
        let flash_off = base + (sec_idx * SECTOR_SIZE) as u32;
        let crc = crc32_ieee(sector);

        let mut committed = false;
        let mut last_err = String::new();

        for attempt in 0..=MAX_SECTOR_RETRIES {
            if cancel.load(Ordering::Relaxed) {
                return Err(FLASH_CANCEL_MSG.into());
            }
            // Drain stale events before sending sector chunks
            while dev.poll().is_some() {}

            dev.flash_write_chunk(0, sector)
                .map_err(|e| format!("USB MIDI error sending sector {sec_idx}: {e}"))?;
            dev.flash_write_commit_sector(flash_off, sector.len() as u16, crc)
                .map_err(|e| format!("USB MIDI error committing sector {sec_idx}: {e}"))?;

            let deadline = Instant::now() + Duration::from_secs(4);
            let mut ack_status: Option<u8> = None;
            while Instant::now() < deadline {
                if let Some(TonexEvent::FlashSectorAck { status }) =
                    dev.poll_timeout(Duration::from_millis(50))
                {
                    ack_status = Some(status);
                    break;
                }
            }

            match ack_status {
                Some(0) => {
                    written_sectors += 1;
                    committed = true;
                    break;
                }
                Some(5) => {
                    skipped_sectors += 1;
                    committed = true;
                    break;
                }
                Some(1) => {
                    last_err = format!(
                        "Sector 0x{flash_off:06X} CRC32 mismatch (attempt {}/{})",
                        attempt + 1,
                        MAX_SECTOR_RETRIES + 1
                    );
                    continue;
                }
                Some(2) => {
                    return Err(format!(
                        "Flash write/verify error at 0x{flash_off:06X} — aborted safely."
                    ));
                }
                Some(3) => {
                    return Err("Flash writer session not unlocked on pedal.".into());
                }
                Some(4) => {
                    return Err(format!("Pedal rejected sector bounds at 0x{flash_off:06X}."));
                }
                Some(other) => {
                    return Err(format!(
                        "Unexpected flash sector status {other} at 0x{flash_off:06X}."
                    ));
                }
                None => {
                    last_err = format!(
                        "Timed out waiting for sector 0x{flash_off:06X} ack (attempt {}/{})",
                        attempt + 1,
                        MAX_SECTOR_RETRIES + 1
                    );
                    continue;
                }
            }
        }

        if !committed {
            return Err(format!(
                "{last_err}. {FLASH_CANCEL_MSG}"
            ));
        }

        sectors_committed += 1;
        let done_bytes = (sectors_committed * SECTOR_SIZE).min(total_bytes);
        let pct = sectors_committed as f32 / total_sectors.max(1) as f32;
        let elapsed = started.elapsed().as_secs_f32().max(0.05);
        let kbps = (done_bytes as f32 / 1024.0) / elapsed;
        let rem_kb = total_bytes.saturating_sub(done_bytes) as f32 / 1024.0;
        let eta = if kbps > 1.0 { rem_kb / kbps } else { 0.0 };
        on_progress(
            frac_start + frac_span * pct,
            &format!("{label} · {:.0}%", pct * 100.0),
            &format!("{kbps:.0} KB/s · ~{eta:.0}s left ({written_sectors} written, {skipped_sectors} identical)"),
        );
    }

    Ok(StreamStats {
        written_sectors,
        skipped_sectors,
        elapsed_s: started.elapsed().as_secs_f32().max(0.1),
    })
}

fn wait_write_end(
    dev: &mut TonexMidi,
    action: u8,
    timeout: Duration,
    expected_sha: &[u8; 32],
    unlocked: &mut bool,
) -> Result<[u8; 32], String> {
    while dev.poll().is_some() {}
    dev.flash_write_end(action)
        .map_err(|e| format!("Failed to finalize flash verification: {e}"))?;
    *unlocked = false;

    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        if let Some(TonexEvent::FlashWriteEndAck { ok, sha256 }) =
            dev.poll_timeout(Duration::from_millis(100))
        {
            if !ok {
                return Err("Pedal hardware SHA-256 verification failed.".into());
            }
            if &sha256 != expected_sha {
                return Err(format!(
                    "Post-flash SHA-256 mismatch!\nExpected: {}\nReadback: {}",
                    sha256_hex(expected_sha),
                    sha256_hex(&sha256)
                ));
            }
            return Ok(sha256);
        }
    }
    Err("Timed out waiting for post-flash SHA-256 verification.".into())
}

fn run_install_worker(
    dev: &mut TonexMidi,
    cancel: &AtomicBool,
    unlocked: &mut bool,
    on_progress: &mut dyn FnMut(f32, &str, &str),
) -> Result<(String, String, bool), String> {
    while dev.poll().is_some() {}

    if dev.is_tonex_pedal() {
        on_progress(0.03, "Reading the pedal's boot header…", "Single boot or dual boot (IK kept)?");
        if pedal_has_dual_boot(dev, cancel)? {
            return run_dual_install_worker(dev, cancel, unlocked, on_progress);
        }
    }

    // 1. Fetch verified 512-byte FCB from pedal
    on_progress(
        0.04,
        "Reading QSPI Flash Configuration Block…",
        "Verifying FCFB header from pedal ROM",
    );
    let fcb = fetch_fcb_512(dev, cancel)?;

    // 2. Build 160 KB bootable i.MX RT1061 QSPI image + expected SHA-256
    on_progress(
        0.08,
        &format!("Building OpenRig {BUNDLED_FW_VERSION} boot image…"),
        "160 KB (FCB + IVT + Boot Stub + FW + Default NAM)",
    );
    let image = build_openrig_qspi_image(&fcb, dev.is_tonex_pedal())?;
    let expected_sha = sha256_bytes(&image);

    // 3. Unlock verified flash writer
    begin_flash_write(dev, 0, image.len() as u32, cancel, unlocked)?;

    // 4. Stream all 40 x 4 KB sectors with per-sector CRC32 + verify
    let stats = stream_sectors(
        dev,
        0,
        &image,
        &format!("Installing OpenRig {BUNDLED_FW_VERSION}"),
        0.10,
        0.82,
        cancel,
        on_progress,
    )?;

    // 5. Finalize: verify written range SHA-256 & preserve existing flash presets (or init on first install)
    on_progress(
        0.95,
        "Verifying SHA-256 & preserving presets…",
        "Checking firmware integrity on pedal flash",
    );
    let verified_sha = wait_write_end(dev, 1, Duration::from_secs(15), &expected_sha, unlocked)?;
    let hex = sha256_hex(&verified_sha);
    let summary = format!(
        "Installed OpenRig {BUNDLED_FW_VERSION} ({:.1}s, {} written / {} skipped) — ready to play!",
        stats.elapsed_s, stats.written_sectors, stats.skipped_sectors
    );
    Ok((summary, hex, false))
}

/// TONEX Pedal with the dual boot: writes only OpenRig's payload at 0xE10000 (the firmware refuses anything
/// else there too). IK, the loader and the presets stay. The header sector goes last, and the loader starts IK
/// while the header's sum does not match, so an interrupted install leaves a pedal that still starts.
fn run_dual_install_worker(
    dev: &mut TonexMidi,
    cancel: &AtomicBool,
    unlocked: &mut bool,
    on_progress: &mut dyn FnMut(f32, &str, &str),
) -> Result<(String, String, bool), String> {
    on_progress(
        0.08,
        &format!("Building OpenRig {BUNDLED_FW_VERSION} dual boot payload…"),
        "IK stays on the flash; only OpenRig's slot at 0xE10000 is written",
    );
    let image = build_dualboot_payload(BUNDLED_PEDAL_FW_BIN, BUNDLED_NAMB_BIN, BUNDLED_PEDAL_COLD_BIN)?;
    let expected_sha = sha256_bytes(&image);
    begin_flash_write(dev, DUAL_META_OFF, image.len() as u32, cancel, unlocked)?;
    let stats = stream_sectors(
        dev,
        DUAL_META_OFF,
        &image,
        &format!("Installing OpenRig {BUNDLED_FW_VERSION} (dual boot)"),
        0.10,
        0.82,
        cancel,
        on_progress,
    )?;
    on_progress(0.95, "Verifying SHA-256…", "Checking OpenRig's dual boot slot on the pedal flash");
    let verified_sha = wait_write_end(dev, 1, Duration::from_secs(15), &expected_sha, unlocked)?;
    let summary = format!(
        "Installed OpenRig {BUNDLED_FW_VERSION} in the dual boot slot ({:.1}s, {} written / {} skipped). IK is kept. \
         Switch the pedal off and on to start it (B while the blue light blinks starts IK).",
        stats.elapsed_s, stats.written_sectors, stats.skipped_sectors
    );
    Ok((summary, sha256_hex(&verified_sha), false))
}

/// A Step 2 restore on a dual boot pedal runs while IK's BEE decrypts AHB reads of IK's area. Only firmware that
/// knows the dual boot reads that area raw (it reports the layout in FLASH_RO_INFO); older firmware would see
/// every IK sector as different and fail its read-back checks.
fn firmware_knows_dual_boot(dev: &mut TonexMidi, cancel: &AtomicBool) -> Result<bool, String> {
    for _attempt in 0..4 {
        if cancel.load(Ordering::Relaxed) {
            return Err("Restore cancelled before writing flash.".into());
        }
        while dev.poll().is_some() {}
        dev.request_flash_info().map_err(|e| format!("Failed to query flash chip: {e}"))?;
        let deadline = Instant::now() + Duration::from_millis(1200);
        while Instant::now() < deadline {
            if let Some(TonexEvent::FlashInfo(fi)) = dev.poll_timeout(Duration::from_millis(80)) {
                return Ok(fi.ok && fi.layout == FLASH_LAYOUT_DUAL);
            }
        }
    }
    Err("No response from the pedal's flash driver — restore refused.".into())
}

/// Result of 5-layer validation of an OpenRig ToneX One stock QSPI flash backup.
pub struct ValidatedStockBackup {
    /// The backup was made on a TONEX Pedal (sidecar `# Device:` line), not on a ToneX One.
    /// The two share the MCU but not the flash contents: never restore one's backup to the other.
    pub pedal: bool,
    pub data: Vec<u8>,
    pub sha256: [u8; 32],
    pub sha256_hex: String,
    pub sidecar_text: String,
}

/// `# Device:` lines written by `flash_backup.rs` into a verified backup's .sha256 sidecar.
pub const SIDECAR_DEVICE_ONE: &str = "# Device: ToneX One (MIMXRT1061)";
pub const SIDECAR_DEVICE_PEDAL: &str = "# Device: TONEX Pedal (MIMXRT1061, master)";

/// Returns the SHA-256 hex and whether the backup is a TONEX Pedal one.
fn parse_openrig_sidecar(text: &str) -> Result<(String, bool), String> {
    let token = text
        .split_whitespace()
        .next()
        .unwrap_or("")
        .trim()
        .to_ascii_lowercase();
    if token.len() < 64 || !token[..64].bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("Invalid .sha256 sidecar format — refused.".into());
    }
    let one = text.lines().any(|l| l.trim() == SIDECAR_DEVICE_ONE);
    let pedal = text.lines().any(|l| l.trim() == SIDECAR_DEVICE_PEDAL);
    let has_verified = text.contains("# Verified: MCU double-pass SHA-256 == PC SHA-256");
    if one == pedal || !has_verified {
        return Err(
            "The .sha256 file was not created by OpenRig's verified ToneX One backup — refused."
                .into(),
        );
    }
    Ok((token[..64].to_string(), pedal))
}

fn validate_stock_backup_bytes(data: &[u8]) -> Result<(), String> {
    if data.len() < 1024 * 1024
        || data.len() > 64 * 1024 * 1024
        || !data.len().is_power_of_two()
        || (data.len() % SECTOR_SIZE) != 0
    {
        return Err(format!(
            "Invalid backup size ({} bytes; expected a 16 MB QSPI flash dump) — refused.",
            data.len()
        ));
    }
    if &data[0..4] != b"FCFB" {
        return Err(
            "Not a ToneX One firmware backup (missing NXP FCB 'FCFB' header at 0x000000) — refused."
                .into(),
        );
    }
    if data[0x1000] != 0xD1 || !matches!(data[0x1003], 0x40 | 0x41) {
        return Err(
            "Not a bootable i.MX RT106x firmware backup (missing NXP IVT header at 0x001000) — refused."
                .into(),
        );
    }
    if &data[0x2080..0x2084] == b"ORBG" {
        return Err(
            "This dump already has OpenRig installed, not factory stock firmware — refused.".into(),
        );
    }
    Ok(())
}

/// Validates a `.bin` stock backup and its companion OpenRig `.sha256` sidecar using 5 layers:
/// 1) OpenRig `.sha256` sidecar metadata, 2) power-of-2 QSPI flash size, 3) NXP FCB `"FCFB"`,
/// 4) NXP IVT header at `0x1000`, 5) not an OpenRig `"ORBG"` dump + bit-exact SHA-256 match.
pub fn validate_stock_backup_file(bin_path: &Path) -> Result<ValidatedStockBackup, String> {
    let sha_path = bin_path.with_extension("sha256");
    let sidecar_text = std::fs::read_to_string(&sha_path).map_err(|_| {
        format!(
            "Missing OpenRig verification file ({}). Keep the .bin and .sha256 files in the same folder.",
            sha_path
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("backup.sha256")
        )
    })?;
    let (expected_hex, pedal) = parse_openrig_sidecar(&sidecar_text)?;

    let data = std::fs::read(bin_path)
        .map_err(|e| format!("Failed to read stock backup ({}): {e}", bin_path.display()))?;
    validate_stock_backup_bytes(&data)?;

    let sha256 = sha256_bytes(&data);
    let sha256_hex = sha256_hex(&sha256);
    if sha256_hex != expected_hex {
        return Err(format!(
            "Stock backup file is CORRUPTED or modified (SHA-256 mismatch) — refused!\nExpected: {}\nActual:   {}",
            &expected_hex[..16],
            &sha256_hex[..16]
        ));
    }

    Ok(ValidatedStockBackup {
        pedal,
        data,
        sha256,
        sha256_hex,
        sidecar_text,
    })
}

fn run_restore_worker(
    bin_path: &Path,
    dev: &mut TonexMidi,
    cancel: &AtomicBool,
    unlocked: &mut bool,
    on_progress: &mut dyn FnMut(f32, &str, &str),
) -> Result<(String, String, bool), String> {
    // 1. Read and cryptographically verify backup file BEFORE touching flash!
    on_progress(
        0.02,
        "Verifying stock backup integrity…",
        "Checking FCB, IVT, OpenRig signature & SHA-256 before flashing",
    );
    let valid = validate_stock_backup_file(bin_path)?;
    if valid.pedal != dev.is_tonex_pedal() {
        return Err(if valid.pedal {
            "This backup was made on a TONEX Pedal, not on this ToneX One — refused.".into()
        } else {
            "This backup was made on a ToneX One, not on this TONEX Pedal — refused.".into()
        });
    }
    if valid.pedal && pedal_has_dual_boot(dev, cancel)? && !firmware_knows_dual_boot(dev, cancel)? {
        return Err("This Pedal has the dual boot, and the OpenRig running now cannot read IK's encrypted area raw, \
                    so the restore could not verify itself — refused. Install this app's OpenRig with Step 3 \
                    first (IK stays), switch the pedal off and on, then restore."
            .into());
    }
    let data = valid.data;
    let file_sha = valid.sha256;
    if cancel.load(Ordering::Relaxed) {
        return Err("Restore cancelled before writing flash.".into());
    }

    // 2. Unlock verified flash writer
    on_progress(
        0.05,
        "Starting factory stock restore…",
        "Unlocking verified QSPI flash writer",
    );
    begin_flash_write(dev, 0, data.len() as u32, cancel, unlocked)?;

    // 3. Stream all 4 KB sectors (MCU automatically skips identical sectors with status 5!)
    let stats = stream_sectors(
        dev,
        0,
        &data,
        "Restoring Stock Firmware",
        0.06,
        0.86,
        cancel,
        on_progress,
    )?;

    // 4. Full-chip SHA-256 verify + cold reboot into stock IK firmware!
    on_progress(
        0.95,
        "Verifying full-chip SHA-256…",
        "Confirming bit-exact factory restore before rebooting to stock",
    );
    let verified_sha = wait_write_end(dev, 2, Duration::from_secs(25), &file_sha, unlocked)?;
    let hex = sha256_hex(&verified_sha);
    let summary = format!(
        "Factory stock firmware restored ({:.1}s, {} written / {} identical skipped) · Rebooting to stock IK firmware…",
        stats.elapsed_s, stats.written_sectors, stats.skipped_sectors
    );
    Ok((summary, hex, true))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The installed image: boot_meta points at the firmware and default capture where they are,
    /// and the bundled firmware fits the 136 KB slot and the RAM code region.
    #[test]
    fn install_image_layout_matches_boot_meta() {
        let fcb = [0u8; 512];
        let img = build_openrig_qspi_image(&fcb, false).expect("bundled firmware fits");
        assert_eq!(img.len(), 0x3_8000);
        let u32_at = |o: usize| u32::from_le_bytes(img[o..o + 4].try_into().unwrap());
        assert_eq!(u32_at(0x2080), 0x4742_524F); // "ORBG"
        assert_eq!(u32_at(0x2084), 0x6000_3000); // firmware in flash
        assert_eq!(u32_at(0x2088), 0x2022_0040); // firmware in RAM
        assert_eq!(u32_at(0x208C) as usize, (BUNDLED_FW_BIN.len() + 3) & !3);
        assert_eq!(u32_at(0x2090), 0x6002_5000); // default capture in flash
        assert_eq!(&img[FW_SLOT_OFFSET..FW_SLOT_OFFSET + BUNDLED_FW_BIN.len()], BUNDLED_FW_BIN);
        assert_eq!(&img[NAMB_OFFSET..NAMB_OFFSET + BUNDLED_NAMB_BIN.len()], BUNDLED_NAMB_BIN);
        assert_eq!(&img[COLD_OFFSET..COLD_OFFSET + BUNDLED_COLD_BIN.len()], BUNDLED_COLD_BIN);
        assert!(BUNDLED_FW_BIN.len() <= FW_MAX_LEN && FW_MAX_LEN <= FW_SLOT_SIZE);
        assert!(BUNDLED_COLD_BIN.len() <= COLD_MAX_LEN);
        // Nothing of the firmware spills into the capture's sectors, nor capture into cold blob.
        assert!(FW_SLOT_OFFSET + BUNDLED_FW_BIN.len() <= NAMB_OFFSET);
        assert!(NAMB_OFFSET + BUNDLED_NAMB_BIN.len() <= COLD_OFFSET);
    }

    fn synthetic_stock_dump() -> Vec<u8> {
        let mut data = vec![0xFFu8; 1024 * 1024]; // 1 MB power-of-2 QSPI image
        data[0..4].copy_from_slice(b"FCFB");
        data[0x1000] = 0xD1;
        data[0x1003] = 0x40;
        data
    }

    fn sidecar_for(data: &[u8]) -> String {
        sidecar_for_device(data, SIDECAR_DEVICE_ONE)
    }

    fn sidecar_for_device(data: &[u8], device: &str) -> String {
        let hex = sha256_hex(&sha256_bytes(data));
        format!("{hex}  stock_test.bin\n{device}\n# Verified: MCU double-pass SHA-256 == PC SHA-256\n")
    }

    #[test]
    fn backup_sidecar_says_which_device() {
        let good = synthetic_stock_dump();
        let tmp = std::env::temp_dir().join(format!("openrig_backup_dev_test_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&tmp);
        std::fs::create_dir_all(&tmp).unwrap();
        let bin = tmp.join("stock.bin");
        std::fs::write(&bin, &good).unwrap();
        std::fs::write(bin.with_extension("sha256"), sidecar_for_device(&good, SIDECAR_DEVICE_ONE)).unwrap();
        assert!(!validate_stock_backup_file(&bin).unwrap().pedal);
        std::fs::write(bin.with_extension("sha256"), sidecar_for_device(&good, SIDECAR_DEVICE_PEDAL)).unwrap();
        assert!(validate_stock_backup_file(&bin).unwrap().pedal);
        // Both device lines, or none: refused.
        let both = format!("{SIDECAR_DEVICE_ONE}\n{SIDECAR_DEVICE_PEDAL}");
        std::fs::write(bin.with_extension("sha256"), sidecar_for_device(&good, &both)).unwrap();
        assert!(validate_stock_backup_file(&bin).is_err());
        std::fs::write(bin.with_extension("sha256"), sidecar_for_device(&good, "# Device: something")).unwrap();
        assert!(validate_stock_backup_file(&bin).is_err());
        let _ = std::fs::remove_dir_all(&tmp);
    }

    #[test]
    fn stock_backup_validator_enforces_all_five_layers() {
        let tmp = std::env::temp_dir().join(format!(
            "openrig_backup_test_{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&tmp);
        std::fs::create_dir_all(&tmp).unwrap();

        let bin = tmp.join("stock.bin");
        let sha = bin.with_extension("sha256");

        // 1. Valid stock dump + OpenRig sidecar passes
        let good = synthetic_stock_dump();
        std::fs::write(&bin, &good).unwrap();
        std::fs::write(&sha, sidecar_for(&good)).unwrap();
        assert!(validate_stock_backup_file(&bin).is_ok());

        // 2. Corrupted byte fails SHA-256 check
        let mut flipped = good.clone();
        flipped[0x5000] ^= 0x01;
        std::fs::write(&bin, &flipped).unwrap();
        assert!(validate_stock_backup_file(&bin)
            .err()
            .unwrap()
            .contains("SHA-256 mismatch"));

        // 3. Random non-OpenRig .sha256 sidecar is rejected
        std::fs::write(&bin, &good).unwrap();
        let hex = sha256_hex(&sha256_bytes(&good));
        std::fs::write(&sha, format!("{hex}  random.bin\n")).unwrap();
        assert!(validate_stock_backup_file(&bin)
            .err()
            .unwrap()
            .contains("not created by OpenRig"));

        // 4. OpenRig ("ORBG") dump is rejected as not factory stock
        let mut openrig = good.clone();
        openrig[0x2080..0x2084].copy_from_slice(b"ORBG");
        std::fs::write(&bin, &openrig).unwrap();
        std::fs::write(&sha, sidecar_for(&openrig)).unwrap();
        assert!(validate_stock_backup_file(&bin)
            .err()
            .unwrap()
            .contains("already has OpenRig installed"));

        // 5. Random non-FCB / non-IVT / wrong-size files are rejected
        assert!(validate_stock_backup_bytes(b"hello world").is_err());
        let mut no_fcb = good.clone();
        no_fcb[0..4].copy_from_slice(b"PDF%");
        assert!(validate_stock_backup_bytes(&no_fcb)
            .err()
            .unwrap()
            .contains("FCFB"));
        let mut no_ivt = good.clone();
        no_ivt[0x1000] = 0x00;
        assert!(validate_stock_backup_bytes(&no_ivt)
            .err()
            .unwrap()
            .contains("IVT"));

        let _ = std::fs::remove_dir_all(&tmp);
    }

    #[test]
    fn pedal_install_image_carries_the_pedal_build() {
        let mut fcb = [0u8; 512];
        fcb[0..4].copy_from_slice(b"FCFB");
        let img = build_openrig_qspi_image(&fcb, true).expect("Pedal firmware fits");
        let u32_at = |o: usize| u32::from_le_bytes(img[o..o + 4].try_into().unwrap());
        assert_eq!(img.len(), OPENRIG_IMAGE_SIZE);
        assert_eq!(u32_at(0x2080), 0x4742_524F); // "ORBG"
        assert_eq!(u32_at(0x208C) as usize, (BUNDLED_PEDAL_FW_BIN.len() + 3) & !3);
        assert_eq!(&img[FW_SLOT_OFFSET..FW_SLOT_OFFSET + BUNDLED_PEDAL_FW_BIN.len()], BUNDLED_PEDAL_FW_BIN);
        assert_eq!(&img[COLD_OFFSET..COLD_OFFSET + BUNDLED_PEDAL_COLD_BIN.len()], BUNDLED_PEDAL_COLD_BIN);
        assert_eq!(BUNDLED_PEDAL_COLD_BIN.get(0..4), Some(&b"COLD"[..]));
        // Not the One's firmware.
        assert_ne!(&img[FW_SLOT_OFFSET..FW_SLOT_OFFSET + 64], &BUNDLED_FW_BIN[..64]);
        // The rest of the layout is the One's.
        let one = build_openrig_qspi_image(&fcb, false).unwrap();
        // (FCB, IVT, BootData, boot stub, ORBG and load addresses; only the firmware length differs).
        assert_eq!(&img[..0x208C], &one[..0x208C]);
        assert_eq!(&img[0x2090..FW_SLOT_OFFSET], &one[0x2090..FW_SLOT_OFFSET]);
    }

    #[test]
    fn dual_boot_is_read_from_ivt_entry_word() {
        let ivt = |entry: u32| {
            let mut b = vec![0xD1, 0x00, 0x20, 0x41];
            b.extend_from_slice(&entry.to_le_bytes());
            b
        };
        assert_eq!(ivt_says_dual_boot(&ivt(0x6000_2000)), Ok(false)); // IK alone, or a single-boot install
        assert_eq!(ivt_says_dual_boot(&ivt(0x60E0_0000)), Ok(true)); // IK's IVT enters the loader
        assert!(ivt_says_dual_boot(&[0xFF; 8]).is_err()); // erased / unreadable: refuse, never guess
        assert!(ivt_says_dual_boot(&[0xD1, 0, 0x20]).is_err());
    }

    #[test]
    fn dual_boot_payload_matches_the_loader_layout() {
        let fw = vec![0x11u8; 1001];
        let namb = vec![0x22u8; 99];
        let mut cold = b"COLD".to_vec();
        cold.extend_from_slice(&[0x33; 50]);
        let img = build_dualboot_payload(&fw, &namb, &cold).unwrap();
        let w = |i: usize| u32::from_le_bytes(img[i * 4..i * 4 + 4].try_into().unwrap());
        assert_eq!(img.len(), DUAL_IMAGE_SIZE);
        assert_eq!(w(0), 0x524F_4244); // "DBOR"
        assert_eq!((w(1), w(2), w(3)), (0x60E1_1000, 0x2022_0040, 1004));
        assert_eq!((w(4), w(5), w(6)), (0x60E3_4000, 0x2027_D000, 100));
        assert_eq!((w(7), w(8), w(9)), (0x2022_0041, 0x60E3_8000, 56));
        let parts = [&img[0x1000..0x1000 + 1004], &img[0x2_4000..0x2_4000 + 100], &img[0x2_8000..0x2_8000 + 56]];
        let sum = parts.iter().fold(0u32, |s, p| s.wrapping_add(sum32_words(p)));
        assert_eq!(w(10), sum);
        assert_eq!(&img[0x1000..0x1000 + 1001], &fw[..]);
        assert!(img[0x2_8000 + 56..].iter().all(|&b| b == 0xFF));
        // Inside the payload area, clear of the loader (0xE00000) and the presets (0xF00000).
        assert!(DUAL_META_OFF >= 0xE1_0000 && DUAL_META_OFF as usize + DUAL_IMAGE_SIZE <= 0xF0_0000);
        // Header sector last: an interrupted write leaves the old header, its sum fails, the loader starts IK.
        assert_eq!(*sector_write_order(DUAL_IMAGE_SIZE / SECTOR_SIZE).last().unwrap(), 0);
        assert!(build_dualboot_payload(&fw, &namb, b"XXXXold").is_err());
        assert!(build_dualboot_payload(&fw, &vec![0; DUAL_NAMB_MAX_LEN + 1], &cold).is_err());
        assert!(build_dualboot_payload(&vec![0; FW_MAX_LEN + 4], &namb, &cold).is_err());
    }

    #[test]
    fn bundled_pedal_build_fits_the_dual_boot_slot() {
        let img = build_dualboot_payload(BUNDLED_PEDAL_FW_BIN, BUNDLED_NAMB_BIN, BUNDLED_PEDAL_COLD_BIN).unwrap();
        assert_eq!(&img[DUAL_FW_OFF..DUAL_FW_OFF + BUNDLED_PEDAL_FW_BIN.len()], BUNDLED_PEDAL_FW_BIN);
        assert_eq!(&img[DUAL_COLD_OFF..DUAL_COLD_OFF + BUNDLED_PEDAL_COLD_BIN.len()], BUNDLED_PEDAL_COLD_BIN);
    }

    /// The payload the app builds is byte for byte what make_dualboot_image.py wrote to the pedal on 2026-12-09
    /// (rebuilt from that image's own parts). Skipped when the TonexPedal dump is not next to this checkout.
    #[test]
    fn dual_boot_payload_equals_the_image_on_the_pedal() {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../probe/fwdump/pedal_dualboot_select.bin");
        let Ok(flash) = std::fs::read(&path) else {
            eprintln!("(no {}: skipped)", path.display());
            return;
        };
        let base = DUAL_META_OFF as usize;
        let w = |i: usize| u32::from_le_bytes(flash[base + i * 4..base + i * 4 + 4].try_into().unwrap()) as usize;
        assert_eq!(w(0), 0x524F_4244);
        let part = |src: usize, len: usize| &flash[src - 0x6000_0000..src - 0x6000_0000 + len];
        let img = build_dualboot_payload(part(w(1), w(3)), part(w(4), w(6)), part(w(8), w(9))).unwrap();
        let end = DUAL_COLD_OFF + w(9);
        assert_eq!(&img[..end], &flash[base..base + end]);
        assert_eq!(u32::from_le_bytes(flash[0x1004..0x1008].try_into().unwrap()), PEDAL_DUAL_LOADER_ENTRY);
        assert_eq!(ivt_says_dual_boot(&flash[0x1000..0x1008]), Ok(true));
    }

    #[test]
    fn install_sector_order_writes_boot_headers_last() {
        let order = sector_write_order(40);
        assert_eq!(order.len(), 40);
        assert_eq!(order[0], 2);
        assert_eq!(order[order.len() - 2], 1);
        assert_eq!(order[order.len() - 1], 0);
    }

    #[test]
    fn install_image_never_overlaps_persisted_preset_storage() {
        // Firmware install writes 0x00000..OPENRIG_IMAGE_SIZE; user presets live at
        // QSPI_PERSIST_HDR_OFF (0x10_0000) and QSPI_PERSIST_POOL_OFF (0x11_0000).
        const QSPI_PERSIST_HDR_OFF: usize = 0x10_0000;
        assert!(
            OPENRIG_IMAGE_SIZE <= QSPI_PERSIST_HDR_OFF,
            "Install image 0x{:X} must never touch persisted preset storage at 0x{:X}",
            OPENRIG_IMAGE_SIZE,
            QSPI_PERSIST_HDR_OFF
        );
    }
}
