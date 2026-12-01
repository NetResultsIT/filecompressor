/********************************************************************************
 *   Copyright (C) 2018 by NetResults S.r.l. ( http://www.netresults.it )       *
 *   Author(s):                                                                 *
 *              Francesco Lamonica  <f.lamonica@netresults.it>                  *
 ********************************************************************************/

#include "NrFileCompressor.h"
#include "miniz.h"

#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QDir>
#include <QStringList>

#include <cstring>
#include <memory>

#ifdef NRFILECOMPRESSOR_DEBUG
  // Off by default: the library does not print. Define NRFILECOMPRESSOR_DEBUG to see why a call failed.
  #include <QDebug>
  #define NRFC_DBG(msg) qDebug() << "NrFileCompressor:" << msg
#else
  #define NRFC_DBG(msg) do { } while (false)
#endif


#define GZIP_EXT ".gz"
#define ZIP_EXT ".zip"

// general purpose bit 11 of a zip entry: the name is UTF-8
#define ZIP_FLAG_UTF8 (1 << 11)


BEGIN_NRFILECOMPRESSOR_NAMESPACE


NrFileCompressor::NrFileCompressor()
{
    /* empty ctor */
}


/*!
 * \brief NrFileCompressor::fileCompress the basic function to be called to compress a file (zip file will be created in current working dir)
 * \param i_fileName the filename (without path) of the file to be compressed
 * \param i_srcpath the path where the file to be compressed is located
 * \param i_algo the type of compression to be used, either GZIP or ZIP
 * \param i_level the compression level: -1 (the default level, 6), or 0 (store, fastest) .. 10 (smallest, slowest)
 * \return 0 if successful, a negative CompressErrorType otherwise
 */
int NrFileCompressor::fileCompress(QString const& i_fileName, const QString &i_srcpath, NrFileCompressor::compressedFileFormatEnum i_algo, int i_lev)
{
    return fileCompress(i_fileName, i_srcpath, QDir::currentPath(), i_algo, i_lev);
}

/*!
 * \brief NrFileCompressor::fileCompress the basic function to be called to compress a file
 * \param i_fileName the filename (without path) of the file to be compressed
 * \param i_srcpath the path where the file to be compressed is located
 * \param i_dstpath the path where the compressed file should be created (it must exists and be writable)
 * \param i_algo the type of compression to be used, either GZIP or ZIP
 * \param i_level the compression level: -1 (the default level, 6), or 0 (store, fastest) .. 10 (smallest, slowest)
 * \return 0 if successful, a negative CompressErrorType otherwise
 */
int NrFileCompressor::fileCompress(QString const& i_fileName, const QString &i_srcpath, const QString &i_dstpath, NrFileCompressor::compressedFileFormatEnum i_algo, int i_lev)
{
    if (i_algo == NrFileCompressor::GZIP_ARCHIVE) {
        return compressGzipFile(i_fileName, i_srcpath, i_dstpath, i_lev);
    } else {
        return compressZipFile(i_fileName, i_srcpath, i_dstpath, i_lev);
    }
}



QString calculateNameCompliantWithZipAlgoMiniZ(const QString &filename)
{
    QString s = filename;
    s.replace("\\", "_");
    s.replace("/", "_");
    s.replace(":", "_");
    return s;
}

QString calculateFilenameWithPath(const QString &i_dstPath, const QString & filename)
{
    QString destfileWithpath = QDir::fromNativeSeparators(i_dstPath);
    if (!destfileWithpath.endsWith("/")) {
        destfileWithpath.append("/");
    }
    destfileWithpath.append(filename);
    return destfileWithpath;
}


/*!
 * \brief NrFileCompressor::getCompressedFilename
 * \param i_fileName the name of the file to compress
 * \param i_algo the algorithm that should be used to compress
 * \return the filename with the correct extension denoting the compression
 */
