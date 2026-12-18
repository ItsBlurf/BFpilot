use super::{component, record_kind, result_code, with_record, AbiResult, Kind, Source, Status, NAME_BYTES};
use core::ffi::{c_char, c_int, c_void};
use core::{slice, str};
use ntfs_rs::boot::{BootSector, BOOT_SECTOR_BYTES};
use ntfs_rs::file_lifecycle::{NodeKind, Removal};
use ntfs_rs::namespace_writer::RenameTarget;
use ntfs_rs::linux_names::{encode_linux, windows_reserved};
use ntfs_rs::resident_writer::{WriteIo, Writer, MAX_WRITE, METADATA_SCRATCH_BYTES};
use ntfs_rs::security::{FileAccessToken, TokenSid};
use ntfs_rs::security_create;
use ntfs_rs::security_store::{descriptor_scratch_bytes, read_descriptor};
use ntfs_rs::volume::{ReadAt, Volume};
use ntfs_rs::{std_info, Error, Result};

type Write = unsafe extern "C" fn(*mut c_void, u64, *const c_void, usize) -> c_int;
type Flush = unsafe extern "C" fn(*mut c_void) -> c_int;
/// Fill up to the requested bytes. Returns the count, 0 at a premature end,
/// -1 when the caller cancelled and any other negative value on failure.
type Fill = unsafe extern "C" fn(*mut c_void, *mut c_void, usize) -> isize;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct WriteSource {
    source: Source,
    write: Option<Write>,
    flush: Option<Flush>,
}

struct Image {
    source: Source,
    write: Write,
    flush: Flush,
}

impl ReadAt for Image {
    fn read_exact_at(&mut self, offset: u64, output: &mut [u8]) -> Result<()> {
        self.source.read_exact_at(offset, output)
    }
}

impl WriteIo for Image {
    fn write_at(&mut self, offset: u64, bytes: &[u8]) -> Result<()> {
        let end = offset.checked_add(bytes.len() as u64).ok_or(Error::Overflow)?;
        if end > self.source.length {
            return Err(Error::Io);
        }
        let rc = unsafe {
            (self.write)(self.source.context, offset, bytes.as_ptr().cast(), bytes.len())
        };
        if rc == 0 { Ok(()) } else { Err(Error::Io) }
    }

    fn flush(&mut self) -> Result<()> {
        let rc = unsafe { (self.flush)(self.source.context) };
        if rc == 0 { Ok(()) } else { Err(Error::Io) }
    }
}

fn directory_descriptor(
    volume: &mut Volume<Source>,
    work: &mut [u8],
    parent: u64,
    descriptor: &mut [u8],
) -> AbiResult<(u64, usize)> {
    child_descriptor(volume, work, parent, true, descriptor)
}

/// Build the security descriptor a new child inherits from parent after
/// checking that parent's owner may add that kind of child.
fn child_descriptor(
    volume: &mut Volume<Source>,
    work: &mut [u8],
    parent: u64,
    directory: bool,
    descriptor: &mut [u8],
) -> AbiResult<(u64, usize)> {
    const ADD_FILE: u32 = 2;
    const ADD_SUBDIRECTORY: u32 = 4;
    const MAX_DESCRIPTOR: usize = 0x20014;
    let access = if directory { ADD_SUBDIRECTORY } else { ADD_FILE };
    let mode = if directory { 0o700 } else { 0o600 };
    let record_bytes = volume.boot.record_bytes as usize;
    let index_bytes = descriptor_scratch_bytes(volume.boot.index_block_bytes as usize);
    with_record(volume, work, parent, |volume, mft, id, record, work| {
        if record_kind(record, std_info::read(record)?.attributes)? != Kind::Directory {
            return Err(Status::NotDirectory);
        }
        let (secure, rest) = work.split_at_mut(record_bytes);
        let (index, rest) = rest.split_at_mut(index_bytes);
        let parent = read_descriptor(volume, mft, record, secure, index, &mut rest[..MAX_DESCRIPTOR])?;
        let owner = parent.owner.ok_or(Status::AccessDenied)?.raw();
        let group = parent.group.ok_or(Status::AccessDenied)?.raw();
        // Model the directory owner locally, like Slate's mapped caller.
        // Include Everyone and Authenticated Users for ordinary account SIDs.
        // Never assume Administrators membership or modify an existing ACL.
        let everyone = [1,1,0,0,0,0,0,1,0,0,0,0];
        let authenticated = [1,1,0,0,0,0,0,5,11,0,0,0];
        let account = owner.len() == 28 && owner.starts_with(&[1,5,0,0,0,0,0,5,21,0,0,0]);
        let groups = [
            TokenSid { sid: &everyone, deny_only: false },
            TokenSid { sid: &authenticated, deny_only: !account },
        ];
        if !parent.check_file_access(&FileAccessToken { user: owner, groups: &groups }, access)? {
            return Err(Status::AccessDenied);
        }
        let length = security_create::descriptor(parent.raw(), owner, group, mode, directory, descriptor)?;
        Ok((id, length))
    })
}

