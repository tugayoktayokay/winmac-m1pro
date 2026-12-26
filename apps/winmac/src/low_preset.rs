//! `WINMAC_GRAPHICS_PRESET=shadows|low|ultralow`: lowers the title's own graphics settings in the block
//! it is about to make current (`crate::hooks::title_settings`'s detour). Unset, nothing is written.
//! `WINMAC_PRESET_KEEP=name,name` leaves fields as the title has them, to find the one behind a fault.
//! The offsets and values are from Dhwaj1108/WinMac-16GB (GPL-3.0-or-later), commit 3e379f9. The frame
//! rate and motion blur it also sets are left to `settings.ini`.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, Ordering};

/// The size of the title's settings block.
const BLOCK: usize = 0x6F8;

#[derive(Debug, Clone, Copy, PartialEq)]
enum Low {
    Int(i32),
    Float(f32),
    Flag(bool),
}

type Field = (&'static str, usize, Low);

const SHADOWS: &[Field] = &[
    ("dir_shadows", 0x4a0, Low::Int(0)),
    ("local_shadows", 0x4b8, Low::Int(0)),
    ("dir_ss_shadows", 0x50c, Low::Float(0.0)),
    ("rt_directional_shadows", 0x588, Low::Int(0)),
    ("rt_local_shadows", 0x58c, Low::Int(0)),
    ("rt_lod_light_shadows", 0x590, Low::Flag(false)),
    ("rt_dynamic_shadows", 0x591, Low::Flag(false)),
    ("shadow_alpha", 0x59c, Low::Int(0)),
    ("shadow_soft_shadows", 0x5ac, Low::Int(0)),
    ("shadow_grass_shadows", 0x5a4, Low::Int(0)),
    ("shadow_long_shadows", 0x5a8, Low::Flag(false)),
    ("shadow_particle_shadows", 0x5a9, Low::Flag(false)),
    ("height_shadows", 0x614, Low::Float(0.0)),
];

const LIGHTING: &[Field] = &[
    ("gi", 0x4a8, Low::Int(0)),
    ("lighting_quality", 0x4b4, Low::Int(0)),
    ("mirror_quality", 0x4bc, Low::Int(0)),
    ("reflections", 0x4c4, Low::Int(0)),
    ("volumetrics", 0x4d8, Low::Int(0)),
    ("water_quality", 0x4dc, Low::Int(0)),
    ("alpha_transmission", 0x4f4, Low::Int(0)),
    ("decal_quality", 0x500, Low::Int(0)),
    ("deepsurface_quality", 0x508, Low::Int(0)),
    ("hair_gpu_memory_budget", 0x51c, Low::Int(0)),
    ("hair_simulation_quality", 0x520, Low::Int(0)),
    ("texture_distance_all", 0x528, Low::Float(1.0)),
    ("texture_streaming_quality", 0x564, Low::Int(0)),
    ("vol_lighting", 0x5e0, Low::Int(0)),
    ("vol_unclamped", 0x5e8, Low::Flag(false)),
    ("sharpen", 0x5b4, Low::Float(0.75)),
    ("ssro_samples", 0x5b8, Low::Int(1)),
    ("tree_quality", 0x5c8, Low::Int(0)),
    ("tree_tessellation_enabled", 0x5cc, Low::Flag(false)),
    ("imposter_quality", 0x5d0, Low::Int(0)),
    ("vehicle_hd_count", 0x5dc, Low::Int(0)),
    ("water_reflection_res_x", 0x5f0, Low::Int(256)),
    ("water_reflection_res_y", 0x5f4, Low::Int(128)),
    ("water_ssr", 0x5f8, Low::Flag(false)),
    ("water_lighting", 0x5ec, Low::Int(0)),
    ("water_sim", 0x604, Low::Int(0)),
    ("water_wave_sim", 0x608, Low::Int(0)),
    ("water_tess", 0x60c, Low::Int(0)),
    ("timecycle_quality", 0x61c, Low::Int(0)),
    ("tessellation", 0x4d0, Low::Int(0)),
    ("pom", 0x584, Low::Int(0)),
    ("particles", 0x4c0, Low::Int(0)),
    ("grass_lod", 0x518, Low::Float(0.5)),
    ("detail_dist", 0x524, Low::Float(0.75)),
];

/// After `LIGHTING`, whose values for the same fields these replace.
const ULTRALOW: &[Field] = &[
    ("grass_lod", 0x518, Low::Float(0.25)),
    ("detail_dist", 0x524, Low::Float(0.5)),
    ("small_cull", 0x55c, Low::Float(2.0)),
];

fn fields(preset: &str, keep: &str) -> Option<Vec<Field>> {
    let lists: &[&[Field]] = match preset.trim().to_ascii_lowercase().as_str() {
        "shadows" => &[SHADOWS],
        "low" => &[SHADOWS, LIGHTING],
        "ultralow" => &[SHADOWS, LIGHTING, ULTRALOW],
        _ => return None,
    };
    let kept: Vec<&str> = keep.split(',').map(str::trim).collect();
    Some(lists.iter().flat_map(|l| l.iter().copied()).filter(|f| !kept.contains(&f.0) && !winmac_hle::title_fields::overridden_at(f.1)).collect())
}

fn read(block: &[u8], at: usize, kind: Low) -> Low {
    let four = || [block[at], block[at + 1], block[at + 2], block[at + 3]];
    match kind {
        Low::Int(_) => Low::Int(i32::from_le_bytes(four())),
        Low::Float(_) => Low::Float(f32::from_le_bytes(four())),
        Low::Flag(_) => Low::Flag(block[at] != 0),
    }
}

fn put(block: &mut [u8], at: usize, value: Low) {
    match value {
        Low::Int(v) => block[at..at + 4].copy_from_slice(&v.to_le_bytes()),
        Low::Float(v) => block[at..at + 4].copy_from_slice(&v.to_le_bytes()),
        Low::Flag(v) => block[at] = u8::from(v),
    }
}

static FIELDS: OnceLock<Vec<Field>> = OnceLock::new();
static NOTED: AtomicBool = AtomicBool::new(false);

/// Reads the switches, before the title runs.
pub fn init() {
    let Ok(preset) = std::env::var("WINMAC_GRAPHICS_PRESET") else { return };
    let keep = std::env::var("WINMAC_PRESET_KEEP").unwrap_or_default();
    match fields(&preset, &keep) {
        Some(list) => {
            println!("graphics preset {} ({} fields)", preset.trim(), list.len());
            let _ = FIELDS.set(list);
        }
        None => tracing::warn!("WINMAC_GRAPHICS_PRESET={preset} is not shadows, low or ultralow: nothing lowered"),
    }
}

/// Writes the preset into the settings block at `settings`.
///
/// # Safety
/// `settings` is null or the title's settings block, `BLOCK` writable bytes no other thread uses now.
pub unsafe fn write(settings: *mut u8) {
    let Some(list) = FIELDS.get() else { return };
    if settings.is_null() {
        return;
    }
    // SAFETY: the caller's block.
    let block = unsafe { std::slice::from_raw_parts_mut(settings, BLOCK) };
    let first = !NOTED.swap(true, Ordering::AcqRel);
    for &(name, at, value) in list {
        if first {
            println!("graphics preset: {name} {:?} -> {value:?}", read(block, at, value));
        }
        put(block, at, value);
    }
}

#[test]
fn the_preset_stays_inside_the_block_and_writes_what_it_names() {
    let mut block = vec![0xA5u8; BLOCK];
    let list = fields("ultralow", "gi").unwrap();
    assert!(list.iter().all(|f| f.0 != "gi" && f.1 + 4 <= BLOCK));
    for &(_, at, v) in &list {
        put(&mut block, at, v);
        assert_eq!(read(&block, at, v), v);
    }
    assert_eq!(block[0x4a8], 0xA5);
    assert_eq!(read(&block, 0x518, Low::Float(0.0)), Low::Float(0.25));
    assert!(fields("high", "").is_none());
}
