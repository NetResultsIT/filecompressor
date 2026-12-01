/********************************************************************************
 *   Copyright (C) 2026 by Kalliope S.r.l. ( https://www.kalliope.com )         *
 *   Author(s):                                                                 *
 *              Francesco Lamonica  <f.lamonica@netresults.it>                  *
 ********************************************************************************/

// Tests of NrFileCompressor. The archives are checked with miniz itself (a gzip
// stream is a raw deflate stream with a 10 bytes header and an 8 bytes footer)
// and, where the tools exist (macOS, Linux), with gzip -t and unzip -t.
// Non ASCII text is written with byte escapes, so the file does not depend on the
// compiler's source encoding (MSVC without /utf-8).

#include "NrFileCompressor.h"
#include "miniz.h"

#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <iostream>
#include <sstream>

static const int kErrInvalidArgument = NrFileCompressor::E_INVALID_ARGUMENT;

namespace {

QByteArray makeData(qint64 size)
{
    // Half text that compresses, half pseudo random bytes, deterministic.
    QByteArray data;
    data.reserve(static_cast<int>(size));
    quint32 state = 12345u;
    const QByteArray text("The quick brown fox jumps over the lazy dog 0123456789\n");
    while (data.size() < size) {
        if ((data.size() / 4096) % 2 == 0) {
            data.append(text);
        } else {
            for (int i = 0; i < 61; ++i) {
                state = state * 1664525u + 1013904223u;
                data.append(static_cast<char>(state >> 24));
            }
        }
    }
    data.truncate(static_cast<int>(size));
    return data;
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return false;
    }
    const bool ok = f.write(data) == data.size();
    f.close();
    return ok && f.error() == QFileDevice::NoError;
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    return f.readAll();
}

quint32 crcOf(const QByteArray &data)
{
    return static_cast<quint32>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char *>(data.constData()),
                                         static_cast<size_t>(data.size())));
}

quint32 le32(const QByteArray &a, int pos)
{
    return static_cast<quint32>(static_cast<quint8>(a[pos]))
         | (static_cast<quint32>(static_cast<quint8>(a[pos + 1])) << 8)
         | (static_cast<quint32>(static_cast<quint8>(a[pos + 2])) << 16)
         | (static_cast<quint32>(static_cast<quint8>(a[pos + 3])) << 24);
}

void appendLe16(QByteArray &a, quint16 v)
{
    a.append(static_cast<char>(v & 0xFF));
    a.append(static_cast<char>(v >> 8));
}

void appendLe32(QByteArray &a, quint32 v)
{
    appendLe16(a, static_cast<quint16>(v & 0xFFFF));
    appendLe16(a, static_cast<quint16>(v >> 16));
}

struct RawEntry {
    QByteArray name;    // bytes as stored in the archive
    quint16 flags;
    QByteArray data;    // stored (not compressed)
};

// Builds a zip archive with stored entries and the given general purpose flags: miniz always sets
// the UTF-8 flag, so an entry without it can only be made by hand.
QByteArray buildStoredZip(const QList<RawEntry> &entries)
{
    QByteArray out;
    QByteArray central;
    for (const RawEntry &e : entries) {
        const quint32 offset = static_cast<quint32>(out.size());
        const quint32 crc = crcOf(e.data);
        appendLe32(out, 0x04034b50);
        appendLe16(out, 20);
        appendLe16(out, e.flags);
        appendLe16(out, 0);
        appendLe16(out, 0);
        appendLe16(out, 0x21);
        appendLe32(out, crc);
        appendLe32(out, static_cast<quint32>(e.data.size()));
        appendLe32(out, static_cast<quint32>(e.data.size()));
        appendLe16(out, static_cast<quint16>(e.name.size()));
        appendLe16(out, 0);
        out.append(e.name);
        out.append(e.data);

        appendLe32(central, 0x02014b50);
        appendLe16(central, 20);
        appendLe16(central, 20);
        appendLe16(central, e.flags);
        appendLe16(central, 0);
        appendLe16(central, 0);
        appendLe16(central, 0x21);
        appendLe32(central, crc);
        appendLe32(central, static_cast<quint32>(e.data.size()));
        appendLe32(central, static_cast<quint32>(e.data.size()));
        appendLe16(central, static_cast<quint16>(e.name.size()));
        appendLe16(central, 0);
        appendLe16(central, 0);
        appendLe16(central, 0);
        appendLe16(central, 0);
        appendLe32(central, 0);
        appendLe32(central, offset);
        central.append(e.name);
    }
    const quint32 cdOffset = static_cast<quint32>(out.size());
    out.append(central);
    appendLe32(out, 0x06054b50);
    appendLe16(out, 0);
    appendLe16(out, 0);
    appendLe16(out, static_cast<quint16>(entries.size()));
    appendLe16(out, static_cast<quint16>(entries.size()));
    appendLe32(out, static_cast<quint32>(central.size()));
    appendLe32(out, cdOffset);
    appendLe16(out, 0);
    return out;
}

