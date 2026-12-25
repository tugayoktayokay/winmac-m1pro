//! F9 performance panel: frame times while the title runs, after VODKA's
//! F9 overlay (GPL-3.0, git.gtahub.st/ClemEsBot1/vodka-continued). Each
//! present's interval feeds a ring of frame times; every 250 ms the panel
//! is drawn again from the ring. With the panel off, a present reads one
//! atomic and nothing else is done.
//!
//! `WINMAC_PERF_OVERLAY` sets the first size (`off`, `simple`, `full`);
//! the panel key (F9) cycles simple -> full -> off -> simple. The full
//! panel plots the last 120 frames and marks the hitches, as VODKA's does.

use std::collections::VecDeque;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::{Duration, Instant};

use crate::overlay::{Band, Panel, Row, Span, Tone};

/// Frame times kept: about two minutes at 15 fps, one at 40.
const KEPT: usize = 2400;
/// Frame times shown in the full panel's graph.
const GRAPH: usize = 120;
/// The panel's refresh interval.
const REFRESH: Duration = Duration::from_millis(250);
/// A frame time the graph draws at its full height.
const LEAST_SCALE_MS: f64 = 40.0;
/// A hitch's tone: VODKA marks the hitches with dots.
const HITCH_TONE: Tone = Tone::Rgb([255, 122, 89]);

/// The panel's size: off, simple (version, fps, frame time), or full
/// (everything, with the frame graph).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Size {
    Off = 0,
    Simple = 1,
    Full = 2,
}

impl Size {
    fn from_text(text: &str) -> Option<Size> {
        match text.trim().to_ascii_lowercase().as_str() {
            "0" | "off" | "false" | "no" => Some(Size::Off),
            "mini" | "small" | "simple" | "1" | "on" | "true" | "yes" => Some(Size::Simple),
            "2" | "full" => Some(Size::Full),
            _ => None,
        }
    }
}

/// The size, `u32::MAX` until the environment was read the first time.
static SIZE: AtomicU32 = AtomicU32::new(u32::MAX);

fn size() -> Size {
    let set = SIZE.load(Ordering::Relaxed);
    if set != u32::MAX {
        return match set {
            1 => Size::Simple,
            2 => Size::Full,
            _ => Size::Off,
        };
    }
    let start = std::env::var("WINMAC_PERF_OVERLAY")
        .ok()
        .and_then(|text| Size::from_text(&text))
        .unwrap_or(Size::Off) as u32;
    let _ = SIZE.compare_exchange(u32::MAX, start, Ordering::AcqRel, Ordering::Acquire);
    size()
}

fn set_size(size: Size) {
    SIZE.store(size as u32, Ordering::Release);
}

/// Presses of the panel key so far; cycling simple -> full -> off.
pub fn toggle() {
    let next = match size() {
        Size::Off => Size::Simple,
        Size::Simple => Size::Full,
        Size::Full => Size::Off,
    };
    set_size(next);
    if next == Size::Off {
        crate::overlay::hide_corner();
    }
    // Let the next present redraw at once, and hide or draw again.
    if let Some(state) = &mut *state().lock().unwrap_or_else(|e| e.into_inner()) {
        state.refreshed = Some(Instant::now() - REFRESH);
    }
}

/// What the frame summary stage line read, for the full panel's rows.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub(crate) struct Stage {
    pub(crate) gpu_ms: f64,
    pub(crate) upload_ms: f64,
    pub(crate) present_ms: f64,
    pub(crate) wrapped_mib: u64,
    pub(crate) physical_mib: u64,
    /// Compute, vertex, mesh and geometry pipelines made, and how many wait.
    pub(crate) made: [u64; 4],
    pub(crate) waiting: u64,
}

/// The panel's samples, kept between presents.
#[derive(Debug, Default)]
struct Samples {
    /// (when, took ns) of the presents' intervals, oldest first.
    ring: VecDeque<(Instant, u64)>,
    /// The last frame summary's stage costs.
    stage: Option<Stage>,
    /// What the title renders at, and what is shown at.
    sizes: Option<((u32, u32), (u32, u32))>,
    /// When the panel was drawn last.
    refreshed: Option<Instant>,
}

/// How long a frame may take before it counts as a hitch, in milliseconds
/// (the native Metal backend's own limit; the host tests stand in for it).
#[cfg(any(windows, target_os = "macos"))]
fn hitch_limit_ms() -> f64 {
    crate::metal::hitch_ms() as f64 / 1e6
}

#[cfg(not(any(windows, target_os = "macos")))]
fn hitch_limit_ms() -> f64 {
    50.0
}

fn state() -> &'static Mutex<Option<Samples>> {
    static STATE: Mutex<Option<Samples>> = Mutex::new(None);
    &STATE
}

