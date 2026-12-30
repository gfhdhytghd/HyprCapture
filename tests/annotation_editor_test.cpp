#include "ui/annotation_editor.hpp"
#include "ui/material_icon.hpp"
#include "ui/touch_gesture.hpp"
#include "ui/hdr_backdrop.hpp"
#include <QtCore/qfloat16.h>
#include <QPointingDevice>

#include <QApplication>
#include <QAbstractButton>
#include <QDialog>
#include <QDialogButtonBox>
#include <QImage>
#include <QHelpEvent>
#include <QListWidget>
#include <QLineEdit>
#include <QLabel>
#include <QTextBlock>
#include <QTextLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QSlider>
#include <QColorSpace>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTest>
#include <QWheelEvent>
#include <future>

namespace {
QImage image(QSize size = QSize(240, 160), QColor color = Qt::transparent) {
    QImage result(size, QImage::Format_ARGB32_Premultiplied);
    result.fill(color);
    return result;
}
void initialize(AnnotationEditor& editor, const QImage& source) {
    editor.resize(900, 650);
    editor.setImage(source);
    editor.setImageDisplayRect(QRect(QPoint(40, 30), source.size() * 2));
    editor.show();
    QApplication::processEvents();
}
QPoint displayed(const QPoint& native) { return QPoint(40, 30) + native * 2; }
void selectTool(AnnotationEditor& editor, int id) {
    auto* button = editor.findChild<QToolButton*>(QString("annotationTool%1").arg(id));
    QVERIFY(button);
    if (!button->isVisible()) {
        const int group = id == 4 ? 3 : id == 6 ? 5 : id == 10 ? 2 : -1;
        QVERIFY(group >= 0);
        auto* trigger = editor.findChild<QToolButton*>(QString("annotationTool%1").arg(group));
        QVERIFY(trigger);
        QTest::mouseClick(trigger, Qt::LeftButton);
        if (!button->isVisible())
            QTest::mouseClick(trigger, Qt::LeftButton);
        QVERIFY(button->isVisible());
    }
    QTest::mouseClick(button, Qt::LeftButton);
}
void openPanel(AnnotationEditor& editor, const char* triggerName, const char* panelName) {
    auto* trigger = editor.findChild<QAbstractButton*>(QString::fromLatin1(triggerName));
    auto* panel = editor.findChild<QWidget*>(QString::fromLatin1(panelName));
    QVERIFY(trigger);
    QVERIFY(panel);
    if (!panel->isVisible())
        QTest::mouseClick(trigger, Qt::LeftButton);
    if (!panel->isVisible())
        QTest::mouseClick(trigger, Qt::LeftButton);
    QVERIFY(panel->isVisible());
}
void chooseVariant(AnnotationEditor& editor, int group, const char* optionName) {
    const QByteArray trigger = QString("annotationTool%1").arg(group).toLatin1();
    openPanel(editor, trigger.constData(), "annotationVariantPanel");
    auto* option = editor.findChild<QAbstractButton*>(QString::fromLatin1(optionName));
    QVERIFY(option);
    QVERIFY(option->isVisible());
    QTest::mouseClick(option, Qt::LeftButton);
}
void verifyToolbarInside(AnnotationEditor& editor) {
    auto* toolbar = editor.toolbarWidget();
    QVERIFY(toolbar);
    QVERIFY(toolbar->isVisible());
    QVERIFY2(editor.rect().contains(toolbar->geometry()), qPrintable(QString("Toolbar %1,%2 %3x%4 outside %5x%6")
        .arg(toolbar->x()).arg(toolbar->y()).arg(toolbar->width()).arg(toolbar->height()).arg(editor.width()).arg(editor.height())));
    for (auto* button : toolbar->findChildren<QAbstractButton*>()) {
        if (button->isVisible())
            QVERIFY2(editor.rect().contains(QRect(button->mapTo(&editor, QPoint()), button->size())), qPrintable(button->objectName()));
    }
}
void verifyPanelInside(AnnotationEditor& editor, const char* panelName) {
    auto* panel = editor.findChild<QWidget*>(QString::fromLatin1(panelName));
    QVERIFY(panel);
    QVERIFY(panel->isVisible());
    QVERIFY(editor.rect().contains(QRect(panel->mapTo(&editor, QPoint()), panel->size())));
    for (auto* button : panel->findChildren<QAbstractButton*>()) {
        if (button->isVisible())
            QVERIFY2(editor.rect().contains(QRect(button->mapTo(&editor, QPoint()), button->size())), qPrintable(button->objectName()));
    }
}
void drag(AnnotationEditor& editor, const QPoint& from, const QPoint& to) {
    auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
    QVERIFY(canvas);
    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, displayed(from));
    QTest::mouseMove(canvas, displayed(to));
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, displayed(to));
    QApplication::processEvents();
}
void defaults() {
    QSettings settings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/hyprcapture/editor.ini", QSettings::IniFormat);
    settings.clear();
    settings.sync();
}
}

// Native arrows would take a style-dependent strip of the field; the edit may only lose the frame and padding, and the
// widest value must still fit. Qt 6.12 insets the edit by the style-sheet frame, so exact width equality is too strict.
static bool spinBoxFitsValue(QSpinBox* spin) {
    auto* edit = spin->findChild<QLineEdit*>();
    const QString widest = spin->prefix() + QString::number(spin->maximum()) + spin->suffix();
    return edit && spin->width() - edit->width() <= 8 && edit->fontMetrics().horizontalAdvance(widest) <= edit->contentsRect().width();
}

class AnnotationEditorTest final : public QObject {
    Q_OBJECT
  private slots:
    void layeredInkPreservesExportAndSelectsExactFallback() {
        defaults();
        AnnotationEditor editor; initialize(editor,image()); editor.setHdrEnabled(true);
        QImage hdr(image().size(),QImage::Format_RGBA16FPx4_Premultiplied); hdr.fill(Qt::white);
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        selectTool(editor,5); drag(editor,{31,33},{101,81});
        QVERIFY(!editor.needsHdrAnnotationComposition());
        const auto sdr=editor.resultImage(); const auto linear=editor.resultImageOn(hdr);
        editor.setExternalImagePresentation(true,false);
        QVERIFY(!editor.externalAnnotationPresentation());
        const auto ink=canvas->grab().toImage();
        QVERIFY(ink.pixelColor(displayed({66,57})).alpha()>0);
        QCOMPARE(ink.pixelColor(displayed({180,120})).alpha(),0);
        QCOMPARE(editor.resultImage(),sdr); QCOMPARE(editor.resultImageOn(hdr),linear);
        editor.setExternalImagePresentation(true,true);
        QCOMPARE(canvas->grab().toImage().pixelColor(displayed({66,57})).alpha(),0);
        QCOMPARE(editor.resultImageOn(hdr),linear);
        editor.setExternalImagePresentation(true,false);
        editor.findChild<QSlider*>("annotationHdrGain")->setValue(400);
        drag(editor,{41,43},{111,91});
        QVERIFY(editor.needsHdrAnnotationComposition());
        const auto gain=editor.resultImageOn(hdr);
        editor.setExternalImagePresentation(false); QCOMPARE(editor.resultImageOn(hdr),gain);
        editor.setExternalImagePresentation(true,true); QCOMPARE(editor.resultImageOn(hdr),gain);
        editor.undo(); QVERIFY(!editor.needsHdrAnnotationComposition());
        QCOMPARE(editor.resultImageOn(hdr),linear);
        editor.redo(); QVERIFY(editor.needsHdrAnnotationComposition());
        editor.clearAnnotations(); editor.findChild<QSlider*>("annotationHdrGain")->setValue(100);
        selectTool(editor,9); drag(editor,{31,33},{101,81}); QVERIFY(editor.needsHdrAnnotationComposition());
        editor.clearAnnotations();
        // Even gain>1 Spotlight is only translucent black, independent of base.
        editor.findChild<QSlider*>("annotationHdrGain")->setValue(400);
        selectTool(editor,10); drag(editor,{31,33},{101,81});
        QVERIFY(!editor.needsHdrAnnotationComposition());
        editor.setExternalImagePresentation(true,false);
        const auto mask=canvas->grab().toImage().pixelColor(displayed({180,120}));
        QCOMPARE(mask.red(),0); QCOMPARE(mask.green(),0); QCOMPARE(mask.blue(),0); QVERIFY(mask.alpha()>0);
    }