struct GzipInfo {
    QByteArray payload;     // decompressed bytes
    quint32 crc;            // footer
    quint32 isize;          // footer
    QByteArray header;
};

// Returns an empty string when the archive is well formed, else the reason.
QString parseGzip(const QByteArray &gz, qint64 expectedSize, GzipInfo *info)
{
    if (gz.size() < 18) {
        return QStringLiteral("gzip file too short: %1").arg(gz.size());
    }
    info->header = gz.left(10);
    info->crc = le32(gz, gz.size() - 8);
    info->isize = le32(gz, gz.size() - 4);
    QByteArray out(static_cast<int>(expectedSize) + 1, 0);
    const size_t n = tinfl_decompress_mem_to_mem(out.data(), static_cast<size_t>(out.size()), gz.constData() + 10,
                                                 static_cast<size_t>(gz.size() - 18), 0);
    if (n == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) {
        return QStringLiteral("inflate failed");
    }
    out.truncate(static_cast<int>(n));
    info->payload = out;
    return QString();
}

QString utf8(const char *bytes)
{
    return QString::fromUtf8(bytes);
}

bool toolAvailable(const QString &name)
{
#ifdef Q_OS_WIN
    Q_UNUSED(name);
    return false;
#else
    return !QStandardPaths::findExecutable(name).isEmpty();
#endif
}

int runTool(const QString &tool, const QStringList &args, QString *output)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(QStandardPaths::findExecutable(tool), args);
    if (!p.waitForFinished(60000)) {
        p.kill();
        return -1000;
    }
    *output = QString::fromLocal8Bit(p.readAll());
    return p.exitCode();
}

class CompressThread : public QThread
{
public:
    CompressThread(const QString &name, const QString &src, const QString &dst, NrFileCompressor::compressedFileFormatEnum algo)
        : m_name(name), m_src(src), m_dst(dst), m_algo(algo), m_result(12345) {}
    int result() const { return m_result; }
protected:
    void run() override { m_result = NrFileCompressor::fileCompress(m_name, m_src, m_dst, m_algo, 6); }
private:
    QString m_name, m_src, m_dst;
    NrFileCompressor::compressedFileFormatEnum m_algo;
    int m_result;
};

} // namespace


class tst_NrFileCompressor : public QObject
{
    Q_OBJECT

private:
    QString makeSubDir(QTemporaryDir &tmp, const QString &name)
    {
        QDir(tmp.path()).mkpath(name);
        return QDir(tmp.path()).filePath(name);
    }
    void checkZipArchive(const QString &zipPath, const QString &expectedEntry, const QByteArray &expectedData, bool expectUtf8Flag);
    void checkNoLeftovers(const QString &dir);

private slots:
    void gzipRoundTrip_data();
    void gzipRoundTrip();
    void zipRoundTrip_data();
    void zipRoundTrip();
    void nonAsciiNames_data();
    void nonAsciiNames();
    void colonInNameZip();
    void overwriteExistingArchive_data();
    void overwriteExistingArchive();
    void errorsSourceMissing_data();
    void errorsSourceMissing();
    void errorsDestinationMissing_data();
    void errorsDestinationMissing();
    void errorsSourceIsDirectory_data();
    void errorsSourceIsDirectory();
    void errorsArchiveNameIsDirectory_data();
    void errorsArchiveNameIsDirectory();
    void levels_data();
    void levels();
    void invalidLevels_data();
    void invalidLevels();
    void noConsoleOutput_data();
    void noConsoleOutput();
    void threads_data();
    void threads();
    void getCompressedFilename();
    void externalTools_data();
    void externalTools();
    void writeFailureDevFull_data();
    void writeFailureDevFull();
    void uncompressEntryNames();
    void uncompressUnsafeNames();
    void uncompressMissingOrBadArchive();
    void uncompressCreatesNothingOutsideDestination();
    void windowsLongPath_data();
    void windowsLongPath();
    void windowsSourceOpenByAnotherFile_data();
    void windowsSourceOpenByAnotherFile();
};

