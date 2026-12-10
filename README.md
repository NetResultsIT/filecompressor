# filecompressor
[![Quality Gate Status](https://sonarcloud.io/api/project_badges/measure?project=NetResultsIT_filecompressor&metric=alert_status)](https://sonarcloud.io/summary/new_code?id=NetResultsIT_filecompressor)
[![Coverage](https://sonarcloud.io/api/project_badges/measure?project=NetResultsIT_filecompressor&metric=coverage)](https://sonarcloud.io/summary/new_code?id=NetResultsIT_filecompressor)
[![Coverage workflow](https://github.com/NetResultsIT/filecompressor/actions/workflows/coverage.yml/badge.svg)](https://github.com/NetResultsIT/filecompressor/actions/workflows/coverage.yml)

A simple c++ (minimal Qt) wrapper around miniz.c: it compresses one file into a gzip or a zip archive and extracts
zip archives. Qt 6 (`QT -= gui`); tested with Qt 6.8.6 on macOS and Qt 6.4 on Linux, Qt 5 is not verified.

## Use
Add `src/nrFileCompressor.pri` to your qmake project (it adds `miniz.c`, `NrFileCompressor.cpp`, the include path and
the define `MINIZ_NO_ZLIB_COMPATIBLE_NAMES`, so that miniz does not define `deflate`, `crc32` ... that would clash with
zlib). See `example/` for a program.

```cpp
int r = NrFileCompressor::fileCompress("app.log", "/path/to/src", "/path/to/dst", NrFileCompressor::GZIP_ARCHIVE, 6);
// r == 0: /path/to/dst/app.log.gz exists; r < 0: a NrFileCompressor::CompressErrorType, nothing is left in dst
```

The library does not print. Define `NRFILECOMPRESSOR_DEBUG` to get a `qDebug()` line for each failure.

## Formats
- **gzip** (`<name>.gz`, RFC 1952): header, deflate stream, CRC32 and ISIZE (the size modulo 2^32). `gzip -t` accepts it.
- **zip** (`<name>.zip`): one entry named like the source file, in which '\\', '/' and ':' are replaced by '_'
  (`getCompressedFilename` does the same for the archive name). The entry name is UTF-8 with the UTF-8 flag of the zip
  format. An archive with an entry over 4 GiB is written as ZIP64 (checked with one entry of 4.7 GB: `unzip -t` and
  Python `zipfile` read it); a ZIP64 archive needs a reader that supports it.
- `uncompressZipFile` extracts every file entry into one folder (directories of the entry names are dropped, an
  existing file is overwritten). Entry names are UTF-8 when the entry has the UTF-8 flag, else Latin-1 (the zip format
  says CP437). Entries with a ".." component or a ':' in the file name are skipped.

## File names and paths
Names are `QString`, in any language, on every platform: files are opened with `QFile` (long paths and Unicode names
on Windows), miniz only sees the entry names and the bytes through callbacks.

## Levels
`-1` (miniz default, 6), or `0` (store) to `10` (smallest, slowest). Any other level returns `E_INVALID_ARGUMENT`.

## Error codes
`0` is success, every error is negative (`CompressErrorType`):

| Value | Name | Meaning |
|---|---|---|
| -1 | `E_FILE_NOT_OPEN` | the source (or the archive to extract) is missing, is not a file or cannot be read |
| -2 | `E_FILE_NOT_WRITEABLE` | the destination cannot be created or written (missing folder, disk full ...) |
| -3 | `E_MINIZ_ERROR` | miniz failed (compression, corrupt archive) |
| -4 | `E_INVALID_ARGUMENT` | the level is not -1 or 0..10 |

After a failure the partial archive is removed (an archive of the same name that existed is already replaced when the
compression starts).

## miniz
`src/miniz.c` and `src/miniz.h` are the amalgamated files of miniz 3.1.2 (https://github.com/richgel999/miniz),
MIT license: `src/miniz-LICENSE`, the version and where the files come from in `src/miniz-VERSION`. miniz symbols
(`mz_*`, `tdefl_*`, `tinfl_*`) are global: a program that links another miniz can clash.

## Tests
`tests/tst_nrfilecompressor` (Qt Test): `qmake && make && ./tst_nrfilecompressor`. `gzip -t` and `unzip -t` are used
when the tools exist (macOS, Linux).

`scripts/coverage.sh <build dir>` builds the tests with clang source-based coverage, runs them and writes the
report of `src/` (miniz left out) into the build folder (needs clang and llvm; on Linux also `libclang-rt-dev`).
The workflow `.github/workflows/coverage.yml` runs it on every push to master and every pull request and sends
the result to SonarQube Cloud.

## License
MIT, see `LICENSE`.