    void previewDamageIncludesResetUndoAndSkippedSnapshots() {
        defaults(); AnnotationEditor editor; initialize(editor,image());
        QImage hdr(image().size(),QImage::Format_RGBA16FPx4_Premultiplied); hdr.fill(Qt::white);
        auto first=editor.pqPreviewFrameRendererOn(hdr,173)();
        QCOMPARE(first.damage,QRegion(hdr.rect()));
        selectTool(editor,5); drag(editor,{31,33},{71,53});
        auto ink=editor.pqPreviewFrameRendererOn(hdr,173)();
        QVERIFY(!ink.damage.isEmpty()); QVERIFY(ink.damage.boundingRect().width()<hdr.width());
        QCOMPARE(ink.pixels,hyprcapture::ui::hdrToPq10(editor.previewImageOn(hdr),nullptr,173));
        auto same=editor.pqPreviewFrameRendererOn(hdr,173)(); QVERIFY(same.damage.isEmpty());
        QCOMPARE(same.pixels.cacheKey(),ink.pixels.cacheKey());
        editor.undo(); auto undo=editor.pqPreviewFrameRendererOn(hdr,173)();
        QVERIFY(undo.damage.contains(ink.damage.boundingRect()));
        QCOMPARE(undo.pixels,first.pixels);
    }

    void layeredTransparentInkOverlapsLikeSdr() {
        defaults(); AnnotationEditor editor; initialize(editor,image());
        editor.setHdrEnabled(true); editor.setExternalImagePresentation(true,false);
        selectTool(editor,6);
        drag(editor,{31,33},{101,81}); drag(editor,{31,33},{101,81});
        QVERIFY(!editor.needsHdrAnnotationComposition());
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        const auto ink=canvas->grab().toImage().pixelColor(displayed({66,57}));
        const auto sdr=editor.resultImage().pixelColor(66,57);
        QCOMPARE(ink,sdr);
        QVERIFY(ink.alpha()>130 && ink.alpha()<150); // Two 85/255 alpha strokes.
        QCOMPARE(canvas->grab().toImage().pixelColor(displayed({180,120})).alpha(),0);
    }

    void immutableBaseSeedsHdrCacheWithoutCapturingInk() {
        defaults(); AnnotationEditor editor; initialize(editor,image());
        QImage hdr(image().size(),QImage::Format_RGBA16FPx4_Premultiplied); hdr.fill(Qt::white);
        selectTool(editor,5); drag(editor,{31,33},{71,53});
        const auto base=editor.pqPreviewFrameRendererOn(hdr,173,true)();
        QCOMPARE(base.pixels,hyprcapture::ui::hdrToPq10(hdr,nullptr,173));
        auto composite=editor.pqPreviewFrameRendererOn(hdr,173)();
        QVERIFY(composite.damage.boundingRect().width()<hdr.width());
        QCOMPARE(composite.pixels,hyprcapture::ui::hdrToPq10(editor.previewImageOn(hdr),nullptr,173));
        QCOMPARE(base.pixels,hyprcapture::ui::hdrToPq10(hdr,nullptr,173));
    }

