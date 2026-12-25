//! Streaming RAR extraction for the embedded service. The C++ side owns
//! both directory handles and the output transaction. Only leaf names for
//! later volumes cross the input boundary. rars never opens a path itself.
use rars::{Archive, ArchiveReadOptions as Options, ArchiveReader, ErrorKind};
use std::{
    ffi::{c_char, c_int, CStr, CString},
    fs::File,
    io::{self, BufReader, Read, Seek, SeekFrom, Write},
    os::fd::FromRawFd,
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicI32, Ordering},
        Arc,
    },
};

// WfmEngineResult. A negative file descriptor is a negated result code.
const CANCELLED: i32 = 1;
const PASSWORD: i32 = 2;
const BAD_PASSWORD: i32 = 3;
const UNSUPPORTED: i32 = 4;
const MISSING: i32 = 5;
const UNSAFE: i32 = 6;
const NO_SPACE: i32 = 8;
const IO: i32 = 9;
const DATA: i32 = 10;
const MAX_ITEMS: u64 = 250_000;
const MAX_VOLUMES: usize = 65_536;

extern "C" {
    fn bf_rar_input(ctx: usize, name: *const c_char) -> c_int;
    fn bf_rar_cancelled(ctx: usize) -> c_int;
    fn bf_rar_begin(
        ctx: usize,
        name: *const c_char,
        directory: c_int,
        seconds: i64,
        nanos: u32,
        large: c_int,
    ) -> c_int;
    fn bf_rar_write(ctx: usize, data: *const u8, n: usize) -> c_int;
    fn bf_rar_total(ctx: usize, total: u64);
}

// The volume iterator can run on a decoder thread. Only the immutable
// input handle and the cancellation check are shared. Member output is serial.
struct Job {
    ctx: usize,
    error: AtomicI32,
}

impl Job {
    fn fail(&self, code: i32) -> io::Error {
        let _ = self
            .error
            .compare_exchange(0, code, Ordering::Relaxed, Ordering::Relaxed);
        io::Error::other("RAR extraction stopped")
    }
    fn check(&self) -> io::Result<()> {
        if self.error.load(Ordering::Relaxed) != 0 {
            return Err(io::Error::other("prior failure"));
        }
        if unsafe { bf_rar_cancelled(self.ctx) } != 0 {
            return Err(self.fail(CANCELLED));
        }
        Ok(())
    }
}

struct Input {
    file: BufReader<File>,
    position: u64,
    job: Arc<Job>,
}
impl Read for Input {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.job.check()?;
        loop {
            match self.file.read(data) {
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(_) => return Err(self.job.fail(IO)),
                Ok(n) => {
                    self.position += n as u64;
                    return Ok(n);
                }
            }
        }
    }
}
impl Seek for Input {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        self.job.check()?;
        // rars uses independent cursors and seeks before *each* read.
        // A normal absolute seek would throw away all prefetched bytes.
        if let SeekFrom::Start(target) = pos {
            if let Ok(delta) = i64::try_from(i128::from(target) - i128::from(self.position)) {
                if delta != 0 {
                    self.file
                        .seek_relative(delta)
                        .map_err(|_| self.job.fail(IO))?;
                }
                self.position = target;
                return Ok(target);
            }
        }
        self.position = self.file.seek(pos).map_err(|_| self.job.fail(IO))?;
        Ok(self.position)
    }
}

struct Member(Arc<Job>);
impl Write for Member {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.0.check()?;
        let status = unsafe { bf_rar_write(self.0.ctx, data.as_ptr(), data.len()) };
        if status != 0 {
            return Err(self.0.fail(status));
        }
        Ok(data.len())
    }
    // The output stream is committed only after rars verifies the member.
    fn flush(&mut self) -> io::Result<()> {
        self.0.check()
    }
}