QString
NrFileCompressor::getCompressedFilename(const QString &i_fileName, NrFileCompressor::compressedFileFormatEnum i_algo)
{
    switch(i_algo) {
        case NrFileCompressor::GZIP_ARCHIVE:
            return i_fileName + GZIP_EXT;
        case NrFileCompressor::ZIP_ARCHIVE:
            return calculateNameCompliantWithZipAlgoMiniZ(i_fileName) + ZIP_EXT;
        default:
            return i_fileName;
    }
}

namespace {

// Levels accepted by miniz: 0 (store) .. 10 (uber), and -1 for its default.
bool isValidLevel(int level)
{
    return level >= -1 && level <= MZ_UBER_COMPRESSION;
}

int effectiveLevel(int level)
{
    return level < 0 ? static_cast<int>(MZ_DEFAULT_LEVEL) : level;
}

// What the callbacks of miniz do on a QFile, and which side failed (to tell a source from a destination error).
struct FileIoContext
{
    QFile *pFile;
    bool failed;
};

size_t readCallback(void *pOpaque, mz_uint64 fileOfs, void *pBuf, size_t n)
{
    FileIoContext *pCtx = static_cast<FileIoContext *>(pOpaque);
    if (pCtx->pFile->pos() != static_cast<qint64>(fileOfs) && !pCtx->pFile->seek(static_cast<qint64>(fileOfs))) {
        pCtx->failed = true;
        return 0;
    }
    const qint64 got = pCtx->pFile->read(static_cast<char *>(pBuf), static_cast<qint64>(n));
    if (got < 0 || static_cast<size_t>(got) != n) {
        pCtx->failed = true;
        return got < 0 ? 0 : static_cast<size_t>(got);
    }
    return n;
}

size_t writeCallback(void *pOpaque, mz_uint64 fileOfs, const void *pBuf, size_t n)
{
    FileIoContext *pCtx = static_cast<FileIoContext *>(pOpaque);
    if (pCtx->pFile->pos() != static_cast<qint64>(fileOfs) && !pCtx->pFile->seek(static_cast<qint64>(fileOfs))) {
        pCtx->failed = true;
        return 0;
    }
    const qint64 written = pCtx->pFile->write(static_cast<const char *>(pBuf), static_cast<qint64>(n));
    if (written < 0 || static_cast<size_t>(written) != n) {
        pCtx->failed = true;
        return written < 0 ? 0 : static_cast<size_t>(written);
    }
    return n;
}

// Removes a partial output file that this call created.
void discardOutput(QFile *pFile)
{
    pFile->close();
    QFile::remove(pFile->fileName());
}

} // namespace

/*******************
 *     ZIP PART    *
 * *****************/

/*!
 * \brief NrFileCompressor::compressZipFile
 * \param i_filename the filename (without path) of the file to be compressed
 * \param i_srcpath the path where the file to be compressed is located
 * \param i_dstpath the path where the compressed file should be created (it must exists and be writable)
 * \param level the level of compression to be used while compressing the ZIP file (-1=default (6), 0=storing, 10=maximum)
 * \return a integer return code, 0 meaning the process was successfull, a negative CompressErrorType otherwise
 * \warning the filename \em cannot contain characters '\', '/' or ':' if it does they will be replaced by "_"
 * \note The archive "<filename>.zip" holds one entry, named like the source file (after the replacement above), in UTF-8
 *       with the UTF-8 flag of the zip format. A failure removes the archive (an existing one with the same name is
 *       replaced already when the compression starts).
 */
