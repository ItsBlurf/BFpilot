#![no_std]

mod writer;

use core::char::decode_utf16;
use core::ffi::{c_char, c_int, c_void};
use core::panic::PanicInfo;
use core::{slice, str};

use ntfs_rs::boot::{BootSector, BOOT_SECTOR_BYTES, MAX_WRITER_RECORD_BYTES};
use ntfs_rs::filename::{FileNameValue, DOS};
use ntfs_rs::index::IndexEntry;
use ntfs_rs::mft::{
    file_reference, reference_number, reference_sequence, system_record, MftRecord,
};
use ntfs_rs::reparse::ATTR_REPARSE;
use ntfs_rs::std_info::{self, DUP_INDEX_PRESENT, MODIFIED, REPARSE_POINT};
use ntfs_rs::volume::{mft_space_bytes, ReadAt, Volume};
use ntfs_rs::{Error, Result};

const WORKSPACE: usize = 512 * 1024;
const MAX_READ: usize = 2 * 1024 * 1024;
const NAME_BYTES: usize = 255 * 3;
const FIRST_USER_RECORD: u64 = 16;
const UNIX_EPOCH: i64 = 11_644_473_600;
const RECORD_IN_USE: u16 = 1;
const RECORD_DIRECTORY: u16 = 2;

#[repr(i32)]
#[derive(Clone, Copy)]
enum Status {
    Ok = 0,
    Argument,
    Io,
    InvalidImage,
    Unsupported,
    NoEntry,
    Stale,
    NotDirectory,
    IsDirectory,
    Cancelled,
    Exists,
    NoSpace,
    AccessDenied,
}

impl From<Error> for Status {
    fn from(error: Error) -> Self {
        match error {
            Error::Io => Status::Io,
            Error::Unsupported => Status::Unsupported,
            Error::NotFound => Status::NoEntry,
            Error::Exists => Status::Exists,
            Error::NoSpace => Status::NoSpace,
            Error::AccessDenied | Error::NotPermitted => Status::AccessDenied,
            _ => Status::InvalidImage,
        }
    }
}

type AbiResult<T> = core::result::Result<T, Status>;
type Reader = unsafe extern "C" fn(*mut c_void, u64, *mut c_void, usize) -> c_int;
type Visitor = unsafe extern "C" fn(*mut c_void, *const c_char, usize, *const Entry) -> c_int;

unsafe extern "C" {
    fn abort() -> !;
}