static void addFormats()
{
    QTest::addColumn<int>("algo");
    QTest::newRow("gzip") << static_cast<int>(NrFileCompressor::GZIP_ARCHIVE);
    QTest::newRow("zip") << static_cast<int>(NrFileCompressor::ZIP_ARCHIVE);
}

static void addSizes()
{
    QTest::addColumn<qint64>("size");
    const qint64 mib = 1024 * 1024;
    QTest::newRow("0") << qint64(0);
    QTest::newRow("1") << qint64(1);
    QTest::newRow("1000") << qint64(1000);
    QTest::newRow("1001") << qint64(1001);
    QTest::newRow("1MiB-1") << (mib - 1);
    QTest::newRow("1MiB") << mib;
    QTest::newRow("1MiB+1") << (mib + 1);
    QTest::newRow("3MiB+7") << (3 * mib + 7);
}

void tst_NrFileCompressor::checkZipArchive(const QString &zipPath, const QString &expectedEntry, const QByteArray &expectedData,
                                           bool expectUtf8Flag)
{
    const QByteArray zip = readFile(zipPath);
    QVERIFY2(!zip.isEmpty(), qPrintable(zipPath));
    mz_zip_archive za;
    memset(&za, 0, sizeof(za));
    QVERIFY(mz_zip_reader_init_mem(&za, zip.constData(), static_cast<size_t>(zip.size()), 0));
    QCOMPARE(int(mz_zip_reader_get_num_files(&za)), 1);
    mz_zip_archive_file_stat st;
    QVERIFY(mz_zip_reader_file_stat(&za, 0, &st));
    QCOMPARE(QString::fromUtf8(st.m_filename), expectedEntry);
    QCOMPARE(QByteArray(st.m_filename), expectedEntry.toUtf8());
    QCOMPARE(qint64(st.m_uncomp_size), qint64(expectedData.size()));
    QCOMPARE(quint32(st.m_crc32), crcOf(expectedData));
    if (expectUtf8Flag) {
        QVERIFY2((st.m_bit_flag & (1 << 11)) != 0, "the UTF-8 flag (bit 11) of a non ASCII entry name is not set");
    }
    QByteArray back(static_cast<int>(expectedData.size()), 0);
    if (!expectedData.isEmpty()) {
        QVERIFY(mz_zip_reader_extract_to_mem(&za, 0, back.data(), static_cast<size_t>(back.size()), 0));
    }
    QVERIFY(back == expectedData);
    mz_zip_reader_end(&za);
}

void tst_NrFileCompressor::checkNoLeftovers(const QString &dir)
{
    // after a failure the destination folder holds no (partial) archive
    const QStringList left = QDir(dir).entryList(QStringList() << QStringLiteral("*.gz") << QStringLiteral("*.zip"),
                                                 QDir::Files | QDir::System | QDir::Hidden);
    QVERIFY2(left.isEmpty(), qPrintable(left.join(QLatin1Char(','))));
}

void tst_NrFileCompressor::gzipRoundTrip_data() { addSizes(); }

void tst_NrFileCompressor::gzipRoundTrip()
{
    QFETCH(qint64, size);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(size);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));

    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, NrFileCompressor::GZIP_ARCHIVE, 6), 0);

    const QByteArray gz = readFile(dst + QStringLiteral("/x.log.gz"));
    GzipInfo info;
    const QString err = parseGzip(gz, size, &info);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    // header: ID1 ID2 CM FLG MTIME(4) XFL OS
    QCOMPARE(info.header.left(4), QByteArray("\x1f\x8b\x08\x00", 4));
    QCOMPARE(info.header.at(8), char(0));
    QVERIFY(info.header.at(9) == char(3) || info.header.at(9) == char(0));
    QVERIFY(info.payload == data);
    QCOMPARE(info.crc, crcOf(data));
    QCOMPARE(info.isize, static_cast<quint32>(size));
}

void tst_NrFileCompressor::zipRoundTrip_data() { addSizes(); }