fn volume(job: &Arc<Job>, leaf: &Path, options: Options<'_>) -> rars::Result<Option<Archive>> {
    job.check()?;
    let name = CString::new(leaf.as_os_str().as_encoded_bytes()).map_err(|_| job.fail(UNSAFE))?;
    let fd = unsafe { bf_rar_input(job.ctx, name.as_ptr()) };
    if fd == -MISSING {
        return Ok(None);
    }
    if fd < 0 {
        return Err(job.fail(-fd).into());
    }
    // Ownership transfers to File exactly once.
    let input = Input {
        file: BufReader::with_capacity(256 * 1024, unsafe { File::from_raw_fd(fd) }),
        position: 0,
        job: job.clone(),
    };
    let arc = ArchiveReader::read_reader_with_options(input, options)?;
    if arc.truncation().is_some()
        || (matches!(arc, Archive::Rar50Plus(_)) && arc.end_block_offset().is_none())
    {
        return Err(job.fail(DATA).into());
    }
    Ok(Some(arc))
}

// Numeric suffixes may be before the extension (part02.rar, disk_1.rar)
// or after it (disk.rar.002). Only sibling basenames may be generated.
struct Series<'a> {
    prefix: &'a str,
    suffix: &'a str,
    number: usize,
    width: usize,
}
impl<'a> Series<'a> {
    fn parse(leaf: &'a Path) -> Option<Self> {
        let name = leaf.file_name()?.to_str()?;
        let end = if name.ends_with(|c: char| c.is_ascii_digit()) {
            name.len()
        } else {
            name.rfind('.')?
        };
        let prefix = name[..end].trim_end_matches(|c: char| c.is_ascii_digit());
        let digits = &name[prefix.len()..end];
        let number = digits.parse().ok()?;
        Some(Self {
            prefix,
            suffix: &name[end..],
            number,
            width: digits.len(),
        })
    }

    fn path(&self, number: usize, width: usize) -> PathBuf {
        let extension = if number > self.number
            && (self.suffix.eq_ignore_ascii_case(".exe")
                || self.suffix.eq_ignore_ascii_case(".sfx"))
        {
            ".rar"
        } else {
            self.suffix
        };
        format!("{}{:0width$}{}", self.prefix, number, extension).into()
    }
}

fn next_name(arc: &Archive, first: &Path, index: usize) -> Option<PathBuf> {
    if arc.volume_naming() == rars::volume_name::VolumeNaming::Part {
        if let Some(series) = Series::parse(first) {
            if series.number <= 1 {
                return Some(series.path(series.number + index, series.width));
            }
        }
    }
    arc.volume_path(first, index)
}

// Validate the selected volume first. In particular a standalone file named
// "backup2.rar" must never be redirected to a different, nearby archive.
fn first_volume(
    job: &Arc<Job>,
    selected: &Path,
    opts: Options<'_>,
) -> rars::Result<(PathBuf, Archive)> {
    let part = volume(job, selected, opts)?.ok_or_else(|| job.fail(MISSING))?;
    if !part.is_volume() || part.is_first_volume() == Some(true) {
        return Ok((selected.to_owned(), part));
    }
    let mut candidates = Vec::new();
    let mut add = |path: PathBuf| {
        if path != selected && !candidates.contains(&path) {
            candidates.push(path);
        }
    };
    let ext = selected
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .as_bytes();
    if ext.len() == 3
        && matches!(ext[0].to_ascii_lowercase(), b'r'..=b'z')
        && ext[1..].iter().all(u8::is_ascii_digit)
    {
        for suffix in ["rar", "RAR", "exe", "EXE", "sfx"] {
            add(selected.with_extension(suffix));
        }
    } else if let Some(series) = Series::parse(selected) {
        // Header volume numbers are zero based. Some older headers only
        // tell us a member started in a preceding volume.
        if part.is_first_volume().is_none() && series.number <= 1 {
            return Ok((selected.to_owned(), part));
        }
        for base in [1, 0] {
            if series.number <= base {
                continue;
            }
            let distance = series.number - base;
            if distance >= MAX_VOLUMES || part.volume_index().is_some_and(|n| n != distance as u64)
            {
                continue;
            }
            // On reaching part10 the first file could be part1 or part01.
            // There are at most five significant digits in a supported set.
            // Preserve a longer explicit zero pad without probing every width.
            let min_width = if series.width > 6 { series.width } else { 1 };
            for width in (min_width..=series.width).rev() {
                if series.path(series.number, width) != selected {
                    continue;
                }
                let first = series.path(base, width);
                add(first.clone());
                if series.suffix.eq_ignore_ascii_case(".rar") {
                    add(first.with_extension("exe"));
                    add(first.with_extension("sfx"));
                }
            }
        }
    } else if part.is_first_volume().is_none() {
        return Ok((selected.to_owned(), part));
    }
    let expected = part.volume_index();
    drop(part);
    for path in candidates {
        let Some(first) = volume(job, &path, opts)? else {
            continue;
        };
        if !first.is_volume()
            || first.is_first_volume() == Some(false)
            || first.has_next_volume() == Some(false)
        {
            continue;
        }
        if let Some(index) = expected {
            if next_name(&first, &path, index as usize)
                .is_none_or(|p| !p.as_os_str().eq_ignore_ascii_case(selected.as_os_str()))
            {
                continue;
            }
        }
        return Ok((path, first));
    }
    Err(job.fail(MISSING).into())
}