#[panic_handler]
fn panic(_: &PanicInfo<'_>) -> ! {
    unsafe { abort() }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Source {
    context: *mut c_void,
    read: Option<Reader>,
    length: u64,
}

impl ReadAt for Source {
    fn read_exact_at(&mut self, offset: u64, output: &mut [u8]) -> Result<()> {
        let end = offset
            .checked_add(output.len() as u64)
            .ok_or(Error::Overflow)?;
        if end > self.length {
            return Err(Error::Io);
        }
        let read = self.read.ok_or(Error::Io)?;
        let result = unsafe {
            read(
                self.context,
                offset,
                output.as_mut_ptr().cast(),
                output.len(),
            )
        };
        if result == 0 {
            Ok(())
        } else {
            Err(Error::Io)
        }
    }
}

#[repr(C)]
pub struct Info {
    serial: u64,
    volume_bytes: u64,
    free_bytes: u64,
    sector_bytes: u32,
    cluster_bytes: u32,
    record_bytes: u32,
    flags: u16,
    major: u8,
    minor: u8,
    dirty: u32,
}

#[repr(u32)]
#[derive(Clone, Copy, PartialEq)]
enum Kind {
    File = 1,
    Directory,
    Reparse,
}

#[repr(C)]
pub struct Entry {
    id: u64,
    size: u64,
    modified: i64,
    attributes: u32,
    kind: Kind,
}

fn unix_seconds(value: u64) -> i64 {
    (value / 10_000_000) as i64 - UNIX_EPOCH
}

fn component(name: &str) -> bool {
    !name.is_empty()
        && name != "."
        && name != ".."
        && !name
            .chars()
            .any(|ch| ch == '/' || ch == '\\' || ch.is_ascii_control())
}

fn result_code<T>(result: AbiResult<T>) -> c_int {
    match result {
        Ok(_) => Status::Ok as c_int,
        Err(status) => status as c_int,
    }
}

unsafe fn with_volume<T>(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    use_volume: impl FnOnce(&mut Volume<Source>, &mut [u8]) -> AbiResult<T>,
) -> AbiResult<T> {
    if source.is_null() || scratch.is_null() || size < WORKSPACE {
        return Err(Status::Argument);
    }
    let mut source = unsafe { source.read() };
    if source.read.is_none() || source.length < BOOT_SECTOR_BYTES as u64 {
        return Err(Status::Argument);
    }
    let mut sector = [0; BOOT_SECTOR_BYTES];
    source.read_exact_at(0, &mut sector)?;
    let boot = BootSector::parse(&sector)?;
    let volume_bytes = boot
        .total_sectors
        .checked_mul(u64::from(boot.bytes_per_sector))
        .ok_or(Status::InvalidImage)?;
    if volume_bytes > source.length {
        return Err(Status::InvalidImage);
    }
    if boot.record_bytes as usize > MAX_WRITER_RECORD_BYTES {
        return Err(Status::Unsupported);
    }
    let mut volume = Volume::new(source, boot)?;
    let scratch = unsafe { slice::from_raw_parts_mut(scratch.cast(), WORKSPACE) };
    use_volume(&mut volume, scratch)
}

fn record_at<'a>(
    volume: &mut Volume<Source>,
    mft: &MftRecord<'_>,
    id: u64,
    record: &'a mut [u8],
) -> AbiResult<(u64, MftRecord<'a>)> {
    let number = if id == 0 {
        system_record::ROOT
    } else {
        reference_number(id)
    };
    if id != 0 && number < FIRST_USER_RECORD && number != system_record::ROOT {
        return Err(Status::NoEntry);
    }
    volume.read_mft_record(mft, number, record)?;
    let record = MftRecord::parse(record, volume.boot.bytes_per_sector)?;
    let sequence = record.sequence_number()?;
    if (id != 0 && sequence != reference_sequence(id)) || record.flags()? & RECORD_IN_USE == 0 {
        return Err(Status::Stale);
    }
    if record.base_file_reference()? != 0
        || record
            .physical_record_number()?
            .is_some_and(|physical| physical != number)
    {
        return Err(Status::InvalidImage);
    }
    Ok((file_reference(number, sequence)?, record))
}

fn with_record<T>(
    volume: &mut Volume<Source>,
    work: &mut [u8],
    id: u64,
    use_record: impl FnOnce(
        &mut Volume<Source>,
        &MftRecord<'_>,
        u64,
        &MftRecord<'_>,
        &mut [u8],
    ) -> AbiResult<T>,
) -> AbiResult<T> {
    let size = volume.boot.record_bytes as usize;
    let (table, rest) = work.split_at_mut(mft_space_bytes(size));
    let (record, rest) = rest.split_at_mut(size);
    let mft = volume.load_mft(table)?;
    let (actual_id, record) = record_at(volume, &mft, id, record)?;
    use_record(volume, &mft, actual_id, &record, rest)
}

fn record_kind(record: &MftRecord<'_>, attributes: u32) -> AbiResult<Kind> {
    if attributes & REPARSE_POINT != 0 || record.local_attribute(ATTR_REPARSE, &[])?.is_some() {
        Ok(Kind::Reparse)
    } else if record.flags()? & RECORD_DIRECTORY != 0 {
        Ok(Kind::Directory)
    } else {
        Ok(Kind::File)
    }
}

