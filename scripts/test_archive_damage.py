"""A damaged archive must not count as extracted. Run under Linux:
test_archive_damage.py <EngineExtractTest>, built by WfmHelper/makefile.linux
(target _o_linux/EngineExtractTest)."""
import gzip, io, os, subprocess, sys, tarfile, tempfile, zipfile

engine = os.path.abspath(sys.argv[1])
names = [f"file{i}.bin" for i in range(6)]
content = {name: os.urandom(3000) for name in names}


def make_tar():
    out, offsets = io.BytesIO(), []
    with tarfile.open(fileobj=out, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name in names:
            info = tarfile.TarInfo(name)
            info.size = len(content[name])
            offsets.append(tar.offset)
            tar.addfile(info, io.BytesIO(content[name]))
        end = tar.offset
    return out.getvalue(), offsets, end


tar, offsets, end = make_tar()
broken = bytearray(tar)
broken[offsets[3] + 10:offsets[3] + 200] = os.urandom(190)
packed = io.BytesIO()
with zipfile.ZipFile(packed, "w", zipfile.ZIP_DEFLATED) as z:
    for name in names:
        z.writestr(name, content[name])

cases = [
    # name, bytes, complete
    ("good.tar", tar, True),
    ("no-end-mark.tar", tar[:end], True),
    ("good.tar.gz", gzip.compress(tar), True),
    ("no-end-mark.tar.gz", gzip.compress(tar[:end]), True),
    ("good.zip", packed.getvalue(), True),
    ("header.tar", bytes(broken), False),
    ("header.tar.gz", gzip.compress(bytes(broken)), False),
    ("cut-in-header.tar", tar[:offsets[3] + 100], False),
    ("cut-in-file.tar", tar[:offsets[3] + 600], False),
    ("cut.tar.gz", gzip.compress(tar)[:-4000], False),
]
failed = 0
for name, data, complete in cases:
    with tempfile.TemporaryDirectory() as work:
        archive, target = os.path.join(work, name), os.path.join(work, "out")
        os.mkdir(target)
        with open(archive, "wb") as f:
            f.write(data)
        run = subprocess.run([engine, archive, target], capture_output=True, text=True, timeout=60)
        same = all(os.path.isfile(os.path.join(target, n)) and
                   open(os.path.join(target, n), "rb").read() == content[n] for n in names)
        ok = (run.returncode == 0 and same) if complete else run.returncode != 0
        failed += not ok
        print("ok  " if ok else "FAIL", name, run.stdout.strip().splitlines()[-1:])
sys.exit(1 if failed else 0)
