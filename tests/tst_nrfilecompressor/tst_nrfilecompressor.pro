QT += testlib
QT -= gui

CONFIG += console testcase warn_on c++17
CONFIG -= app_bundle

TARGET = tst_nrfilecompressor
TEMPLATE = app

include(../../src/nrFileCompressor.pri)

SOURCES += tst_nrfilecompressor.cpp