fn index_item(
    entry: IndexEntry<'_>,
    buffer: &mut [u8; NAME_BYTES],
) -> AbiResult<Option<(usize, Entry)>> {
    if reference_number(entry.file_reference) < FIRST_USER_RECORD
        || (entry.name.namespace & 3) == DOS
    {
        return Ok(None);
    }
    let mut used = 0;
    for ch in decode_utf16(entry.name.code_units()) {
        // Linux can store names that Windows and this interface cannot use. Show
        // a replacement mark, so that one such name does not hide its folder.
        let ch = match ch {
            Ok(ch) if ch != '/' && ch != '\\' && !ch.is_ascii_control() => ch,
            _ => char::REPLACEMENT_CHARACTER,
        };
        let end = used + ch.len_utf8();
        if end > buffer.len() {
            return Err(Status::Unsupported);
        }
        ch.encode_utf8(&mut buffer[used..end]);
        used = end;
    }
    let name = str::from_utf8(&buffer[..used]).map_err(|_| Status::InvalidImage)?;
    if !component(name) {
        return Err(Status::Unsupported);
    }
    let name_value = FileNameValue::parse_prefix(entry.file_name_value)?;
    let info = name_value.duplicated_information;
    let modified = ntfs_rs::bytes::u64_at(info, 8)?;
    let size = ntfs_rs::bytes::u64_at(info, 40)?;
    let attributes = ntfs_rs::bytes::u32_at(info, 48)?;
    let kind = if attributes & REPARSE_POINT != 0 {
        Kind::Reparse
    } else if attributes & DUP_INDEX_PRESENT != 0 {
        Kind::Directory
    } else {
        Kind::File
    };
    Ok(Some((
        used,
        Entry {
            id: entry.file_reference,
            size: if kind == Kind::File { size } else { 0 },
            modified: unix_seconds(modified),
            attributes,
            kind,
        },
    )))
}

fn visit_directory(
    volume: &mut Volume<Source>,
    work: &mut [u8],
    id: u64,
    mut visit: impl FnMut(&[u8], Entry) -> AbiResult<()>,
) -> AbiResult<()> {
    with_record(volume, work, id, |volume, _, _, record, work| {
        let info = std_info::read(record)?;
        match record_kind(record, info.attributes)? {
            Kind::File => return Err(Status::NotDirectory),
            Kind::Reparse => return Err(Status::Unsupported),
            Kind::Directory => (),
        }
        let mut name = [0; NAME_BYTES];
        let mut error = None;
        let result = volume.visit_directory(record, work, |entry| {
            let result = match index_item(entry, &mut name) {
                Ok(Some((size, item))) => visit(&name[..size], item),
                Ok(None) => Ok(()),
                Err(status) => Err(status),
            };
            if let Err(status) = result {
                error = Some(status);
                return Err(Error::NotPermitted);
            }
            Ok(())
        });
        if let Some(status) = error {
            return Err(status);
        }
        Ok(result?)
    })
}

/// # Safety
/// The pointers must follow the valid, distinct caller-owned buffer contract in the header.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_volume(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    scan_free: c_int,
    out: *mut Info,
) -> c_int {
    if out.is_null() {
        return Status::Argument as c_int;
    }
    let result = unsafe {
        with_volume(source, scratch, size, |volume, work| {
            let boot = volume.boot;
            let record_size = boot.record_bytes as usize;
            let (mft, rest) = work.split_at_mut(record_size);
            let (record, rest) = rest.split_at_mut(record_size);
            let info = volume.read_volume_info(mft, record)?;
            let free_bytes = if scan_free != 0 {
                let (extension, bitmap) = rest.split_at_mut(128 * 1024);
                let allocated = volume.allocated_clusters(mft, record, extension, bitmap)?;
                let clusters = boot.total_sectors / u64::from(boot.sectors_per_cluster);
                clusters
                    .checked_sub(allocated)
                    .and_then(|free| free.checked_mul(u64::from(boot.cluster_bytes)))
                    .ok_or(Status::InvalidImage)?
            } else {
                0
            };
            out.write(Info {
                serial: boot.serial_number,
                volume_bytes: boot.total_sectors * u64::from(boot.bytes_per_sector),
                free_bytes,
                sector_bytes: u32::from(boot.bytes_per_sector),
                cluster_bytes: boot.cluster_bytes,
                record_bytes: boot.record_bytes,
                flags: info.flags,
                major: info.major_version,
                minor: info.minor_version,
                dirty: u32::from(info.is_dirty()),
            });
            Ok(())
        })
    };
    result_code(result)
}

