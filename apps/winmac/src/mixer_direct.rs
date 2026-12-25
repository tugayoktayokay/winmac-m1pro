//! `WINMAC_MIXER_DIRECT=1`: the title's mixer thread mixes each block itself.
//!
//! The title offers every 256-sample block to its job threads: it posts a job, sleeps 2 ms for one of them to take it,
//! and then waits for that thread, or mixes the block itself when none came. The job threads have no priority of the
//! sound's: on a warm MacBook Air, whose cores run slowly, the real-time mixer stood waiting for them, and the 187.5
//! blocks a second fell to 155. With a time of 0 the title's own code posts nothing and mixes at once.
//! That time is written in one place, as the mixer starts; here it is written as 0.

use crate::title_code::Whole;

/// The mixer's hand-over, which reads the time: push rsi ; push rdi ; sub rsp, 28h ; mov rax, [rcx].
const HAND_OVER: Whole = Whole {
    name: "the mixer's hand-over",
    rva: 0x43A_E230,
    entry: &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x01],
    len: 0xD7,
    hash: 0x2888_5907_EF2F_6F5,
};

/// mov dword [the time], 2 ; the first bytes of the next instruction.
const TIME: u32 = 0x43A_64DD;
const TIME_OLD: [u8; 13] = [0xC7, 0x05, 0xA1, 0x34, 0x74, 0x05, 0x02, 0x00, 0x00, 0x00, 0x48, 0x89, 0x05];
const TIME_NEW: [u8; 13] = [0xC7, 0x05, 0xA1, 0x34, 0x74, 0x05, 0x00, 0x00, 0x00, 0x00, 0x48, 0x89, 0x05];

/// With the switch, has the mixer mix its blocks itself in the image of `size` bytes at `base`.
///
/// # Safety
/// `base` is the mapped title image; no title thread runs yet.
#[cfg(windows)]
pub unsafe fn install(base: usize, size: usize) {
    if std::env::var("WINMAC_MIXER_DIRECT").as_deref() != Ok("1") {
        return;
    }
    // SAFETY: the caller's promise.
    if !unsafe { HAND_OVER.is_in(base, size) } {
        println!("mixer direct   left out: {} at title+{:#x} is not the code expected", HAND_OVER.name, HAND_OVER.rva);
    } else if winmac_loader::patch_code(base as u64, TIME, &TIME_OLD, &TIME_NEW) {
        println!("mixer direct   on: the mixer's thread mixes each block itself");
    } else {
        println!("mixer direct   left out: the place that sets the time is not the code expected");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_the_time_changes() {
        let changed: Vec<usize> = (0..TIME_OLD.len()).filter(|&i| TIME_OLD[i] != TIME_NEW[i]).collect();
        assert_eq!(changed, [6]);
        assert_eq!((TIME_OLD[6], TIME_NEW[6]), (2, 0));
    }

    #[test]
    fn the_place_written_is_the_one_the_hand_over_reads() {
        let at = i32::from_le_bytes(TIME_OLD[2..6].try_into().unwrap());
        // cmp dword [the time], 0 at title+43AE24C: seven bytes, its displacement 573B735h.
        assert_eq!(TIME as i32 + 10 + at, 0x43A_E253 + 0x573_B735);
    }
}
