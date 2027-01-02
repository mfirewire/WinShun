#pragma once

#include <QObject>

// The .svg picture tests (tst_svg.cpp). The class is declared here, in
// a header of its own, and defined out of line in the .cpp: moc reads
// only this file for the target, and its lexer does not read raw
// strings (pitfalls), which the drawings in the .cpp are full of.
// This header holds no literal of any kind, so no drawing, of
// whatever shape, can hide the class from moc again.
class SvgTest : public QObject {
    Q_OBJECT

private slots:
    void rendersPictureAndAlpha();
    void logicalSizesAndRaster();
    void externalReferencesStripped();
    void obfuscatedReferencesRefused();
    void embeddedPicturesCapped();
    void emptyBrokenAndStillFrame();
    void preserveAspectRatioForms();
    void missingOffscreenPlugin();
    void sandboxDrawsRepeatedly();
    void constructedInputsStayLinear();
    void qmlFacesWired();
    void fontFallbackRewrite();
    void fontFallbackRenders();
};