/// Validate the boot sector and clamp the image to the volume.
fn writable_boot(image: &mut Image) -> AbiResult<BootSector> {
    let mut sector = [0; BOOT_SECTOR_BYTES];
    image.read_exact_at(0, &mut sector)?;
    let boot = BootSector::parse(&sector)?;
    let volume_bytes = boot.total_sectors.checked_mul(u64::from(boot.bytes_per_sector))
        .ok_or(Status::InvalidImage)?;
    if volume_bytes > image.source.length {
        return Err(Status::InvalidImage);
    }
    if !boot.writable_geometry() {
        return Err(Status::Unsupported);
    }
    image.source.length = volume_bytes;
    Ok(boot)
}

/// Probe the root through the read callback only. Never initialize or
/// modify the journal while deciding whether a drive can enter write mode.
/// # Safety
/// The source and caller-owned buffers must remain valid through the call.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_check_write(
    source: *const Source, scratch: *mut c_void, size: usize, stage: *mut u32,
) -> c_int {
    if stage.is_null() || source.is_null() || scratch.is_null() || size < METADATA_SCRATCH_BYTES {
        return Status::Argument as c_int;
    }
    *stage = 1;
    let mut src = source.read();
    let work = slice::from_raw_parts_mut(scratch.cast::<u8>(), size);
    let check = (|| -> AbiResult<()> {
        let mut sector = [0; BOOT_SECTOR_BYTES];
        src.read_exact_at(0, &mut sector)?;
        let boot = BootSector::parse(&sector)?;
        if !boot.writable_geometry() { return Err(Status::Unsupported); }
        let mut volume = Volume::new(src, boot)?;
        *stage = 2;
        let mut desc = [0; 4096];
        if let Err(err) = directory_descriptor(&mut volume, work, 0, &mut desc) {
            // Keep the rejection stage useful without logging account names,
            // identifiers or any files on the volume.
            if matches!(err, Status::AccessDenied) {
                let record_size = boot.record_bytes as usize;
                let index_size = descriptor_scratch_bytes(boot.index_block_bytes as usize);
                let _ = with_record(&mut volume, work, 0, |volume, mft, _, record, work| {
                    let (secure, rest) = work.split_at_mut(record_size);
                    let (index, rest) = rest.split_at_mut(index_size);
                    let sd = read_descriptor(volume, mft, record, secure, index, &mut rest[..0x20014])?;
                    *stage = match (sd.owner, sd.group) {
                        (None, _) => 21,
                        (_, None) => 22,
                        _ => 23, // Both present, directory creation denied.
                    };
                    Ok(())
                });
            }
            return Err(err);
        }
        *stage = 3;
        child_descriptor(&mut volume, work, 0, false, &mut desc)?;
        *stage = 4;
        Writer::prepare_with_diagnostics(&mut src, boot, work, |reason| {
            // A small stable identifier for the failing validation step.
            *stage = reason.bytes().fold(4_u32, |v, byte| v.wrapping_mul(31) + u32::from(byte));
        })?;
        *stage = 0;
        Ok(())
    })();
    result_code(check)
}

/// Run one operation inside a writer session. A writer that hit an I/O
/// failure is abandoned without finish so it never advertises a clean
/// volume; logical refusals still end the session cleanly.
fn session<T>(
    image: &mut Image,
    boot: BootSector,
    work: &mut [u8],
    operation: impl FnOnce(&mut Writer, &mut Image, &mut [u8]) -> AbiResult<T>,
) -> AbiResult<T> {
    let mut writer = Writer::prepare(image, boot, work)?;
    writer.initialize(image, work)?;
    let result = operation(&mut writer, image, work);
    if matches!(result, Err(Status::Io)) {
        return Err(Status::Io);
    }
    writer.finish(image, work)?;
    result
}

fn mkdir(image: &mut Image, work: &mut [u8], parent: u64, name: &[u8], time: u64) -> AbiResult<()> {
    let boot = writable_boot(image)?;
    let mut descriptor = [0; 4096];
    let mut volume = Volume::new(image.source, boot)?;
    let (id, length) = directory_descriptor(&mut volume, work, parent, &mut descriptor)?;
    let mut writer = Writer::prepare(image, boot, work)?;
    writer.initialize(image, work)?;
    let created = writer.create_node(image, id, name, NodeKind::Directory, &descriptor[..length],
                                     time, None, &[], work);
    // End a healthy writer even after a name collision or another logical
    // refusal. A failed writer refuses finish and never advertises clean.
    if matches!(created, Err(Error::Io)) {
        return Err(Status::Io);
    }
    writer.finish(image, work)?;
    created?;
    Ok(())
}