int NrFileCompressor::compressZipFile(const QString &i_filename, const QString &i_srcpath, const QString &i_dstpath, int level)
{
    const char *s_pComment = "Zipped with NrFileCompressor! Invalid chars replaced with _";

    if (!isValidLevel(level)) {
        NRFC_DBG("invalid compression level" << level);
        return NrFileCompressor::E_INVALID_ARGUMENT;
    }

    const QString entryName = calculateNameCompliantWithZipAlgoMiniZ(i_filename);
    const QString compressedfilename = getCompressedFilename(i_filename, NrFileCompressor::ZIP_ARCHIVE);

    const QString destfilename = calculateFilenameWithPath(i_dstpath, compressedfilename);
    const QString srcfilename = calculateFilenameWithPath(i_srcpath, i_filename);

    if (!QFileInfo(srcfilename).isFile()) {
        NRFC_DBG("cannot find file to compress:" << srcfilename);
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }

    QFile fin(srcfilename);
    if (!fin.open(QIODevice::ReadOnly)) {
        NRFC_DBG("cannot open the file to compress:" << srcfilename << fin.errorString());
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }

    QFile fout(destfilename);
    if (!fout.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        NRFC_DBG("cannot create the archive:" << destfilename << fout.errorString());
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }

    FileIoContext readCtx = { &fin, false };
    FileIoContext writeCtx = { &fout, false };

    mz_zip_archive zip_archive;
    //reset the zip archive
    memset(&zip_archive, 0, sizeof(zip_archive));
    zip_archive.m_pWrite = writeCallback;
    zip_archive.m_pIO_opaque = &writeCtx;

    //the entry (UTF-8 name, the time of the source file)
    const QByteArray entryNameUtf8 = entryName.toUtf8();
    const MZ_TIME_T mtime = static_cast<MZ_TIME_T>(QFileInfo(srcfilename).lastModified().toSecsSinceEpoch());

    //init for writing, add "filename" file to the archive with a (possibly) modified name "entryName" (the one that it will
    //be unzipped with) as the original might have some invalid characters in it: '/', '\' or ':'
    bool res = mz_zip_writer_init(&zip_archive, 0);
    if (res) {
        res = mz_zip_writer_add_read_buf_callback(&zip_archive, entryNameUtf8.constData(), readCallback, &readCtx,
                                                  static_cast<mz_uint64>(fin.size()), &mtime,
                                                  s_pComment, static_cast<mz_uint16>(strlen(s_pComment)),
                                                  static_cast<mz_uint>(effectiveLevel(level)), nullptr, 0, nullptr, 0);
    }
    if (res) {
        res = mz_zip_writer_finalize_archive(&zip_archive);
    }
    if (!res) {
        NRFC_DBG("zip error:" << mz_zip_get_error_string(mz_zip_get_last_error(&zip_archive)));
    }
    const bool ended = mz_zip_writer_end(&zip_archive);

    fin.close();
    if (res && ended) {
        fout.flush();
        const bool writeError = writeCtx.failed || fout.error() != QFileDevice::NoError;
        fout.close();
        if (!writeError && fout.error() == QFileDevice::NoError) {
            return 0;
        }
        writeCtx.failed = true;
    }

    discardOutput(&fout);
    if (writeCtx.failed) {
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }
    if (readCtx.failed) {
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }
    return NrFileCompressor::E_MINIZ_ERROR;
}

/*!
 * \brief NrFileCompressor::uncompressZipFile method to uncompress a zip archive file
 * \param filename the full path of the zip archive file to be uncompresses
 * \param destDir the destination directory where extracted files will be stored (it must exist)
 * \return 0 if successful, a negative CompressErrorType otherwise
 * \note Currently the method skips directories and doesn't preserve files relative path.
 *       Furthermore, files in destDir are overwritten from extracted files having the same name.
 *       Entry names are decoded as UTF-8 when the UTF-8 flag of the entry is set, else as Latin-1 (the zip
 *       specification says CP437 for these). Entries with a ".." path component, with a ':' in the file name,
 *       or with an empty name are skipped, so nothing is written outside destDir. Files extracted before an error
 *       stay in destDir, the file being extracted when the error happens is removed.
 */
