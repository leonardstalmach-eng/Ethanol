// Only the Story launcher exports a distinct, per-launch wake path. It atomically
// replaces that file just before SIGCONT. Never consume the marker: several
// queues and the D3D shim can be waiting across the very same suspension.
use std::time::{Duration, SystemTime};

const FRESH: Duration = Duration::from_millis(1500);
pub(super) const SLICE: Duration = Duration::from_secs(1);

fn credit(span: Duration, wake: SystemTime, now: SystemTime) -> Duration {
    let Ok(age) = now.duration_since(wake) else { return Duration::ZERO };
    if age > FRESH { return Duration::ZERO; }
    // Always charge a full polling slice, plus any delay after the wake.
    // A previous slice's marker therefore cannot reset a later, genuine stall.
    span.saturating_sub(SLICE + age)
}

fn marker() -> Option<SystemTime> {
    let path = std::env::var_os("ETHANOL_RESUME_EVENT")?;
    let name = path.to_str()?;
    if !(name.starts_with("Z:\\") || name.starts_with("z:\\")) || !name.ends_with(".hold.wake") {
        return None;
    }
    let meta = std::fs::symlink_metadata(path).ok()?;
    if !meta.is_file() { return None; }
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x400;
        if meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0 { return None; }
    }
    meta.modified().ok()
}

pub(crate) fn suspended(span: Duration) -> Duration {
    if span <= SLICE { return Duration::ZERO; }
    marker().map_or(Duration::ZERO, |wake| credit(span, wake, SystemTime::now()))
}

#[cfg(test)]
mod tests {
    use super::*;
    const MS: fn(u64) -> Duration = Duration::from_millis;

    #[test]
    fn nineteen_second_pause_preserves_prior_stalls() {
        let now = SystemTime::UNIX_EPOCH + MS(100000);
        let span = MS(19285);
        let excluded = credit(span, now - MS(7), now);
        assert_eq!(excluded, MS(18278));
        assert_eq!(MS(3000) + span - excluded, MS(4007));
        assert!(MS(14000) + span - excluded >= MS(15000));
    }

    #[test]
    fn every_waiter_sees_each_new_wake_only_in_its_own_slice() {
        let now = SystemTime::UNIX_EPOCH + MS(100000);
        for _ in 0..4 {
            assert_eq!(credit(MS(135000), now, now), MS(134000));
            assert_eq!(credit(MS(1200), now, now + MS(1200)), MS(0));
            assert_eq!(credit(MS(19000), now + MS(20400), now + MS(20405)), MS(17995));
        }
    }

    #[test]
    fn stale_future_and_brief_waits_get_no_credit() {
        let now = SystemTime::UNIX_EPOCH + MS(100000);
        assert_eq!(credit(MS(19000), now - MS(1501), now), MS(0));
        assert_eq!(credit(MS(19000), now + MS(1), now), MS(0));
        assert_eq!(credit(MS(900), now, now), MS(0));
        assert_eq!(credit(MS(1400), now - MS(900), now), MS(0));
    }
}