fn extract(
    job: &Arc<Job>,
    selected: &Path,
    secret: &[u8],
    threads: usize,
    free: u64,
) -> rars::Result<()> {
    let password = (!secret.is_empty()).then_some(secret);
    let mut opts = Options::with_optional_password(password)
        .with_threads(threads)
        .with_rar50_decode_workers(0)
        // Legacy RAR3 filters run in rars' instruction-bounded, no-I/O
        // interpreter. No native program from the archive is launched.
        .with_rar3_vm_programs(true)
        .with_strict_member_sizes(true)
        .with_max_header_count(MAX_ITEMS + 16)
        .with_max_header_bytes(128 << 20)
        .with_max_reader_workspace_bytes(768 << 20)
        .with_max_rar50_dictionary_bytes(4u64 << 30)
        .with_max_total_output_bytes(free);
    let (first, arc) = first_volume(job, selected, opts)?;
    let mut reached_selected = first == selected;
    let encoding = arc.detect_legacy_name_encoding();
    let mut total = 0u64;
    let mut large = false;
    if !arc.is_volume() {
        for item in arc.members() {
            let n = item.meta.unpacked_size;
            if n == u64::MAX {
                total = 0;
                large = true;
                break;
            }
            total = total.checked_add(n).ok_or_else(|| job.fail(DATA))?;
            large |= n >= 32 << 20;
        }
        if total > free {
            return Err(job.fail(NO_SPACE).into());
        }
        unsafe { bf_rar_total(job.ctx, total) };
    } else {
        large = true;
    }
    // rars deliberately serializes block decoding under its aggregate
    // workspace quota. For a single RAR5/7 volume we can inspect *all*
    // dictionaries first. Bound those and the parallel queue separately.
    // Keep the aggregate quota for legacy, multipart and large dictionaries.
    if let Archive::Rar50Plus(v) = &arc {
        // PS5 measurements show that scheduling more workers for small
        // streams costs more than decoding them. Keep the user limit as
        // a ceiling and scale block workers with actual output size.
        let workers = threads.min(total.div_ceil(64 << 20) as usize);
        if workers > 1 {
            let mut max_dictionary = 0;
            for item in v
                .files()
                .filter(|f| !f.is_stored() && !f.is_directory() && !f.is_redirection())
            {
                max_dictionary =
                    max_dictionary.max(item.decoded_compression_info()?.dictionary_size);
            }
            if max_dictionary <= 256 << 20 {
                opts.rar50_decode_workers = Some(workers);
                opts.rar50_dictionary_size_limit = Some(256 << 20);
                opts.max_reader_workspace_bytes = None;
            }
        }
    }
    let mut index = 0usize;
    let mut next = arc.has_next_volume();
    let volumes = std::iter::from_fn(|| {
        if next == Some(false) {
            return None;
        }
        index += 1;
        if index >= MAX_VOLUMES {
            return if next == Some(true) {
                Some(Err(job.fail(DATA).into()))
            } else {
                None
            };
        }
        let path = next_name(&arc, &first, index);
        let Some(path) = path else {
            return if next == Some(true) {
                Some(Err(job.fail(MISSING).into()))
            } else {
                None
            };
        };
        match volume(job, &path, opts) {
            Ok(Some(value)) => {
                if value.volume_index().is_some_and(|n| n != index as u64) {
                    return Some(Err(job.fail(MISSING).into()));
                }
                if path.as_os_str().eq_ignore_ascii_case(selected.as_os_str()) {
                    reached_selected = true;
                }
                next = value.has_next_volume();
                Some(Ok(value))
            }
            Ok(None) if next == Some(true) => Some(Err(job.fail(MISSING).into())),
            Ok(None) => None,
            Err(e) => Some(Err(e)),
        }
    });
    let mut count = 0;
    arc.extract_with_volumes(volumes, opts, |meta| {
        job.check()?;
        count += 1;
        if count > MAX_ITEMS {
            return Err(job.fail(DATA).into());
        }
        let decoded = rars::filename::decoded_name(&meta.name, meta.name_is_unicode, encoding)?;
        let name = CString::new(decoded.as_ref()).map_err(|_| job.fail(UNSAFE))?;
        let (secs, ns) = meta
            .modified
            .map(|t| (t.unix_seconds(), t.nanoseconds()))
            .unwrap_or((0, u32::MAX));
        let code = unsafe {
            bf_rar_begin(
                job.ctx,
                name.as_ptr(),
                meta.is_directory.into(),
                secs,
                ns,
                large.into(),
            )
        };
        if code != 0 {
            return Err(job.fail(code).into());
        }
        Ok(Box::new(Member(job.clone())))
    })?;
    job.check()?;
    if !reached_selected {
        return Err(job.fail(MISSING).into());
    }
    Ok(())
}