int NrFileCompressor::uncompressZipFile(const QString &filename, const QString &destDir)
{
    QFile fin(filename);
    if (!QFileInfo(filename).isFile() || !fin.open(QIODevice::ReadOnly)) {
        NRFC_DBG("cannot open the archive:" << filename);
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }

    const QString destination = !destDir.isEmpty() ? destDir : QStringLiteral(".");
    if (!QFileInfo(destination).isDir()) {
        NRFC_DBG("the destination is not a folder:" << destination);
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }

    FileIoContext readCtx = { &fin, false };

    mz_zip_archive zip_archive;
    memset(&zip_archive, 0, sizeof(zip_archive));
    zip_archive.m_pRead = readCallback;
    zip_archive.m_pIO_opaque = &readCtx;

    // init for read
    bool res = mz_zip_reader_init(&zip_archive, static_cast<mz_uint64>(fin.size()), 0);
    if (!res)
    {
        NRFC_DBG("zip error:" << mz_zip_get_error_string(mz_zip_get_last_error(&zip_archive)));
        mz_zip_reader_end(&zip_archive);
        return readCtx.failed ? NrFileCompressor::E_FILE_NOT_OPEN : NrFileCompressor::E_MINIZ_ERROR;
    }

    const mz_uint count = mz_zip_reader_get_num_files(&zip_archive);

    // extract the files
    for (mz_uint i = 0; i < count; ++i)
    {
        mz_zip_archive_file_stat file_stat;
        if (!mz_zip_reader_file_stat(&zip_archive, i, &file_stat))
        {
            continue;
        }

        if (mz_zip_reader_is_file_a_directory(&zip_archive, i))
        {
            // skip directories
            continue;
        }

        const QByteArray rawName(file_stat.m_filename);
        QString entryName = (file_stat.m_bit_flag & ZIP_FLAG_UTF8)
                                ? QString::fromUtf8(rawName) : QString::fromLatin1(rawName);
        entryName.replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QStringList parts = entryName.split(QLatin1Char('/'));
        const QString destfn = parts.last();
        if (parts.contains(QStringLiteral("..")) || destfn.isEmpty() || destfn == QLatin1String(".")
            || destfn.contains(QLatin1Char(':')) || destfn.contains(QChar(0)))
        {
            // not a name we extract
            continue;
        }

        const QString destfilename = QDir::fromNativeSeparators(destination) + QLatin1Char('/') + destfn;

        QFile fout(destfilename);
        if (!fout.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            NRFC_DBG("cannot create" << destfilename << fout.errorString());
            mz_zip_reader_end(&zip_archive);
            return NrFileCompressor::E_FILE_NOT_WRITEABLE;
        }

        FileIoContext writeCtx = { &fout, false };
        res = mz_zip_reader_extract_to_callback(&zip_archive, i, writeCallback, &writeCtx, 0);
        if (res)
        {
            fout.flush();
            fout.close();
            if (fout.error() != QFileDevice::NoError)
            {
                writeCtx.failed = true;
                res = false;
            }
        }
        if (!res)
        {
            NRFC_DBG("error while extracting" << destfilename << mz_zip_get_error_string(mz_zip_get_last_error(&zip_archive)));
            discardOutput(&fout);
            mz_zip_reader_end(&zip_archive);
            if (writeCtx.failed) {
                return NrFileCompressor::E_FILE_NOT_WRITEABLE;
            }
            return readCtx.failed ? NrFileCompressor::E_FILE_NOT_OPEN : NrFileCompressor::E_MINIZ_ERROR;
        }
    }

    // close the archive
    mz_zip_reader_end(&zip_archive);

    return 0;
}


/*********************
 *     gZIP PART     *
 * *******************/


quint8 NrFileCompressor::getByte(quint32 var, quint8 bytenum)
{
    int shift;
    switch(bytenum) {
    case 1:
        shift = 8;
        break;
    case 2:
        shift = 16;
        break;
    case 3:
        shift = 24;
        break;
    default: //(LSB)
        shift = 0;
        break;
    }
    return (var >> shift) & 0xFF;
}