fn valid_name(name: &[u8]) -> bool {
    let Ok(text) = str::from_utf8(name) else { return false };
    if !component(text) || text.ends_with([' ', '.']) || windows_reserved(text) {
        return false;
    }
    let mut stored = [0; 510];
    let Ok(length) = encode_linux(name, &mut stored) else { return false };
    // BFpilot exposes the on-disk spelling. Reject encodings that would
    // produce a different name until the reader also understands them.
    stored[..length].chunks_exact(2)
        .map(|pair| u16::from_le_bytes([pair[0], pair[1]]))
        .eq(text.encode_utf16())
}

/// # Safety
/// The caller supplies distinct valid buffers and holds exclusive volume
/// ownership throughout the call. Callback failures must never be hidden.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_mkdir(
    source: *const WriteSource, scratch: *mut c_void, size: usize, parent: u64,
    name: *const c_char, length: usize, ntfs_timestamp: u64,
) -> c_int {
    if source.is_null() || scratch.is_null() || size < METADATA_SCRATCH_BYTES ||
        name.is_null() || length == 0 || length > NAME_BYTES {
        return Status::Argument as c_int;
    }
    let backing = unsafe { source.read() };
    let (Some(write), Some(flush)) = (backing.write, backing.flush) else {
        return Status::Argument as c_int;
    };
    if backing.source.read.is_none() {
        return Status::Argument as c_int;
    }
    let name = unsafe { slice::from_raw_parts(name.cast(), length) };
    if !valid_name(name) {
        return Status::Argument as c_int;
    }
    let work = unsafe { slice::from_raw_parts_mut(scratch.cast(), METADATA_SCRATCH_BYTES) };
    result_code(mkdir(&mut Image { source: backing.source, write, flush },
                      work, parent, name, ntfs_timestamp))
}

/// Resolve a caller directory ID (0 is the root) to its full reference.
fn directory_reference(image: &Image, boot: BootSector, work: &mut [u8], id: u64) -> AbiResult<u64> {
    let mut volume = Volume::new(image.source, boot)?;
    with_record(&mut volume, work, id, |_, _, actual, record, _| {
        if record_kind(record, std_info::read(record)?.attributes)? != Kind::Directory {
            return Err(Status::NotDirectory);
        }
        Ok(actual)
    })
}

fn io_status(error: Error) -> Status {
    Status::from(error)
}

/// Remove the last name of a just-created staged file and reclaim it.
fn discard_staged(writer: &mut Writer, image: &mut Image, work: &mut [u8], parent: u64, staged: &[u8], reference: u64)
    -> AbiResult<()> {
    if writer.remove_node(image, parent, staged, reference, false, work)? == Removal::Orphaned {
        writer.reclaim_orphan(image, reference, work)?;
    }
    Ok(())
}

#[allow(clippy::too_many_arguments)]
fn create_file(
    image: &mut Image, work: &mut [u8], data: &mut [u8], parent: u64, staged: &[u8], name: &[u8],
    time: u64, total: u64, fill: Fill, context: *mut c_void, victim: u64,
) -> AbiResult<u64> {
    let boot = writable_boot(image)?;
    let mut descriptor = [0; 4096];
    let mut volume = Volume::new(image.source, boot)?;
    let (id, length) = child_descriptor(&mut volume, work, parent, false, &mut descriptor)?;
    session(image, boot, work, |writer, image, work| {
        let reference = writer.create_node(image, id, staged, NodeKind::File, &descriptor[..length],
                                           time, None, &[], work).map_err(io_status)?;
        let mut copy = || -> AbiResult<()> {
            let mut offset = 0u64;
            while offset < total {
                let want = (total - offset).min(data.len().min(MAX_WRITE) as u64) as usize;
                let got = unsafe { fill(context, data.as_mut_ptr().cast(), want) };
                if got == -1 {
                    return Err(Status::Cancelled);
                }
                if got <= 0 || got as usize > want {
                    return Err(Status::Argument);
                }
                writer.write(image, reference, offset, &data[..got as usize], work).map_err(io_status)?;
                offset += got as u64;
            }
            let target = if victim != 0 { RenameTarget::Replace(victim) } else { RenameTarget::None };
            if writer.rename_ex(image, id, reference, staged, id, name, target, work).map_err(io_status)?
                == Some(Removal::Orphaned) {
                writer.reclaim_orphan(image, victim, work).map_err(io_status)?;
            }
            Ok(())
        };
        match copy() {
            Ok(()) => Ok(reference),
            Err(Status::Io) => Err(Status::Io),
            Err(status) => {
                discard_staged(writer, image, work, id, staged, reference)?;
                Err(status)
            }
        }
    })
}