void tst_NrFileCompressor::zipRoundTrip()
{
    QFETCH(qint64, size);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QString out = makeSubDir(tmp, QStringLiteral("out"));
    const QByteArray data = makeData(size);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));

    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, NrFileCompressor::ZIP_ARCHIVE, 6), 0);

    checkZipArchive(dst + QStringLiteral("/x.log.zip"), QStringLiteral("x.log"), data, false);

    QCOMPARE(NrFileCompressor::uncompressZipFile(dst + QStringLiteral("/x.log.zip"), out), 0);
    QVERIFY(readFile(out + QStringLiteral("/x.log")) == data);
    QCOMPARE(QDir(out).entryList(QDir::Files).size(), 1);
}

void tst_NrFileCompressor::nonAsciiNames_data()
{
    QTest::addColumn<int>("algo");
    QTest::addColumn<QString>("folder");
    QTest::addColumn<QString>("file");
    const QList<QPair<const char *, QString> > names = {
        { "e-grave", utf8("\xC3\xA8") },
        { "omega", utf8("\xCE\xA9") },
        { "cjk", utf8("\xE6\x97\xA5\xE6\x9C\xAC") },
        { "emoji", utf8("\xF0\x9F\x99\x82") },
        { "mixed", utf8("\xC3\xA8-\xCE\xA9-\xE6\x97\xA5\xE6\x9C\xAC-\xF0\x9F\x99\x82") },
    };
    for (const auto &n : names) {
        QTest::addRow("gzip %s", n.first) << int(NrFileCompressor::GZIP_ARCHIVE) << (QStringLiteral("dir-") + n.second)
                                          << (QStringLiteral("log-") + n.second + QStringLiteral(".log"));
        QTest::addRow("zip %s", n.first) << int(NrFileCompressor::ZIP_ARCHIVE) << (QStringLiteral("dir-") + n.second)
                                         << (QStringLiteral("log-") + n.second + QStringLiteral(".log"));
    }
}

void tst_NrFileCompressor::nonAsciiNames()
{
    QFETCH(int, algo);
    QFETCH(QString, folder);
    QFETCH(QString, file);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, folder + QStringLiteral("-src"));
    const QString dst = makeSubDir(tmp, folder + QStringLiteral("-dst"));
    const QString out = makeSubDir(tmp, folder + QStringLiteral("-out"));
    const QByteArray data = makeData(100001);
    QVERIFY(writeFile(src + QLatin1Char('/') + file, data));

    QCOMPARE(NrFileCompressor::fileCompress(file, src, dst, format, 6), 0);

    const QString archive = dst + QLatin1Char('/') + NrFileCompressor::getCompressedFilename(file, format);
    QVERIFY2(QFileInfo(archive).isFile(), qPrintable(archive));
    QCOMPARE(QDir(dst).entryList(QDir::Files).size(), 1);

    if (format == NrFileCompressor::GZIP_ARCHIVE) {
        GzipInfo info;
        const QString err = parseGzip(readFile(archive), data.size(), &info);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(info.payload == data);
        QCOMPARE(info.isize, quint32(data.size()));
    } else {
        checkZipArchive(archive, file, data, true);
        QCOMPARE(NrFileCompressor::uncompressZipFile(archive, out), 0);
        QVERIFY(readFile(out + QLatin1Char('/') + file) == data);
    }
}

void tst_NrFileCompressor::colonInNameZip()
{
#ifdef Q_OS_WIN
    QSKIP("':' is not allowed in a Windows file name");
#else
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(5000);
    QVERIFY(writeFile(src + QStringLiteral("/a:b.log"), data));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("a:b.log"), src, dst, NrFileCompressor::ZIP_ARCHIVE, 6), 0);
    checkZipArchive(dst + QStringLiteral("/a_b.log.zip"), QStringLiteral("a_b.log"), data, false);
#endif
}

void tst_NrFileCompressor::overwriteExistingArchive_data() { addFormats(); }

void tst_NrFileCompressor::overwriteExistingArchive()
{
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray first = makeData(300000);
    const QByteArray second = makeData(1234);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), first));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6), 0);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), second));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6), 0);

    const QString archive = dst + QLatin1Char('/') + NrFileCompressor::getCompressedFilename(QStringLiteral("x.log"), format);
    if (format == NrFileCompressor::GZIP_ARCHIVE) {
        GzipInfo info;
        const QString err = parseGzip(readFile(archive), second.size(), &info);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(info.crc, crcOf(second));
        QVERIFY(info.payload == second);
    } else {
        checkZipArchive(archive, QStringLiteral("x.log"), second, false);
    }
}

