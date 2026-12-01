# Changelog

## 2.1.0 (unreleased)
Fixes, with source compatible API (class, static methods and enumerators unchanged; one enumerator appended).

### Changed behaviour (check it if you use the library)
- Error codes: every failure returns a negative `CompressErrorType`. Before, some paths returned `EXIT_FAILURE` (+1).
- `E_INVALID_ARGUMENT` (-4, new, appended) for a compression level that is not -1 or 0..10 (it was passed to miniz).
- Zip: the entry in `x.log.zip` is named `x.log` (it was `x.log.zip`): `uncompressZipFile` of such an archive now
  extracts `x.log`.
- No output: nothing is written to std::cout / std::cerr any more (the "Input bytes remaining" line per MB, the
  "Compressing ..." lines). Define `NRFILECOMPRESSOR_DEBUG` for `qDebug()` messages.
- `uncompressZipFile` skips entries with a ".." component or a ':' in the file name, and returns
  `E_FILE_NOT_WRITEABLE` when the destination is not a folder.
- Levels: -1 is accepted (default level), 10 stays accepted.

### Fixed
- gzip footer: ISIZE was the size with bit 0 (and bit 31 on Windows) cleared, so `gzip -t` failed for every file of
  odd size. It is now the size modulo 2^32.
- Non ASCII file and folder names (zip names went through Latin-1); on Windows long paths work too. Files are opened
  with `QFile`; miniz reads and writes through callbacks.
- Every failure closes the files and removes the partial archive; every write of a gzip archive is checked (a full disk
  gives `E_FILE_NOT_WRITEABLE`)
- The unused `_FILE_OFFSET_BITS` / `_LARGEFILE64_SOURCE` defines (placed after the includes, so ineffective) are gone.
- `example/main.cpp` builds with the current API.
- The warning for `139` assigned to a `char` in the gzip header.

### Updated
- miniz 2.0.7 -> 3.1.2 (MIT, see `src/miniz-LICENSE`): security fixes of the inflate code and of the ZIP64 parsing.
  The build uses `MINIZ_NO_ZLIB_COMPATIBLE_NAMES` (in `nrFileCompressor.pri`): code of yours that called miniz through
  the zlib names (`deflateInit2`, `crc32` ...) must use the `mz_` names.

### Added
- Tests: `tests/tst_nrfilecompressor`.
- README: formats, names, levels, error codes, ZIP64.
