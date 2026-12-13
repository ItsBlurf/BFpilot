"""Build the embedded source service with the selected PS5 SDK."""
import argparse, hashlib, json, os, shutil, subprocess, sys
from pathlib import Path
from build_toolchain import windows_linker
root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser()
p.add_argument('--out', type=Path, default=Path('build/internal/bf-pkg-source.elf'))
p.add_argument('--library', type=Path, default=Path('build/internal/libsmb2.a'))
p.add_argument('--build', type=Path, default=Path('build/pkg-source'))
p.add_argument('--curl-prefix', type=Path)
p.add_argument('--ntfs-library', type=Path)
a = p.parse_args()
sdk = Path(os.environ['PS5_PAYLOAD_SDK'])
cc = str(sdk/'win/prospero-clang.cmd') if os.name == 'nt' else str(sdk/'bin/prospero-clang')
assert shutil.which(cc), 'load ps5dev-env.ps1 first'
compile_command = [sys.executable, str(root/'compile_wrapper.py'), cc] if os.name == 'nt' else [cc]
build = a.build if a.build.is_absolute() else root/a.build
output = a.out if a.out.is_absolute() else root/a.out
library = a.library if a.library.is_absolute() else root/a.library
assert library.is_file()
build.mkdir(parents=True, exist_ok=True); output.parent.mkdir(parents=True, exist_ok=True)
names = ['pkg_source_main', 'pkg_source_store', 'pkg_source_codec', 'pkg_source_journal', 'pkg_source_wire_io',
         'pkg_source_http', 'pkg_source_stream', 'pkg_file', 'remote_io', 'smb', 'path_ops', 'fs_at', 'kernel_guard']
sources = [f'src/{name}.c' for name in names]
libraries = [Path(os.path.relpath(library, root)).as_posix()]
feature_flags = []
if a.curl_prefix is not None:
    curl = a.curl_prefix.resolve()
    curl_library = curl/'lib/libcurl.a'
    if not curl_library.is_file() or not (curl/'include/curl/curl.h').is_file():
        p.error('--curl-prefix must contain the configured static curl library and headers')
    libraries.append(str(curl_library))
    # A curl prefix built with --tls also holds mbedTLS; link it after libcurl.
    for tls_lib in ('libmbedtls.a', 'libmbedx509.a', 'libmbedcrypto.a'):
        if (curl/'lib'/tls_lib).is_file():
            libraries.append(str(curl/'lib'/tls_lib))
    feature_flags += ['-DBFPILOT_ENABLE_NET_READ=1', '-DCURL_STATICLIB',
                     '-I'+str(curl/'include'), '-Ithird_party/yxml']
    sources += ['src/net_io.c', 'src/net_records.c', 'third_party/yxml/yxml.c']
if a.ntfs_library is not None:
    ntfs = a.ntfs_library if a.ntfs_library.is_absolute() else root / a.ntfs_library
    if not ntfs.is_file():
        p.error('--ntfs-library must contain the configured Slate NTFS reader archive')
    libraries.append(str(ntfs))
    feature_flags.append('-DBFPILOT_ENABLE_NTFS_IMAGE=1')
    sources += ['src/ntfs_mount.c', 'src/ntfs_image.c', 'src/ntfs_partitions.c',
                'third_party/unrar-ps5/lzma2601/C/Sha256.c']
objects = []
for source in sources:
    obj = build/(Path(source).stem+'.o'); relative = Path(os.path.relpath(obj, root)).as_posix(); objects.append(relative)
    subprocess.run([*compile_command, '-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-ffunction-sections', '-fdata-sections', '-Isrc', '-Ithird_party/libsmb2/include',
                    *feature_flags, '-c', source, '-o', relative], cwd=root, check=True)
# Invoke the selected LLVM linker directly to preserve Windows argument boundaries.
if os.name == 'nt':
    # The SDK batch driver can add startup objects twice with newer Clang.
    # Link once, explicitly, as the main payload does on Windows.
    subprocess.run([str(windows_linker()), '-m', 'elf_x86_64_fbsd',
                    '--sysroot='+str(sdk), '-T', str(sdk/'ldscripts/elf_x86_64.x'),
                    '-pie', '--eh-frame-hdr', '--hash-style=sysv',
                    '--build-id=sha1', '--unresolved-symbols=report-all', '-z', 'now',
                    '-z', 'start-stop-visibility=hidden', '-z', 'rodynamic',
                    '-z', 'common-page-size=0x4000', '-z', 'max-page-size=0x4000',
                    '--default-script', 'main.script', '--gc-sections',
                    '-L'+str(sdk/'target/lib'), '-L'+str(sdk/'target/user/homebrew/lib'),
                    '-l:crt1.o', '-l:crti.o', '-l:crtbegin.o', '-o', Path(os.path.relpath(output,root)).as_posix(),
                    *objects, *libraries, '-lpthread', '-lc', '-lkernel_web',
                    '-lSceLibcInternal', '-lSceNet', '-lc_stub_weak', '-lkernel_stub_weak',
                    '-l:crtend.o', '-l:crtn.o'], cwd=root, check=True)
else:
    subprocess.run([cc, '-Wl,--gc-sections', '-o', Path(os.path.relpath(output, root)).as_posix(),
                    *objects, *libraries, '-lpthread'], cwd=root, check=True)
strip = shutil.which('llvm-strip') if os.name == 'nt' else str(sdk/'bin/prospero-strip')
subprocess.run([strip, '--strip-all', str(output)], check=True)
print(json.dumps({'service':str(output),'sha256':hashlib.sha256(output.read_bytes()).hexdigest(),'bytes':output.stat().st_size}))