void tst_NrFileCompressor::errorsSourceMissing_data() { addFormats(); }

void tst_NrFileCompressor::errorsSourceMissing()
{
    QFETCH(int, algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("missing.log"), src, dst,
                                            static_cast<NrFileCompressor::compressedFileFormatEnum>(algo), 6),
             int(NrFileCompressor::E_FILE_NOT_OPEN));
    QVERIFY(QDir(dst).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
}

void tst_NrFileCompressor::errorsDestinationMissing_data() { addFormats(); }

void tst_NrFileCompressor::errorsDestinationMissing()
{
    QFETCH(int, algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), makeData(5000)));
    const QString dst = tmp.path() + QStringLiteral("/no/such/folder");
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst,
                                            static_cast<NrFileCompressor::compressedFileFormatEnum>(algo), 6),
             int(NrFileCompressor::E_FILE_NOT_WRITEABLE));
    QVERIFY(!QFileInfo::exists(tmp.path() + QStringLiteral("/no")));
    // the source is untouched and can be removed (the handles are closed)
    QVERIFY(QFile::remove(src + QStringLiteral("/x.log")));
}

void tst_NrFileCompressor::errorsSourceIsDirectory_data() { addFormats(); }

void tst_NrFileCompressor::errorsSourceIsDirectory()
{
    QFETCH(int, algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    QVERIFY(QDir(src).mkdir(QStringLiteral("adir.log")));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("adir.log"), src, dst,
                                            static_cast<NrFileCompressor::compressedFileFormatEnum>(algo), 6),
             int(NrFileCompressor::E_FILE_NOT_OPEN));
    checkNoLeftovers(dst);
}

void tst_NrFileCompressor::errorsArchiveNameIsDirectory_data() { addFormats(); }

void tst_NrFileCompressor::errorsArchiveNameIsDirectory()
{
    // a directory named like the archive makes the compression fail in a way that works also as root
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(70000);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));
    const QString archiveName = NrFileCompressor::getCompressedFilename(QStringLiteral("x.log"), format);
    QVERIFY(QDir(dst).mkdir(archiveName));

    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6),
             int(NrFileCompressor::E_FILE_NOT_WRITEABLE));
    QVERIFY(QFileInfo(dst + QLatin1Char('/') + archiveName).isDir());
    QVERIFY(readFile(src + QStringLiteral("/x.log")) == data);
    QVERIFY(QFile::remove(src + QStringLiteral("/x.log")));
}

void tst_NrFileCompressor::levels_data()
{
    QTest::addColumn<int>("algo");
    QTest::addColumn<int>("level");
    for (int level : { -1, 0, 1, 6, 9, 10 }) {
        QTest::addRow("gzip %d", level) << int(NrFileCompressor::GZIP_ARCHIVE) << level;
        QTest::addRow("zip %d", level) << int(NrFileCompressor::ZIP_ARCHIVE) << level;
    }
}

void tst_NrFileCompressor::levels()
{
    QFETCH(int, algo);
    QFETCH(int, level);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(200003);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, level), 0);
    const QString archive = dst + QLatin1Char('/') + NrFileCompressor::getCompressedFilename(QStringLiteral("x.log"), format);
    if (format == NrFileCompressor::GZIP_ARCHIVE) {
        GzipInfo info;
        const QString err = parseGzip(readFile(archive), data.size(), &info);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(info.payload == data);
    } else {
        checkZipArchive(archive, QStringLiteral("x.log"), data, false);
    }
}

void tst_NrFileCompressor::invalidLevels_data()
{
    QTest::addColumn<int>("algo");
    QTest::addColumn<int>("level");
    for (int level : { -2, 11, 100 }) {
        QTest::addRow("gzip %d", level) << int(NrFileCompressor::GZIP_ARCHIVE) << level;
        QTest::addRow("zip %d", level) << int(NrFileCompressor::ZIP_ARCHIVE) << level;
    }
}

