INCLUDEPATH += $$PWD

# miniz without the zlib compatible names (deflateInit2, crc32, ...): they clash with zlib in the same program
DEFINES += MINIZ_NO_ZLIB_COMPATIBLE_NAMES


SOURCES += \
    $$PWD/miniz.c \
    $$PWD/NrFileCompressor.cpp


HEADERS += \
    $$PWD/miniz.h \
    $$PWD/NrFileCompressor.h
