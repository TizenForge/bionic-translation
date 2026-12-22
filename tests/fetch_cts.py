#!/usr/bin/env python3
"""Download the Bionic tests of Android 12 into a directory, one subdirectory for each architecture."""
import argparse
import hashlib
import io
import pathlib
import shutil
import urllib.request
import zipfile
import zlib

URL = "https://dl.google.com/dl/android/cts/android-cts-12_r16-linux_x86-{}.zip"
ARCHITECTURES = {"arm": ("arm", "32"), "arm64": ("arm", "64"), "x86": ("x86", "32"), "x86_64": ("x86", "64")}

# A test of the ARM suite reads these libraries of Android 12. The image has 777 MB, and the libraries are in the first 319 MB.
SYSTEM_URL = "https://dl.google.com/developers/android/sc/images/gsi/aosp_arm64-exp-SQ3A.220705.003.A1-8672226-6554a6c4.zip"
# For each library: its SHA-256 and its parts in system.img as pairs of offset and size.
SYSTEM_LIBRARIES = {
    "libc.so": ("72f1aa31549cad6d15e1d8272a4ed61ee80d932f99e2436347abc0fe27fe42f9", [(120795136, 853124)]),
    "libdl.so": ("8f25ee676e1a372b3d86fd7b9004e080c67fbf492268f53cf646083e6d3a863c", [(121651200, 5332)]),
    "libm.so": ("843da816d9244f5ea055b52a2a424ed02c0a4fd4fcf5e978f57c25eeeddd8488", [(121663488, 122628)]),
    "libjnigraphics.so": ("28ef053b6f2a797ea730c7db13c4b8adfe17a9cbfead14c8c4537b11b4629a0c", [(577712128, 15820)]),
    "liblog.so": ("33d65db54af06e81685f4399b9f945e39660b5c20289d923e2ef76f8f60949f4", [(577822720, 42032)]),
    "libstdc++.so": ("7f55e03ce903a32c2f8d4b263babf04d261bf47e417c186d68cc131c29735804", [(594595840, 10224)]),
    "libz.so": ("5b5ecdb6117b5a734dda691c587207204954c85c85ce7cf886a71af1504aaa05", [(597266432, 4096), (142929920, 61440), (597270528, 4028)]),
}


class RemoteFile(io.RawIOBase):
    """The archives have 4 GB, and the tests need only a few ranges of them."""

    def __init__(self, url):
        self.url = url
        self.position = 0
        with urllib.request.urlopen(urllib.request.Request(url, method="HEAD")) as response:
            self.size = int(response.headers["Content-Length"])

    def seekable(self):
        return True

    def readable(self):
        return True

    def tell(self):
        return self.position

    def seek(self, offset, whence=io.SEEK_SET):
        self.position = offset + {io.SEEK_SET: 0, io.SEEK_CUR: self.position, io.SEEK_END: self.size}[whence]
        return self.position

    def readinto(self, buffer):
        end = min(self.position + len(buffer), self.size)
        if end <= self.position:
            return 0
        request = urllib.request.Request(self.url, headers={"Range": f"bytes={self.position}-{end - 1}"})
        with urllib.request.urlopen(request) as response:
            if response.status != 206:
                raise OSError("the server does not support ranges")
            data = response.read()
        buffer[: len(data)] = data
        self.position += len(data)
        return len(data)


def extract(archive, bits, target):
    root = f"android-cts/testcases/lib{bits}/bionic-loader-test-libs/"
    for info in archive.infolist():
        if info.filename == f"android-cts/testcases/CtsBionicTestCases{bits}":
            path = target / "CtsBionicTestCases"
        elif info.filename.startswith(root) and not info.is_dir():
            path = target / "bionic-loader-test-libs" / info.filename[len(root) :]
        else:
            continue
        if ".." in path.parts:
            raise ValueError(info.filename)
        path.parent.mkdir(parents=True, exist_ok=True)
        with archive.open(info) as source, path.open("wb") as output:
            shutil.copyfileobj(source, output)
        path.chmod(0o755)


def extract_system_libraries(source, target):
    """source is at the start of the archive, and system.img is the first file in it."""
    header = source.read(30)
    source.read(int.from_bytes(header[26:28], "little") + int.from_bytes(header[28:30], "little"))
    contents = {part: b"" for _, parts in SYSTEM_LIBRARIES.values() for part in parts}
    inflate = zlib.decompressobj(-zlib.MAX_WBITS)
    image, position = b"", 0
    for offset, size in sorted(contents):
        while position + len(image) < offset + size:
            skipped = min(len(image), offset - position)
            image = image[skipped:]
            position += skipped
            compressed = source.read(1 << 20)
            if not compressed:
                raise OSError("the system image is too short")
            image += inflate.decompress(compressed)
        contents[offset, size] = image[offset - position :][:size]
    target.mkdir(parents=True, exist_ok=True)
    for name, (checksum, parts) in SYSTEM_LIBRARIES.items():
        data = b"".join(contents[part] for part in parts)
        if hashlib.sha256(data).hexdigest() != checksum:
            raise ValueError(f"wrong checksum of {name}")
        (target / name).write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=pathlib.Path)
    parser.add_argument("architecture", nargs="*", help="default: " + " ".join(ARCHITECTURES))
    arguments = parser.parse_args()
    for name in arguments.architecture or ARCHITECTURES:
        if name not in ARCHITECTURES:
            parser.error(f"unknown architecture {name}")
        package, bits = ARCHITECTURES[name]
        target = arguments.directory / name
        if name == "arm" and not (target / "system-lib").exists():
            with urllib.request.urlopen(SYSTEM_URL) as response:
                extract_system_libraries(response, target / "system-lib")
        if (target / "CtsBionicTestCases").exists():
            continue
        remote = io.BufferedReader(RemoteFile(URL.format(package)), 4 << 20)
        with zipfile.ZipFile(remote) as archive:
            extract(archive, bits, target)


if __name__ == "__main__":
    main()