/// One present's interval (`took_ns`, the time since the present before).
/// Called from the presenting thread; cheap while the panel is off.
pub fn note_frame(took_ns: u64) {
    let open = size() != Size::Off;
    let now = Instant::now();
    let refresh = open && {
        let samples = state().lock().unwrap_or_else(|e| e.into_inner());
        samples.as_ref().and_then(|s| s.refreshed).map_or(true, |at| now.duration_since(at) >= REFRESH)
    };
    {
        let mut samples = state().lock().unwrap_or_else(|e| e.into_inner());
        let samples = samples.get_or_insert_with(Samples::default);
        let ring = &mut samples.ring;
        while let Some(&(at, _)) = ring.front() {
            if now.duration_since(at) < Duration::from_secs(70) {
                break;
            }
            ring.pop_front();
        }
        ring.push_back((now, took_ns));
        while ring.len() > KEPT {
            ring.pop_front();
        }
    }
    if refresh {
        draw(now);
    }
}

/// The frame summary's stage costs (`crate::metal`'s report), every few
/// seconds, for the full panel.
pub(crate) fn note_stage(stage: Stage) {
    if size() == Size::Off {
        return;
    }
    let mut samples = state().lock().unwrap_or_else(|e| e.into_inner());
    samples.get_or_insert_with(Samples::default).stage = Some(stage);
}

/// What the title renders at and what is shown at, once a present.
pub(crate) fn note_sizes(render: (u32, u32), output: (u32, u32)) {
    if size() == Size::Off {
        return;
    }
    let mut samples = state().lock().unwrap_or_else(|e| e.into_inner());
    samples.get_or_insert_with(Samples::default).sizes = Some((render, output));
}

/// Frame times of the last `window`, oldest first, in milliseconds.
fn window_ms(now: Instant, window: Duration) -> Vec<f64> {
    let samples = state().lock().unwrap_or_else(|e| e.into_inner());
    let Some(samples) = &*samples else { return Vec::new() };
    samples.ring.iter().filter(|(at, _)| now.duration_since(*at) <= window).map(|&(_, ns)| ns as f64 / 1e6).collect()
}

/// Draws the panel again, from the samples and the stage line.
fn draw(now: Instant) {
    let size = size();
    if size == Size::Off {
        return;
    }
    let (version, fps, frame_ms) = {
        let times = window_ms(now, Duration::from_secs(1));
        if times.is_empty() {
            (env!("CARGO_PKG_VERSION").to_owned(), 0.0, 0.0)
        } else {
            let frame_ms = times.iter().sum::<f64>() / times.len() as f64;
            (env!("CARGO_PKG_VERSION").to_owned(), times.len() as f64, frame_ms)
        }
    };
    let mut rows = vec![Row {
        band: Band::Title,
        spans: vec![Span {
            column: 1,
            text: format!("WinMac {version}  (F9 cycles)"),
            tone: Tone::Heading,
        }],
    }];
    if size == Size::Simple {
        rows.push(fps_row(fps, frame_ms));
    } else {
        let minute = window_ms(now, Duration::from_secs(60));
        rows.push(fps_row(fps, frame_ms));
        rows.push(low_row(minute));
        rows.push(Row { band: Band::Rule, spans: Vec::new() });
        rows.push(graph_row(now));
        if let Some(samples) = &*state().lock().unwrap_or_else(|e| e.into_inner()) {
            if let Some((render, output)) = samples.sizes {
                rows.push(Row {
                    band: Band::Plain,
                    spans: vec![Span {
                        column: 1,
                        text: format!("Render {}×{}   shown {}×{}", render.0, render.1, output.0, output.1),
                        tone: Tone::Text,
                    }],
                });
            }
            if let Some(row) = frame_generation_row(fps) {
                rows.push(row);
            }
            if let Some(stage) = samples.stage {
                rows.push(Row {
                    band: Band::Plain,
                    spans: vec![Span {
                        column: 1,
                        text: format!(
                            "GPU {:.1} ms   upload {:.1} ms   present {:.2} ms",
                            stage.gpu_ms, stage.upload_ms, stage.present_ms
                        ),
                        tone: Tone::Text,
                    }],
                });
                rows.push(Row {
                    band: Band::Plain,
                    spans: vec![Span {
                        column: 1,
                        text: format!(
                            "Metal {} MiB   GPU textures {} MiB",
                            stage.wrapped_mib, stage.physical_mib
                        ),
                        tone: Tone::Text,
                    }],
                });
                let made = stage.made.iter().sum::<u64>();
                rows.push(Row {
                    band: Band::Plain,
                    spans: vec![Span {
                        column: 1,
                        text: format!(
                            "Pipelines {made} made, {} waiting",
                            stage.waiting
                        ),
                        tone: Tone::Text,
                    }],
                });
            }
        }
    }
    rows.push(Row {
        band: Band::Plain,
        spans: vec![Span {
            column: 1,
            text: match size {
                Size::Full => "Full: the last frames above; F9 to simple",
                Size::Simple => "Simple: F9 to full",
                Size::Off => "",
            }
            .to_owned(),
            tone: Tone::Dim,
        }],
    });
    {
        let mut samples = state().lock().unwrap_or_else(|e| e.into_inner());
        let samples = samples.get_or_insert_with(Samples::default);
        samples.refreshed = Some(now);
    }
    crate::overlay::show_in_corner(Panel { columns: 52, rows });
}