/// # Safety
/// The pointers and callback must follow the caller-owned buffer contract in the header.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_list(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    parent: u64,
    visit: Option<Visitor>,
    context: *mut c_void,
) -> c_int {
    let Some(visit) = visit else {
        return Status::Argument as c_int;
    };
    let result = unsafe {
        with_volume(source, scratch, size, |volume, work| {
            visit_directory(volume, work, parent, |name, item| {
                if visit(context, name.as_ptr().cast(), name.len(), &item) != 0 {
                    return Err(Status::Cancelled);
                }
                Ok(())
            })
        })
    };
    result_code(result)
}

/// # Safety
/// The pointers must follow the valid, distinct caller-owned buffer contract in the header.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_lookup(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    parent: u64,
    name: *const c_char,
    length: usize,
    out: *mut Entry,
) -> c_int {
    if name.is_null() || out.is_null() || length == 0 || length > NAME_BYTES {
        return Status::Argument as c_int;
    }
    let wanted = unsafe { slice::from_raw_parts(name.cast(), length) };
    if !str::from_utf8(wanted).is_ok_and(component) {
        return Status::Argument as c_int;
    }
    let result = unsafe {
        with_volume(source, scratch, size, |volume, work| {
            let mut found = None;
            visit_directory(volume, work, parent, |name, item| {
                if name == wanted && found.replace(item).is_some() {
                    return Err(Status::InvalidImage);
                }
                Ok(())
            })?;
            out.write(found.ok_or(Status::NoEntry)?);
            Ok(())
        })
    };
    result_code(result)
}

/// # Safety
/// The pointers must follow the valid, distinct caller-owned buffer contract in the header.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_stat(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    id: u64,
    out: *mut Entry,
) -> c_int {
    if out.is_null() {
        return Status::Argument as c_int;
    }
    let result = unsafe {
        with_volume(source, scratch, size, |volume, work| {
            with_record(volume, work, id, |volume, mft, actual_id, record, work| {
                let info = std_info::read(record)?;
                let kind = record_kind(record, info.attributes)?;
                let size = if kind == Kind::File {
                    volume.data_size_resolved(mft, record, reference_number(actual_id), work)?
                } else {
                    0
                };
                out.write(Entry {
                    id: actual_id,
                    size,
                    modified: unix_seconds(info.times[MODIFIED]),
                    attributes: info.attributes,
                    kind,
                });
                Ok(())
            })
        })
    };
    result_code(result)
}

/// # Safety
/// The pointers must follow the valid, distinct caller-owned buffer contract in the header.
#[no_mangle]
pub unsafe extern "C" fn bfntfs_pread(
    source: *const Source,
    scratch: *mut c_void,
    size: usize,
    id: u64,
    offset: u64,
    out: *mut c_void,
    length: usize,
    obtained: *mut usize,
) -> c_int {
    if obtained.is_null() || (length != 0 && out.is_null()) || length > MAX_READ {
        return Status::Argument as c_int;
    }
    unsafe { obtained.write(0) };
    let result = unsafe {
        with_volume(source, scratch, size, |volume, work| {
            with_record(volume, work, id, |volume, mft, actual_id, record, work| {
                let info = std_info::read(record)?;
                match record_kind(record, info.attributes)? {
                    Kind::Directory => return Err(Status::IsDirectory),
                    Kind::Reparse => return Err(Status::Unsupported),
                    Kind::File => (),
                }
                let number = reference_number(actual_id);
                let file_size = volume.data_size_resolved(mft, record, number, work)?;
                let amount = file_size.saturating_sub(offset).min(length as u64) as usize;
                if amount != 0 {
                    let output = slice::from_raw_parts_mut(out.cast(), amount);
                    volume.read_data_resolved(mft, record, number, work, offset, output)?;
                    obtained.write(amount);
                }
                Ok(())
            })
        })
    };
    result_code(result)
}