void tst_NrFileCompressor::invalidLevels()
{
    QFETCH(int, algo);
    QFETCH(int, level);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), makeData(5000)));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst,
                                            static_cast<NrFileCompressor::compressedFileFormatEnum>(algo), level),
             kErrInvalidArgument);
    checkNoLeftovers(dst);
    QVERIFY(QFile::remove(src + QStringLiteral("/x.log")));
}

void tst_NrFileCompressor::noConsoleOutput_data() { addFormats(); }

void tst_NrFileCompressor::noConsoleOutput()
{
    // the library does not print: neither on success, nor on failure
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QString out = makeSubDir(tmp, QStringLiteral("out"));
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), makeData(3 * 1024 * 1024 + 7)));

    std::ostringstream capturedOut, capturedErr;
    std::streambuf *oldOut = std::cout.rdbuf(capturedOut.rdbuf());
    std::streambuf *oldErr = std::cerr.rdbuf(capturedErr.rdbuf());
    const int ok = NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6);
    const int missing = NrFileCompressor::fileCompress(QStringLiteral("none.log"), src, dst, format, 6);
    const int badDst = NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst + QStringLiteral("/no/such"), format, 6);
    int unz = 0;
    if (format == NrFileCompressor::ZIP_ARCHIVE) {
        unz = NrFileCompressor::uncompressZipFile(dst + QStringLiteral("/x.log.zip"), out);
        unz += NrFileCompressor::uncompressZipFile(dst + QStringLiteral("/none.zip"), out) == 0 ? 1 : 0;
    }
    std::cout.rdbuf(oldOut);
    std::cerr.rdbuf(oldErr);

    QCOMPARE(ok, 0);
    QVERIFY(missing < 0);
    QVERIFY(badDst < 0);
    QCOMPARE(unz, 0);
    QCOMPARE(QString::fromStdString(capturedOut.str()), QString());
    QCOMPARE(QString::fromStdString(capturedErr.str()), QString());
}

void tst_NrFileCompressor::threads_data() { addFormats(); }

void tst_NrFileCompressor::threads()
{
    // regression: 2 MB buffers on the stack of the (default size) stack of a worker thread crashed
    QFETCH(int, algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(3 * 1024 * 1024);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));
    CompressThread t(QStringLiteral("x.log"), src, dst, static_cast<NrFileCompressor::compressedFileFormatEnum>(algo));
    t.start();
    QVERIFY(t.wait(60000));
    QCOMPARE(t.result(), 0);
    QCOMPARE(QDir(dst).entryList(QDir::Files).size(), 1);
}

void tst_NrFileCompressor::getCompressedFilename()
{
    QCOMPARE(NrFileCompressor::getCompressedFilename(QStringLiteral("a.log"), NrFileCompressor::GZIP_ARCHIVE),
             QStringLiteral("a.log.gz"));
    QCOMPARE(NrFileCompressor::getCompressedFilename(QStringLiteral("a.log"), NrFileCompressor::ZIP_ARCHIVE),
             QStringLiteral("a.log.zip"));
    QCOMPARE(NrFileCompressor::getCompressedFilename(QStringLiteral("a.log"), NrFileCompressor::NO_COMPRESSION),
             QStringLiteral("a.log"));
    QCOMPARE(NrFileCompressor::getCompressedFilename(QStringLiteral("a/b\\c:d.log"), NrFileCompressor::ZIP_ARCHIVE),
             QStringLiteral("a_b_c_d.log.zip"));
    // gzip keeps the name as it is
    QCOMPARE(NrFileCompressor::getCompressedFilename(QStringLiteral("a_b.log"), NrFileCompressor::GZIP_ARCHIVE),
             QStringLiteral("a_b.log.gz"));
}

void tst_NrFileCompressor::externalTools_data() { addSizes(); }

