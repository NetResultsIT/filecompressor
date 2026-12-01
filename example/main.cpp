#include <QCoreApplication>
#include <QDebug>

#include <NrFileCompressor.h>

//#define COMPRESS_GZIP 1
#define COMPRESS_ZIP 1

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    // the library does not print: the result is the return value (0 or a negative NrFileCompressor::CompressErrorType)
#ifdef COMPRESS_GZIP
    int gres = NrFileCompressor::fileCompress("random.txt", ".", ".", NrFileCompressor::GZIP_ARCHIVE, 6);
    if (gres == 0) qDebug() << "done";
    else qDebug() << "gzip error" << gres;
#endif

#ifdef COMPRESS_ZIP
    int zres = NrFileCompressor::fileCompress("random.txt", ".", ".", NrFileCompressor::ZIP_ARCHIVE, 6);
    if (zres == 0) qDebug() << "compress done";
    else qDebug() << "zip error" << zres;

    zres = NrFileCompressor::uncompressZipFile("random.txt.zip", ".");
    if (zres == 0) qDebug() << "uncompress done";
    else qDebug() << "unzip error" << zres;
#endif

    return 0; //a.exec();
}