fn writer_source(source: *const WriteSource) -> Option<Image> {
    if source.is_null() {
        return None;
    }
    let backing = unsafe { source.read() };
    let (Some(write), Some(flush)) = (backing.write, backing.flush) else { return None };
    backing.source.read?;
    Some(Image { source: backing.source, write, flush })
}

unsafe fn name_arg<'a>(name: *const c_char, length: usize) -> Option<&'a [u8]> {
    if name.is_null() || length == 0 || length > NAME_BYTES {
        return None;
    }
    let name = unsafe { slice::from_raw_parts(name.cast(), length) };
    str::from_utf8(name).ok().filter(|text| component(text)).map(|_| name)
}

/// # Safety
/// Distinct valid buffers; exclusive volume ownership for the whole call.
/// The new file is written under staged, then renamed to name in one
/// transaction (replacing victim when it is nonzero). On any refusal the
/// staged file is removed and name is untouched.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_create_file(
    source: *const WriteSource, scratch: *mut c_void, size: usize, data: *mut c_void, data_size: usize,
    parent: u64, staged: *const c_char, staged_length: usize, name: *const c_char, length: usize,
    ntfs_timestamp: u64, total: u64, fill: Option<Fill>, context: *mut c_void, victim: u64, out: *mut u64,
) -> c_int {
    let (Some(mut image), Some(fill)) = (writer_source(source), fill) else { return Status::Argument as c_int };
    if scratch.is_null() || size < METADATA_SCRATCH_BYTES || data.is_null() || data_size == 0 || out.is_null() {
        return Status::Argument as c_int;
    }
    let (Some(staged), Some(name)) = (unsafe { name_arg(staged, staged_length) }, unsafe { name_arg(name, length) })
        else { return Status::Argument as c_int };
    if !valid_name(staged) || !valid_name(name) || staged == name {
        return Status::Argument as c_int;
    }
    let work = unsafe { slice::from_raw_parts_mut(scratch.cast(), METADATA_SCRATCH_BYTES) };
    let data = unsafe { slice::from_raw_parts_mut(data.cast(), data_size) };
    match create_file(&mut image, work, data, parent, staged, name, ntfs_timestamp, total, fill, context, victim) {
        Ok(reference) => {
            unsafe { out.write(reference) };
            Status::Ok as c_int
        }
        Err(status) => status as c_int,
    }
}

/// # Safety
/// Distinct valid buffers; exclusive volume ownership for the whole call.
/// Removes one file or empty directory name and reclaims a freed record.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_remove(
    source: *const WriteSource, scratch: *mut c_void, size: usize, parent: u64,
    name: *const c_char, length: usize, reference: u64,
) -> c_int {
    let Some(mut image) = writer_source(source) else { return Status::Argument as c_int };
    let Some(name) = (unsafe { name_arg(name, length) }) else { return Status::Argument as c_int };
    if scratch.is_null() || size < METADATA_SCRATCH_BYTES || reference == 0 {
        return Status::Argument as c_int;
    }
    let work = unsafe { slice::from_raw_parts_mut(scratch.cast(), METADATA_SCRATCH_BYTES) };
    let result = writable_boot(&mut image).and_then(|boot| {
        let parent = directory_reference(&image, boot, work, parent)?;
        session(&mut image, boot, work, |writer, image, work| {
            if writer.remove_node(image, parent, name, reference, false, work).map_err(io_status)?
                == Removal::Orphaned {
                writer.reclaim_orphan(image, reference, work).map_err(io_status)?;
            }
            Ok(())
        })
    });
    result_code(result)
}

/// # Safety
/// Distinct valid buffers; exclusive volume ownership for the whole call.
/// Renames or moves one entry within the volume; the destination must not
/// exist.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_rename(
    source: *const WriteSource, scratch: *mut c_void, size: usize, old_parent: u64, reference: u64,
    old: *const c_char, old_length: usize, new_parent: u64, new: *const c_char, new_length: usize,
) -> c_int {
    let Some(mut image) = writer_source(source) else { return Status::Argument as c_int };
    let (Some(old), Some(new)) = (unsafe { name_arg(old, old_length) }, unsafe { name_arg(new, new_length) })
        else { return Status::Argument as c_int };
    if scratch.is_null() || size < METADATA_SCRATCH_BYTES || reference == 0 || !valid_name(new) {
        return Status::Argument as c_int;
    }
    let work = unsafe { slice::from_raw_parts_mut(scratch.cast(), METADATA_SCRATCH_BYTES) };
    let result = writable_boot(&mut image).and_then(|boot| {
        let old_parent = directory_reference(&image, boot, work, old_parent)?;
        let new_parent = directory_reference(&image, boot, work, new_parent)?;
        session(&mut image, boot, work, |writer, image, work| {
            writer.move_entry(image, old_parent, reference, old, new_parent, new, work).map_err(io_status)
        })
    });
    result_code(result)
}