int NrFileCompressor::writeGzipHeader(QFile *pFile, quint32 i_mtime)
{
    /*
        It builds the GZIP file structure with his header and footer in this format:
        (http://www.zlib.org/rfc-gzip.html)

        +---+---+---+---+---+---+---+---+---+---+=============================+---+---+---+---+---+---+---+---+
        |ID1|ID2|CM |FLG|     MTIME     |XFL|OS |   ....COMPRESSED DATA....   |     CRC32     |     ISIZE     |
        +---+---+---+---+---+---+---+---+---+---+=============================+---+---+---+---+---+---+---+---+

        The first 10 bytes header is fixed, the CRC32 is the checksum of uncompressed data
        and the ISIZE is the size of uncompressed data in bytes (modulo 2^32).
     */
    const quint8 id1    = 31;   //Fixed value identifying GZip
    const quint8 id2    = 139;  //Fixed value identifying GZip
    const quint8 cm     = 8;    //(Fixed value identifying GZip) is the standard deflate method
    const quint8 flg    = 0;    //0 means no extra flags
    const quint8 xflg   = 0;    //0 means no extra flags

#ifdef WIN32
    const quint8 os     = 0;    //0 is Dos/win, 3 is Unix-style (used for line endings)
#else
    const quint8 os     = 3;    //0 is Dos/win, 3 is Unix-style (used for line endings)
#endif

    const quint8 header[10] = {
        id1, id2, cm, flg,
        getByte(i_mtime, 0), getByte(i_mtime, 1), getByte(i_mtime, 2), getByte(i_mtime, 3),
        xflg, os
    };

    if (pFile->write(reinterpret_cast<const char *>(header), sizeof(header)) != static_cast<qint64>(sizeof(header))) {
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }
    return 0;
}


int NrFileCompressor::writeGzipFooter(QFile *pFile, quint32 i_crc32, quint32 i_size)
{
    const quint8 footer[8] = {
        getByte(i_crc32, 0), getByte(i_crc32, 1), getByte(i_crc32, 2), getByte(i_crc32, 3),
        getByte(i_size, 0), getByte(i_size, 1), getByte(i_size, 2), getByte(i_size, 3)
    };

    if (pFile->write(reinterpret_cast<const char *>(footer), sizeof(footer)) != static_cast<qint64>(sizeof(footer))) {
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }
    return 0;
}


/*!
 * \brief NrFileCompressor::compressGzipFile
 * \param i_filename the filename (without path) of the file to be compressed
 * \param i_srcpath the path where the file to be compressed is located
 * \param i_dstpath the path where the compressed file should be created (it must exists and be writable)
 * \param level the level of compression to be used while compressing the GZIP file (-1=default (6), 0=storing, 10=maximum)
 * \return a integer return code, 0 meaning the process was successfull, a negative CompressErrorType otherwise
 * \note The archive is "<filename>.gz". A failure removes it (an existing one with the same name is replaced already
 *       when the compression starts).
 */