/// # Safety
/// The synchronous caller owns ctx and both terminated strings until return.
/// No callback may unwind through the C ABI.
#[no_mangle]
pub unsafe extern "C" fn bf_rar_extract(
    ctx: usize,
    first: *const c_char,
    password: *const c_char,
    threads: u32,
    free: u64,
) -> c_int {
    let Ok(leaf) = CStr::from_ptr(first).to_str() else {
        return UNSAFE;
    };
    let pw = CStr::from_ptr(password).to_bytes();
    let job = Arc::new(Job {
        ctx,
        error: AtomicI32::new(0),
    });
    let result = extract(
        &job,
        Path::new(leaf),
        pw,
        threads.clamp(1, 8) as usize,
        free,
    );
    let code = job.error.load(Ordering::Relaxed);
    if code != 0 {
        return code;
    }
    match result {
        Ok(()) => 0,
        // A volume set larger than the free space hits the output cap, and a
        // set without its end block can only notice the gap itself.
        Err(e) if e.limit_detail().is_some_and(|d| d.kind == rars::LimitKind::TotalOutput) => NO_SPACE,
        Err(e) if matches!(e.root_cause(), rars::Error::MissingVolume) => MISSING,
        Err(e) => match e.kind() {
            ErrorKind::PasswordRequired => PASSWORD,
            ErrorKind::BadPassword => BAD_PASSWORD,
            ErrorKind::ChecksumMismatch if !pw.is_empty() => BAD_PASSWORD,
            ErrorKind::UnsafePath => UNSAFE,
            ErrorKind::Io | ErrorKind::SourceChanged => IO,
            ErrorKind::Cancelled => CANCELLED,
            ErrorKind::UnsupportedFormat | ErrorKind::UnsupportedFeature => UNSUPPORTED,
            _ => DATA,
        },
    }
}