void tst_NrFileCompressor::externalTools()
{
    if (!toolAvailable(QStringLiteral("gzip")) || !toolAvailable(QStringLiteral("unzip"))) {
        QSKIP("gzip or unzip is not available");
    }
    QFETCH(qint64, size);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QString name = utf8("x-\xC3\xA8-\xE6\x97\xA5\xE6\x9C\xAC.log");
    const QByteArray data = makeData(size);
    QVERIFY(writeFile(src + QLatin1Char('/') + name, data));
    QCOMPARE(NrFileCompressor::fileCompress(name, src, dst, NrFileCompressor::GZIP_ARCHIVE, 6), 0);
    QCOMPARE(NrFileCompressor::fileCompress(name, src, dst, NrFileCompressor::ZIP_ARCHIVE, 6), 0);

    QString output;
    QCOMPARE(runTool(QStringLiteral("gzip"), { QStringLiteral("-t"), dst + QLatin1Char('/') + name + QStringLiteral(".gz") },
                     &output), 0);
    QVERIFY2(output.isEmpty(), qPrintable(output));
    QCOMPARE(runTool(QStringLiteral("unzip"), { QStringLiteral("-t"), dst + QLatin1Char('/') + name + QStringLiteral(".zip") },
                     &output), 0);
    QVERIFY2(output.contains(QStringLiteral("No errors detected")), qPrintable(output));

    // gzip -dc restores the bytes
    QProcess p;
    p.start(QStandardPaths::findExecutable(QStringLiteral("gzip")),
            { QStringLiteral("-dc"), dst + QLatin1Char('/') + name + QStringLiteral(".gz") });
    QVERIFY(p.waitForFinished(60000));
    QVERIFY(p.readAllStandardOutput() == data);
}

void tst_NrFileCompressor::writeFailureDevFull_data() { addFormats(); }

void tst_NrFileCompressor::writeFailureDevFull()
{
#ifndef Q_OS_LINUX
    QSKIP("/dev/full exists on Linux only");
#else
    if (!QFileInfo::exists(QStringLiteral("/dev/full"))) {
        QSKIP("/dev/full is not available");
    }
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), makeData(1234567)));
    const QString archive = dst + QLatin1Char('/') + NrFileCompressor::getCompressedFilename(QStringLiteral("x.log"), format);
    QVERIFY(QFile::link(QStringLiteral("/dev/full"), archive));

    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6),
             int(NrFileCompressor::E_FILE_NOT_WRITEABLE));
    // the partial output (here the link) is removed, /dev/full itself stays
    QVERIFY(!QFileInfo(archive).isSymLink());
    QVERIFY(QFileInfo::exists(QStringLiteral("/dev/full")));
#endif
}

void tst_NrFileCompressor::uncompressEntryNames()
{
    // an entry with the UTF-8 flag is decoded as UTF-8, one without as Latin-1
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString out = makeSubDir(tmp, QStringLiteral("out"));
    const QByteArray a = makeData(100);
    const QByteArray b = makeData(200);
    const QByteArray c = makeData(300);
    const QList<RawEntry> entries = {
        { QByteArray("utf8-\xC3\xA8-\xE6\x97\xA5\xE6\x9C\xAC.txt"), quint16(1 << 11), a },
        { QByteArray("latin1-\xE9.txt"), quint16(0), b },
        { QByteArray("sub/dir/inner.txt"), quint16(0), c },
    };
    QVERIFY(writeFile(tmp.path() + QStringLiteral("/t.zip"), buildStoredZip(entries)));

    QCOMPARE(NrFileCompressor::uncompressZipFile(tmp.path() + QStringLiteral("/t.zip"), out), 0);
    QVERIFY(readFile(out + QLatin1Char('/') + utf8("utf8-\xC3\xA8-\xE6\x97\xA5\xE6\x9C\xAC.txt")) == a);
    QVERIFY(readFile(out + QLatin1Char('/') + QString::fromLatin1("latin1-\xE9.txt")) == b);
    QVERIFY(readFile(out + QStringLiteral("/inner.txt")) == c);
}

