// Story pause barrier. Only the monitor checks for a request while playing.
// Never let the launcher stop this process midway through a GPU submission.
use super::{Host, WHY_SYNC, D3D12_FENCE_FLAG_NONE, ID3D12Fence};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

static REQUEST: OnceLock<Option<PathBuf>> = OnceLock::new();
static PENDING: AtomicBool = AtomicBool::new(false);

fn ticket(path: &Path) -> Option<Vec<u8>> {
    let meta = std::fs::symlink_metadata(path).ok()?;
    if !meta.is_file() || !(40..=96).contains(&meta.len()) { return None; }
    let bytes = std::fs::read(path).ok()?;
    let mut fields = std::str::from_utf8(&bytes).ok()?.split_ascii_whitespace();
    for _ in 0..2 {
        if fields.next()?.parse::<u32>().ok()? <= 1 { return None; }
    }
    let id = fields.next()?;
    if id.len() != 36 || !id.bytes().all(|c| c.is_ascii_hexdigit() || c == b'-') || fields.next().is_some() {
        return None;
    }
    Some(bytes)
}

// Called from the existing 100 ms monitor. Online has no Story event.
pub(crate) fn poll() {
    let Some(path) = REQUEST.get_or_init(|| {
        let name = std::env::var("ETHANOL_RESUME_EVENT").ok()?;
        if !(name.starts_with("Z:\\") || name.starts_with("z:\\")) || !name.ends_with(".hold.wake") {
            return None;
        }
        Some(PathBuf::from(name.strip_suffix(".wake")?))
    }) else { return };
    PENDING.store(path.is_file(), Ordering::Release);
}

impl Host {
    // All three fences are independent. Using a shared signal could mistake
    // the first queue to finish for completion of every queue.
    fn story_idle(&self, path: &Path) -> bool {
        let mut fences = Vec::with_capacity(3);
        for queue in self.queues.iter().chain(std::iter::once(&self.copy_queue)) {
            // SAFETY: the live device owns each queue. The submission guard
            // prevents later work overtaking our end-of-queue signals.
            let Ok(fence): windows::core::Result<ID3D12Fence> =
                (unsafe { self.device.CreateFence(0, D3D12_FENCE_FLAG_NONE) }) else { return false };
            // SAFETY: a private live fence and a live queue of the same device.
            if unsafe { queue.Signal(&fence, 1) }.is_err() { return false; }
            fences.push(fence);
        }
        let started = Instant::now();
        while started.elapsed() < Duration::from_millis(650) {
            // SAFETY: private fences stay alive until all values are read.
            // Device removal (u64::MAX) is never treated as completion.
            if fences.iter().all(|f| unsafe { f.GetCompletedValue() } == 1) {
                return true;
            }
            if !path.is_file() { break; }
            std::thread::sleep(Duration::from_millis(2));
        }
        false
    }

    #[inline]
    pub(crate) fn story_frame_boundary(&self) {
        if PENDING.load(Ordering::Acquire) { self.park_story(); }
    }

    #[cold]
    fn park_story(&self) {
        let Some(Some(path)) = REQUEST.get() else { return };
        let Some(request) = ticket(path) else { return };
        let ack = path.with_extension("hold.drained");
        let Ok(mut submitted) = self.submitted.try_lock() else { return };
        self.settle(&mut submitted, WHY_SYNC);
        let Ok(_present) = self.present_lock.try_lock() else { return };
        if !self.story_idle(path) || ticket(path).as_ref() != Some(&request) { return; }
        let Ok(mut file) = std::fs::OpenOptions::new().write(true).create_new(true).open(&ack) else { return };
        let written = file.write_all(&request).is_ok();
        drop(file);
        if written {
            tracing::info!("Story pause: graphics, compute and copy queues drained");
            let since = Instant::now();
            // The launcher removes its ticket on continue or cancellation.
            // Stop waiting if the owner disappears before sending SIGSTOP.
            while since.elapsed() < Duration::from_secs(4) && ticket(path).as_ref() == Some(&request) {
                std::thread::sleep(Duration::from_millis(8));
            }
        }
        let _ = std::fs::remove_file(ack);
        PENDING.store(false, Ordering::Release);
        // Keep both guards until the wake or cancellation. In particular do
        // not release the submission lock after acknowledging the ticket.
        drop(_present);
        drop(submitted);
    }
}
