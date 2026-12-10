/** Structural performance/stability checks for the PS5 I/O hot paths. */
import assert from 'assert'
import fs from 'fs'
import path from 'path'
import { fileURLToPath } from 'url'

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const read = (name) => fs.readFileSync(path.join(root, name), 'utf8')

const transfer = read('src/transfer.c')
const fileServer = read('src/fs.c')
const webServer = read('src/websrv_lite.c')
const archive = read('src/archive_worker.cpp')
const search = read('src/search.c')

assert(transfer.includes('BFPILOT_TRANSFER_BUF_SIZE (8 * 1024 * 1024)'),
  'copy buffer stays 8 MiB')
assert(transfer.includes('BFPILOT_COPY_PIPELINE_MIN_SIZE'),
  'large-file pipeline threshold')
assert(transfer.includes('buffers[2]'), 'copy pipeline is bounded to two slots')
assert(transfer.includes('copy_file_pipelined'), 'large-file pipelined copy')
assert(transfer.includes('copy_file_serial'), 'small-file/fallback serial copy')
assert(transfer.includes('BFPILOT_WRITEBACK_SYNC_BYTES'),
  'large writes have bounded writeback checkpoints')
assert(transfer.includes('posix_memalign(&buffer, BFPILOT_IO_ALIGNMENT'),
  'copy/upload buffers request PS5-page alignment')
assert(transfer.includes('POSIX_FADV_SEQUENTIAL'), 'copy source sequential hint')
assert(transfer.includes('source became shorter during copy'),
  'copy detects source truncation')
assert(transfer.includes('source changed during copy'),
  'copy revalidates source after transfer')
assert(!/transfer_upload_request[\s\S]*posix_fallocate\(/.test(
  transfer.slice(transfer.indexOf('transfer_upload_request'))),
  'live HTTP upload must not preallocate the whole body')

assert(fileServer.includes('BFPILOT_STREAM_BUF_SIZE (2 * 1024 * 1024)'),
  'download buffer is 2 MiB')
assert(fileServer.includes('POSIX_FADV_SEQUENTIAL'),
  'download source sequential hint')
assert(fileServer.includes('buffer_aligned'), 'download alignment telemetry')
assert(!fileServer.includes('sendfile('),
  'download avoids filesystem-dependent PS5 sendfile kernel risk')

assert(webServer.includes('BFPILOT_CONN_SNDBUF (4 * 1024 * 1024)'),
  'download send-window request is 4 MiB')
assert(!/setsockopt\([^;]*TCP_NODELAY/.test(webServer),
  'bulk HTTP never enables TCP_NODELAY')

assert(archive.includes('BFPILOT_ARCHIVE_IO_ALIGNMENT 0x4000U'),
  'ZIP buffers use PS5 page alignment')
assert(archive.includes('BFPILOT_ZIP_IN_BUFFER_SIZE (16U * 1024U * 1024U)'),
  'ZIP input buffer remains 16 MiB')
assert(archive.includes('BFPILOT_ZIP_OUT_BUFFER_SIZE (64U * 1024U * 1024U)'),
  'ZIP output buffer remains 64 MiB')
assert(archive.includes('ArchiveWritebackCheckpoint'),
  'large ZIP outputs bound dirty-page accumulation')
assert(archive.includes('posix_fallocate(fd, 0, (off_t)size)'),
  'known-size archive outputs reserve storage before decode')
const preallocate = archive.slice(
  archive.indexOf('PreallocateOutputFile'),
  archive.indexOf('CheckDestinationSpace'))
assert(!preallocate.includes('fsync('),
  'successful preallocation does not add a redundant blocking fsync')
assert(archive.includes('POSIX_FADV_SEQUENTIAL'),
  'ZIP volumes use sequential read hints')

assert(search.includes('fstatat(dirfd(dir), ent->d_name, &st, AT_SYMLINK_NOFOLLOW)'),
  'index metadata lookup is parent-anchored and no-follow')
assert(search.includes('stopped_early'),
  'search stops once the requested page plus one match is known')
assert(search.includes('matchedExact'), 'search reports early-stop count semantics')

// Archive progress status: in-place overwrite for non-terminal states, the
// durable temp-file rename only for terminal ones, and a status route that
// holds the shared lock for the file read alone, never while sending.
const writeStatus = archive.slice(archive.indexOf('WriteStatus(bool force) {'),
  archive.indexOf('SetStatus(const std::string &state'))
assert(/if\(!terminal && OverwriteStatusInPlace\(/.test(writeStatus),
  'non-terminal archive status overwrites in place')
assert(writeStatus.indexOf('OverwriteStatusInPlace') < writeStatus.indexOf('BFPILOT_ARCHIVE_STATUS_TMP') &&
  /terminal && fsync\(fd\)/.test(writeStatus) && writeStatus.includes('rename(BFPILOT_ARCHIVE_STATUS_TMP'),
  'terminal archive status stays durable and atomic')
const overwrite = archive.slice(archive.indexOf('OverwriteStatusInPlace(const char'),
  archive.indexOf('WriteStatus(bool force) {'))
assert(overwrite.includes('pthread_mutex_lock(&bfpilot_archive_status_lock)') &&
  !overwrite.includes('O_TRUNC') && !overwrite.includes('ftruncate'),
  'in-place status pads under the shared lock instead of truncating')
const statusRoute = transfer.slice(transfer.indexOf('archive_status_handler(const http_request_t *req) {'),
  transfer.indexOf('archive_support_handler(const http_request_t *req) {'))
const locked = statusRoute.slice(statusRoute.indexOf('pthread_mutex_lock'), statusRoute.indexOf('pthread_mutex_unlock'))
assert(locked.includes('archive_status_load') && !/websrv_send|serve_owned|serve_error/.test(locked),
  'archive status route reads under the lock and sends after releasing it')

const copyFile = transfer.slice(transfer.indexOf('copy_file(const char *src, const char *dst, const struct stat *expected) {'),
  transfer.indexOf('}\n', transfer.indexOf('return rc;\n}', transfer.indexOf('copy_file(const char *src, const char *dst, const struct stat *expected) {'))))
const reserve = transfer.slice(transfer.indexOf('static int reserve_internal_output('), transfer.indexOf('static int\ncopy_file('))
assert(/expected_size >= BFPILOT_COPY_PIPELINE_MIN_SIZE\) \{\s*reserved = reserve_internal_output/.test(copyFile),
  'large copies reserve internal SSD space')
assert(reserve.includes('output.st_dev != internal.st_dev') && reserve.includes('output.st_size != 0') &&
  /if\(status != 0\) \{[\s\S]*ftruncate\(fd, 0\)/.test(reserve) && reserve.includes('lseek(fd, 0, SEEK_SET) != 0'),
  'reservation is internal-only, on an empty file, rolled back on refusal and rewound')
assert(copyFile.indexOf('rc == 0 && reserved') > 0 &&
  copyFile.indexOf('rc == 0 && reserved') < copyFile.indexOf('fsync(out)') &&
  copyFile.includes('(unsigned long long)written != expected_size'),
  'a reserved copy proves its write offset equals the source size before publication')
assert(!/web-file-manager|WFM v1\.16 \(MIT\)/.test(reserve), 'reservation code is BFpilot-authored')

console.log('performance/stability contract host checks passed')
