# SZNS RDR 0.1.0 preview r2 third-party notices

The Android application carries GPL-3.0-or-later terms. See android/NOTICE.md for upstream launcher, native host, shader and frame-generation attribution. The project and component notices retain their original paths. The source and notice archives contain the complete notice texts collected for this release.

## CPython and the Android stage

The packer carries CPython 3.14.6 under the Python Software Foundation terms. See release/dependencies/licenses/CPython-LICENSE.txt and cpython-bundled/Doc/license.rst for the upstream incorporated-software acknowledgments, including Python standard-library code. The CPython source archive includes these texts, the original SBOM and vendored source.

| Component | Release evidence and accompanying notice |
|---|---|
| bzip2 1.0.8, BeeWare recipe 3 | _bz2 defines bzip2 symbols without a bzip2 shared-library dependency. Its upstream licence accompanies the source. |
| libffi 3.4.4, recipe 3 | _ctypes defines libffi call and closure symbols. The upstream libffi and build-tool licences accompany the source. |
| XZ Utils 5.4.6, recipe 1 | _lzma contains liblzma symbols. Upstream COPYING identifies liblzma as public domain and lists distinct terms for the command-line tools and build system. The original COPYING and GPL/LGPL texts accompany the source. |
| Zstandard 1.5.7, recipe 2 | _zstd contains Zstandard implementation symbols. The source includes the dual licence texts. The ZBIC decoder has its own Zstandard notice under dm/third_party/zstd-zbic. |
| OpenSSL 3.5.7, recipe 0 | _ssl and _hashlib reference libssl_python.so or libcrypto_python.so. Those shared libraries were absent from the APK and Python ZIP file inventories. The underlying Apache-2.0 licence, source and recipe are supplied for the Python build. |
| SQLite 3.50.4, recipe 0 | _sqlite3 references libsqlite3_python.so, absent from the same inventories. The recipe's autoconf archive and the complete editable SQLite source tree accompany the public-domain notice. |
| Expat, libmpdec and HACL* | CPython's build configuration records vendored static archives for pyexpat, decimal and hash modules. The CPython SBOM, Expat COPYING, mpdecimal README and the upstream HACL* licence accompany that source. |
| mimalloc and zlib | CPython's incorporated-software acknowledgments cover mimalloc. The zlib extension dynamically references the Android platform libz.so. |
| Capstone and python-lz4 | Their bindings and native code are included in the stage. Capstone BSD terms, LLVM attribution, the python-lz4 licence and underlying LZ4 terms accompany their source archives. |

BeeWare's recipe licences sit separately from each library's licence. The manifest records the archives, digests and patch checks. SPIRV-Tools and SPIRV-Headers each include their upstream source and licence.

## Managed translator

The vendored Ryujinx tree carries its licensing and attribution. The managed inventory, the Gommon, Humanizer, RecyclableMemoryStream, MsgPack.Cli and System.CodeDom notices, and source references are in release/dependencies. NativeAOT comes with Microsoft's runtime licence and third-party notice files. The exact runtime source subtree, package notices, and package receipt for the byte-identical translator rebuild accompany those texts. The Microsoft.NET.ILLink.Tasks notices cover the restored build tool. The original restore record remains unavailable.

Use the previously verified external Turnip download documented in the bundled installation guide. Its own distribution carries its source references and notices.
