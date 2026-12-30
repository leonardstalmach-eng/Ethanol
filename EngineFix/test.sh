#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp story_wait.rs "$work/"
cd "$work"
cat > clock.rs <<'RUST'
mod story_wait;

#[test]
fn rejects_missing_markers_and_normal_poll_slices() {
    use std::time::Duration;
    assert_eq!(story_wait::suspended(Duration::from_secs(30)),Duration::ZERO);
    assert_eq!(story_wait::suspended(Duration::from_millis(999)),Duration::ZERO);
}

fn main() {
    use std::time::Duration;
    let credited = story_wait::suspended(Duration::from_secs(19));
    if std::env::args().nth(1).as_deref()==Some("fresh") {
        assert!(credited>Duration::from_secs(16) && credited<=Duration::from_secs(18));
    } else {
        assert_eq!(credited,Duration::ZERO);
    }
}
RUST
unset ETHANOL_RESUME_EVENT
"${RUSTC:-rustc}" --edition 2024 --test clock.rs -o tests
./tests
"${RUSTC:-rustc}" --edition 2024 clock.rs -o probe
# Windows-form names are literal, disposable filenames on this Mac.
./probe
export ETHANOL_RESUME_EVENT='Z:\qa\story-temporary.hold.wake'
./probe
touch -t 200101010000 "$ETHANOL_RESUME_EVENT"
./probe
touch "$ETHANOL_RESUME_EVENT"
./probe fresh
ln -s "$ETHANOL_RESUME_EVENT" 'Z:\qa\link.hold.wake'
ETHANOL_RESUME_EVENT='Z:\qa\link.hold.wake' ./probe
touch 'Z:\qa\other.wake'
ETHANOL_RESUME_EVENT='Z:\qa\other.wake' ./probe
echo 'Wake marker checks passed.'
