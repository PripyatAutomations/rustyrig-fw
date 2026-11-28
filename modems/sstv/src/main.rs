// SPDX-License-Identifier: GPL-2.0-only
// Receive-only RustyRig SSTV worker. The MIT-licensed sstv DSP crate also
// supports encoding; the TX path is intentionally not armed in this worker.
// FD 4: mono 16 kHz signed little-endian PCM, supplied by the core's routing tap.
// FD 1: newline-terminated SSTV_IMAGE <absolute PNG path> events.
use std::fs::{self, File};
use std::io::{BufReader, Read, Write};
use std::os::fd::FromRawFd;
use std::path::PathBuf;
use std::time::{SystemTime, UNIX_EPOCH};
use sstv::{Decoder, Mode};

fn output_dir() -> Result<PathBuf, std::io::Error> {
    let base = std::env::var_os("XDG_DATA_HOME")
        .filter(|s| std::path::Path::new(s).is_absolute())
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME")
            .map(|home| PathBuf::from(home).join(".local/share")))
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let directory = base.join("rustyrig/sstv");
    fs::create_dir_all(&directory)?;
    Ok(directory)
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    // RustyRig's rr_dsp_worker_spawn supplies the raw stream on descriptor 4.
    // The child owns this descriptor after spawn. Reading stops at EOF.
    let pcm = unsafe { File::from_raw_fd(4) };
    let reader = BufReader::with_capacity(64 * 1024, pcm);
    let mut bytes = reader.bytes();
    let samples = std::iter::from_fn(move || {
        let lo = bytes.next()?.ok()?;
        let hi = bytes.next()?.ok()?;
        Some(i16::from_le_bytes([lo, hi]))
    });
    let output = output_dir()?;
    let mut index = 0u64;
    for image in Decoder::from_samples(Mode::Auto, samples, 16_000).rgb_images() {
        let micros = SystemTime::now().duration_since(UNIX_EPOCH)
            .unwrap_or_default().as_micros();
        let filename = format!("sstv-{}-{}-{}.png", std::process::id(), micros, index);
        index = index.saturating_add(1);
        let destination = output.join(filename);
        if let Err(error) = image.save(&destination) {
            eprintln!("rrmodem-sstv: failed to save decoded image: {error}");
            continue;
        }
        // Paths are generated internally; they never contain newlines.
        let mut stdout = std::io::stdout().lock();
        writeln!(stdout, "SSTV_IMAGE {}", destination.display())?;
        stdout.flush()?;
    }
    Ok(())
}