fn fps_row(fps: f64, frame_ms: f64) -> Row {
    Row {
        band: Band::Plain,
        spans: vec![
            Span { column: 1, text: format!("FPS {fps:.1}"), tone: Tone::Value },
            Span { column: 10, text: format!("frame {frame_ms:.1} ms"), tone: Tone::Text },
        ],
    }
}

fn low_row(mut minute: Vec<f64>) -> Row {
    if minute.is_empty() {
        return Row {
            band: Band::Plain,
            spans: vec![Span { column: 1, text: "no frames yet".to_owned(), tone: Tone::Dim }],
        };
    }
    minute.sort_unstable_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let last = minute.len() - 1;
    let one_percent = minute[last * 99 / 100];
    let tenth_percent = minute[last * 999 / 1000];
    let worst = minute[last];
    let limit = hitch_limit_ms();
    let hitches = minute.iter().filter(|&&ms| ms >= limit).count();
    Row {
        band: Band::Plain,
        spans: vec![Span {
            column: 1,
            text: format!("1% low {one_percent:.1} ms   0.1% {tenth_percent:.1} ms   worst {worst:.1} ms   hitches {hitches}"),
            tone: Tone::Text,
        }],
    }
}

/// The last 120 frames as bars, oldest first, newest against the right
/// margin; hitches stand out. VODKA plots the same frames.
fn graph_row(now: Instant) -> Row {
    let times = {
        let samples = state().lock().unwrap_or_else(|e| e.into_inner());
        samples
            .as_ref()
            .map(|s| {
                s.ring
                    .iter()
                    .rev()
                    .take(GRAPH)
                    .rev()
                    .filter(|(at, _)| now.duration_since(*at) <= Duration::from_secs(70))
                    .map(|&(_, ns)| ns as f64 / 1e6)
                    .collect::<Vec<f64>>()
            })
            .unwrap_or_default()
    };
    if times.is_empty() {
        return Row {
            band: Band::Plain,
            spans: vec![Span { column: 1, text: "frame times: none yet".to_owned(), tone: Tone::Dim }],
        };
    }
    let scale = times.iter().cloned().fold(LEAST_SCALE_MS, f64::max);
    let hitch_ms = hitch_limit_ms();
    let bars = times
        .into_iter()
        .map(|ms| {
            let height = ((ms / scale) * 255.0).clamp(1.0, 255.0) as u8;
            let tone = if ms >= hitch_ms { HITCH_TONE } else { Tone::Value };
            (height, tone)
        })
        .collect();
    Row {
        band: Band::Bars(bars),
        spans: vec![Span { column: 1, text: String::new(), tone: Tone::Dim }],
    }
}

/// Frame generation's row: MetalFX's multiplier, what is shown and what
/// the title made. None while frame generation is off or not answered.
fn frame_generation_row(fps: f64) -> Option<Row> {
    let (on, _) = crate::live::state(crate::live::Live::FrameGeneration)?;
    if on != 1 {
        return None;
    }
    let multiplier = crate::live::state(crate::live::Live::FrameGenerationMultiplier)
        .map(|(value, _)| value)
        .filter(|&value| (2..=4).contains(&value))
        .unwrap_or(2);
    let made_fps = if multiplier != 0 { fps / multiplier as f64 } else { fps };
    Some(Row {
        band: Band::Plain,
        spans: vec![Span {
            column: 1,
            text: format!("Frame generation: MetalFX {multiplier}x   shown {fps:.1}   made {made_fps:.1}"),
            tone: Tone::Text,
        }],
    })
}

mod tests {
    use super::*;
    // The size and the samples are shared statics: the tests take turns.
    static TURNS: Mutex<()> = Mutex::new(());

    fn turn() -> std::sync::MutexGuard<'static, ()> {
        TURNS.lock().unwrap_or_else(|e| e.into_inner())
    }

    #[test]
    fn cycles_simple_full_off() {
        let _turn = turn();
        set_size(Size::Off);
        toggle();
        assert_eq!(size(), Size::Simple);
        toggle();
        assert_eq!(size(), Size::Full);
        toggle();
        assert_eq!(size(), Size::Off);
        set_size(Size::Off);
    }

    #[test]
    fn env_text_is_read() {
        assert_eq!(Size::from_text("full"), Some(Size::Full));
        assert_eq!(Size::from_text("SIMPLE "), Some(Size::Simple));
        assert_eq!(Size::from_text("0"), Some(Size::Off));
        assert_eq!(Size::from_text("ultra"), None);
    }

    #[test]
    fn a_frame_enters_the_graph() {
        let _turn = turn();
        // The ring keeps the frame and the graph draws one bar per frame.
        set_size(Size::Full);
        *state().lock().unwrap_or_else(|e| e.into_inner()) = None;
        note_frame(33_000_000);
        note_frame(16_000_000);
        let now = Instant::now();
        let bars = match graph_row(now).band {
            Band::Bars(bars) => bars,
            _ => Vec::new(),
        };
        assert_eq!(bars.len(), 2);
        assert!(bars[0].0 > bars[1].0);
        // Toggling from full turns the panel off.
        toggle();
        assert_eq!(size(), Size::Off);
        set_size(Size::Off);
    }
}
