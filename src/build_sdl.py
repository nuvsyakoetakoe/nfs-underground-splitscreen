"""Prepare the pinned 32-bit SDL SDK and ship its runtime beside Speed.exe."""
from hashlib import sha256
from pathlib import Path
from urllib.request import urlopen
import os
import sys
import tarfile

root = Path(__file__).resolve().parents[1]
sdk = root / "build/sdl3"
sdk.mkdir(parents=True, exist_ok=True)
version = "3.4.22"
name = f"SDL3-devel-{version}-mingw.tar.gz"
archive = Path(os.environ.get("NFSU_SDL3_ARCHIVE", sdk / name))
if not archive.exists():
    data = urlopen(f"https://github.com/libsdl-org/SDL/releases/download/release-{version}/{name}").read()
else:
    data = archive.read_bytes()
if sha256(data).hexdigest() != "ae41d22d9ce52214e9d691415caaa1205d9e3eedd0a903a87b0202dba73975c0":
    raise SystemExit("Unexpected SDL3 SDK checksum")
if not archive.exists():
    archive.write_bytes(data)
from io import BytesIO
output = Path(sys.argv[1])
prefix = f"SDL3-{version}/i686-w64-mingw32/"
with tarfile.open(fileobj=BytesIO(data), mode="r:gz") as tar:
    for member in tar:
        if not member.isfile():
            continue
        if member.name.startswith(prefix + "include/SDL3/"):
            dest = sdk / "include/SDL3" / Path(member.name).name
        elif member.name == prefix + "lib/libSDL3.dll.a":
            dest = sdk / "libSDL3.dll.a"
        elif member.name == prefix + "bin/SDL3.dll":
            dest = output / "SDL3.dll"
        elif member.name == f"SDL3-{version}/LICENSE.txt":
            dest = output / "licenses/SDL3.txt"
        else:
            continue
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(tar.extractfile(member).read())