    void cachedPqPreviewMatchesFullRenderer_data() {
        QTest::addColumn<int>("format");
        QTest::newRow("fp16-straight") << int(QImage::Format_RGBA16FPx4);
        QTest::newRow("fp16-premultiplied") << int(QImage::Format_RGBA16FPx4_Premultiplied);
        QTest::newRow("fp32-straight") << int(QImage::Format_RGBA32FPx4);
        QTest::newRow("fp32-premultiplied") << int(QImage::Format_RGBA32FPx4_Premultiplied);
    }
    void cachedPqPreviewMatchesFullRenderer() {
        QFETCH(int, format);
        defaults();
        AnnotationEditor editor;
        initialize(editor, image());
        editor.setHdrEnabled(true);
        QImage hdr(image().size(), QImage::Format_RGBA16FPx4);
        // HDR highlights, negative wide-gamut channels and partial alpha.
        for (int y = 0; y < hdr.height(); ++y) {
            auto* row = reinterpret_cast<qfloat16*>(hdr.scanLine(y));
            for (int x = 0; x < hdr.width(); ++x) {
                row[x*4] = qfloat16(4.0F * x / hdr.width());
                row[x*4+1] = qfloat16(-0.15F);
                row[x*4+2] = qfloat16(0.7F);
                row[x*4+3] = qfloat16(float((x + y) % 5) / 4);
            }
        }
        hdr = hdr.convertToFormat(QImage::Format(format));
        hdr.setColorSpace(QColorSpace::SRgbLinear);
        const QImage original = hdr.copy();
        const auto verify = [&](float reference = 173) {
            const QImage exported = editor.resultImageOn(hdr);
            const QImage sdr = editor.resultImage();
            const auto expected = hyprcapture::ui::hdrToPq10(editor.previewImageOn(hdr), nullptr, reference);
            float peak = 0;
            const auto actual = editor.pqPreviewRendererOn(hdr, reference)(&peak);
            if (actual != expected && actual.size() == expected.size()) {
                bool found = false;
                for (int y = 0; y < actual.height() && !found; ++y)
                    for (int x = 0; x < actual.width(); ++x)
                        if (actual.pixel(x, y) != expected.pixel(x, y)) {
                            qWarning("First PQ difference at %d,%d: %08x vs %08x", x, y, actual.pixel(x, y), expected.pixel(x, y));
                            found = true; break;
                        }
            }
            QCOMPARE(actual, expected);
            QCOMPARE(editor.resultImageOn(hdr), exported);
            QCOMPARE(editor.resultImage(), sdr);
            QCOMPARE(hdr, original);
            QVERIFY(peak >= 0);
            // No detachment or full-frame work for an unchanged snapshot.
            QCOMPARE(editor.pqPreviewRendererOn(hdr, reference)(nullptr).cacheKey(), actual.cacheKey());
        };
        verify();
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        for (int tool : {1, 2, 3, 4, 5, 6, 8, 9, 10}) {
            selectTool(editor, tool);
            if (tool == 1) chooseVariant(editor, 1, "annotationVariantRectFilled");
            if (tool == 3) chooseVariant(editor, 3, "annotationVariantArrowDoubleCurved");
            QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, displayed({31, 33}));
            QTest::mouseMove(canvas, displayed({105, 83}));
            verify(); // Active draft, overlapping earlier objects.
            QTest::mouseMove(canvas, displayed({211, 129}));
            verify(); // Both old and new bounds must be recomposed.
            QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, displayed({211, 129}));
            verify();
            editor.undo(); verify(); editor.redo(); verify();
        }
        editor.clearAnnotations(); verify();
        selectTool(editor, 5); drag(editor, {31, 33}, {71, 53}); verify();
        selectTool(editor, 0);
        drag(editor, {51, 43}, {171, 123}); verify(); // Disjoint old/new ink.
        QTest::keyClick(canvas, Qt::Key_Delete); verify();
        selectTool(editor, 7);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed({21, 29}));
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input);
        input->setPlainText("Italic fj\nHDR text");
        verify(); // Active native text editor is excluded from HDR preview.
        QTest::mouseClick(&editor, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
        verify();
        editor.findChild<QSlider*>("annotationHdrGain")->setValue(400);
        editor.setHdrEnabled(false); verify(); editor.setHdrEnabled(true); verify();
        verify(203); // Reference-white change invalidates cached base/checker.
        hdr.fill(QColor::fromRgbF(0.3, 0.4, 0.5, 0.5));
        const auto expected = hyprcapture::ui::hdrToPq10(editor.previewImageOn(hdr), nullptr, 173);
        QCOMPARE(editor.pqPreviewRendererOn(hdr, 173)(nullptr), expected);
    }

    void cachedPqImagesRemainImmutableDuringViewAndContentChanges() {
        AnnotationEditor editor; initialize(editor, image());
        QImage hdr(image().size(), QImage::Format_RGBA16FPx4_Premultiplied);
        hdr.fill(Qt::white);
        selectTool(editor, 5); drag(editor, {31, 33}, {101, 81});
        const QImage before = editor.pqPreviewRendererOn(hdr, 173)(nullptr);
        const QImage expected = before.copy();
        editor.setImageDisplayRect({10, 20, 300, 200});
        QCOMPARE(editor.pqPreviewRendererOn(hdr, 173)(nullptr).cacheKey(), before.cacheKey());
        editor.clearAnnotations();
        QVERIFY(editor.pqPreviewRendererOn(hdr, 173)(nullptr) != before);
        QCOMPARE(before, expected); // A queued upload can retain an older frame.
    }

    void cachedEditorPqKeepsCapturedWhiteAndSeparateMasteringPeak() {
        for (float reference : {80.F, 173.F}) {
            AnnotationEditor editor; initialize(editor, image());
            QImage hdr(image().size(), QImage::Format_RGBA16FPx4);
            hdr.fill(QColor::fromRgbF(.5, .5, .5));
            // QColor cannot express the >1 linear channels of 173-nit white.
            for (int y = 0; y < hdr.height(); ++y) {
                auto* row = reinterpret_cast<qfloat16*>(hdr.scanLine(y));
                for (int x = 0; x < hdr.width(); ++x)
                    for (int c = 0; c < 3; ++c) row[x*4+c] = qfloat16(reference / 80);
            }
            float peak = 0;
            const auto pq = editor.pqPreviewRendererOn(hdr, reference)(&peak);
            QCOMPARE(pq, hyprcapture::ui::hdrToPq10(hdr, nullptr, reference));
            const auto levels = hyprcapture::ui::hdrPresentationLuminances(false, peak, reference);
            QCOMPARE(levels.encodingMaximum, 10000U);
            QCOMPARE(levels.reference, uint32_t(reference));
            QVERIFY(levels.masteringMaximum >= reference);
            QVERIFY(levels.masteringMaximum <= reference + 1);
        }
    }

    void cachedPqPreviewSnapshotSurvivesEditor() {
        QImage hdr(image().size(), QImage::Format_RGBA16FPx4);
        hdr.fill(Qt::white);
        std::function<QImage(float*)> render;
        QImage expected;
        {
            AnnotationEditor editor; initialize(editor, image());
            selectTool(editor, 5); drag(editor, {31, 33}, {101, 81});
            render = editor.pqPreviewRendererOn(hdr, 173);
            expected = hyprcapture::ui::hdrToPq10(editor.previewImageOn(hdr), nullptr, 173);
            editor.clearAnnotations();
        }
        auto worker = std::async(std::launch::async, [render] { return render(nullptr); });
        QCOMPARE(worker.get(), expected);
    }

    void externalHdrBaseOnlyChangesPresentation() {
        AnnotationEditor editor;
        const QImage source=image(QSize(240,160),Qt::white);
        initialize(editor,source);
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        QVERIFY(canvas);
        QCOMPARE(canvas->grab().toImage().pixelColor(displayed(QPoint(60,60))),QColor(Qt::white));
        editor.setExternalImagePresentation(true);
        QVERIFY(editor.externalImagePresentation());
        QApplication::processEvents();
        QVERIFY(canvas->grab().toImage().pixelColor(displayed(QPoint(60,60)))!=QColor(Qt::white));
        QCOMPARE(editor.resultImage(),source);
        selectTool(editor,5);
        drag(editor,QPoint(30,30),QPoint(90,70));
        QVERIFY(editor.resultImage()!=source);
        editor.setExternalImagePresentation(false);
        QVERIFY(!editor.externalImagePresentation());
        QCOMPARE(canvas->grab().toImage().pixelColor(displayed(QPoint(130,100))),QColor(Qt::white));
    }

    void touchGestureCancelsDraftAndRequiresAllFingersUp() {
        using G=hyprcapture::ui::TouchGesture;
        G g;
        QCOMPARE(g.update({{1,{20,20}}}).front().action,G::Action::BeginStroke);
        QCOMPARE(g.update({{1,{30,30}},{2,{50,30}}}).front().action,G::Action::CancelStroke);
        auto u=g.update({{1,{30,10}},{2,{50,10}}});
        QCOMPARE(u.front().action,G::Action::Scroll); QCOMPARE(u.front().delta,20.);
        QCOMPARE(g.update({{1,{30,10}}}).front().action,G::Action::EndScroll);
        QVERIFY(g.update({{1,{40,20}}}).empty()); g.update({});
        QCOMPARE(g.update({{3,{10,10}}}).front().action,G::Action::BeginStroke);
        QCOMPARE(g.update({{3,{10,10}}},true).front().action,G::Action::CancelStroke);
        QVERIFY(g.update({{3,{30,40}}}).empty());
    }
    void canvasHelpDoesNotCreateNativeTooltip() {
        AnnotationEditor editor;
        initialize(editor,image({240,160},Qt::white));
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        QVERIFY(canvas);
        QVERIFY(canvas->toolTip().isEmpty());
        QVERIFY(!canvas->accessibleDescription().isEmpty());
    }
    void finalTouchPanIncludesHorizontalMotion() {
        using Gesture=hyprcapture::ui::TouchGesture;
        Gesture gesture;
        gesture.update({{1,{10,20}},{2,{30,20}}},false,true);
        const auto motion=gesture.update({{1,{25,20}},{2,{45,20}}},false,true);
        QCOMPARE(motion.size(),1);
        QCOMPARE(motion[0].action,Gesture::Action::Scroll);
        QCOMPARE(motion[0].movement,QPointF(15,0));
        QCOMPARE(motion[0].delta,0.0);
    }
    void scrollingKeepsObjectsAndUndoAtDocumentCoordinates() {
        AnnotationEditor editor; const QImage source=image({240,160},Qt::white); initialize(editor,source);
        selectTool(editor,5); drag(editor,{60,40},{100,40});
        const auto before=editor.resultImage(); const auto snapshot=editor.snapshot();
        hyprcapture::ui::ScrollLayout layout{source.rect(),source.size()};
        editor.setScrollImage(source,layout,true);
        layout.minimumY=-80; layout.maximumY=120; layout.viewportY=120;
        QImage output=image({240,360},Qt::white);
        editor.setScrollImage(output,layout,false); editor.setImageDisplayRect({});
        auto result=editor.resultImage(); QCOMPARE(result.pixelColor(80,120),QColor("#ff5252"));
        editor.undo(); QCOMPARE(editor.resultImage(),output); editor.redo(); QCOMPARE(editor.resultImage(),result);
        editor.restore(snapshot); QCOMPARE(editor.resultImage(),before);
    }
    void annotationsFollowPinnedPanelPrefixAndSeam() {
        using hyprcapture::ui::ScrollLayout;
        // Model the actual compositor: prefix [-40,30), then viewport at
        // document 30, with its lower part shifted by maximumY-documentY.
        for(bool afterPin : {false,true}) for(int row : {20,60,130}) {
            AnnotationEditor editor;
            auto source=image({240,160},Qt::white); initialize(editor,source);
            ScrollLayout layout{source.rect(),source.size()};
            layout.initialContent=source.rect(); layout.minimumY=-40;
            if(afterPin) {
                layout.content=QRect(0,0,160,160); layout.viewportY=120; layout.maximumY=120;
                layout.panels.push_back({QRect(160,0,80,160),30,0,160,100,120,true});
            }
            editor.setScrollImage(source,layout,true);
            selectTool(editor,5); drag(editor,{180,row},{220,row});
            layout.content=QRect(0,0,160,160); layout.viewportY=180;layout.maximumY=180;
            layout.panels={{QRect(160,0,80,160),30,0,160,100,180,true}};
            auto output=image({240,380},Qt::white);
            editor.setScrollImage(output,layout,false);editor.setImageDisplayRect({});
            const int doc=row+(afterPin?30:0);
            const int expected=doc+40+(doc>=130?150:0);
            const auto result=editor.resultImage();
            QCOMPARE(result.pixelColor(200,expected),QColor("#ff5252"));
            auto linear=output.convertToFormat(QImage::Format_RGBA16FPx4_Premultiplied);
            linear.setColorSpace(QColorSpace::SRgbLinear);editor.setHdrEnabled(true);
            const auto hdr=editor.resultImageOn(linear);
            QVERIFY(!hdr.isNull());QVERIFY(hdr.pixelColor(200,expected).greenF()<.4F);
            QCOMPARE(editor.previewRendererOn(linear)(),hdr);
            QCOMPARE(editor.pqPreviewRendererOn(linear, 173)(nullptr), hyprcapture::ui::hdrToPq10(hdr, nullptr, 173));
            editor.undo();QCOMPARE(editor.resultImage(),output);QCOMPARE(editor.resultImageOn(linear),linear);
            editor.redo();QCOMPARE(editor.resultImage(),result);QCOMPARE(editor.resultImageOn(linear),hdr);
            QCOMPARE(editor.annotatedPreview(output,layout),result);
        }
    }
    void releasedPanelInkKeepsItsFrozenSeam() {
        using hyprcapture::ui::ScrollLayout;
        for(bool afterRelease : {false,true}) {
            AnnotationEditor editor;auto source=image({240,160},Qt::white);initialize(editor,source);
            ScrollLayout layout{QRect(0,0,160,160),source.size()};
            layout.initialContent=source.rect();layout.minimumY=-40;layout.viewportY=afterRelease?240:120;
            layout.maximumY=layout.viewportY;
            layout.panels={{QRect(160,0,80,160),30,0,160,100,afterRelease?180:120,!afterRelease}};
            if(afterRelease) layout.content=source.rect();
            editor.setScrollImage(source,layout,true);selectTool(editor,5);drag(editor,{180,130},{220,130});
            layout.content=source.rect();layout.viewportY=300;layout.maximumY=300;
            layout.panels[0].active=false;layout.panels[0].maximumY=180;
            auto output=image({240,500},Qt::white);editor.setScrollImage(output,layout,false);editor.setImageDisplayRect({});
            const auto result=editor.resultImage();
            QCOMPARE(result.pixelColor(200,afterRelease?410:350),QColor("#ff5252"));
            QCOMPARE(result.pixelColor(200,afterRelease?350:290),QColor(Qt::white));
            QCOMPARE(editor.annotatedPreview(output,layout),result);
        }
    }
    void annotationsOnOccludingTitleDoNotBecomeSidebarPrefixInk() {
        using hyprcapture::ui::ScrollLayout;
        for(int row : {10,30,130}) {
            AnnotationEditor editor;auto source=image({240,160},Qt::white);initialize(editor,source);
            ScrollLayout layout{QRect(0,0,160,160),source.size()};layout.initialContent=source.rect();
            layout.minimumY=-40;layout.viewportY=layout.maximumY=120;layout.topOcclusion=20;
            layout.panels={{QRect(160,0,80,160),30,20,140,100,120,true}};
            editor.setScrollImage(source,layout,true);selectTool(editor,5);drag(editor,{180,row},{220,row});
            layout.viewportY=layout.maximumY=180;layout.panels[0].maximumY=180;
            auto output=image({240,380},Qt::white);editor.setScrollImage(output,layout,false);editor.setImageDisplayRect({});
            const auto result=editor.resultImage();
            if(row==10) QCOMPARE(result,output);
            else QCOMPARE(result.pixelColor(200,row+70+(row>=120?150:0)),QColor("#ff5252"));
        }
    }
    void scrollingInkStaysPutWhileFadingThenRelocates() {
        AnnotationEditor editor;
        const auto source = image({240,160}, Qt::white);
        initialize(editor, source);
        selectTool(editor, 5);
        drag(editor, {60,100}, {100,100});
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        hyprcapture::ui::ScrollLayout layout{source.rect(), source.size()};
        editor.setScrollImage(source, layout, true);
        editor.setAnnotationPresentation(false, 1, 0);
        const auto before = canvas->grab().toImage();
        QCOMPARE(before.pixelColor(displayed({80,100})), QColor("#ff5252"));
        layout.viewportY = layout.maximumY = 20;
        editor.setScrollImage(source, layout, true);
        const auto fading = canvas->grab().toImage();
        QCOMPARE(fading.pixelColor(displayed({80,100})), before.pixelColor(displayed({80,100})));
        editor.setAnnotationPresentation(false, 0, -12);
        const auto hidden = canvas->grab().toImage();
        QVERIFY(hidden.pixelColor(displayed({80,100})) != QColor("#ff5252"));
        editor.setAnnotationPresentation(true, 1, 0);
        const auto stopped = canvas->grab().toImage();
        QCOMPARE(stopped.pixelColor(displayed({80,80})), QColor("#ff5252"));
        QVERIFY(stopped.pixelColor(displayed({80,100})) != QColor("#ff5252"));
    }
    void newCaptureResetsHiddenInkPresentation() {
        AnnotationEditor editor;
        const auto source = image({240,160}, Qt::white);
        initialize(editor, source);
        editor.setAnnotationPresentation(false, 0, -12);
        editor.setImage(source);
        selectTool(editor, 5);
        drag(editor, {60,100}, {100,100});
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QCOMPARE(canvas->grab().toImage().pixelColor(displayed({80,100})), QColor("#ff5252"));
    }
    void toolbarHelpCannotCreateNativeTooltipWindow() {
        AnnotationEditor editor;
        initialize(editor, image());
        auto* button = editor.findChild<QToolButton*>("annotationTool5");
        QVERIFY(button && !button->toolTip().isEmpty());
        QHelpEvent help(QEvent::ToolTip, button->rect().center(), button->mapToGlobal(button->rect().center()));
        QApplication::sendEvent(button, &help);
        QCOMPARE(button->accessibleDescription(), button->toolTip());
        for (auto* window : QApplication::topLevelWidgets())
            QVERIFY(!window->isVisible() || window->windowType() != Qt::ToolTip);
    }
    void touchSecondFingerDoesNotCommitInkOrNumber() {
        AnnotationEditor editor; auto source=image({240,160},Qt::white); initialize(editor,source); selectTool(editor,5);
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        auto* device=QTest::createTouchDevice(QInputDevice::DeviceType::TouchScreen);
        QTest::touchEvent(canvas,device).press(0,displayed({40,40}),canvas);
        QTest::touchEvent(canvas,device).move(0,displayed({80,40}),canvas);
        QTest::touchEvent(canvas,device).stationary(0).press(1,displayed({100,50}),canvas);
        QTest::touchEvent(canvas,device).release(0,displayed({80,40}),canvas).release(1,displayed({100,50}),canvas);
        QCOMPARE(editor.resultImage(),source);
        auto* undo=editor.findChild<QPushButton*>("annotationUndo"); if(undo) QVERIFY(!undo->isEnabled());
    }
    void materialIconsRenderAtRequestedDeviceResolution() {
        const auto icon = hyprcapture::ui::materialIcon("edit", QColor("#26313d"));
        QVERIFY(!icon.isNull());
        for (qreal scale : {1.0, 1.25, 1.5, 2.0, 3.0}) {
            const QPixmap pixmap = icon.pixmap(QSize(24, 24), scale);
            QCOMPARE(pixmap.size(), QSize(qRound(24 * scale), qRound(24 * scale)));
            QCOMPARE(pixmap.devicePixelRatio(), scale);
            const QImage rendered = pixmap.toImage();
            int covered = 0;
            for (int y = 0; y < rendered.height(); ++y)
                for (int x = 0; x < rendered.width(); ++x)
                    covered += rendered.pixelColor(x, y).alpha() > 0;
            QVERIFY(covered > 25 * scale * scale);
        }
        const auto highResolution = icon.pixmap(QSize(24, 24), 2.0).toImage();
        const auto upscaledBitmap = icon.pixmap(QSize(24, 24), 1.0).toImage().scaled(48, 48, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QVERIFY(highResolution != upscaledBitmap);
    }
    void init() { defaults(); }

    void transparentExportAndNativeCoordinates() {
        AnnotationEditor editor;
        QImage source = image();
        source.setDevicePixelRatio(2);
        initialize(editor, source);
        QCOMPARE(editor.canvasGeometry(), QRect(40, 30, 480, 320));
        QCOMPARE(editor.resultImage().size(), source.size());
        QCOMPARE(editor.resultImage().devicePixelRatio(), 1.0);
        QCOMPARE(editor.resultImage().pixelColor(100, 100).alpha(), 0);
        selectTool(editor, 5);
        drag(editor, QPoint(20, 30), QPoint(100, 70));
        const QImage result = editor.resultImage();
        QCOMPARE(result.pixelColor(60, 50), QColor("#ff5252"));
        QCOMPARE(result.pixelColor(150, 120).alpha(), 0);
        // Display checkerboard must not appear in exported transparent pixels.
        QVERIFY(editor.grab().toImage().pixelColor(350, 260).alpha() > 0);
    }

    void backgroundUpdatePreservesEditsAndHistory() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 5);
        drag(editor, QPoint(20, 30), QPoint(100, 70));
        const QImage edited = editor.resultImage();
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
        editor.redo();
        QCOMPARE(editor.resultImage(), edited);
        const QImage newBackground = image(source.size(), Qt::white);
        editor.setImage(newBackground, true);
        QCOMPARE(editor.resultImage().pixelColor(60, 50), QColor("#ff5252"));
        QCOMPARE(editor.resultImage().pixelColor(150, 120), QColor(Qt::white));
        editor.undo();
        QCOMPARE(editor.resultImage(), newBackground);
        editor.redo();
        QCOMPARE(editor.resultImage().pixelColor(60, 50), QColor("#ff5252"));
        const QImage resized = image(QSize(100, 120), Qt::black);
        editor.setImage(resized, true);
        QCOMPARE(editor.resultImage(), resized);
        editor.undo();
        QCOMPARE(editor.resultImage(), resized);
    }

    void mosaicIsOpaqueAndUndoable() {
        AnnotationEditor editor;
        QImage source = image();
        for (int y = 30; y <= 90; ++y)
            for (int x = 20; x <= 100; ++x)
                source.setPixelColor(x, y, QColor(x % 2 ? 255 : 0, y % 2 ? 255 : 0, 30, (x + y) % 2 ? 60 : 220));
        initialize(editor, source);
        selectTool(editor, 9);
        drag(editor, QPoint(20, 30), QPoint(100, 90));
        const QImage result = editor.resultImage();
        for (int y = 30; y < 90; ++y)
            for (int x = 20; x < 100; ++x)
                QCOMPARE(result.pixelColor(x, y).alpha(), 255);
        QCOMPARE(result.pixelColor(22, 32), result.pixelColor(28, 37));
        QCOMPARE(result.pixelColor(140, 100).alpha(), 0);
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
        editor.redo();
        QCOMPARE(editor.resultImage(), result);
    }

    void shapeVariantsAndClearUndo() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 1);
        int rectangleVariants = 0;
        for (auto* button : editor.findChildren<QAbstractButton*>())
            rectangleVariants += button->isVisible() && button->objectName().startsWith("annotationVariantRect");
        QCOMPARE(rectangleVariants, 4);
        chooseVariant(editor, 1, "annotationVariantRectFilled");
        drag(editor, QPoint(20, 30), QPoint(80, 80));
        QCOMPARE(editor.resultImage().pixelColor(50, 55), QColor("#ff5252"));
        selectTool(editor, 3);
        int arrowVariants = 0;
        for (auto* button : editor.findChildren<QAbstractButton*>())
            arrowVariants += button->isVisible() && button->objectName().startsWith("annotationVariantArrow");
        QCOMPARE(arrowVariants, 4);
        chooseVariant(editor, 3, "annotationVariantArrowDoubleCurved");
        drag(editor, QPoint(110, 30), QPoint(210, 80));
        const QImage twoAnnotations = editor.resultImage();
        editor.clearAnnotations();
        QCOMPARE(editor.resultImage(), source);
        editor.undo();
        QCOMPARE(editor.resultImage(), twoAnnotations);
        editor.redo();
        QCOMPARE(editor.resultImage(), source);
    }

    void selectMoveDeleteAndUndo() {
        AnnotationEditor editor;
        initialize(editor, image());
        selectTool(editor, 5);
        drag(editor, QPoint(20, 30), QPoint(100, 70));
        const QImage before = editor.resultImage();
        selectTool(editor, 0);
        drag(editor, QPoint(60, 50), QPoint(90, 80));
        QCOMPARE(editor.resultImage().pixelColor(90, 80), QColor("#ff5252"));
        QCOMPARE(editor.resultImage().pixelColor(60, 50).alpha(), 0);
        editor.undo();
        QCOMPARE(editor.resultImage(), before);
        editor.redo();
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(90, 80)));
        QTest::keyClick(canvas, Qt::Key_Delete);
        QCOMPARE(editor.resultImage(), image());
        editor.undo();
        QCOMPARE(editor.resultImage().pixelColor(90, 80), QColor("#ff5252"));
    }

    void selectionOutlineStaysVisibleWhenHighlightMatchesImage() {
        const QPalette original = QApplication::palette();
        const auto restore = qScopeGuard([&] { QApplication::setPalette(original); });
        QPalette palette = original;
        palette.setColor(QPalette::Highlight, Qt::white);
        QApplication::setPalette(palette);
        AnnotationEditor editor;
        const QImage source = image(QSize(240, 160), Qt::white);
        initialize(editor, source);
        selectTool(editor, 5);
        drag(editor, QPoint(20, 30), QPoint(100, 70));
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QVERIFY(canvas);
        const QRect imageArea(displayed(QPoint()), source.size() * 2);
        const auto darkPixels = [&] {
            const QImage rendered = canvas->grab().toImage();
            int count = 0;
            for (int y = imageArea.top(); y <= imageArea.bottom(); ++y)
                for (int x = imageArea.left(); x <= imageArea.right(); ++x)
                    count += rendered.pixelColor(x, y).lightness() < 128;
            return count;
        };
        QCOMPARE(darkPixels(), 0);
        selectTool(editor, 0);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(60, 50)));
        QApplication::processEvents();
        // A white highlight vanishes on a white capture; the dark under-stroke must not.
        QVERIFY(darkPixels() > 100);
    }

    void allDrawingToolsExport() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        // Each drawing tool must produce pixels at native resolution.
        for (const int tool : {1, 2, 3, 4, 5, 6, 10}) {
            editor.setImage(source);
            selectTool(editor, tool);
            drag(editor, QPoint(20, 30), QPoint(100, 70));
            QVERIFY2(editor.resultImage() != source, qPrintable(QString("Tool %1 exported no annotation").arg(tool)));
            editor.undo();
            QCOMPARE(editor.resultImage(), source);
        }
        selectTool(editor, 8);
        QTest::mouseClick(editor.findChild<QWidget*>("annotationCanvas"), Qt::LeftButton, Qt::NoModifier, displayed(QPoint(50, 50)));
        QVERIFY(editor.resultImage() != source);
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
    }

    void textIsMultilineAndNeverOpensAModalWindow() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        QVERIFY(!QApplication::activeModalWidget());
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input && input->isVisible());
        QVERIFY(!input->window()->isModal());
        QTest::keyClicks(input, "TRED");
        QTest::keyClick(input, Qt::Key_Return);
        QTest::keyClicks(input, "second line");
        QCOMPARE(input->toPlainText(), QString("TRED\nsecond line"));
        const auto screenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_TEXT_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            editor.update();
            for (auto* widget : editor.findChildren<QWidget*>()) widget->update();
            QTest::qWait(30);
            QVERIFY(editor.grab().save(screenshot));
        }
        QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(!input->isVisible());
        QVERIFY(canvas->isEnabled());
        QVERIFY(editor.resultImage() != source);
        QVERIFY(editor.findChild<QToolButton*>("annotationTool7")->isChecked());
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
    }

    void paletteWidthControlsAndRendering() {
        AnnotationEditor editor;
        initialize(editor, image());
        openPanel(editor, "annotationColorTrigger", "annotationColorPanel");
        auto* panel = editor.findChild<QWidget*>("annotationColorPanel");
        auto* spin = editor.findChild<QSpinBox*>("annotationWidth");
        auto* minus = editor.findChild<QToolButton*>("annotationWidthDecrease");
        auto* plus = editor.findChild<QToolButton*>("annotationWidthIncrease");
        QVERIFY(spin && minus && plus);
        // No native arrows beside the custom -/+ buttons, and the value has room to render.
        QVERIFY(spinBoxFitsValue(spin));
        spin->setValue(4);
        QTest::mouseClick(plus, Qt::LeftButton); QCOMPARE(spin->value(), 5);
        QTest::mouseClick(minus, Qt::LeftButton); QCOMPARE(spin->value(), 4);
        for (auto* child : {static_cast<QWidget*>(spin), static_cast<QWidget*>(minus), static_cast<QWidget*>(plus)})
            QVERIFY(panel->rect().contains(QRect(child->mapTo(panel, QPoint()), child->size())));
        const auto screenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_PALETTE_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            for (bool dark : {false, true}) {
                QTest::mouseClick(editor.findChild<QToolButton*>(dark ? "annotationThemeDark" : "annotationThemeLight"), Qt::LeftButton);
                panel->update();
                for (auto* child : panel->findChildren<QWidget*>()) child->update();
                QTest::qWait(20);
                QVERIFY(panel->grab().save(screenshot + (dark ? "-dark.png" : "-light.png")));
            }
        }
    }

    void textBoxMovesResizesAndRetainsFormatting() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        auto* panel = editor.findChild<QWidget*>("annotationTextPanel");
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(!editor.findChild<QWidget*>("annotationTextDragHandle"));
        auto* size = editor.findChild<QSpinBox*>("annotationTextSize");
        auto* color = editor.findChild<QLineEdit*>("annotationTextColor");
        auto* font = editor.findChild<QPushButton*>("annotationTextFont");
        auto* fonts = editor.findChild<QListWidget*>("annotationTextFontList");
        QVERIFY(panel && input && size && color && font && fonts);
        QVERIFY(input->placeholderText().isEmpty());
        QVERIFY(panel->findChildren<QLabel*>().isEmpty());
        QCOMPARE(font->height(), size->height());
        QCOMPARE(color->height(), size->height());
        QVERIFY(spinBoxFitsValue(size));
        auto* controls = editor.findChild<QWidget*>("annotationTextControls");
        QVERIFY(controls && controls->isVisible());
        QCOMPARE(controls->parentWidget(), &editor);
        QVERIFY(!controls->geometry().intersects(panel->geometry()));
        QVERIFY(editor.rect().contains(controls->geometry()));
        const QPoint controlsBefore = controls->pos();
        const QRect before = panel->geometry();
        const auto drag = [](QWidget* target, QPoint start, QPoint delta) {
            const QPoint endGlobal = target->mapToGlobal(start) + delta;
            QTest::mousePress(target, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(target, start + delta);
            QTest::mouseRelease(target, Qt::LeftButton, Qt::NoModifier, target->mapFromGlobal(endGlobal));
        };
        drag(input->viewport(), QPoint(100, 70), QPoint(30, 20));
        QCOMPARE(panel->pos(), before.topLeft() + QPoint(30, 20));
        QCOMPARE(controls->x(), controlsBefore.x() + 30);
        QVERIFY(editor.rect().contains(controls->geometry()));
        QVERIFY(!controls->geometry().intersects(panel->geometry()));
        const QSize previous = panel->size();
        drag(panel, QPoint(panel->width()-2, panel->height()/2), QPoint(60, 0));
        drag(panel, QPoint(panel->width()/2, panel->height()-2), QPoint(0, 35));
        QCOMPARE(panel->size(), previous + QSize(60, 35));
        QVERIFY(!controls->geometry().intersects(panel->geometry()));
        for (int corner = 0; corner < 4; ++corner) {
            const QRect original = panel->geometry();
            const bool right = corner & 1, bottom = corner & 2;
            const QPoint start(right ? panel->width()-2 : 2, bottom ? panel->height()-2 : 2);
            const QPoint delta(right ? 10 : -10, bottom ? 10 : -10);
            drag(panel, start, delta);
            QCOMPARE(panel->size(), original.size() + QSize(10, 10));
            QCOMPARE(panel->pos(), original.topLeft() + QPoint(right ? 0 : -10, bottom ? 0 : -10));
            panel->setGeometry(original);
        }
        const QRect beforeBorder = panel->geometry();
        drag(panel, QPoint(35, 2), QPoint(10, 10));
        QCOMPARE(panel->size(), beforeBorder.size());
        QCOMPARE(panel->pos(), beforeBorder.topLeft() + QPoint(10, 10));
        // The floating bar follows the frame when it switches from below to above.
        panel->move(100, 280);
        QVERIFY(controls->geometry().bottom() < panel->geometry().top());
        QVERIFY(editor.rect().contains(controls->geometry()));
        auto* paletteButton = editor.findChild<QToolButton*>("annotationTextPaletteButton");
        auto* textPalette = editor.findChild<QWidget*>("annotationTextPalette");
        auto* saturation = editor.findChild<QWidget*>("annotationTextSaturationValue");
        auto* hue = editor.findChild<QWidget*>("annotationTextHue");
        QVERIFY(paletteButton && textPalette && saturation && hue);
        QTest::mouseClick(paletteButton, Qt::LeftButton);
        QVERIFY(textPalette->isVisible());
        QVERIFY(editor.rect().contains(textPalette->geometry()));
        const auto paletteScreenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_TEXT_PALETTE_SCREENSHOT");
        if (!paletteScreenshot.isEmpty()) {
            editor.update();
            for (auto* child : editor.findChildren<QWidget*>()) child->update();
            QTest::qWait(20);
            QVERIFY(editor.grab().save(paletteScreenshot));
        }
        QTest::mouseClick(hue, Qt::LeftButton, Qt::NoModifier, QPoint(10, 90));
        QTest::mouseClick(saturation, Qt::LeftButton, Qt::NoModifier, QPoint(120, 60));
        QVERIFY(QColor(color->text()).isValid());
        QCOMPARE(input->palette().color(QPalette::Text), QColor(color->text()));
        auto* increase = editor.findChild<QToolButton*>("annotationTextSizeIncrease");
        auto* decrease = editor.findChild<QToolButton*>("annotationTextSizeDecrease");
        QVERIFY(increase && decrease);
        size->setValue(30);
        QTest::mouseClick(increase, Qt::LeftButton); QCOMPARE(size->value(), 31);
        QTest::mouseClick(decrease, Qt::LeftButton); QCOMPARE(size->value(), 30);
        QVERIFY(increase->x() > size->x());
        QVERIFY(increase->y() < decrease->y());
        QVERIFY(color->y() > size->y());
        QVERIFY(color->x() > paletteButton->x());
        QCOMPARE(font->height(), 24);
        QCOMPARE(size->height(), 24);
        QCOMPARE(color->height(), 24);
        QVERIFY(controls->height() <= 64);
        auto* preset = editor.findChild<QToolButton*>("annotationTextPreset4d94ff");
        QVERIFY(preset && preset->isVisible());
        QCOMPARE(preset->parentWidget(), controls);
        QVERIFY(preset->x() > color->geometry().right());
        QCOMPARE(preset->geometry().center().y(), color->geometry().center().y());
        QTest::mouseClick(preset, Qt::LeftButton);
        QCOMPARE(color->text(), QString("#4d94ff"));
        QCOMPARE(input->palette().color(QPalette::Text), QColor("#4d94ff"));
        color->setText("#0055ff");
        QTest::mouseClick(font, Qt::LeftButton);
        QVERIFY(fonts->isVisible());
        QVERIFY(!textPalette->isVisible());
        QVERIFY(!QApplication::activeModalWidget());
        const QString family = fonts->item(0)->text();
        QTest::mouseClick(fonts->viewport(), Qt::LeftButton, Qt::NoModifier, fonts->visualItemRect(fonts->item(0)).center());
        QCOMPARE(input->font().family(), family);
        QCOMPARE(input->font().pixelSize(), 30);
        QCOMPARE(input->palette().color(QPalette::Text), QColor("#0055ff"));
        QTest::keyClicks(input, "Visible text wraps inside the resized frame and keeps its chosen font.");
        QApplication::processEvents();
        const QRect beforeSelection = panel->geometry();
        drag(input->viewport(), QPoint(5, 15), QPoint(90, 0));
        QCOMPARE(panel->geometry(), beforeSelection);
        QVERIFY(input->textCursor().hasSelection());
        const QRect beforeBlank = panel->geometry();
        drag(input->viewport(), QPoint(input->viewport()->width()-20, input->viewport()->height()-20), QPoint(5, 5));
        QCOMPARE(panel->pos(), beforeBlank.topLeft() + QPoint(5, 5));
        QCOMPARE(panel->size(), beforeBlank.size());
        QVERIFY(input->document()->firstBlock().layout()->lineCount() > 1);
        const QRect box(input->viewport()->mapTo(&editor, QPoint()), input->viewport()->size());
        const QString screenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_STYLED_TEXT_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            editor.update();
            for (auto* widget : editor.findChildren<QWidget*>()) widget->update();
            QTest::qWait(30);
            QVERIFY(editor.grab().save(screenshot));
        }
        QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
        const QImage edited = editor.resultImage();
        QVERIFY(edited != source);
        bool blueText = false;
        for (int y = 0; y < edited.height(); ++y)
            for (int x = 0; x < edited.width(); ++x) {
                const QColor pixel = edited.pixelColor(x,y);
                if (pixel.alpha() > 128 && pixel.blue() > 240 && pixel.red() < 10) blueText = true;
            }
        QVERIFY(blueText);
        editor.undo(); QCOMPARE(editor.resultImage(), source);
        editor.redo(); QCOMPARE(editor.resultImage(), edited);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        selectTool(editor, 0);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, box.topLeft() + QPoint(8, 8));
        auto* reopened = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(reopened && reopened->isVisible());
        QCOMPARE(editor.findChild<QSpinBox*>("annotationTextSize")->value(), 30);
        QCOMPARE(editor.findChild<QLineEdit*>("annotationTextColor")->text(), QString("#0055ff"));
        QCOMPARE(reopened->font().family(), family);
        QCOMPARE(QRect(reopened->viewport()->mapTo(&editor, QPoint()), reopened->viewport()->size()), box);
        QTest::keyClick(reopened, Qt::Key_Escape);
        QCOMPARE(editor.resultImage(), edited);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        selectTool(editor, 7);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, box.topLeft() + QPoint(8, 8));
        reopened = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(reopened && reopened->isVisible());
        QVERIFY(reopened->toPlainText().startsWith("Visible text"));
        QTest::keyClick(reopened, Qt::Key_Escape);
    }

    void hdrPreviewIncludesDraftAndSwitchingKeepsGain() {
        AnnotationEditor editor;
        initialize(editor, image());
        QVERIFY(!editor.hdrEnabled());
        auto* gain = editor.findChild<QSlider*>("annotationHdrGain");
        QVERIFY(gain && gain->isHidden());
        editor.setHdrEnabled(true);
        QVERIFY(!gain->isHidden());
        gain->setValue(400);
        selectTool(editor, 5);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QImage hdr(image().size(), QImage::Format_RGBA16FPx4);
        hdr.fill(Qt::transparent);
        hdr.setColorSpace(QColorSpace::SRgbLinear);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(30,30)));
        QTest::mouseMove(canvas, displayed(QPoint(90,70)));
        QVERIFY(editor.previewImageOn(hdr) != editor.resultImageOn(hdr));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(90,70)));
        const QImage fullHdr = editor.resultImageOn(hdr);
        auto renderSnapshot = editor.previewRendererOn(hdr);
        const QImage snapshot = renderSnapshot();
        const QImage sdr = editor.resultImage();
        editor.setHdrEnabled(false);
        QVERIFY(gain->isHidden());
        QCOMPARE(gain->value(), 400);
        QCOMPARE(editor.resultImage(), sdr);
        QVERIFY(editor.resultImageOn(hdr) != fullHdr);
        // A worker renders captured values even after the live editor changes mode.
        auto worker = std::async(std::launch::async, renderSnapshot);
        QCOMPARE(worker.get(), snapshot);
        editor.setHdrEnabled(true);
        QCOMPARE(editor.resultImageOn(hdr), fullHdr);
        editor.undo();
        QCOMPARE(editor.resultImage(), image());
        editor.redo();
        QCOMPARE(editor.resultImageOn(hdr), fullHdr);
    }

    void hdrGainRampTracksTextColorAndHidesWithPalette() {
        AnnotationEditor editor;
        editor.setHdrEnabled(true);
        initialize(editor, image());
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        auto* button = editor.findChild<QToolButton*>("annotationTextPaletteButton");
        auto* gain = editor.findChild<QSlider*>("annotationTextHdrGain");
        auto* color = editor.findChild<QLineEdit*>("annotationTextColor");
        QVERIFY(button && gain && color);
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(gain->isVisible());
        color->setText("#ff0000");
        const QImage red = gain->grab().toImage();
        color->setText("#0000ff");
        const QImage blue = gain->grab().toImage();
        QVERIFY(red != blue);
        gain->setValue(400);
        QVERIFY(gain->grab().toImage() != blue);
        if (QGuiApplication::platformName() == "offscreen")
            QVERIFY(!gain->property("hdrPreviewAvailable").toBool());
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(!gain->isVisible());
    }

    void hdrTextGainPreservesSdrAndUndo() {
        AnnotationEditor editor;
        editor.setHdrEnabled(true);
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        auto* gain = editor.findChild<QSlider*>("annotationHdrGain");
        QVERIFY(gain);
        QCOMPARE(gain->value(), 100);
        gain->setValue(200);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        auto* textGain = editor.findChild<QSlider*>("annotationTextHdrGain");
        QVERIFY(input && textGain);
        QCOMPARE(textGain->value(), 200);
        editor.findChild<QLineEdit*>("annotationTextColor")->setText("#ffffff");
        input->setPlainText("HDR");
        QImage base(source.size(), QImage::Format_RGBA32FPx4);
        base.fill(Qt::transparent);
        base.setColorSpace(QColorSpace::SRgbLinear);
        const auto maximum = [](const QImage& image) {
            const QImage fp = image.convertToFormat(QImage::Format_RGBA32FPx4);
            float result = 0;
            for (int y = 0; y < fp.height(); ++y) {
                const float* row = reinterpret_cast<const float*>(fp.constScanLine(y));
                for (int x = 0; x < fp.width(); ++x) result = std::max(result, row[x*4]);
            }
            return result;
        };
        const QImage sdr = editor.resultImage();
        const float twice = maximum(editor.resultImageOn(base));
        textGain->setValue(400);
        QCOMPARE(editor.resultImage(), sdr);
        const float four = maximum(editor.resultImageOn(base));
        editor.setHdrEnabled(false);
        QVERIFY(!editor.hdrEnabled());
        QVERIFY(!textGain->isVisible());
        QCOMPARE(textGain->value(), 400);
        const float sdrBrightness = maximum(editor.resultImageOn(base));
        QVERIFY(std::abs(four / sdrBrightness - 4.0F) < 0.03F);
        QCOMPARE(editor.resultImage(), sdr);
        editor.setHdrEnabled(true);
        QCOMPARE(maximum(editor.resultImageOn(base)), four);
        QCOMPARE(textGain->value(), 400);
        QVERIFY(twice > 1.0F);
        QVERIFY(std::abs(four / twice - 2.0F) < 0.02F);
        QTest::mouseClick(&editor, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
        QVERIFY(!input->isVisible());
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
        editor.redo();
        QCOMPARE(maximum(editor.resultImageOn(base)), four);
    }

    void textAutosavesAndOutsideClickFinishes() {
        AnnotationEditor editor;
        const QImage source = image();
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input);
        QVERIFY(!editor.findChild<QPushButton*>("annotationTextAccept"));
        QVERIFY(!editor.findChild<QPushButton*>("annotationTextCancel"));
        QSignalSpy changed(&editor, &AnnotationEditor::annotationsChanged);
        QTest::keyClicks(input, "save this");
        QVERIFY(changed.count() > 0);
        QTest::mouseClick(&editor, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
        QVERIFY(!input->isVisible());
        QVERIFY(canvas->isEnabled());
        const QImage saved = editor.resultImage();
        QVERIFY(saved != source);
        editor.undo();
        QCOMPARE(editor.resultImage(), source);
        editor.redo();
        QCOMPARE(editor.resultImage(), saved);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        selectTool(editor, 7);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(20, 30)));
        input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input);
        input->setPlainText("updated text");
        QTest::keyClick(input, Qt::Key_Escape);
        QVERIFY(!input->isVisible());
        QVERIFY(editor.resultImage() != saved);
        editor.undo();
        QCOMPARE(editor.resultImage(), saved);
        QSignalSpy cancelled(&editor, &AnnotationEditor::cancelRequested);
        QTest::keyClick(canvas, Qt::Key_Escape);
        QCOMPARE(cancelled.count(), 1);
    }

    void restoreFinishesActiveText_data() {
        QTest::addColumn<bool>("existing");
        QTest::newRow("new") << false;
        QTest::newRow("existing") << true;
    }

    void restoreFinishesActiveText() {
        QFETCH(bool, existing);
        AnnotationEditor editor;
        const QImage source = image(QSize(400, 300), Qt::white);
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        const QPoint origin = displayed(QPoint(20, 30));
        if (existing) {
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, origin);
            editor.findChild<QPlainTextEdit*>("annotationTextInput")->setPlainText("saved text");
            QTest::keyClick(editor.findChild<QPlainTextEdit*>("annotationTextInput"), Qt::Key_Return, Qt::ControlModifier);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        const auto restored = editor.resultImage();
        const auto state = editor.snapshot();
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, origin);
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input && input->isVisible());
        input->setPlainText("unfinished changes");
        editor.restore(state);
        QVERIFY(!input->isVisible());
        QVERIFY(canvas->isEnabled());
        QCOMPARE(editor.resultImage(), restored);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        QCOMPARE(editor.resultImage(), restored);

        // A new session must not retain the old editing index or history.
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, displayed(QPoint(300, 230)));
        input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input && input->isVisible());
        input->setPlainText("new session");
        QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
        const auto updated = editor.resultImage();
        QVERIFY(updated != restored);
        editor.undo();
        QCOMPARE(editor.resultImage(), restored);
        editor.redo();
        QCOMPARE(editor.resultImage(), updated);
    }

    void textCompletionAfterAnnotationsCleared_data() {
        QTest::addColumn<bool>("existing");
        QTest::newRow("new") << false;
        QTest::newRow("existing") << true;
    }

    void textCompletionAfterAnnotationsCleared() {
        QFETCH(bool, existing);
        AnnotationEditor editor;
        const QImage source = image(QSize(400, 300), Qt::white);
        initialize(editor, source);
        selectTool(editor, 7);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        const QPoint origin = displayed(QPoint(20, 30));
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, origin);
        auto* input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
        QVERIFY(input && input->isVisible());
        input->setPlainText("text before clear");
        if (existing) {
            QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, origin);
            input = editor.findChild<QPlainTextEdit*>("annotationTextInput");
            QVERIFY(input && input->isVisible());
        }
        editor.clearAnnotations();
        input->setPlainText("late edit after clear");
        QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(!input->isVisible());
        QVERIFY(canvas->isEnabled());
        QCOMPARE(editor.resultImage(), source);
    }

    void fitBringsOffscreenImageIntoViewport() {
        AnnotationEditor editor;
        editor.resize(600, 400);
        editor.setImage(image(QSize(1000, 600), Qt::white));
        editor.setImageDisplayRect(QRect(-500, -300, 1000, 600));
        editor.show();
        QCOMPARE(editor.canvasGeometry(), QRect(-500, -300, 1000, 600));
        editor.fitImage();
        QVERIFY(editor.rect().contains(editor.canvasGeometry()));
        verifyToolbarInside(editor);
        QVERIFY(!editor.canvasGeometry().intersects(editor.toolbarWidget()->geometry()));
        const QImage native = editor.resultImage();
        editor.setImage(image(QSize(1000, 600), Qt::black), true);
        QVERIFY(editor.rect().contains(editor.canvasGeometry()));
        QCOMPARE(editor.resultImage().size(), native.size());
    }

    void toolbarFollowsSelection_data() {
        QTest::addColumn<QRect>("selection");
        QTest::addColumn<bool>("below");
        QTest::newRow("below") << QRect(200, 80, 320, 200) << true;
        QTest::newRow("above-near-bottom") << QRect(200, 500, 320, 180) << false;
        QTest::newRow("left-edge-clamp") << QRect(-150, 30, 320, 200) << true;
        QTest::newRow("right-edge-clamp") << QRect(1030, 30, 320, 200) << true;
    }

    void toolbarFollowsSelection() {
        QFETCH(QRect, selection);
        QFETCH(bool, below);
        AnnotationEditor editor;
        editor.resize(1100, 720);
        editor.setImage(image(selection.size()));
        editor.setImageDisplayRect(selection);
        editor.show();
        QApplication::processEvents();
        QCOMPARE(editor.canvasGeometry(), selection);
        verifyToolbarInside(editor);
        const QRect toolbar = editor.toolbarWidget()->geometry();
        QVERIFY(toolbar.height() <= 64); // The desktop toolbar is one compact strip.
        if (below) {
            QVERIFY(toolbar.top() > selection.bottom());
            QVERIFY(toolbar.top() - selection.bottom() <= 24);
        } else {
            QVERIFY(toolbar.bottom() < selection.top());
            QVERIFY(selection.top() - toolbar.bottom() <= 24);
        }
        QVERIFY(!toolbar.intersects(selection.intersected(editor.rect())));
    }

    void zoomAndPanRepositionToolbarWithoutChangingExport() {
        AnnotationEditor editor;
        editor.resize(1100, 720);
        editor.setImage(image(QSize(240, 160), Qt::white));
        editor.setImageDisplayRect(QRect(280, 200, 480, 320));
        editor.show();
        QApplication::processEvents();
        selectTool(editor, 5);
        auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
        QVERIFY(canvas);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(320, 260));
        QTest::mouseMove(canvas, QPoint(480, 340));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(480, 340));
        const QImage native = editor.resultImage();
        QCOMPARE(native.pixelColor(60, 50), QColor("#ff5252"));
        const QRect initialImage = editor.canvasGeometry();
        const QRect initialToolbar = editor.toolbarWidget()->geometry();
        const QPoint zoomPoint = initialImage.center();
        QWheelEvent zoom(zoomPoint, canvas->mapToGlobal(zoomPoint), {}, QPoint(0, 120),
                         Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &zoom);
        QTRY_VERIFY(editor.canvasGeometry().width() > initialImage.width());
        QTRY_VERIFY(editor.toolbarWidget()->geometry() != initialToolbar);
        verifyToolbarInside(editor);
        QCOMPARE(editor.resultImage(), native);

        const QRect zoomedImage = editor.canvasGeometry();
        const QRect zoomedToolbar = editor.toolbarWidget()->geometry();
        const QPoint start = zoomedImage.center();
        const QPoint delta(60, -60);
        QTest::mousePress(canvas, Qt::MiddleButton, Qt::NoModifier, start);
        QTest::mouseMove(canvas, start + delta);
        QTest::mouseRelease(canvas, Qt::MiddleButton, Qt::NoModifier, start + delta);
        QTRY_COMPARE(editor.canvasGeometry().topLeft(), zoomedImage.topLeft() + delta);
        QTRY_VERIFY(editor.toolbarWidget()->geometry() != zoomedToolbar);
        verifyToolbarInside(editor);
        const QRect toolbar = editor.toolbarWidget()->geometry();
        QVERIFY(toolbar.top() > editor.canvasGeometry().bottom());
        QVERIFY(toolbar.top() - editor.canvasGeometry().bottom() <= 24);
        QCOMPARE(editor.resultImage(), native);
    }

    void narrowToolbarWrapsAndKeepsActionsAccessible() {
        AnnotationEditor editor;
        editor.resize(1100, 720);
        editor.setImage(image());
        editor.setImageDisplayRect(QRect(300, 80, 320, 200));
        editor.show();
        QApplication::processEvents();
        const int wideHeight = editor.toolbarWidget()->height();
        for (const int width : {360, 280}) {
            editor.resize(width, 720);
            editor.setImageDisplayRect(QRect(40, 80, 200, 140));
            QApplication::processEvents();
            verifyToolbarInside(editor);
            QVERIFY(editor.toolbarWidget()->height() > wideHeight);
            for (const int tool : {0, 1, 2, 3, 5, 7, 8, 9}) {
                auto* button = editor.findChild<QToolButton*>(QString("annotationTool%1").arg(tool));
                QVERIFY(button);
                QVERIFY(button->isVisible());
            }
            for (const char* name : {"annotationUndo", "annotationRedo", "annotationConfirm", "annotationCancel", "annotationColorTrigger", "annotationMore"}) {
                auto* button = editor.findChild<QAbstractButton*>(QString::fromLatin1(name));
                QVERIFY(button);
                QVERIFY(button->isVisible());
            }
            openPanel(editor, "annotationMore", "annotationMorePanel");
            verifyPanelInside(editor, "annotationMorePanel");
            for (const char* name : {"annotationClear", "annotationFit", "annotationReselect", "annotationPin"}) {
                auto* button = editor.findChild<QAbstractButton*>(QString::fromLatin1(name));
                QVERIFY(button);
                QVERIFY(button->isVisible());
            }
            QTest::mouseClick(editor.findChild<QAbstractButton*>("annotationMore"), Qt::LeftButton);
        }
    }

    void popoversStayInsideNarrowViewport() {
        AnnotationEditor editor;
        editor.resize(280, 600);
        editor.setImage(image());
        editor.setImageDisplayRect(QRect(40, 300, 200, 140));
        editor.show();
        QApplication::processEvents();
        verifyToolbarInside(editor);
        for (const int group : {1, 2, 3, 5}) {
            const QByteArray trigger = QString("annotationTool%1").arg(group).toLatin1();
            openPanel(editor, trigger.constData(), "annotationVariantPanel");
            verifyPanelInside(editor, "annotationVariantPanel");
            QTest::mouseClick(editor.findChild<QAbstractButton*>(QString::fromLatin1(trigger)), Qt::LeftButton);
        }
        openPanel(editor, "annotationColorTrigger", "annotationColorPanel");
        verifyPanelInside(editor, "annotationColorPanel");
        auto* hue = editor.findChild<QWidget*>("annotationHue");
        auto* saturation = editor.findChild<QWidget*>("annotationSaturationValue");
        QVERIFY(hue && hue->isVisible());
        QVERIFY(saturation && saturation->isVisible());
        QVERIFY(editor.rect().contains(QRect(hue->mapTo(&editor, QPoint()), hue->size())));
        QVERIFY(editor.rect().contains(QRect(saturation->mapTo(&editor, QPoint()), saturation->size())));
        auto* color = editor.findChild<QToolButton*>("annotationColor4d94ff");
        QVERIFY(color && color->isVisible());
        QTest::mouseClick(color, Qt::LeftButton);
        QVERIFY(!editor.findChild<QWidget*>("annotationColorPanel")->isVisible());
    }

    void shortcutsAndPreferences() {
        {
            AnnotationEditor editor;
            initialize(editor, image());
            auto* canvas = editor.findChild<QWidget*>("annotationCanvas");
            canvas->setFocus();
            QTest::keyClick(canvas, Qt::Key_D);
            QVERIFY(editor.findChild<QToolButton*>("annotationTool5")->isChecked());
            QVERIFY(!editor.findChild<QWidget*>("annotationVariantPanel")->isVisible());
            QTest::keyClick(canvas, Qt::Key_D, Qt::ShiftModifier);
            QVERIFY(editor.findChild<QToolButton*>("annotationTool1")->isChecked());
            drag(editor, QPoint(20, 30), QPoint(100, 70));
            const QImage edited = editor.resultImage();
            QCOMPARE(edited.pixelColor(60, 50), QColor("#ff5252")); // Shift+D selects a filled rectangle.
            canvas->setFocus();
            QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(editor.resultImage(), image());
            QTest::keyClick(canvas, Qt::Key_Y, Qt::ControlModifier);
            QCOMPARE(editor.resultImage(), edited);
            QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier);
            QTest::keyClick(canvas, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
            QCOMPARE(editor.resultImage(), edited);
            openPanel(editor, "annotationColorTrigger", "annotationColorPanel");
            auto* dark = editor.findChild<QToolButton*>("annotationThemeDark");
            QVERIFY(dark);
            QVERIFY(dark->isVisible());
            QTest::mouseClick(dark, Qt::LeftButton);
            editor.findChild<QSpinBox*>("annotationWidth")->setValue(11);
            auto* blue = editor.findChild<QToolButton*>("annotationColor4d94ff");
            QVERIFY(blue);
            QVERIFY(blue->isVisible());
            QTest::mouseClick(blue, Qt::LeftButton);
        }
        AnnotationEditor restored;
        initialize(restored, image());
        QCOMPARE(restored.findChild<QSpinBox*>("annotationWidth")->value(), 11);
        QVERIFY(restored.findChild<QToolButton*>("annotationThemeDark")->isChecked());
        selectTool(restored, 5);
        drag(restored, QPoint(20, 30), QPoint(100, 70));
        QCOMPARE(restored.resultImage().pixelColor(60, 50), QColor("#4d94ff"));
    }
};

int main(int argc, char** argv) {
    QTemporaryDir config;
    if (!config.isValid())
        return 1;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QApplication app(argc, argv);
    AnnotationEditorTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "annotation_editor_test.moc"