void tst_NrFileCompressor::uncompressUnsafeNames()
{
    // entries that would leave the destination or name a drive / stream are skipped, the others are extracted
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString out = makeSubDir(tmp, QStringLiteral("work/out"));
    const QByteArray d = makeData(50);
    const QList<RawEntry> entries = {
        { QByteArray("..\\evil1.txt"), quint16(0), d },
        { QByteArray("../evil2.txt"), quint16(0), d },
        { QByteArray("C:x.txt"), quint16(0), d },
        { QByteArray("a/../evil3.txt"), quint16(0), d },
        { QByteArray("."), quint16(0), d },
        { QByteArray(".."), quint16(0), d },
        { QByteArray("dir/"), quint16(0), QByteArray() },
        { QByteArray("good.txt"), quint16(0), d },
    };
    QVERIFY(writeFile(tmp.path() + QStringLiteral("/t.zip"), buildStoredZip(entries)));

    QCOMPARE(NrFileCompressor::uncompressZipFile(tmp.path() + QStringLiteral("/t.zip"), out), 0);
    QStringList files = QDir(out).entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    QCOMPARE(files, QStringList() << QStringLiteral("good.txt"));
    QVERIFY(QDir(out).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    // nothing was written next to the destination
    QCOMPARE(QDir(tmp.path() + QStringLiteral("/work")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
             QStringList() << QStringLiteral("out"));
}

void tst_NrFileCompressor::uncompressMissingOrBadArchive()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString out = makeSubDir(tmp, QStringLiteral("out"));
    QCOMPARE(NrFileCompressor::uncompressZipFile(tmp.path() + QStringLiteral("/none.zip"), out), int(NrFileCompressor::E_FILE_NOT_OPEN));
    QVERIFY(writeFile(tmp.path() + QStringLiteral("/bad.zip"), QByteArray("this is not a zip archive at all, really")));
    QVERIFY(NrFileCompressor::uncompressZipFile(tmp.path() + QStringLiteral("/bad.zip"), out) < 0);
    // the bad archive is closed and can be removed
    QVERIFY(QFile::remove(tmp.path() + QStringLiteral("/bad.zip")));
    QVERIFY(QDir(out).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
}

void tst_NrFileCompressor::uncompressCreatesNothingOutsideDestination()
{
    // extraction into a destination that does not exist fails and creates nothing
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), makeData(1000)));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, NrFileCompressor::ZIP_ARCHIVE, 6), 0);
    QCOMPARE(NrFileCompressor::uncompressZipFile(dst + QStringLiteral("/x.log.zip"), tmp.path() + QStringLiteral("/nowhere")),
             int(NrFileCompressor::E_FILE_NOT_WRITEABLE));
    QVERIFY(!QFileInfo::exists(tmp.path() + QStringLiteral("/nowhere")));
}

void tst_NrFileCompressor::windowsLongPath_data() { addFormats(); }

void tst_NrFileCompressor::windowsLongPath()
{
#ifndef Q_OS_WIN
    QSKIP("Windows only: paths longer than 260 characters");
#else
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString dir = tmp.path();
    const QString segment = QString(60, QLatin1Char('d'));
    while (dir.size() < 300) {
        dir += QLatin1Char('/') + segment;
    }
    const QString src = dir + QStringLiteral("/src");
    const QString dst = dir + QStringLiteral("/dst");
    QVERIFY(QDir().mkpath(src));
    QVERIFY(QDir().mkpath(dst));
    const QByteArray data = makeData(100000);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6), 0);
    const QString archive = dst + QLatin1Char('/') + NrFileCompressor::getCompressedFilename(QStringLiteral("x.log"), format);
    QVERIFY(archive.size() > 260);
    if (format == NrFileCompressor::GZIP_ARCHIVE) {
        GzipInfo info;
        const QString err = parseGzip(readFile(archive), data.size(), &info);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(info.payload == data);
    } else {
        checkZipArchive(archive, QStringLiteral("x.log"), data, false);
    }
#endif
}

void tst_NrFileCompressor::windowsSourceOpenByAnotherFile_data() { addFormats(); }

void tst_NrFileCompressor::windowsSourceOpenByAnotherFile()
{
#ifndef Q_OS_WIN
    QSKIP("Windows only: the log file is still open for writing by the logger while it is compressed");
#else
    QFETCH(int, algo);
    const NrFileCompressor::compressedFileFormatEnum format = static_cast<NrFileCompressor::compressedFileFormatEnum>(algo);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString src = makeSubDir(tmp, QStringLiteral("src"));
    const QString dst = makeSubDir(tmp, QStringLiteral("dst"));
    const QByteArray data = makeData(100000);
    QVERIFY(writeFile(src + QStringLiteral("/x.log"), data));
    QFile other(src + QStringLiteral("/x.log"));
    QVERIFY(other.open(QIODevice::ReadWrite));
    QCOMPARE(NrFileCompressor::fileCompress(QStringLiteral("x.log"), src, dst, format, 6), 0);
    other.close();
#endif
}

QTEST_GUILESS_MAIN(tst_NrFileCompressor)
#include "tst_nrfilecompressor.moc"
