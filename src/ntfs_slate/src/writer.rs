use super::{component, record_kind, result_code, with_record, AbiResult, Kind, Source, Status, NAME_BYTES};
use core::ffi::{c_char, c_int, c_void};
use core::{slice, str};
use ntfs_rs::boot::{BootSector, BOOT_SECTOR_BYTES};
use ntfs_rs::file_lifecycle::NodeKind;
use ntfs_rs::linux_names::{encode_linux, windows_reserved};
use ntfs_rs::resident_writer::{WriteIo, Writer, METADATA_SCRATCH_BYTES};
use ntfs_rs::security::FileAccessToken;
use ntfs_rs::security_create;
use ntfs_rs::security_store::{descriptor_scratch_bytes, read_descriptor};
use ntfs_rs::volume::{ReadAt, Volume};
use ntfs_rs::{std_info, Error, Result};

type Write = unsafe extern "C" fn(*mut c_void, u64, *const c_void, usize) -> c_int;
type Flush = unsafe extern "C" fn(*mut c_void) -> c_int;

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
    const ADD_SUBDIRECTORY: u32 = 4;
    const MAX_DESCRIPTOR: usize = 0x20014;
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
        if !parent.check_file_access(&FileAccessToken { user: owner, groups: &[] }, ADD_SUBDIRECTORY)? {
            return Err(Status::AccessDenied);
        }
        let length = security_create::descriptor(parent.raw(), owner, group, 0o700, true, descriptor)?;
        Ok((id, length))
    })
}

fn mkdir(image: &mut Image, work: &mut [u8], parent: u64, name: &[u8], time: u64) -> AbiResult<()> {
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