int NrFileCompressor::compressGzipFile(const QString &i_filename, const QString &i_srcpath, const QString &i_dstpath, int level)
{
    if (!isValidLevel(level)) {
        NRFC_DBG("invalid compression level" << level);
        return NrFileCompressor::E_INVALID_ARGUMENT;
    }

    QString compressedfilename = getCompressedFilename(i_filename, NrFileCompressor::GZIP_ARCHIVE);
    QString destfilename = calculateFilenameWithPath(i_dstpath, compressedfilename);
    QString srcfilename = calculateFilenameWithPath(i_srcpath, i_filename);

    if (!QFileInfo(srcfilename).isFile()) {
        NRFC_DBG("cannot find file to compress:" << srcfilename);
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }

    QFile fin(srcfilename);
    if (!fin.open(QIODevice::ReadOnly)) {
        NRFC_DBG("cannot open the file to compress:" << srcfilename << fin.errorString());
        return NrFileCompressor::E_FILE_NOT_OPEN;
    }

    QFile fout(destfilename);
    if (!fout.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        NRFC_DBG("cannot create the archive:" << destfilename << fout.errorString());
        return NrFileCompressor::E_FILE_NOT_WRITEABLE;
    }

    const qint64 BUF_SIZE = (1024 * 1024);

    ///////////////////////////////////////////////////////////////////
    ///
    /// We need to create those buffers in the heap, cause in Visual
    /// Studio the stack memory is limited to 1MB and the following
    /// instructions:
    /// quint8 s_inbuf[BUF_SIZE];
    /// quint8 s_outbuf[BUF_SIZE];
    /// make the gzip compression crash at runtime

    std::unique_ptr<unsigned char[]> s_inbuf(new unsigned char [BUF_SIZE]);
    std::unique_ptr<unsigned char[]> s_outbuf(new unsigned char [BUF_SIZE]);

    ///
    ///
    ///
    ///////////////////////////////////////////////////////////////////

    // Init the z_stream
    mz_stream stream;
    memset(&stream, 0, sizeof(stream));
    stream.next_in = s_inbuf.get();
    stream.avail_in = 0;
    stream.next_out = s_outbuf.get();
    stream.avail_out = static_cast<unsigned int>(BUF_SIZE);

    int result = 0;

    //write the GZip file header
    result = writeGzipHeader(&fout, static_cast<quint32>(QFileInfo(srcfilename).lastModified().toSecsSinceEpoch()));

    // Compression.
    qint64 finSize = fin.size();
    qint64 infile_remaining = finSize;
    quint32 crc = 0;
    bool streamOpen = false;

    if (result == 0)
    {
        if (mz_deflateInit2(&stream, effectiveLevel(level), MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9, MZ_DEFAULT_STRATEGY) != MZ_OK)
        {
            NRFC_DBG("deflateInit2() failed");
            result = NrFileCompressor::E_MINIZ_ERROR;
        }
        else
        {
            streamOpen = true;
            //init the crc for uncompressed data
            crc = static_cast<quint32>(mz_crc32(0, nullptr, 0));
        }
    }

    //reading loop
    while (result == 0)
    {
        if (!stream.avail_in)
        {
          // Input buffer is empty, so read more bytes from input file.
          const qint64 n = qMin(BUF_SIZE, infile_remaining);

          if (n > 0 && fin.read(reinterpret_cast<char *>(s_inbuf.get()), n) != n)
          {
            NRFC_DBG("failed reading from input file" << fin.errorString());
            result = NrFileCompressor::E_FILE_NOT_OPEN;
            break;
          }

          //update the crc
          crc = static_cast<quint32>(mz_crc32(crc, s_inbuf.get(), static_cast<size_t>(n)));

          stream.next_in = s_inbuf.get();
          stream.avail_in = static_cast<unsigned int>(n);

          infile_remaining -= n;
        }

        const int status = mz_deflate(&stream, infile_remaining ? MZ_NO_FLUSH : MZ_FINISH);

        if ((status == MZ_STREAM_END) || (!stream.avail_out))
        {
          // Output buffer is full, or compression is done, so write buffer to output file.
          const qint64 n = BUF_SIZE - static_cast<qint64>(stream.avail_out);
          if (fout.write(reinterpret_cast<const char *>(s_outbuf.get()), n) != n)
          {
            NRFC_DBG("failed writing to output file" << fout.errorString());
            result = NrFileCompressor::E_FILE_NOT_WRITEABLE;
            break;
          }
          stream.next_out = s_outbuf.get();
          stream.avail_out = static_cast<unsigned int>(BUF_SIZE);
        }

        if (status == MZ_STREAM_END)
            break;
        else if (status != MZ_OK)
        {
            NRFC_DBG("deflate() failed with status" << status);
            result = NrFileCompressor::E_MINIZ_ERROR;
        }
    }

    if (streamOpen && mz_deflateEnd(&stream) != MZ_OK && result == 0)
    {
        NRFC_DBG("deflateEnd() failed");
        result = NrFileCompressor::E_MINIZ_ERROR;
    }

    fin.close();

    if (result == 0)
    {
        //write the GZIP file footer: the size is modulo 2^32 (RFC 1952)
        result = writeGzipFooter(&fout, crc, static_cast<quint32>(finSize));
    }
    if (result == 0)
    {
        if (!fout.flush() || fout.error() != QFileDevice::NoError)
        {
            result = NrFileCompressor::E_FILE_NOT_WRITEABLE;
        }
    }
    if (result == 0)
    {
        fout.close();
        if (fout.error() != QFileDevice::NoError)
        {
            result = NrFileCompressor::E_FILE_NOT_WRITEABLE;
        }
    }

    if (result != 0)
    {
        discardOutput(&fout);
    }

    return result;
}


END_NRFILECOMPRESSOR_NAMESPACE
