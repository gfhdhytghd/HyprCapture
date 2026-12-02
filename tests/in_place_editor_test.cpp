#include "shared/protocol.hpp"
#include "shared/shot_channel.hpp"
#include "ui/shot_result.hpp"
#include <sys/socket.h>
#include <signal.h>
#include <fcntl.h>
#include <cmath>
#include "shared/trusted_path.hpp"
#include "ui/annotation_editor.hpp"
#include "ui/live_text_layer.hpp"
#include "ui/live_text_layout.hpp"
#include <QSignalSpy>
#include <QMenu>
#include <QVariantAnimation>
#include <QElapsedTimer>
#include <QToolButton>
#include "ui/capture_overlay.hpp"
#include "ui/clipboard_utils.hpp"
#include "ui/i18n.hpp"
#include "ui/hdr_image.hpp"
#include "ui/hdr_gpu.hpp"
#include "ui/hdr_backdrop.hpp"
#include "ui/hdr_thumbnail.hpp"
#include <QtCore/qfloat16.h>
#include <QColorSpace>

#include <QApplication>
#include <QAbstractButton>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLocalSocket>
#include <QPainter>
#include <QPushButton>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QSemaphore>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QWindow>
#include <QTimer>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWheelEvent>
#include <QScreen>
#include <QProcess>
#include <QJsonDocument>
#include <QJsonObject>
#include "shared/hdr_color.hpp"
#include <cstdio>
#include <thread>
#include <pwd.h>
#include <unistd.h>

namespace {

const QByteArray kOcrJson = R"({"text":"Hello","poly":[[10,10],[60,10],[60,30],[10,30]],"level":"word"}
{"text":"world","poly":[[70,10],[120,10],[120,30],[70,30]],"level":"word"}
{"text":"中文","poly":[[10,50],[50,50],[50,70],[10,70]]}
{"text":"Tilt","poly":[[100,100],[140,120],[130,140],[90,120]]}
)";
QString ocrFixture(const char* name) { return QDir::homePath()+"/"+QString::fromLatin1(name); }
QByteArray readOcrFile(const QString& path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{}; }
hyprcapture::OcrConfig fakeOcr(const QByteArray& output = kOcrJson, const QByteArray& extra = {}, const std::string& format = "json", const std::string& mode = "text_layer") {
    const QString notification = QDir::homePath()+"/.nix-profile/bin/notify-send";
    QFile notifier(notification);
    if (!notifier.open(QIODevice::WriteOnly|QIODevice::Truncate)) return {};
    notifier.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > '"+ocrFixture("ocr-notification").toUtf8()+"'\n");
    notifier.close(); notifier.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
    const QString script = ocrFixture("fake-ocr");
    QFile file(script);
    if (!file.open(QIODevice::WriteOnly|QIODevice::Truncate)) return {};
    file.write(("#!/bin/sh\nprintf '%s' \"$1\" > '"+ocrFixture("ocr-png").toUtf8()+"'\nstat -c %a \"$1\" > '"+ocrFixture("ocr-mode").toUtf8()+"'\ncp \"$1\" '"+ocrFixture("ocr-input.png").toUtf8()+"'\nprintf x >> '"+ocrFixture("ocr-count").toUtf8()+"'\n"));
    file.write(extra);
    if (!output.isEmpty()) file.write("cat <<'OCR_OUTPUT'\n"+output+(output.endsWith('\n')?QByteArray{}:QByteArray("\n"))+"OCR_OUTPUT\n");
    file.close(); file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
    hyprcapture::OcrConfig config;
    config.mode=mode; config.engine="command"; config.output=format;
    config.command="'"+script.toStdString()+"' {image}"; config.timeout=2;
    return config;
}
void showOcrEditor(AnnotationEditor& editor, const hyprcapture::OcrConfig& config) {
    editor.resize(900,650);
    QImage base(300,200,QImage::Format_ARGB32); base.fill(QColor(24,61,97));
    editor.setImage(base); editor.setImageDisplayRect(QRect(40,30,600,400));
    editor.setOcrConfig(config,hyprcapture::NotificationBackend::System);
    editor.show(); QApplication::processEvents();
}

constexpr int kLogicalWidth = 800;
constexpr int kLogicalHeight = 600;
const QSize kWindowPixels(400, 240);
const QRect kOpaquePatch(80, 50, 240, 140);

QString writeArtifact(const QImage& image) {
    const QString path = hyprcapture::ui::runtimeFile(QStringLiteral("in-place-test"), QStringLiteral(".rgba"));
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return {};
    const bool linear = hyprcapture::ui::isHdrImage(image);
    const QImage rgba = image.convertToFormat(linear ? QImage::Format_RGBA16FPx4 : QImage::Format_RGBA8888);
    for (int y = 0; y < rgba.height(); ++y) {
        const auto bytes = static_cast<qint64>(rgba.width()) * (linear ? 8 : 4);
        if (file.write(reinterpret_cast<const char*>(rgba.constScanLine(y)), bytes) != bytes) {
            file.remove();
            return {};
        }
    }
    return path;
}

QString sessionJson(const hyprcapture::CaptureDefaults& defaults, bool includeWindow = true,
                    QSize logicalSize = QSize(kLogicalWidth, kLogicalHeight), QRect windowGeometry = QRect(100, 100, 200, 120),
                    QRect stagePreview = {}, bool fullscreen = false) {
    QImage desktop(logicalSize * 2, QImage::Format_RGBA8888);
    desktop.fill(QColor(17, 29, 53));
    const QString desktopPath = writeArtifact(desktop);
    if (desktopPath.isEmpty())
        return {};

    hyprcapture::CaptureSession session;
    session.id = "in-place-test";
    session.defaults = defaults;
    session.defaults.language = qEnvironmentVariable("HYPRCAPTURE_TEST_LANGUAGE", QStringLiteral("en")).toStdString();
    session.cursorPosition = hyprcapture::Point{static_cast<double>(windowGeometry.center().x()), static_cast<double>(windowGeometry.center().y())};
    hyprcapture::MonitorInfo monitor;
    monitor.name = "test-2x";
    monitor.logicalGeometry = {0, 0, static_cast<double>(logicalSize.width()), static_cast<double>(logicalSize.height())};
    monitor.scale = 2;
    monitor.focused = true;
    monitor.artifactPath = desktopPath.toStdString();
    monitor.artifactWidth = desktop.width();
    monitor.artifactHeight = desktop.height();
    session.monitors.push_back(monitor);

    if (includeWindow) {
        QImage window(windowGeometry.size() * 2, QImage::Format_RGBA8888);
        window.fill(Qt::transparent);
        {
            QPainter painter(&window);
            painter.scale(static_cast<double>(window.width()) / kWindowPixels.width(), static_cast<double>(window.height()) / kWindowPixels.height());
            painter.fillRect(QRect(40, 30, 320, 180), QColor(30, 110, 80, 128));
            painter.fillRect(kOpaquePatch, QColor(34, 149, 98));
        }
        const QString windowPath = writeArtifact(window);
        if (windowPath.isEmpty())
            return {};
        hyprcapture::WindowInfo info;
        info.address = "0xtest";
        info.appClass = "test-app";
        info.title = "Native resolution test";
        info.focused = true;
        info.fullscreen = fullscreen;
        if (stagePreview.isValid()) {
            info.stagePreview = true;
            info.selectionGeometry = hyprcapture::Rect{double(stagePreview.x()), double(stagePreview.y()), double(stagePreview.width()), double(stagePreview.height())};
            info.selectionClipGeometry = *info.selectionGeometry;
        }
        info.fullGeometry = {static_cast<double>(windowGeometry.x()), static_cast<double>(windowGeometry.y()),
                             static_cast<double>(windowGeometry.width()), static_cast<double>(windowGeometry.height())};
        info.visibleGeometry = info.fullGeometry;
        info.artifactPath = windowPath.toStdString();
        info.artifactWidth = window.width();
        info.artifactHeight = window.height();
        session.windows.push_back(info);
    }
    return QString::fromStdString(hyprcapture::encodeSessionJson(session));
}

QPushButton* modeButton(CaptureOverlay& overlay, const QString& mode) {
    for (auto* button : overlay.findChildren<QPushButton*>(QStringLiteral("captureModeButton")))
        if (button->property("captureMode").toString() == mode)
            return button;
    return nullptr;
}

QString hdrSessionJson(const hyprcapture::CaptureDefaults& defaults, bool active) {
    auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, false).toStdString());
    if (!session) return {};
    auto& monitor = session->monitors.front();
    QFile::remove(QString::fromStdString(monitor.artifactPath));
    QImage linear(64, 64, QImage::Format_RGBA16FPx4);
    linear.fill(Qt::white);
    const QString path = hyprcapture::ui::runtimeFile("hdr-session-test", ".rgba");
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
        file.write(reinterpret_cast<const char*>(linear.constBits()), linear.sizeInBytes()) != linear.sizeInBytes()) return {};
    file.close();
    monitor.hdrActive = active;
    monitor.artifactPath = path.toStdString();
    monitor.artifactWidth = linear.width(); monitor.artifactHeight = linear.height();
    monitor.artifactFormat = "rgba16f-linear-srgb";
    return QString::fromStdString(hyprcapture::encodeSessionJson(*session));
}

bool chooseBackground(CaptureOverlay& overlay, const QString& value) {
    auto* select = overlay.findChild<QWidget*>(QStringLiteral("windowBackground"));
    auto* trigger = select ? select->findChild<QPushButton*>() : nullptr;
    if (!trigger || !trigger->isVisible())
        return false;
    QTest::mouseClick(trigger, Qt::LeftButton);
    for (auto* button : overlay.findChildren<QPushButton*>()) {
        if (button->isVisible() && button->property("value").toString() == value) {
            QTest::mouseClick(button, Qt::LeftButton);
            return true;
        }
    }
    return false;
}

void selectRegion(CaptureOverlay& overlay, const QPoint& start, const QPoint& end) {
    QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(&overlay, end);
    QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, end);
}

QRect editorToolbarCluster(CaptureOverlay& overlay, AnnotationEditor& editor) {
    auto* capture = overlay.findChild<QWidget*>(QStringLiteral("toolbar"));
    const QRect annotation(editor.toolbarWidget()->mapTo(&overlay, QPoint()), editor.toolbarWidget()->size());
    return capture ? annotation.united(QRect(capture->mapTo(&overlay, QPoint()), capture->size())) : annotation;
}

void verifyEditorToolbarCluster(CaptureOverlay& overlay, AnnotationEditor& editor) {
    const QRect cluster = editorToolbarCluster(overlay, editor);
    const QRect image = editor.canvasGeometry();
    if (auto* capture = overlay.findChild<QWidget*>(QStringLiteral("toolbar")))
        QVERIFY(editor.toolbarGeometry().bottom() < capture->y());
    QVERIFY(overlay.rect().contains(cluster));
    QVERIFY(!cluster.intersects(image));
    const int gap = cluster.top() > image.bottom() ? cluster.top() - image.bottom() : image.top() - cluster.bottom();
    QVERIFY(gap > 0 && gap <= 24);
    for (auto* toolbar : {overlay.findChild<QWidget*>(QStringLiteral("toolbar")), editor.toolbarWidget()}) {
        QVERIFY(toolbar);
        for (auto* button : toolbar->findChildren<QAbstractButton*>()) {
            if (button->isVisible())
                QVERIFY2(overlay.rect().contains(QRect(button->mapTo(&overlay, QPoint()), button->size())), qPrintable(button->objectName()));
        }
    }
}

bool clickEditorAction(AnnotationEditor& editor, const char* name) {
    auto* button = editor.findChild<QAbstractButton*>(QString::fromLatin1(name));
    if (!button)
        return false;
    if (!button->isVisible()) {
        auto* more = editor.findChild<QAbstractButton*>(QStringLiteral("annotationMore"));
        if (!more || !more->isVisible())
            return false;
        QTest::mouseClick(more, Qt::LeftButton);
    }
    if (!button->isVisible())
        return false;
    QTest::mouseClick(button, Qt::LeftButton);
    return true;
}

} // namespace

class InPlaceEditorTest final : public QObject {
    Q_OBJECT

  private slots:
    void cleanup() { qunsetenv("HYPRCAPTURE_REDUCED_MOTION"); }
    void ocrCharacterGeometry() {
        hyprcapture::ui::LiveTextLayout layout;
        auto response=hyprcapture::parseOcrJsonLines(R"({"text":"中a文","poly":[[0,0],[110,0],[110,20],[0,20]]})");
        QVERIFY(response); layout.setResults(response.results);
        QCOMPARE(layout.runs.size(),std::size_t(1)); QCOMPARE(layout.runs[0].glyphs.size(),std::size_t(3));
        QCOMPARE(layout.hit(QPointF(42,10)),1); QCOMPARE(layout.hit(QPointF(60,10)),2);
        response=hyprcapture::parseOcrJsonLines(R"({"text":"A😀é中","poly":[[0,0],[200,0],[200,20],[0,20]]})");
        QVERIFY(response); layout.setResults(response.results);
        QCOMPARE(layout.runs[0].glyphs.size(),std::size_t(4));
        QCOMPARE(layout.runs[0].glyphs[1].end-layout.runs[0].glyphs[1].begin,2); // surrogate pair
        QCOMPARE(layout.runs[0].glyphs[2].end-layout.runs[0].glyphs[2].begin,2); // combining mark
        QCOMPARE(layout.text,QString::fromStdString(hyprcapture::joinOcrText(response.results)));
    }
    void ocrVisibilityAndShot() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        for (const auto* mode : {"off","capture","text_layer","both"}) {
            AnnotationEditor editor; auto config=fakeOcr(); config.mode=mode;
            showOcrEditor(editor,config);
            auto* button=editor.findChild<QToolButton*>("annotationLiveText"); QVERIFY(button);
            QCOMPARE(button->isVisible(),std::string(mode)!="off");
            QCOMPARE(button->isCheckable(),std::string(mode)!="capture");
        }
        int sockets[2]; QCOMPARE(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets),0);
        hyprcapture::ui::enableShotResult(sockets[0]);
        const auto cleanup=qScopeGuard([&] { hyprcapture::ui::enableShotResult(-1);close(sockets[0]);close(sockets[1]); });
        hyprcapture::CaptureDefaults d; d.inPlaceEditToolbar=true; d.rememberSettings=false; d.ocr=fakeOcr();
        CaptureOverlay overlay(d,false,false,false,sessionJson(d));
        overlay.show(); overlay.beginInPlaceEdit();
        QVERIFY(overlay.m_editor);
        QVERIFY(overlay.m_editor->findChild<QToolButton*>("annotationLiveText")->isHidden());
    }
    void ocrWorkerRefinesBeforeSelection() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        for (const bool native : {false,true}) {
            const QByteArray words=native?R"(,"words":[{"text":"中","box":[0,0,26,12],"conf":0.8},{"text":"文","box":[20,0,44,12],"conf":0.7}])":"";
            const auto config=fakeOcr(QByteArray(R"({"text":"中文","poly":[[0,0],[44,0],[44,12],[0,12]])")+words+"}\n");
            QWidget canvas; canvas.resize(100,60); canvas.show();
            hyprcapture::ui::LiveTextLayer layer(&canvas);
            layer.configure(config,hyprcapture::NotificationBackend::System,true);
            QImage base(44,12,QImage::Format_RGBA8888); base.fill(Qt::white);
            { QPainter painter(&base); painter.fillRect(QRect(5,2,13,8),Qt::black); painter.fillRect(QRect(25,2,13,8),Qt::black); }
            layer.setSource(base); layer.setView(QTransform());
            QSignalSpy recognized(&layer,&hyprcapture::ui::LiveTextLayer::recognized);
            layer.toggle();
            QTRY_COMPARE_WITH_TIMEOUT(recognized.count(),1,5000);
            QVERIFY(layer.isOn()); QVERIFY(!layer.busy());
            // Refinement moves the native first glyph center from 13 to 11.5.
            // The layout test separately checks both sources' selected quads.
            QTest::mousePress(&layer,Qt::LeftButton,Qt::NoModifier,QPoint(1,6));
            QTest::mouseMove(&layer,QPoint(12,6));
            QTest::mouseRelease(&layer,Qt::LeftButton,Qt::NoModifier,QPoint(12,6));
            QCOMPARE(layer.selectedText(),QString::fromUtf8("中"));
            const QImage input(ocrFixture("ocr-input.png"));
            QCOMPARE(input.convertToFormat(QImage::Format_RGBA8888),base);
            QVERIFY(!QFile::exists(QString::fromUtf8(readOcrFile(ocrFixture("ocr-png")))));
            layer.stop();
        }
    }
    void ocrLayerSelectionAndCache() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        QFile::remove(ocrFixture("ocr-count"));
        AnnotationEditor editor; showOcrEditor(editor,fakeOcr());
        auto* canvas=editor.findChild<QWidget*>("annotationCanvas");
        auto* button=editor.findChild<QToolButton*>("annotationLiveText");
        auto* layer=editor.findChild<hyprcapture::ui::LiveTextLayer*>(); QVERIFY(canvas&&button&&layer);
        // Make a real annotation before OCR; its undo entry must remain the last.
        QTest::mousePress(canvas,Qt::LeftButton,Qt::NoModifier,QPoint(160,190));
        QTest::mouseMove(canvas,QPoint(210,240));
        QTest::mouseRelease(canvas,Qt::LeftButton,Qt::NoModifier,QPoint(210,240));
        const QImage before=editor.resultImage();
        QSignalSpy changed(&editor,&AnnotationEditor::annotationsChanged);
        QTest::mouseClick(button,Qt::LeftButton);
        QSignalSpy errorFeedback(layer,&hyprcapture::ui::LiveTextLayer::feedback);
        QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QVERIFY2(layer->isOn(),errorFeedback.isEmpty()?"OCR turned off":qPrintable(errorFeedback.back()[0].toString())); QVERIFY(button->isChecked());
        QVERIFY(!editor.findChild<QToolButton*>("annotationTool1")->isChecked());
        // Even direct canvas input (for example, after a toolbar focus change)
        // must not mutate annotations while the text layer owns input.
        QTest::keyClick(canvas,Qt::Key_Delete);
        QTest::mousePress(canvas,Qt::LeftButton,Qt::NoModifier,QPoint(300,200));
        QTest::mouseMove(canvas,QPoint(340,240));
        QTest::mouseRelease(canvas,Qt::LeftButton,Qt::NoModifier,QPoint(340,240));
        QCOMPARE(changed.count(),0); QCOMPARE(editor.resultImage(),before);
        QCOMPARE(readOcrFile(ocrFixture("ocr-mode")),QByteArray("600\n"));
        QVERIFY(!QFile::exists(QString::fromUtf8(readOcrFile(ocrFixture("ocr-png")))));
        QImage input(ocrFixture("ocr-input.png")); QCOMPARE(input.size(),QSize(300,200));
        QCOMPARE(input.pixelColor(80,80),QColor(24,61,97));
        // Select across rows using anchor/caret; no rectangle/crop is involved.
        QTest::mousePress(layer,Qt::LeftButton,Qt::NoModifier,QPoint(60,70));
        QTest::mouseMove(layer,QPoint(140,150));
        QTest::mouseRelease(layer,Qt::LeftButton,Qt::NoModifier,QPoint(140,150));
        QCOMPARE(layer->selectedText(),QString::fromUtf8("Hello world\n\n中文"));
        QTest::keyClick(layer,Qt::Key_C,Qt::ControlModifier);
        QTRY_COMPARE(readOcrFile(qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD")),QString::fromUtf8("Hello world\n\n中文").toUtf8());
        QTest::mouseDClick(layer,Qt::LeftButton,Qt::NoModifier,QPoint(90,70));
        QCOMPARE(layer->selectedText(),QString("Hello"));
        QTest::mouseClick(layer,Qt::LeftButton,Qt::NoModifier,QPoint(90,70));
        QCOMPARE(layer->selectedText(),QString("Hello world"));
        QTest::mouseMove(layer,QPoint(280,270)); QCOMPARE(layer->cursor().shape(),Qt::IBeamCursor);
        QTest::mouseMove(layer,QPoint(600,380)); QCOMPARE(layer->cursor().shape(),Qt::ArrowCursor);
        QTest::mouseClick(layer,Qt::LeftButton,Qt::NoModifier,QPoint(600,380)); QVERIFY(layer->selectedText().isEmpty());
        QTest::keyClick(layer,Qt::Key_A,Qt::ControlModifier);
        QCOMPARE(layer->selectedText(),QString::fromUtf8("Hello world\n\n中文\nTilt"));
        QTest::keyClick(layer,Qt::Key_C,Qt::ControlModifier);
        QTRY_COMPARE(readOcrFile(qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD")),QString::fromUtf8("Hello world\n\n中文\nTilt").toUtf8());
        // Zoom and pan the underlying canvas; selection uses the same transform.
        const QPoint zoomAt(240,180);
        QWheelEvent wheel(zoomAt,canvas->mapToGlobal(zoomAt),{},QPoint(0,120),Qt::NoButton,Qt::ControlModifier,Qt::NoScrollPhase,false);
        QApplication::sendEvent(layer,&wheel);
        QTest::mousePress(layer,Qt::MiddleButton,Qt::NoModifier,QPoint(200,160));
        QTest::mouseMove(layer,QPoint(250,180));
        QTest::mouseRelease(layer,Qt::MiddleButton,Qt::NoModifier,QPoint(250,180));
        const auto view=editor.canvasGeometry();
        const auto point=[&](double x,double y) { return QPoint(qRound(view.x()+x*view.width()/300.0),qRound(view.y()+y*view.height()/200.0)); };
        QTest::mousePress(layer,Qt::LeftButton,Qt::NoModifier,point(100,110));
        QTest::mouseMove(layer,point(140,130));
        QTest::mouseRelease(layer,Qt::LeftButton,Qt::NoModifier,point(140,130));
        QCOMPARE(layer->selectedText(),QString("Tilt"));
        const auto calls=readOcrFile(ocrFixture("ocr-count"));
        QTest::keyClick(layer,Qt::Key_Escape);
        QVERIFY(!layer->isOn());
        QVERIFY(editor.findChild<QToolButton*>("annotationTool1")->isChecked());
        QTest::mouseClick(button,Qt::LeftButton); QVERIFY(layer->isOn()); QVERIFY(!layer->busy());
        QCOMPARE(readOcrFile(ocrFixture("ocr-count")),calls);
        QTest::keyClick(layer,Qt::Key_Escape);
        QCOMPARE(editor.resultImage(),before);
        editor.undo(); QVERIFY(editor.resultImage()!=before); editor.redo(); QCOMPARE(editor.resultImage(),before);
        editor.setImage(input); QTest::mouseClick(button,Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QCOMPARE(readOcrFile(ocrFixture("ocr-count")).size(),calls.size()+1);
        for (const auto* animation : layer->findChildren<QVariantAnimation*>()) QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
    }
    void ocrHdrWorkerInput() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        QImage sdr(300,200,QImage::Format_ARGB32); sdr.fill(QColor(24,61,97));
        const QImage hdr=hyprcapture::ui::sdrToHdr(sdr);
        QVERIFY(hyprcapture::ui::isHdrImage(hdr));
        const auto config=fakeOcr();
        QWidget canvas; canvas.resize(sdr.size());
        hyprcapture::ui::LiveTextLayer layer(&canvas);
        layer.configure(config,hyprcapture::NotificationBackend::System,true);
        layer.setSource(hdr); layer.setView({}); canvas.show(); layer.toggle();
        QTRY_VERIFY_WITH_TIMEOUT(!layer.busy(),5000); QVERIFY(layer.isOn());
        // The OCR worker must receive the SDR conversion of the HDR source.
        const QImage input(ocrFixture("ocr-input.png"));
        QCOMPARE(input.convertToFormat(QImage::Format_RGB32),
                 hyprcapture::ui::hdrToSdr(hdr).convertToFormat(QImage::Format_RGB32));
        QTest::mousePress(&layer,Qt::LeftButton,Qt::NoModifier,QPoint(10,10));
        QTest::mouseMove(&layer,QPoint(50,70));
        QTest::mouseRelease(&layer,Qt::LeftButton,Qt::NoModifier,QPoint(50,70));
        QCOMPARE(layer.selectedText(),QString::fromUtf8("Hello world\n\n中文"));
        const auto calls=readOcrFile(ocrFixture("ocr-count"));
        layer.turnOff(true); layer.toggle();
        QVERIFY(layer.isOn()); QVERIFY(!layer.busy());
        QCOMPARE(readOcrFile(ocrFixture("ocr-count")),calls);
    }
    void ocrAnimationLifecycleAndContextMenu() {
        qunsetenv("HYPRCAPTURE_REDUCED_MOTION"); qunsetenv("QT_ANIMATIONS_DISABLED");
        AnnotationEditor editor; showOcrEditor(editor,fakeOcr());
        auto* button=editor.findChild<QToolButton*>("annotationLiveText");
        auto* layer=editor.findChild<hyprcapture::ui::LiveTextLayer*>();
        auto* scan=layer->findChild<QVariantAnimation*>("ocrScan"); QVERIFY(scan);
        QTest::mouseClick(button,Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QCOMPARE(scan->state(),QAbstractAnimation::Running); // finish the current pass before revealing
        QTRY_COMPARE_WITH_TIMEOUT(scan->state(),QAbstractAnimation::Stopped,2000);
        auto* phase=layer->findChild<QVariantAnimation*>("ocrPhase"); QVERIFY(phase);
        QTRY_COMPARE_WITH_TIMEOUT(phase->state(),QAbstractAnimation::Stopped,1000);
        QTest::keyClick(layer,Qt::Key_A,Qt::ControlModifier);
        const QString selected=layer->selectedText(); QVERIFY(!selected.isEmpty());
        // A right-click exposes the three text operations without copying an image.
        QContextMenuEvent context(QContextMenuEvent::Mouse,QPoint(90,70),layer->mapToGlobal(QPoint(90,70)));
        QApplication::sendEvent(layer,&context);
        auto* menu=layer->findChild<QMenu*>(); QVERIFY(menu); QCOMPARE(menu->actions().size(),3);
        QCOMPARE(menu->actions()[0]->text(),QString("Copy"));
        QCOMPARE(menu->actions()[1]->text(),QString("Copy all text"));
        QCOMPARE(menu->actions()[2]->text(),QString("Select all"));
        menu->actions()[1]->trigger(); menu->close();
        QTRY_COMPARE(readOcrFile(qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD")),selected.toUtf8());
        QTRY_COMPARE_WITH_TIMEOUT(layer->findChild<QVariantAnimation*>("ocrToast")->state(),QAbstractAnimation::Stopped,2000);
        for(const auto* animation:layer->findChildren<QVariantAnimation*>()) QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
        // Exportable rendering excludes the display-only dim/highlights.
        const QString preview=qEnvironmentVariable("HYPRCAPTURE_OCR_PREVIEW");
        if (!preview.isEmpty()) QVERIFY(editor.grab().save(preview));
        const QImage before=editor.resultImage();
        QTest::mouseClick(button,Qt::LeftButton);
        QVERIFY(layer->isOn()); // preserve drawing-tool state until the off fade finishes
        QTRY_VERIFY_WITH_TIMEOUT(!layer->isOn(),500);
        QCOMPARE(editor.resultImage(),before);
        for(const auto* animation:layer->findChildren<QVariantAnimation*>()) QCOMPARE(animation->state(),QAbstractAnimation::Stopped);
    }
    void ocrOverlayKeepsSessionOpen() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        QTemporaryDir output; QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults; defaults.mode=hyprcapture::CaptureMode::Fullscreen;
        defaults.ocr=fakeOcr(kOcrJson,{},"json","capture"); defaults.saveDir=output.path().toStdString();
        defaults.save=true; defaults.clipboard=true; defaults.showThumbnail=true;
        defaults.rememberSettings=false;
        CaptureOverlay overlay(defaults,false,false,false,sessionJson(defaults));
        overlay.show(); overlay.beginInPlaceEdit();
        auto* editor=overlay.m_editor; QVERIFY(editor);
        auto* layer=editor->findChild<hyprcapture::ui::LiveTextLayer*>();
        QTest::mouseClick(editor->findChild<QToolButton*>("annotationLiveText"),Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QVERIFY(editor->isVisible()); QVERIFY(!overlay.m_finishing);
        QVERIFY(QDir(output.path()).entryList(QDir::Files|QDir::NoDotAndDotDot).isEmpty());
        QCOMPARE(overlay.findChildren<QWidget*>("resultThumbnail").size(),0);
        QVERIFY(!QFile::exists(QString::fromUtf8(readOcrFile(ocrFixture("ocr-png")))));
    }
    void ocrCopyOnlyAndFallback_data() {
        QTest::addColumn<QString>("mode"); QTest::addColumn<QString>("format");
        QTest::newRow("capture-json")<<QString("capture")<<QString("json");
        QTest::newRow("layer-text-fallback")<<QString("text_layer")<<QString("text");
        QTest::newRow("both-text-fallback")<<QString("both")<<QString("text");
    }
    void ocrCopyOnlyAndFallback() {
        QFETCH(QString,mode); QFETCH(QString,format);
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        AnnotationEditor editor; showOcrEditor(editor,fakeOcr(format=="json"?kOcrJson:QByteArray("Plain text"),{},format.toStdString(),mode.toStdString()));
        auto* button=editor.findChild<QToolButton*>("annotationLiveText");
        auto* layer=editor.findChild<hyprcapture::ui::LiveTextLayer*>();
        QVERIFY(!button->isCheckable());
        if (format=="text") QCOMPARE(button->toolTip(),QString("Copy all text (engine has no text positions)"));
        QSignalSpy feedback(layer,&hyprcapture::ui::LiveTextLayer::feedback);
        QFile::remove(ocrFixture("ocr-notification"));
        const QImage before=editor.resultImage(); QTest::mouseClick(button,Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000); QVERIFY(!layer->isOn());
        const QByteArray expected=format=="json"?QString::fromUtf8("Hello world\n\n中文\nTilt").toUtf8():QByteArray("Plain text\n");
        QTRY_COMPARE(readOcrFile(qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD")),expected);
        QVERIFY(!feedback.isEmpty());
        if(format=="text") QCOMPARE(feedback.back()[0].toString(),QString::fromUtf8("Engine has no text positions — copied all text"));
        else QVERIFY(feedback.back()[0].toString().startsWith("Copied "));
        QTest::mouseClick(button,Qt::LeftButton); QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QVERIFY(feedback.back()[0].toString().startsWith("Copied "));
        QCOMPARE(editor.resultImage(),before);
        QVERIFY(!QFile::exists(ocrFixture("ocr-notification")));
        QVERIFY(!QFile::exists(QString::fromUtf8(readOcrFile(ocrFixture("ocr-png")))));
    }
    void ocrEmptyErrorAndCancellation() {
        qputenv("HYPRCAPTURE_REDUCED_MOTION","1");
        const QString clipboard=qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile marker(clipboard); QVERIFY(marker.open(QIODevice::WriteOnly|QIODevice::Truncate)); marker.write("sentinel"); marker.close();
        AnnotationEditor editor; showOcrEditor(editor,fakeOcr(QByteArray{}));
        auto* button=editor.findChild<QToolButton*>("annotationLiveText");
        auto* layer=editor.findChild<hyprcapture::ui::LiveTextLayer*>();
        QSignalSpy feedback(layer,&hyprcapture::ui::LiveTextLayer::feedback);
        QTest::mouseClick(button,Qt::LeftButton); QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QVERIFY(!layer->isOn()); QCOMPARE(feedback.back()[0].toString(),QString("No text found"));
        QCOMPARE(readOcrFile(clipboard),QByteArray("sentinel"));
        editor.setOcrConfig(fakeOcr({},"echo 'engine fixture error' >&2\nexit 7\n"),hyprcapture::NotificationBackend::System);
        QTest::mouseClick(button,Qt::LeftButton); QTRY_VERIFY_WITH_TIMEOUT(!layer->busy(),5000);
        QVERIFY(!layer->isOn()); QVERIFY(feedback.back()[1].toBool());
        QVERIFY(feedback.back()[0].toString().contains("engine fixture error"));
        QTRY_VERIFY(readOcrFile(ocrFixture("ocr-notification")).contains("engine fixture error"));
        QCOMPARE(readOcrFile(clipboard),QByteArray("sentinel"));
        auto slow=fakeOcr({},"echo $$ > '"+ocrFixture("ocr-pid").toUtf8()+"'\nsleep 20\n"); slow.timeout=30;
        QFile::remove(ocrFixture("ocr-pid"));
        editor.setOcrConfig(slow,hyprcapture::NotificationBackend::System);
        QTest::mouseClick(button,Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(ocrFixture("ocr-pid")),5000);
        const int pid=readOcrFile(ocrFixture("ocr-pid")).trimmed().toInt(); QVERIFY(pid>0);
        QElapsedTimer elapsed; elapsed.start(); editor.hide();
        QVERIFY(elapsed.elapsed()<1500); QVERIFY(!layer->busy());
        QTRY_VERIFY_WITH_TIMEOUT(kill(pid,0)!=0,1500);
        QVERIFY(!QFile::exists(QString::fromUtf8(readOcrFile(ocrFixture("ocr-png")))));
        QCOMPARE(readOcrFile(clipboard),QByteArray("sentinel"));
    }
    void shotOverridesAndFinalImage_data() {
        QTest::addColumn<bool>("editor");
        QTest::addColumn<bool>("hdr");
        QTest::newRow("SDR-direct") << false << false;
        QTest::newRow("SDR-annotated") << true << false;
        QTest::newRow("HDR-to-SDR-annotated") << true << true;
    }
    void shotOverridesAndFinalImage() {
        QFETCH(bool, editor);
        QFETCH(bool, hdr);
        int sockets[2];
        QCOMPARE(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
        hyprcapture::ui::enableShotResult(sockets[0]);
        const auto cleanup = qScopeGuard([&] {
            hyprcapture::ui::enableShotResult(-1);
            close(sockets[0]); close(sockets[1]);
        });
        QTemporaryDir output;
        QVERIFY(output.isValid());
        const QString clipboard = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(clipboard);
        const auto thumbnail = output.filePath("thumbnail");
        qputenv("HYPRCAPTURE_TEST_THUMBNAIL", thumbnail.toUtf8());
        const auto reset = qScopeGuard([] { qunsetenv("HYPRCAPTURE_TEST_THUMBNAIL"); });
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Fullscreen;
        defaults.save = defaults.clipboard = defaults.showThumbnail = true;
        defaults.rememberSettings = defaults.confirmBeforeCapture = true;
        defaults.screenshotNotification = true;
        defaults.saveDir = output.path().toStdString();
        defaults.inPlaceEditToolbar = editor;
        defaults.screenshotFormat = hdr ? "heic" : "png";
        const auto settingsPath = qEnvironmentVariable("XDG_CONFIG_HOME") + "/hyprcapture/last-settings.ini";
        QDir().mkpath(QFileInfo(settingsPath).absolutePath());
        QFile settings(settingsPath);
        QVERIFY(settings.open(QIODevice::WriteOnly));
        const QByteArray remembered("[General]\nversion=1\nwindowBackground=black\n");
        QCOMPARE(settings.write(remembered), qint64(remembered.size())); settings.close();
        const auto resetSettings = qScopeGuard([&] { QFile::remove(settingsPath); });
        CaptureOverlay overlay(defaults, false, false, false,
            hdr ? hdrSessionJson(defaults, true) : sessionJson(defaults));
        QVERIFY(!overlay.m_defaults.save && !overlay.m_defaults.clipboard && !overlay.m_defaults.showThumbnail);
        QVERIFY(!overlay.m_defaults.rememberSettings && !overlay.m_defaults.confirmBeforeCapture);
        QVERIFY(!overlay.m_defaults.screenshotNotification);
        QCOMPARE(overlay.m_defaults.screenshotFormat, std::string("png"));
        QVERIFY(overlay.m_defaults.windowBackground == defaults.windowBackground);
        overlay.show();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrStartupWaiting, 2000);
        QImage expected;
        if (editor) {
            overlay.beginInPlaceEdit();
            QVERIFY(overlay.m_editor && overlay.m_editor->isVisible());
            auto* canvas = overlay.m_editor->findChild<QWidget*>("annotationCanvas");
            QVERIFY(canvas);
            QVERIFY(clickEditorAction(*overlay.m_editor, "annotationTool5"));
            const auto rect = overlay.m_editor->canvasGeometry();
            QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, rect.center() - QPoint(30, 30));
            QTest::mouseMove(canvas, rect.center() + QPoint(30, 30));
            QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, rect.center() + QPoint(30, 30));
            expected = overlay.m_editor->resultImage();
            QVERIFY(expected != overlay.renderResultImage());
            overlay.exportInPlaceImage();
        } else {
            expected = overlay.renderResultImage();
            overlay.renderAndSaveCapture();
        }
        QByteArray bytes;
        char buffer[65536];
        for (;;) {
            const auto size = recv(sockets[1], buffer, sizeof(buffer), 0);
            QVERIFY(size >= 0);
            if (!size) break;
            bytes.append(buffer, size);
            if (bytes.size() >= 9 && uint64_t(bytes.size() - 9) >= hyprcapture::shot::payloadSize(std::string_view(bytes.constData(), 9))) break;
        }
        QVERIFY(bytes.size() > 9);
        QCOMPARE(bytes[0], char(0));
        QCOMPARE(hyprcapture::shot::payloadSize(std::string_view(bytes.constData(), 9)), uint64_t(bytes.size() - 9));
        const QImage result = QImage::fromData(bytes.mid(9), "PNG");
        QVERIFY(!result.isNull());
        QCOMPARE(result.convertToFormat(QImage::Format_RGBA8888), expected.convertToFormat(QImage::Format_RGBA8888));
        QTest::qWait(100);
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        QVERIFY(!QFile::exists(clipboard));
        QVERIFY(settings.open(QIODevice::ReadOnly));
        QCOMPARE(settings.readAll(), remembered);
    }
    void shotCancelHasNoImage_data() {
        QTest::addColumn<bool>("rightClick");
        QTest::newRow("Esc") << false;
        QTest::newRow("right-click") << true;
    }
    void shotCancelHasNoImage() {
        QFETCH(bool, rightClick);
        int sockets[2];
        QCOMPARE(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
        hyprcapture::ui::enableShotResult(sockets[0]);
        const auto cleanup = qScopeGuard([&] {
            hyprcapture::ui::enableShotResult(-1);
            close(sockets[0]); close(sockets[1]);
        });
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show();
        if (rightClick) QTest::mouseClick(&overlay, Qt::RightButton, Qt::NoModifier, QPoint(10, 10));
        else QTest::keyClick(&overlay, Qt::Key_Escape);
        char bytes[16];
        QCOMPARE(recv(sockets[1], bytes, sizeof(bytes), 0), ssize_t(9));
        QCOMPARE(bytes[0], char(1));
        QCOMPARE(hyprcapture::shot::payloadSize(std::string_view(bytes, 9)), uint64_t(0));
    }

    void monitorArtifactsMatchSharedTransforms() {
        // Same asymmetric pixel fixture as rgba_transform_test.cpp. Transform 1
        // also verifies that Qt's +90 rotation matches rotate90Clockwise.
        const int expected[8][6] = {
            {1, 2, 3, 4, 5, 6}, {4, 1, 5, 2, 6, 3},
            {6, 5, 4, 3, 2, 1}, {3, 6, 2, 5, 1, 4},
            {3, 2, 1, 6, 5, 4}, {1, 4, 2, 5, 3, 6},
            {4, 5, 6, 1, 2, 3}, {6, 3, 5, 2, 4, 1},
        };
        QImage physical(3, 2, QImage::Format_RGBA8888);
        for (int i = 0; i < 6; ++i)
            physical.setPixelColor(i % 3, i / 3, QColor(i + 1, 0, 0));
        for (int transform = 0; transform < 8; ++transform) {
            const QString path = writeArtifact(physical);
            QVERIFY(!path.isEmpty());
            hyprcapture::CaptureSession session;
            session.id = "monitor-transform-test";
            hyprcapture::MonitorInfo monitor;
            monitor.logicalGeometry = {0, 0, transform % 2 ? 2.0 : 3.0, transform % 2 ? 3.0 : 2.0};
            monitor.transform = transform;
            monitor.artifactPath = path.toStdString();
            monitor.artifactWidth = 3;
            monitor.artifactHeight = 2;
            session.monitors.push_back(monitor);
            CaptureOverlay overlay(session.defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(session)));
            QCOMPARE(overlay.m_monitorArtifacts.size(), std::size_t(1));
            const auto& logical = overlay.m_monitorArtifacts.front().image;
            QCOMPARE(logical.size(), transform % 2 ? QSize(2, 3) : QSize(3, 2));
            for (int i = 0; i < 6; ++i)
                QCOMPARE(logical.pixelColor(i % logical.width(), i / logical.width()), QColor(expected[transform][i], 0, 0));
        }
    }

    void monitorTransformsPreserveLinearHighlightsAndAlpha() {
        const int brightPositions[] = {1, 1, 0, 0, 0, 1, 1, 0};
        QImage linear(2, 1, QImage::Format_RGBA16FPx4);
        linear.setColorSpace(QColorSpace::SRgbLinear);
        auto* pixels = reinterpret_cast<qfloat16*>(linear.bits());
        for (int i = 0; i < 8; ++i) pixels[i] = qfloat16(0.f);
        pixels[0] = qfloat16(2.5f);
        pixels[3] = qfloat16(.5f);
        pixels[4] = qfloat16(4.f);
        pixels[7] = qfloat16(.75f);
        for (int transform = 1; transform < 8; ++transform) {
            hyprcapture::CaptureSession session;
            session.id = "rotated-hdr-test";
            hyprcapture::MonitorInfo monitor;
            monitor.transform = transform;
            monitor.logicalGeometry = {0, 0, transform % 2 ? 1. : 2., transform % 2 ? 2. : 1.};
            monitor.artifactPath = writeArtifact(linear).toStdString();
            monitor.artifactFormat = "rgba16f-linear-srgb";
            monitor.artifactWidth = 2;
            monitor.artifactHeight = 1;
            monitor.hdrActive = true;
            session.monitors.push_back(monitor);
            CaptureOverlay overlay(session.defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(session)));
            QCOMPARE(overlay.m_monitorArtifacts.size(), std::size_t(1));
            const auto& hdr = overlay.m_monitorArtifacts.front().hdrImage;
            QCOMPARE(hdr.format(), QImage::Format_RGBA16FPx4);
            const auto get = [&](int position) {
                const auto* row = reinterpret_cast<const qfloat16*>(hdr.constScanLine(position / hdr.width()));
                return std::pair{float(row[4 * (position % hdr.width())]), float(row[4 * (position % hdr.width()) + 3])};
            };
            QCOMPARE(get(brightPositions[transform]), (std::pair{4.f, .75f}));
            QCOMPARE(get(1 - brightPositions[transform]), (std::pair{2.5f, .5f}));
        }
    }

    void mixedScaleDesktopAndPerMonitorExports() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureSession session;
        session.id = "mixed-scale-desktop-test";
        auto& defaults = session.defaults;
        defaults.mode = hyprcapture::CaptureMode::Fullscreen;
        defaults.fullscreenScope = hyprcapture::FullscreenScope::PerMonitor;
        defaults.inPlaceEditToolbar = defaults.clipboard = defaults.showThumbnail = defaults.screenshotNotification = false;
        defaults.save = true;
        defaults.saveDir = output.path().toStdString();
        defaults.filenameTemplate = "monitors.png";
        session.cursorPosition = hyprcapture::Point{80, 30};
        for (int n = 0; n < 2; ++n) {
            const int scale = n + 1;
            QImage pixels(64 * scale, 48 * scale, QImage::Format_RGBA8888);
            pixels.fill(Qt::black);
            QPainter painter(&pixels);
            painter.fillRect(0, 24 * scale, pixels.width(), 4 * scale, Qt::red);
            painter.end();
            hyprcapture::MonitorInfo monitor;
            monitor.name = "fixture-" + std::to_string(n);
            monitor.logicalGeometry = {64. * n, 0, 64, 48};
            monitor.scale = scale;
            monitor.artifactPath = writeArtifact(pixels).toStdString();
            monitor.artifactWidth = pixels.width();
            monitor.artifactHeight = pixels.height();
            session.monitors.push_back(monitor);
        }
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(session)));
        const auto stitched = CaptureOverlay::renderDesktopSnapshot({0, 0, 128, 48}, false, overlay.m_monitorArtifacts, false, false);
        QCOMPARE(stitched.size(), QSize(256, 96));
        for (int y : {47, 48, 55, 56}) {
            QCOMPARE(stitched.pixelColor(127, y), stitched.pixelColor(128, y));
            QCOMPARE(stitched.pixelColor(127, y), QColor(y >= 48 && y < 56 ? Qt::red : Qt::black));
        }
        QCOMPARE(overlay.renderResultImage().size(), QSize(128, 96));
        overlay.renderAndSaveCapture();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_saveWorker, 3000);
        QCOMPARE(QImage(output.filePath("monitors.png")).size(), QSize(128, 96));
        QCOMPARE(QImage(output.filePath("monitors-1.png")).size(), QSize(64, 48));

        const auto* screen = QGuiApplication::primaryScreen();
        QVERIFY(screen);
        overlay.m_desktopGeometry = screen->geometry();
        const auto size = screen->geometry().size() * screen->devicePixelRatio();
        overlay.m_desktopImage = QImage(size * 2, QImage::Format_RGBA8888);
        overlay.m_desktopImage.fill(Qt::blue);
        const auto fallback = overlay.renderFallbackMonitor(screen);
        QCOMPARE(fallback.size(), size);
        QCOMPARE(fallback.pixelColor(0, 0), QColor(Qt::blue));
    }

    void lockedFallbackDiscardsPixelsWithoutWaitingForGrim() {
        const QString executable = QDir::homePath() + "/.nix-profile/bin/grim";
        const QString marker = QDir::homePath() + "/grim-started";
        QFile script(executable);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        script.write("#!/bin/sh\nprintf x > '" + marker.toUtf8() + "'\nexec sleep 5\n");
        script.close();
        QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        auto cleanup = qScopeGuard([&] { QFile::remove(executable); QFile::remove(marker); });
        QCOMPARE(hyprcapture::ui::trustedSystemProgram("grim"), executable);
        int sockets[2];
        QCOMPARE(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets), 0);
        hyprcapture::ui::SessionLockGuard lock(sockets[1]);
        auto closePeer = qScopeGuard([&] { close(sockets[0]); });
        std::jthread locker([&] {
            QElapsedTimer deadline;
            deadline.start();
            while (deadline.elapsed() < 1000 && !QFile::exists(marker))
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            send(sockets[0], "locked", 6, MSG_NOSIGNAL);
        });
        QElapsedTimer timer;
        timer.start();
        CaptureOverlay overlay({}, false, false, false, {}, nullptr, &lock);
        QVERIFY(QFile::exists(marker));
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(lock.cancelled());
        QVERIFY(overlay.m_desktopImage.isNull());
        QCoreApplication::removePostedEvents(qApp, QEvent::Quit);
    }

    void abandonedSaveDoesNotPublishClipboard() {
        const auto clipboardPath = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(clipboardPath);
        hyprcapture::CaptureDefaults defaults;
        defaults.save = defaults.showThumbnail = false;
        defaults.clipboard = true;
        auto overlay = std::make_unique<CaptureOverlay>(defaults, false, false, false, sessionJson(defaults, false));
        const auto image = overlay->m_monitorArtifacts.front().image;
        overlay->saveImage(image, {}, {}, {}, {}, false, defaults.mode, {});
        overlay->abortForSessionLock();
        overlay.reset(); // Joins the save worker and invalidates its queued completion.
        QCoreApplication::processEvents();
        QVERIFY(!QFile::exists(clipboardPath));
    }

    void obsoleteThumbnailDoesNotRestoreClipboard() {
        auto* clipboard = QApplication::clipboard();
        const auto clipboardPath = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(clipboardPath);
        clipboard->setText(QStringLiteral("before capture"));
        const auto snapshot = hyprcapture::ui::saveClipboardSnapshot();
        QVERIFY(!snapshot.isEmpty());
        clipboard->setText(QStringLiteral("after capture"));
        hyprcapture::ui::restoreClipboardSnapshot(snapshot);
        QCOMPARE(clipboard->text(), QStringLiteral("after capture"));
        QVERIFY(!QFile::exists(clipboardPath));
        QVERIFY(!QFile::exists(snapshot));
    }

    void hdrBaseDoesNotBlockEditorAndDiscardsStaleWork() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.m_hasHdrScreen = true;
        overlay.m_defaults.screenshotFormat = "heic";
        QVERIFY(!overlay.m_windowArtifacts.empty());
        auto& window = overlay.m_windowArtifacts.front();
        window.hdrImage = hyprcapture::ui::sdrToHdr(window.image);
        overlay.m_selectedWindowIndex = 0;
        const auto frozenRender = overlay.hdrResultRenderer();
        const auto expectedFrozen = frozenRender();
        QVERIFY(!expectedFrozen.isNull());

        auto* pool = QThreadPool::globalInstance();
        pool->waitForDone();
        const int oldMax = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start(QRunnable::create([&] { entered.release(); release.acquire(); }));
        QVERIFY(entered.tryAcquire(1, 2000));
        const auto unblock = qScopeGuard([&] { release.release(); pool->waitForDone(); pool->setMaxThreadCount(oldMax); });
        overlay.beginInPlaceEdit();
        QVERIFY(overlay.m_editor && !overlay.m_editor->isHidden());
        QVERIFY(overlay.m_hdrBasePending);
        QVERIFY(overlay.m_editHdrBase.isNull()); // editor appeared with worker unable to run
        const auto generation = overlay.m_hdrBaseGeneration;
        const auto cancelled = overlay.m_hdrBaseCancelled;
        window.hdrImage.fill(QColor(255, 0, 0)); // QImage detaches, queued pixels stay frozen
        QCOMPARE(frozenRender(), expectedFrozen);
        const auto expectedNew = overlay.hdrResultRenderer()();
        QVERIFY(expectedNew != expectedFrozen);
        overlay.refreshInPlaceImage();
        QVERIFY(cancelled->load());
        QVERIFY(overlay.m_hdrBaseGeneration > generation);
        release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrBasePending, 5000);
        QCOMPARE(overlay.m_editHdrBase, expectedNew);
        overlay.leaveInPlaceEdit();
        QVERIFY(overlay.m_editHdrBase.isNull());
        QVERIFY(!overlay.m_hdrBasePending);
    }

    void sdrSessionDoesNotInitializeNativeHdr() {
        const auto globals = hyprcapture::ui::HdrBackdrop::globalsRequestsForTest();
        const bool gpu = hyprcapture::ui::HdrUpload::rendererStartedForTest();
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show();
        QCoreApplication::processEvents();
        QCOMPARE(hyprcapture::ui::HdrBackdrop::globalsRequestsForTest(), globals);
        QCOMPARE(hyprcapture::ui::HdrUpload::rendererStartedForTest(), gpu);
        QVERIFY(overlay.m_hdrBackdrops.empty());
        QVERIFY(qApp->findChildren<QTimer*>("hyprcaptureHdrDrain").empty());
        // A dormant linear snapshot on an SDR output must not start EGL either.
        CaptureOverlay dormant(defaults, false, false, false, hdrSessionJson(defaults, false));
        QCOMPARE(hyprcapture::ui::HdrUpload::rendererStartedForTest(), gpu);
        QCOMPARE(hyprcapture::ui::HdrBackdrop::globalsRequestsForTest(), globals);
    }

    void hdrSessionPrewarmsGpuAndNativeGlobals() {
        if (!hyprcapture::ui::HdrUpload::gpuSupportedForTest()) QSKIP("Build without dmabuf GPU support");
        const auto globals = hyprcapture::ui::HdrBackdrop::globalsRequestsForTest();
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, hdrSessionJson(defaults, true));
        QVERIFY(hyprcapture::ui::HdrUpload::rendererStartedForTest());
        QCOMPARE(hyprcapture::ui::HdrBackdrop::globalsRequestsForTest(), globals + 1);
        QVERIFY(qApp->findChildren<QTimer*>("hyprcaptureHdrDrain").empty());
    }

    void fullscreenWindowUsesContentBounds_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<bool>("hdr");
        QTest::addColumn<QString>("background");
        for (const auto& state : {"normal", "maximized", "fullscreen"})
            for (bool hdr : {false, true})
                for (const auto& background : {"white", "black", "transparent", "real", "follow-system"})
                    QTest::newRow(qPrintable(QString("%1-%2-%3").arg(state).arg(hdr ? "hdr" : "sdr").arg(background)))
                        << QString(state) << hdr << QString(background);
    }

    void fullscreenWindowUsesContentBounds() {
        QFETCH(QString, state);
        QFETCH(bool, hdr);
        QFETCH(QString, background);
        const bool fullscreen = state == "fullscreen";
        const QSize contentSize = fullscreen ? QSize(400, 300) : state == "maximized" ? QSize(240, 160) : QSize(160, 100);
        const QRect content(QPoint(120, 120), contentSize);
        const QRect decorated = content.adjusted(-20, -20, 20, 20);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBorder = hyprcapture::DecorationPolicy::Keep;
        defaults.windowShadow = hyprcapture::DecorationPolicy::Keep;
        defaults.windowBackground = hyprcapture::parseWindowBackground(background.toStdString());
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults).toStdString());
        QVERIFY(session);
        auto& info = session->windows.front();
        QFile::remove(QString::fromStdString(info.artifactPath));
        info.fullscreen = fullscreen;
        // Deliberately retain stale decorated metadata to exercise the UI's
        // content-only fallback as well as native plugin snapshots.
        info.fullGeometry = {double(decorated.x()), double(decorated.y()), double(decorated.width()), double(decorated.height())};
        info.visibleGeometry = {double(content.x()), double(content.y()), double(content.width()), double(content.height())};
        info.borderSize = 8;
        info.rounding = 24;
        QImage image(decorated.size() * 2, QImage::Format_RGBA8888);
        image.fill(QColor(240, 20, 30, 128)); // external decoration/padding
        {
            QPainter painter(&image);
            painter.fillRect(QRect(QPoint(40, 40), contentSize * 2), QColor(34, 149, 98));
        }
        if (hdr) image = hyprcapture::ui::sdrToHdr(image);
        info.artifactFormat = hdr ? "rgba16f-linear-srgb" : "rgba8";
        info.artifactPath = writeArtifact(image).toStdString();
        info.artifactWidth = image.width(); info.artifactHeight = image.height();
        QVERIFY(!info.artifactPath.empty());
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        QVERIFY(!overlay.m_windowArtifacts.empty());
        auto& window = overlay.m_windowArtifacts.front();
        if (background == "real") {
            window.realBackground = QImage(window.image.size(), QImage::Format_RGBA8888);
            window.realBackground.fill(QColor(10, 20, 200));
            window.hdrRealBackground = hyprcapture::ui::sdrToHdr(window.realBackground);
        }
        const auto output = overlay.windowResultRenderer(window, hdr)();
        QVERIFY(!output.isNull());
        QCOMPARE(output.size(), (fullscreen ? content.size() : decorated.size()) * 2);
        QCOMPARE(overlay.windowFrameGeometry(window), fullscreen ? content : content.adjusted(-8, -8, 8, 8));
        if (fullscreen) {
            QCOMPARE(overlay.windowFrameRadii(window, false).max(), 0.0);
            for (const auto& corner : {output.rect().topLeft(), output.rect().topRight(), output.rect().bottomLeft(), output.rect().bottomRight()}) {
                QCOMPARE(output.pixelColor(corner).alpha(), 255);
                if (!hdr) QCOMPARE(output.pixelColor(corner), QColor(34, 149, 98));
                else QVERIFY(output.pixelColor(corner).greenF() > output.pixelColor(corner).redF());
            }
        } else {
            QVERIFY(overlay.windowFrameRadii(window, false).max() > 0);
            QCOMPARE(output.pixelColor(0, 0).alpha(), 128);
        }
    }

    void normalHdrInkNeverQueuesCompositionAndBaseStaysImmutable() {
        hyprcapture::CaptureDefaults defaults; defaults.mode=hyprcapture::CaptureMode::Fullscreen;
        defaults.screenshotFormat="heic";
        CaptureOverlay overlay(defaults,false,false,false,hdrSessionJson(defaults,true));
        overlay.beginInPlaceEdit(); QVERIFY(overlay.m_editor);
        overlay.invalidateHdrEditBase();
        QImage base(overlay.m_editor->resultImage().size(),QImage::Format_RGBA16FPx4_Premultiplied); base.fill(Qt::white);
        overlay.m_editHdrBase=base;
        auto desktop=std::make_unique<hyprcapture::ui::HdrBackdrop>(nullptr); desktop->setReadyForTest(true);
        overlay.m_hdrBackdrops.push_back({overlay.m_monitorArtifacts.front().logicalGeometry,std::move(desktop)});
        overlay.m_hdrEditBackdrop=std::make_unique<hyprcapture::ui::HdrBackdrop>(nullptr);
        overlay.m_hdrEditBackdrop->setReadyForTest(true);
        overlay.m_hdrEditCacheKey=base.cacheKey();
        overlay.m_editor->setHdrEnabled(true);
        const auto key=overlay.m_hdrEditCacheKey;
        overlay.m_hdrEditPreviewDirty=true; overlay.updateHdrEditBackdrop();
        QVERIFY(!overlay.m_hdrEditPreviewBusy);
        QVERIFY(overlay.m_editor->externalImagePresentation());
        QVERIFY(!overlay.m_editor->externalAnnotationPresentation());
        auto* canvas=overlay.m_editor->findChild<QWidget*>("annotationCanvas"); QVERIFY(canvas);
        auto* pen=overlay.m_editor->findChild<QToolButton*>("annotationTool5"); QVERIFY(pen); pen->click();
        QTest::mousePress(canvas,Qt::LeftButton,Qt::NoModifier,overlay.m_editor->canvasGeometry().center());
        for(int i=0;i<8;++i) {
            QTest::mouseMove(canvas,overlay.m_editor->canvasGeometry().center()+QPoint(i+1,i+1));
            overlay.updateHdrEditBackdrop();
            QVERIFY(!overlay.m_hdrEditPreviewBusy); QCOMPARE(overlay.m_hdrEditCacheKey,key);
            QVERIFY(!overlay.m_hdrEditCompositeBackdrop);
        }
        QTest::mouseRelease(canvas,Qt::LeftButton);
        QCOMPARE(overlay.m_editHdrBase,base);
        // Isolated HDR base generation can still be pending: Qt ink must remain
        // enabled, with a frozen native desktop or immediate SDR image below.
        overlay.m_editHdrBase={}; overlay.updateHdrEditPresentation();
        QVERIFY(!overlay.m_editor->externalAnnotationPresentation());
    }

    void nativeDesktopRetentionRequiresMatchingWindowContent() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Real;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.beginInPlaceEdit();
        overlay.m_selectedWindowIndex = 0;
        auto backdrop = std::make_unique<hyprcapture::ui::HdrBackdrop>(nullptr);
        backdrop->setReadyForTest(true);
        overlay.m_hdrBackdrops.push_back({overlay.m_monitorArtifacts.front().logicalGeometry, std::move(backdrop)});
        QVERIFY(overlay.canKeepHdrDesktopInEditor());
        overlay.m_windowBackground = nullptr; // use the frozen defaults without the selector
        for (auto background : {hyprcapture::WindowBackground::FollowSystem, hyprcapture::WindowBackground::Black}) {
            overlay.m_defaults.windowBackground = background;
            QVERIFY(!overlay.canKeepHdrDesktopInEditor());
        }
        overlay.m_defaults.windowBackground = hyprcapture::WindowBackground::Real;
        auto occluder = overlay.m_windowArtifacts.front();
        overlay.m_windowArtifacts.front().zIndex = 1;
        occluder.zIndex = 0;
        overlay.m_windowArtifacts.push_back(occluder);
        QVERIFY(!overlay.canKeepHdrDesktopInEditor());
        overlay.m_windowArtifacts.back().zIndex = 2;
        QVERIFY(overlay.canKeepHdrDesktopInEditor());
        overlay.m_mode = hyprcapture::CaptureMode::Region;
        QVERIFY(overlay.canKeepHdrDesktopInEditor());
        overlay.m_defaults.screenshotFormat = "heic";
        overlay.m_editor->setExternalImagePresentation(true);
        overlay.m_hdrBasePending = true;
        overlay.m_hdrBaseLatest = [] { return QImage{}; }; // failed composition
        overlay.startHdrEditBase();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrBasePending, 5000);
        QVERIFY(overlay.m_editHdrBase.isNull());
        QVERIFY(!overlay.canKeepHdrDesktopInEditor());
        QVERIFY(!overlay.m_editor->externalImagePresentation());
    }

    void hdrResizeCoalescesLatestSnapshot() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults, false));
        overlay.m_hasHdrScreen = true;
        overlay.m_monitorArtifacts.front().hdrImage = hyprcapture::ui::sdrToHdr(overlay.m_monitorArtifacts.front().image);
        overlay.m_dragStart = {20, 20}; overlay.m_dragEnd = {200, 200};
        overlay.beginInPlaceEdit();
        overlay.m_defaults.screenshotFormat = "heic";
        auto* pool = QThreadPool::globalInstance();
        pool->waitForDone();
        const int oldMax = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start(QRunnable::create([&] { entered.release(); release.acquire(); }));
        QVERIFY(entered.tryAcquire(1, 2000));
        const auto unblock = qScopeGuard([&] { release.release(); pool->waitForDone(); pool->setMaxThreadCount(oldMax); });
        overlay.queueHdrEditBase();
        const auto first = overlay.m_hdrBaseCancelled;
        for (int i = 0; i < 30; ++i) {
            overlay.m_dragEnd = {220 + i, 230 + i};
            overlay.queueHdrEditBase();
            QCOMPARE(overlay.m_hdrBaseCancelled, first); // no second submitted task
        }
        QVERIFY(first->load());
        QVERIFY(overlay.m_hdrBaseRunning && overlay.m_hdrBaseLatest);
        const auto expected = overlay.hdrResultRenderer()();
        QVERIFY(!expected.isNull());
        release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrBasePending, 5000);
        QCOMPARE(overlay.m_editHdrBase, expected);
        QVERIFY(!overlay.m_hdrBaseRunning && !overlay.m_hdrBaseLatest);
    }

    void deferredHdrExportFreezesInputAndOptions() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        defaults.save = false; defaults.clipboard = false;
        defaults.showThumbnail = false; defaults.screenshotNotification = false;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.beginInPlaceEdit();
        overlay.m_defaults.screenshotFormat = "heic";
        auto* pool = QThreadPool::globalInstance();
        pool->waitForDone();
        const int oldMax = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start(QRunnable::create([&] { entered.release(); release.acquire(); }));
        QVERIFY(entered.tryAcquire(1, 2000));
        const auto unblock = qScopeGuard([&] { release.release(); pool->waitForDone(); pool->setMaxThreadCount(oldMax); });
        overlay.m_hasHdrScreen = true;
        overlay.m_windowArtifacts.front().hdrImage = hyprcapture::ui::sdrToHdr(overlay.m_windowArtifacts.front().image);
        overlay.queueHdrEditBase();
        overlay.queueHdrEditBase(); // a latest snapshot is waiting behind the cancelled task
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.exportInPlaceImage();
        QVERIFY(overlay.m_hdrExportPending);
        QVERIFY(!overlay.m_editor->isEnabled());
        QVERIFY(!overlay.m_toolbar->isEnabled());
        const auto generation = overlay.m_hdrBaseGeneration;
        const auto image = overlay.m_editor->resultImage();
        overlay.refreshInPlaceImage();
        overlay.queueHdrEditBase();
        QCOMPARE(overlay.m_hdrBaseGeneration, generation);
        QVERIFY(overlay.m_hdrExportPending);
        QCOMPARE(overlay.m_editor->resultImage(), image);
        overlay.m_sdrButton->click(); // even a programmatic late signal is ignored
        QCOMPARE(overlay.m_defaults.screenshotFormat, std::string("heic"));
        release.release();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrExportPending, 5000);
        QVERIFY(!overlay.m_editedOutput.isNull());
        QVERIFY(!overlay.m_editedHdrOutput.isNull());
        QCOMPARE(overlay.m_editedOutput, image);
        // Let the output worker's queued callback run before scope destruction.
        QTRY_VERIFY_WITH_TIMEOUT(finishing.count() > 0, 5000);
    }

    void sdrEditorDoesNotBuildUnusedHdrBase() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.m_hasHdrScreen = true;
        overlay.m_windowArtifacts.front().hdrImage = hyprcapture::ui::sdrToHdr(overlay.m_windowArtifacts.front().image);
        overlay.beginInPlaceEdit();
        QVERIFY(overlay.m_editor && !overlay.m_editor->isHidden());
        QVERIFY(!overlay.m_hdrBasePending);
        QVERIFY(overlay.m_editHdrBase.isNull());
        overlay.m_defaults.screenshotFormat = "heic";
        overlay.queueHdrEditBase();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrBasePending, 5000);
        QVERIFY(!overlay.m_editHdrBase.isNull());
    }

    void hdrExportWaitsAndCloseDoesNotJoinBaseWorker() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        defaults.inPlaceEditToolbar = true;
        auto overlay = std::make_unique<CaptureOverlay>(defaults, false, false, false, sessionJson(defaults));
        auto* pool = QThreadPool::globalInstance();
        pool->waitForDone();
        const int oldMax = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start(QRunnable::create([&] { entered.release(); release.acquire(); }));
        QVERIFY(entered.tryAcquire(1, 2000));
        const auto unblock = qScopeGuard([&] { release.release(); pool->waitForDone(); pool->setMaxThreadCount(oldMax); });
        overlay->m_defaults.screenshotFormat = "heic";
        overlay->beginInPlaceEdit();
        overlay->m_defaults.screenshotFormat = "heic"; // test waiting independent of optional encoder
        overlay->exportInPlaceImage();
        QVERIFY(overlay->m_hdrExportPending);
        QVERIFY(!overlay->m_finishing);
        QVERIFY(overlay->m_editedOutput.isNull());
        const auto cancelled = overlay->m_hdrBaseCancelled;
        QElapsedTimer clock; clock.start(); overlay.reset();
        QVERIFY(clock.elapsed() < 100);
        QVERIFY(cancelled->load());
        release.release(); pool->waitForDone(); QCoreApplication::processEvents();
    }

    void hdrWindowCompositionPreservesNativeBackgroundAndWideGamut() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Real;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        auto& window = overlay.m_windowArtifacts.front();
        window.visibleGeometry = window.fullGeometry;
        window.rounding = {};
        overlay.m_selectedWindowIndex = 0;
        window.hdrImage = QImage(window.image.size(), QImage::Format_RGBA16FPx4);
        window.hdrRealBackground = QImage(window.image.size(), QImage::Format_RGBA16FPx4);
        for (int y=0; y<window.image.height(); ++y) {
            auto* fg = reinterpret_cast<qfloat16*>(window.hdrImage.scanLine(y));
            auto* bg = reinterpret_cast<qfloat16*>(window.hdrRealBackground.scanLine(y));
            for (int x=0; x<window.image.width(); ++x) {
                fg[x*4]=qfloat16(12.5F); fg[x*4+1]=qfloat16(-0.25F); fg[x*4+2]=qfloat16(3.0F);
                fg[x*4+3]=qfloat16(x<100?1.0F:x<200?0.0F:0.5F);
                bg[x*4]=qfloat16(20.0F); bg[x*4+1]=qfloat16(4.0F); bg[x*4+2]=qfloat16(3.0F); bg[x*4+3]=qfloat16(1.0F);
            }
        }
        window.image = hyprcapture::ui::hdrToSdr(window.hdrImage);
        window.realBackground = hyprcapture::ui::hdrToSdr(window.hdrRealBackground);
        const auto rendered = overlay.renderResultImage(true).convertToFormat(QImage::Format_RGBA16FPx4);
        QVERIFY(!rendered.isNull());
        const auto* row = reinterpret_cast<const qfloat16*>(rendered.constScanLine(100));
        QCOMPARE(float(row[50*4]),12.5F); QCOMPARE(float(row[50*4+1]),-0.25F);
        QCOMPARE(float(row[150*4]),20.0F); QCOMPARE(float(row[150*4+1]),4.0F);
        QCOMPARE(float(row[250*4]),16.25F); QCOMPARE(float(row[250*4+1]),1.875F);
        QCOMPARE(float(row[250*4+3]),1.0F);
    }

    void hdrEditorCompositionBenchmark() {
        if (!qEnvironmentVariableIsSet("HYPRCAPTURE_EDITOR_BENCHMARK")) QSKIP("Explicit diagnostic benchmark only");
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Real;
        defaults.inPlaceEditToolbar = true;
        const QRect geometry(100, 30, 1193, 828); // 2386x1656 at scale 2
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults, true, QSize(1440, 900), geometry));
        auto& window = overlay.m_windowArtifacts.front();
        window.hdrImage = hyprcapture::ui::sdrToHdr(window.image);
        window.realBackground = QImage(window.image.size(), QImage::Format_RGBA8888);
        window.realBackground.fill(QColor(17, 29, 53));
        window.hdrRealBackground = hyprcapture::ui::sdrToHdr(window.realBackground);
        window.realBackgroundAttempted = true;
        overlay.m_hasHdrScreen = true;
        overlay.m_defaults.screenshotFormat = "heic";
        overlay.m_selectedWindowIndex = 0;
        printf("trial,sdr_render_ms,hdr_render_ms,editor_begin_ms\n");
        for (int trial=0; trial<5; ++trial) {
            QElapsedTimer clock; clock.start();
            const auto sdr = overlay.renderResultImage(); const double sdrMs=clock.nsecsElapsed()/1e6;
            clock.restart(); const auto hdr = overlay.renderResultImage(true); const double hdrMs=clock.nsecsElapsed()/1e6;
            QVERIFY(!sdr.isNull() && !hdr.isNull());
            clock.restart(); overlay.beginInPlaceEdit(); const double beginMs=clock.nsecsElapsed()/1e6;
            printf("%d,%.3f,%.3f,%.3f\n",trial,sdrMs,hdrMs,beginMs);
            QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrBasePending, 5000);
            QCOMPARE(overlay.m_editHdrBase, hdr);
            overlay.leaveInPlaceEdit();
        }
    }

    void windowHighlightKeepsCornersDimmed() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        QVERIFY(!overlay.m_windowArtifacts.empty());
        auto& window = overlay.m_windowArtifacts.front();
        window.rounding = {24, 0, 18, 8};
        overlay.m_overlayOpacity = 1.0;
        overlay.m_toolbar->hide();
        QVERIFY(overlay.hoveredWindow() == &window);

        QImage pixels(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        overlay.render(&pixels);

        const QRect frame = overlay.globalToLocalRect(window.visibleGeometry);
        QCOMPARE(pixels.pixelColor(frame.center()), QColor(17, 29, 53));
        const QColor dimmed = pixels.pixelColor(frame.topLeft() - QPoint(10, 10));
        QVERIFY(dimmed.blue() < 53);
        QCOMPARE(pixels.pixelColor(frame.topLeft() + QPoint(2, 2)), dimmed);
        QCOMPARE(pixels.pixelColor(frame.topRight() + QPoint(-2, 2)), QColor(17, 29, 53));
        QCOMPARE(pixels.pixelColor(frame.bottomRight() - QPoint(2, 2)), dimmed);
        QCOMPARE(pixels.pixelColor(frame.bottomLeft() + QPoint(5, -5)), QColor(17, 29, 53));
    }

    void windowBackgroundMaskUsesCornerRadiiAndPower() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        QVERIFY(!overlay.m_windowArtifacts.empty());
        auto& window = overlay.m_windowArtifacts.front();
        overlay.m_selectedWindowIndex = 0;
        window.rounding = {50, 0, 25, 10};
        window.borderSize = 10;
        const auto geometry = window.visibleGeometry;
        const QImage frame(geometry.size(), QImage::Format_RGBA8888);
        const QRect pixels = frame.rect();

        const auto circular = overlay.scrollWindowBackground(frame, geometry);
        QVERIFY(!circular.isNull());
        QCOMPARE(circular.pixelColor(pixels.topLeft() + QPoint(10, 10)).alpha(), 0);
        QCOMPARE(circular.pixelColor(pixels.topRight() + QPoint(-2, 2)), QColor(Qt::white));
        QCOMPARE(circular.pixelColor(pixels.bottomRight() - QPoint(2, 2)).alpha(), 0);
        QCOMPARE(circular.pixelColor(pixels.bottomLeft() + QPoint(5, -5)), QColor(Qt::white));

        window.roundingPower = 4;
        const auto superellipse = overlay.scrollWindowBackground(frame, geometry);
        QCOMPARE(superellipse.pixelColor(pixels.topLeft() + QPoint(10, 10)), QColor(Qt::white));
        const auto bordered = overlay.windowFrameRadii(window, false);
        QCOMPARE(bordered.topLeft, 60.0);
        QCOMPARE(bordered.topRight, 0.0);
        QCOMPARE(bordered.bottomRight, 35.0);
        QCOMPARE(bordered.bottomLeft, 20.0);

        window.roundingPower = 1.5;
        const auto corrected = overlay.windowFrameRadii(window, false);
        const double correction = 5 * (std::sqrt(2.0) - 1.0);
        QCOMPARE(corrected.topLeft, 60.0 - correction);
        QCOMPARE(corrected.topRight, 0.0);
    }

    void hdrStartupWaitsForAllBackdropsAndRecoversAfterTimeout_data() {
        QTest::addColumn<bool>("timeout");
        QTest::newRow("all-ready-before-deadline") << false;
        QTest::newRow("late-replies-after-deadline") << true;
    }
    void hdrStartupWaitsForAllBackdropsAndRecoversAfterTimeout() {
        QFETCH(bool, timeout);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        // Inject stalled protocol/GPU state into a real overlay. Native surface
        // readiness is controllable offscreen; no driver or sleep is required.
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults, false));
        auto& first = overlay.m_monitorArtifacts.front();
        first.hdrActive = true;
        first.logicalGeometry.setWidth(400);
        first.hdrImage = hyprcapture::ui::sdrToHdr(first.image);
        first.hdrUpload = hyprcapture::ui::HdrUpload::pendingForTest(first.hdrImage);
        auto second = first;
        second.logicalGeometry.moveLeft(400);
        overlay.m_monitorArtifacts.push_back(second);
        overlay.m_hasHdrScreen = true;
        overlay.m_hdrStartupWaiting = true;
        auto firstSurface = std::make_unique<hyprcapture::ui::HdrBackdrop>(nullptr);
        auto secondSurface = std::make_unique<hyprcapture::ui::HdrBackdrop>(nullptr);
        auto* firstReady = firstSurface.get();
        auto* secondReady = secondSurface.get();
        overlay.m_hdrBackdrops.push_back({overlay.m_monitorArtifacts[0].logicalGeometry, std::move(firstSurface), true});
        overlay.m_hdrBackdrops.push_back({second.logicalGeometry, std::move(secondSurface), true});
        overlay.m_toolbar->hide();
        overlay.show();
        overlay.m_hdrStartupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        const auto parentPixels = [&] {
            QImage image(overlay.size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            overlay.render(&painter); // includes child controls
            return image;
        };
        auto transparent = parentPixels();
        for (int y = 0; y < transparent.height(); ++y)
            for (int x = 0; x < transparent.width(); ++x)
                QCOMPARE(transparent.pixelColor(x, y).alpha(), 0);
        QVERIFY(!overlay.property("hdrFirstParentFrame").toBool());
        QVERIFY(overlay.m_hdrStartupTimer && overlay.m_hdrStartupTimer->isActive());
        firstReady->setReadyForTest(true);
        QVERIFY(overlay.hdrStartupBlocked()); // one monitor still pending
        QVERIFY(overlay.m_toolbar->isHidden());
        if (timeout) {
            overlay.m_hdrStartupDeadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
            const auto fallback = parentPixels();
            QVERIFY(!overlay.m_hdrStartupWaiting);
            QCOMPARE(overlay.property("hdrFirstFrameMode").toString(), QString("deadline_fallback"));
            // Unready monitor paints the frozen SDR desktop only after timeout.
            QVERIFY(fallback.pixelColor(600, 100).blue() > 0);
        }
        secondReady->setReadyForTest(true);
        const auto hdrParent = parentPixels();
        QVERIFY(!overlay.m_hdrStartupWaiting);
        QVERIFY(!overlay.m_hdrStartupTimer->isActive());
        QVERIFY(overlay.m_toolbar->isVisible());
        QVERIFY(overlay.hasHdrBackdrop(overlay.m_monitorArtifacts[1]));
        // Late HDR readiness also removes SDR desktop pixels from the parent.
        QCOMPARE(hdrParent.pixelColor(600, 100).blue(), 0);
        if (!timeout) QCOMPARE(overlay.property("hdrFirstFrameMode").toString(), QString("hdr"));
        QVERIFY(overlay.property("hdrFirstParentFrame").toBool());
        overlay.m_monitorArtifacts[0].hdrUpload->failForTest();
    }
    void sdrStartupDoesNotWaitOrRequestNativeHdr() {
        const auto nativeBefore = hyprcapture::ui::HdrBackdrop::globalsRequestsForTest();
        const auto gpuBefore = hyprcapture::ui::HdrUpload::rendererStartedForTest();
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, hdrSessionJson(defaults, false));
        overlay.show();
        const auto pixels = overlay.grab().toImage();
        QVERIFY(pixels.pixelColor(400, 100).alpha() > 0);
        QVERIFY(!overlay.m_hdrStartupWaiting);
        QVERIFY(!overlay.m_hdrStartupTimer);
        QVERIFY(overlay.m_hdrBackdrops.empty());
        QCOMPARE(hyprcapture::ui::HdrBackdrop::globalsRequestsForTest(), nativeBefore);
        QCOMPARE(hyprcapture::ui::HdrUpload::rendererStartedForTest(), gpuBefore);
    }
    void hdrStartupGateIsEnabledFromSessionAndScopedToOutput() {
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, hdrSessionJson(defaults, true));
        QVERIFY(overlay.m_hdrStartupWaiting);
        QVERIFY(overlay.m_toolbar->isHidden());
        CaptureOverlay sdrPeer(overlay, QRect(1000, 0, 800, 600), false);
        QVERIFY(!sdrPeer.m_hdrStartupWaiting); // HDR output lies outside peer
        CaptureOverlay hdrPeer(overlay, overlay.m_overlayLogicalGeometry, false);
        QVERIFY(hdrPeer.m_hdrStartupWaiting);
    }
    void hdrStartupTimerReleasesStalledUpload() {
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, false, false, false, hdrSessionJson(defaults, true));
        auto stalled = hyprcapture::ui::HdrUpload::pendingForTest(overlay.m_monitorArtifacts.front().hdrImage);
        overlay.m_monitorArtifacts.front().hdrUpload = stalled;
        QElapsedTimer elapsed;
        elapsed.start();
        overlay.show();
        QVERIFY(overlay.m_hdrStartupWaiting);
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrStartupWaiting, 500);
        QVERIFY(elapsed.elapsed() >= 90 && elapsed.elapsed() < 400);
        QCOMPARE(overlay.property("hdrFirstFrameMode").toString(), QString("deadline_fallback"));
        QVERIFY(!overlay.m_hdrStartupTimer->isActive());
        QVERIFY(overlay.m_hdrBackdrops.front().pqQueued);
        stalled->failForTest();
    }
    void quickHdrSessionDoesNotPrewarmOrWait() {
        const auto globals = hyprcapture::ui::HdrBackdrop::globalsRequestsForTest();
        const auto gpu = hyprcapture::ui::HdrUpload::rendererStartedForTest();
        hyprcapture::CaptureDefaults defaults;
        CaptureOverlay overlay(defaults, true, false, false, hdrSessionJson(defaults, true));
        QVERIFY(!overlay.m_hdrStartupWaiting);
        QVERIFY(!overlay.m_hdrStartupTimer);
        QCOMPARE(hyprcapture::ui::HdrBackdrop::globalsRequestsForTest(), globals);
        QCOMPARE(hyprcapture::ui::HdrUpload::rendererStartedForTest(), gpu);
    }
    void hdrCloseBeforeDriverCompletes() {
        hyprcapture::CaptureDefaults defaults;
        auto overlay=std::make_unique<CaptureOverlay>(defaults,false,false,false,sessionJson(defaults));
        QVERIFY(!overlay->m_monitorArtifacts.empty());
        auto pending=hyprcapture::ui::HdrUpload::pendingForTest(overlay->m_monitorArtifacts.front().image);
        overlay->m_monitorArtifacts.front().hdrUpload=pending;
        QElapsedTimer elapsed;elapsed.start();overlay.reset();
        QVERIFY(elapsed.elapsed()<100);
        pending->failForTest(); // late completion holds no widgets or artifact files
        QCoreApplication::processEvents();
        QCOMPARE(pending->state(),hyprcapture::ui::HdrUpload::State::Failed);
    }
    void hdrStartupSurvivesCloseDuringConversion() {
        const QString timingPath = hyprcapture::ui::runtimeFile("hdr-startup-timing", ".log");
        QFile timing(timingPath);
        QVERIFY(timing.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(timing.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        timing.close();
        const auto previousTiming = qgetenv("HYPRCAPTURE_TIMING_FILE");
        qputenv("HYPRCAPTURE_TIMING_FILE", timingPath.toUtf8());
        const auto resetTiming = qScopeGuard([&] {
            if (previousTiming.isNull()) qunsetenv("HYPRCAPTURE_TIMING_FILE");
            else qputenv("HYPRCAPTURE_TIMING_FILE", previousTiming);
            QFile::remove(timingPath);
        });

        // Hold the worker so first paint and destruction must finish before
        // conversion can even start. The conversion then uses unlinked mapped
        // pixels after the overlay is gone, and its queued result is discarded.
        auto* pool = QThreadPool::globalInstance();
        pool->waitForDone();
        const int previousThreads = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore entered, release;
        pool->start(QRunnable::create([&] { entered.release(); release.acquire(); }));
        const auto resetPool = qScopeGuard([&] {
            release.release();
            pool->waitForDone();
            pool->setMaxThreadCount(previousThreads);
        });
        QVERIFY(entered.tryAcquire(1, 5000));
        hyprcapture::CaptureDefaults defaults;
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, false).toStdString());
        QVERIFY(session);
        auto& monitor = session->monitors.front();
        const QString path = hyprcapture::ui::runtimeFile("hdr-startup", ".rgba");
        QImage linear(64, 64, QImage::Format_RGBA16FPx4);
        linear.fill(Qt::white);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QCOMPARE(file.write(reinterpret_cast<const char*>(linear.constBits()), linear.sizeInBytes()), linear.sizeInBytes());
        file.close();
        monitor.artifactPath = path.toStdString();
        monitor.artifactWidth = linear.width(); monitor.artifactHeight = linear.height();
        monitor.artifactFormat = "rgba16f-linear-srgb";
        monitor.hdrActive = true;
        {
            CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
            QVERIFY(!QFile::exists(path));
            overlay.m_monitorArtifacts.front().hdrUpload = hyprcapture::ui::HdrUpload::pendingForTest(overlay.m_monitorArtifacts.front().hdrImage);
            overlay.m_monitorArtifacts.front().hdrUpload->failForTest();
            overlay.show();
            QTRY_VERIFY(overlay.windowHandle() && overlay.windowHandle()->isExposed());
            overlay.repaint();
            QVERIFY(timing.open(QIODevice::ReadOnly));
            const auto before = timing.readAll();
            timing.close();
            QVERIFY(before.contains("overlay.first_paint"));
            QVERIFY(!before.contains("overlay.hdr_backdrop_convert"));
        }
        release.release();
        QVERIFY(pool->waitForDone(5000));
        QCoreApplication::processEvents();
        QVERIFY(timing.open(QIODevice::ReadOnly));
        QVERIFY(timing.readAll().contains("overlay.hdr_backdrop_convert"));
    }

    void dynamicRangeControl() {
        for (bool hasHdrScreen : {false, true}) {
            for (bool visible : {false, true}) {
                for (bool defaultHdr : {false, true}) {
                    hyprcapture::CaptureDefaults defaults;
                    defaults.showHdrControl = visible;
                    defaults.screenshotFormat = defaultHdr ? "heic" : "png";
                    auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, false).toStdString());
                    QVERIFY(session);
                    session->monitors.front().hdrCapable = true; // Capability alone must not enable HDR.
                    // The focused/captured screen is SDR. An unfocused HDR
                    // screen with no artifact must still enable the control.
                    if (hasHdrScreen) {
                        hyprcapture::MonitorInfo other;
                        other.name = "unfocused-HDR";
                        other.logicalGeometry = {800,0,800,600};
                        other.hdrCapable = true;
                        other.hdrActive = true;
                        session->monitors.push_back(other);
                    }
                    CaptureOverlay overlay(defaults,false,false,false,QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
                    overlay.show();
                    QCoreApplication::processEvents();
                    auto* control = overlay.findChild<QWidget*>("dynamicRangeControl");
                    auto* sdr = overlay.findChild<QPushButton*>("screenshotSdr");
                    auto* hdr = overlay.findChild<QPushButton*>("screenshotHdr");
                    QVERIFY(control && sdr && hdr);
                    QCOMPARE(sdr->text(),QString("SDR")); QCOMPARE(hdr->text(),QString("HDR"));
                    QCOMPARE(control->isVisible(),visible && hasHdrScreen);
                    const bool available = hasHdrScreen && hyprcapture::ui::hdrHeicAvailable();
                    QCOMPARE(control->isEnabled(),available);
                    QCOMPARE(hdr->isChecked(),available && defaultHdr);
                    QCOMPARE(sdr->isChecked(),!available || !defaultHdr);
                    if (available && visible) {
                        QTest::mouseClick(hdr,Qt::LeftButton);
                        QVERIFY(hdr->isChecked() && !sdr->isChecked());
                        QTest::mouseClick(sdr,Qt::LeftButton);
                        QVERIFY(sdr->isChecked() && !hdr->isChecked());
                    }
                    overlay.hide();
                }
            }
        }
    }

    void hdrArtifactPreviewAndEditing_data() {
        QTest::addColumn<bool>("both");
        QTest::addColumn<bool>("save");
        QTest::addColumn<QString>("clipboardFormat");
        QTest::addColumn<QString>("dragFormat");
        QTest::newRow("heic-only") << false << true << QString("heic") << QString("heic");
        QTest::newRow("both-sdr-clipboard") << true << true << QString("sdr") << QString("sdr");
        QTest::newRow("heic-clipboard-no-save") << false << false << QString("heic") << QString("heic");
        QTest::newRow("private-sdr-drag") << false << true << QString("heic") << QString("sdr");
    }
    void hdrArtifactPreviewAndEditing() {
        QFETCH(bool, both); QFETCH(bool, save); QFETCH(QString, clipboardFormat); QFETCH(QString, dragFormat);
        if (!hyprcapture::ui::hdrHeicAvailable()) QSKIP("HEIC encoder unavailable");
        const QString copied = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(copied);
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Fullscreen;
        defaults.fullscreenScope = hyprcapture::FullscreenScope::Current;
        defaults.inPlaceEditToolbar = true;
        defaults.clipboard = true; defaults.save = save;
        defaults.hdrSaveSdr = both; defaults.hdrClipboardFormat = clipboardFormat.toStdString();
        defaults.showThumbnail = true;
        defaults.hdrDragFormat = dragFormat.toStdString();
        const QString thumbnail = output.filePath("thumbnail-preview");
        qputenv("HYPRCAPTURE_TEST_THUMBNAIL", thumbnail.toUtf8());
        const auto resetThumbnail = qScopeGuard([] { qunsetenv("HYPRCAPTURE_TEST_THUMBNAIL"); });
        defaults.screenshotFormat = hyprcapture::ui::hdrHeicAvailable() ? "heic" : "png";
        defaults.saveDir = output.path().toStdString();
        QImage linear(QSize(kLogicalWidth, kLogicalHeight) * 2, QImage::Format_RGBA16FPx4);
        for (int y = 0; y < linear.height(); ++y) {
            auto* row = reinterpret_cast<qfloat16*>(linear.scanLine(y));
            for (int x = 0; x < linear.width(); ++x) {
                const float v = x < linear.width() / 2 ? 0.18F * 203 / 80 : 1000.0F / 80;
                for (int c = 0; c < 3; ++c) row[x * 4 + c] = qfloat16(v);
                row[x * 4 + 3] = qfloat16(1.0F);
            }
        }
        const QString path = hyprcapture::ui::runtimeFile("hdr-ui-test", ".rgba");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        QCOMPARE(file.write(reinterpret_cast<const char*>(linear.constBits()), linear.sizeInBytes()), linear.sizeInBytes());
        file.close();
        hyprcapture::CaptureSession session;
        session.id = "hdr-ui-test"; session.defaults = defaults;
        hyprcapture::MonitorInfo monitor;
        monitor.name = "HDR"; monitor.focused = true; monitor.hdrCapable = true; monitor.hdrActive = true;
        monitor.logicalGeometry = {0, 0, kLogicalWidth, kLogicalHeight}; monitor.scale = 2;
        monitor.artifactFormat = "rgba16f-linear-srgb"; monitor.artifactReferenceNits = 203;
        monitor.artifactPath = path.toStdString(); monitor.artifactWidth = linear.width(); monitor.artifactHeight = linear.height();
        session.monitors.push_back(monitor);
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(session)));
        QVERIFY(!QFile::exists(path)); // mapped float pixels must survive unlink
        overlay.show();
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.m_hdrStartupWaiting, 500);
        auto* full = modeButton(overlay, "fullscreen");
        QVERIFY(full);
        QTest::mouseClick(full, Qt::LeftButton);
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QTRY_VERIFY(editor && editor->isVisible());
        QCOMPARE(editor->hdrEnabled(), defaults.screenshotFormat == "heic");
        if (defaults.screenshotFormat == "heic") {
            auto* sdr = overlay.findChild<QPushButton*>("screenshotSdr");
            auto* hdr = overlay.findChild<QPushButton*>("screenshotHdr");
            QVERIFY(sdr && hdr);
            sdr->click();
            QVERIFY(!editor->hdrEnabled());
            hdr->click();
            QVERIFY(editor->hdrEnabled());
        }
        const auto result = editor->resultImage();
        QCOMPARE(result.size(), linear.size());
        const auto expected = hyprcapture::ui::hdrToSdr(linear);
        QCOMPARE(result.pixelColor(100, 100), expected.pixelColor(100, 100));
        QCOMPARE(result.pixelColor(1500, 100), expected.pixelColor(1500, 100));
        const auto untouched = editor->resultImageOn(linear).convertToFormat(QImage::Format_RGBA16FPx4);
        QCOMPARE(float(reinterpret_cast<const qfloat16*>(untouched.constScanLine(100))[1500 * 4]), 12.5F);
        QVERIFY(QMetaObject::invokeMethod(editor, "confirmRequested", Qt::DirectConnection));
        if (save) {
            QTRY_VERIFY_WITH_TIMEOUT(!QDir(output.path()).entryList({"*.heic"}, QDir::Files).isEmpty(), 15000);
            const auto files = QDir(output.path()).entryList({"*.heic"}, QDir::Files);
            QCOMPARE(files.size(), 1);
            QFile heic(QDir(output.path()).filePath(files.front()));
            QVERIFY(heic.open(QIODevice::ReadOnly));
            QTRY_VERIFY_WITH_TIMEOUT(heic.size() > 100, 15000);
            const auto signature = heic.read(12);
            QCOMPARE(signature.mid(4, 4), QByteArray("ftyp"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(copied).size() > 100, 15000);
        QFile clip(copied); QVERIFY(clip.open(QIODevice::ReadOnly));
        const QByteArray header = clip.read(12);
        if (clipboardFormat == "heic") QCOMPARE(header.mid(4,4), QByteArray("ftyp"));
        else QVERIFY(header.startsWith(QByteArray::fromHex("89504e47")));
        QFile hdrAck(thumbnail + ".hdr");
        QTRY_VERIFY_WITH_TIMEOUT(hdrAck.size() > 0, 5000);
        QVERIFY(hdrAck.open(QIODevice::ReadOnly));
        QVERIFY(hdrAck.readAll().toFloat() >= 12.4F); // no clipping to an SDR preview
        QFile dragArgs(thumbnail + ".drag");
        // The mock creates the file before writing the SDR drag path.
        QTRY_VERIFY_WITH_TIMEOUT(dragArgs.exists() && (dragFormat != "sdr" || dragArgs.size() > 0), 5000);
        QVERIFY(dragArgs.open(QIODevice::ReadOnly));
        const QString dragPath = QString::fromUtf8(dragArgs.readAll());
        if (dragFormat == "sdr") {
            QVERIFY(dragPath.endsWith(".png"));
            QVERIFY(!QImage(dragPath).isNull());
            if (!both) { QVERIFY(hyprcapture::ui::isPrivateRuntimePath(dragPath)); QFile::remove(dragPath); }
        } else QVERIFY(dragPath.isEmpty());
        QCOMPARE(QDir(output.path()).entryList({"*.png"}, QDir::Files).size(), both && save ? 1 : 0);
        QCOMPARE(QDir(output.path()).entryList({"*.heic"}, QDir::Files).size(), save ? 1 : 0);

    }

    void rawRowsRemainOwnedAfterArtifactCleanup_data() {
        QTest::addColumn<bool>("topDown");
        QTest::newRow("top-down") << true;
        QTest::newRow("bottom-up") << false;
    }

    void rawRowsRemainOwnedAfterArtifactCleanup() {
        QFETCH(bool, topDown);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        QImage expected(QSize(kLogicalWidth, kLogicalHeight) * 2, QImage::Format_RGBA8888);
        for (int y = 0; y < expected.height(); ++y)
            for (int x = 0; x < expected.width(); ++x)
                expected.setPixelColor(x, y, QColor(x % 251, y % 253, (x + y) % 255));
        const QString path = writeArtifact(topDown ? expected : expected.flipped(Qt::Vertical));
        QVERIFY(!path.isEmpty());
        hyprcapture::CaptureSession session;
        session.id = "raw-row-ownership-test";
        session.defaults = defaults;
        hyprcapture::MonitorInfo monitor;
        monitor.logicalGeometry = {0, 0, kLogicalWidth, kLogicalHeight};
        monitor.scale = 2;
        monitor.artifactPath = path.toStdString();
        monitor.artifactWidth = expected.width();
        monitor.artifactHeight = expected.height();
        monitor.artifactTopDown = topDown;
        session.monitors.push_back(monitor);
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(session)));
        QVERIFY(!QFile::exists(path));
        QCOMPARE(overlay.property("overlayOpacity").toDouble(), 1.0);
        overlay.show();
        QTest::qWait(30);
        selectRegion(overlay, QPoint(200, 180), QPoint(349, 279));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor && editor->isVisible());
        expected.setColorSpace(QColorSpace::SRgb);
        QCOMPARE(editor->resultImage().convertToFormat(QImage::Format_RGBA8888), expected.copy(QRect(400, 360, 300, 200)));
    }

    void windowBackgroundRetainsNativeImageAndAnnotations() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.confirmBeforeCapture = true;
        defaults.saveDir = output.path().toStdString();
        defaults.screenshotNotification = false;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());

        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        QApplication::clipboard()->setText(QStringLiteral("clipboard-before-editor"));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        QVERIFY(overlay.isVisible());
        verifyEditorToolbarCluster(overlay, *editor);
        auto* confirm = editor->findChild<QAbstractButton*>(QStringLiteral("annotationConfirm"));
        auto* cancel = editor->findChild<QAbstractButton*>(QStringLiteral("annotationCancel"));
        auto* previousCancel = overlay.findChild<QAbstractButton*>(QStringLiteral("captureCancel"));
        QVERIFY(confirm && confirm->isVisible());
        QVERIFY(cancel && cancel->isVisible());
        auto* manualSave = editor->findChild<QAbstractButton*>(QStringLiteral("annotationSave"));
        QVERIFY(manualSave && !manualSave->isVisible()); // Capture already saves.
        QVERIFY(previousCancel && !previousCancel->isVisible());
        for (const char* oldOutput : {"annotationCopy", "annotationPin"}) {
            auto* button = editor->findChild<QAbstractButton*>(QString::fromLatin1(oldOutput));
            QVERIFY(!button || !button->isVisible());
        }
        QCOMPARE(finishing.count(), 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-editor"));
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());

        const QImage transparent = editor->resultImage();
        QCOMPARE(transparent.size(), kWindowPixels);
        QCOMPARE(transparent.pixelColor(8, 8).alpha(), 0);
        QCOMPARE(transparent.pixelColor(50, 40).alpha(), 128);
        QCOMPARE(transparent.pixelColor(200, 100), QColor(34, 149, 98));

        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        auto* pen = editor->findChild<QToolButton*>(QStringLiteral("annotationTool5"));
        QVERIFY(canvas);
        QVERIFY(pen);
        if (qEnvironmentVariable("HYPRCAPTURE_TEST_LANGUAGE") == QStringLiteral("zh_CN")) {
            QCOMPARE(hyprcapture::ui::activeUiLanguage(), QStringLiteral("zh_CN"));
            QCOMPARE(pen->accessibleName(), QStringLiteral("画笔"));
            auto* windowMode = modeButton(overlay, QStringLiteral("window"));
            QVERIFY(windowMode);
            QCOMPARE(windowMode->accessibleName(), QStringLiteral("窗口"));
        }
        QTest::mouseClick(pen, Qt::LeftButton);
        const QRect display = editor->canvasGeometry();
        QVERIFY(display.isValid());
        const auto canvasPoint = [&](const QPoint& imagePoint) {
            const QPoint inEditor(display.x() + imagePoint.x() * display.width() / kWindowPixels.width(),
                                  display.y() + imagePoint.y() * display.height() / kWindowPixels.height());
            return canvas->mapFrom(editor, inEditor);
        };
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, canvasPoint(QPoint(120, 90)));
        QTest::mouseMove(canvas, canvasPoint(QPoint(260, 140)));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, canvasPoint(QPoint(260, 140)));
        const QImage annotated = editor->resultImage();
        QVERIFY(annotated.copy(kOpaquePatch) != transparent.copy(kOpaquePatch));

        QVERIFY(chooseBackground(overlay, QStringLiteral("white")));
        const QImage white = editor->resultImage();
        QCOMPARE(white.size(), kWindowPixels);
        QCOMPARE(white.pixelColor(8, 8), QColor(Qt::white));
        QCOMPARE(white.copy(kOpaquePatch), annotated.copy(kOpaquePatch));
        QVERIFY(chooseBackground(overlay, QStringLiteral("transparent")));
        QCOMPARE(editor->resultImage(), annotated);
        editor->undo();
        QCOMPARE(editor->resultImage(), transparent);
        editor->redo();
        QCOMPARE(editor->resultImage(), annotated);
        auto* sameMode = modeButton(overlay, QStringLiteral("window"));
        QVERIFY(sameMode);
        QTest::mouseClick(sameMode, Qt::LeftButton);
        QVERIFY(editor->isVisible());
        QCOMPARE(editor->resultImage(), annotated);
        const QString screenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            QTest::qWait(30);
            QVERIFY(overlay.grab().save(screenshot));
        }
        QCOMPARE(finishing.count(), 0);
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-editor"));
    }

    void transparentClientKeepsRealBackground_data() {
        QTest::addColumn<bool>("fusion");
        QTest::addColumn<bool>("linear");
        QTest::newRow("window-sdr") << false << false;
        QTest::newRow("fusion-sdr") << true << false;
        QTest::newRow("window-linear") << false << true;
        QTest::newRow("fusion-linear") << true << true;
    }
    void transparentClientKeepsRealBackground() {
        // Issue #34: a terminal with background-opacity 0 is alpha 0 nearly
        // everywhere, including its bottom rows. The independent real
        // background must show through, not the monitor snapshot.
        QFETCH(bool, fusion);
        QFETCH(bool, linear);
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = fusion ? hyprcapture::CaptureMode::Region : hyprcapture::CaptureMode::Window;
        defaults.fushionMode = fusion;
        defaults.windowBackground = hyprcapture::WindowBackground::Real;
        defaults.inPlaceEditToolbar = true;
        defaults.save = true;
        defaults.saveDir = output.path().toStdString();
        defaults.clipboard = false;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults).toStdString());
        QVERIFY(session);
        auto& window = session->windows.front();
        QImage terminal(kWindowPixels, QImage::Format_RGBA8888);
        terminal.fill(Qt::transparent);
        const QRect glyphs(16, 16, 60, 12);
        QPainter(&terminal).fillRect(glyphs, QColor(230, 230, 230));
        QImage background(kWindowPixels, QImage::Format_RGBA8888);
        background.fill(QColor(19, 63, 117));
        const auto artifact = [&](const QImage& image) { return writeArtifact(linear ? hyprcapture::ui::sdrToHdr(image, 80) : image).toStdString(); };
        QFile::remove(QString::fromStdString(window.artifactPath));
        window.artifactPath = artifact(terminal);
        window.realBackgroundPath = artifact(background);
        window.realBackgroundWidth = background.width();
        window.realBackgroundHeight = background.height();
        if (linear) {
            window.artifactFormat = "rgba16f-linear-srgb";
            window.artifactReferenceNits = 80;
        }
        QVERIFY(!window.artifactPath.empty() && !window.realBackgroundPath.empty());
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        overlay.show(); QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        QVERIFY(overlay.m_mode == hyprcapture::CaptureMode::Window);
        const auto result = editor->resultImage();
        QCOMPARE(result.size(), kWindowPixels);
        for (const QPoint point : {QPoint(200, 120), QPoint(200, 230), QPoint(8, 232)})
            QCOMPARE(result.pixelColor(point), QColor(19, 63, 117));
        QCOMPARE(result.pixelColor(glyphs.center()), QColor(230, 230, 230));
        QCOMPARE(overlay.renderResultImage(), result);
        QVERIFY(QMetaObject::invokeMethod(editor, "confirmRequested", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(!QDir(output.path()).entryList({"*.png"}, QDir::Files).isEmpty(), 5000);
        const auto saved = output.filePath(QDir(output.path()).entryList({"*.png"}, QDir::Files).front());
        QTRY_COMPARE_WITH_TIMEOUT(QImage(saved).convertToFormat(result.format()), result, 5000);
    }

    void missingWindowTailSamplesDesktopAtNativeScale() {
        // The monitor snapshot is stored at native resolution; the repaired
        // tail must come from beneath the window, not from logical offsets.
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.fushionMode = false;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults).toStdString());
        QVERIFY(session);
        auto& monitor = session->monitors.front();
        QImage desktop(QSize(kLogicalWidth, kLogicalHeight) * 2, QImage::Format_RGBA8888);
        desktop.fill(QColor(17, 29, 53));
        QPainter(&desktop).fillRect(QRect(QPoint(100, 100) * 2, kWindowPixels), QColor(200, 120, 40));
        QFile::remove(QString::fromStdString(monitor.artifactPath));
        monitor.artifactPath = writeArtifact(desktop).toStdString();
        auto& window = session->windows.front();
        QImage clipped(kWindowPixels, QImage::Format_RGBA8888);
        clipped.fill(Qt::transparent);
        QPainter(&clipped).fillRect(QRect(0, 0, kWindowPixels.width(), 200), QColor(34, 149, 98));
        QFile::remove(QString::fromStdString(window.artifactPath));
        window.artifactPath = writeArtifact(clipped).toStdString();
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        overlay.show(); QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        const auto result = overlay.renderResultImage();
        QCOMPARE(result.pixelColor(200, 100), QColor(34, 149, 98));
        for (const QPoint point : {QPoint(20, 205), QPoint(200, 230), QPoint(380, 236)})
            QCOMPARE(result.pixelColor(point), QColor(200, 120, 40));
    }

    void realBackgroundIsHydratedWithoutReplacingForeground() {
        QTemporaryDir commands;
        QVERIFY(commands.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        const QString initial = sessionJson(defaults);
        auto response = hyprcapture::decodeSessionJson(initial.toStdString());
        QVERIFY(response.has_value());
        response->monitors.clear();
        QImage changedForeground(kWindowPixels, QImage::Format_RGBA8888);
        changedForeground.fill(Qt::magenta);
        QImage background(kWindowPixels, QImage::Format_RGBA8888);
        background.fill(QColor(19, 63, 117));
        auto& window = response->windows.front();
        window.artifactPath = writeArtifact(changedForeground).toStdString();
        window.realBackgroundPath = writeArtifact(background).toStdString();
        window.realBackgroundWidth = background.width();
        window.realBackgroundHeight = background.height();
        QFile responseFile(QDir::homePath() + "/.nix-profile/bin/response.json");
        QVERIFY(responseFile.open(QIODevice::WriteOnly));
        const auto bytes = hyprcapture::encodeSessionJson(*response);
        responseFile.write(bytes.data(), bytes.size()); responseFile.close();
        QFile hyprctl(QDir::homePath() + "/.nix-profile/bin/hyprctl");
        const auto removeStub = qScopeGuard([&] { hyprctl.remove(); responseFile.remove(); });
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/usr/bin/python3\nimport json,pathlib,sys\n"
                      "expr=sys.argv[-1]\n"
                      "if 'window_capture(' in expr:\n"
                      " p=pathlib.Path(json.loads(expr.split('(',1)[1][:-1]))\n"
                      " p.write_bytes(pathlib.Path(__file__).with_name('response.json').read_bytes())\n"
                      "print('ok')\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        CaptureOverlay overlay(defaults, false, false, false, initial);
        overlay.show(); QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150,150));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        const auto original = editor->resultImage();
        QVERIFY(chooseBackground(overlay, "real"));
        const auto composed = editor->resultImage();
        QCOMPARE(composed.pixelColor(8,8), QColor(19,63,117));
        QCOMPARE(composed.copy(kOpaquePatch), original.copy(kOpaquePatch));
        QVERIFY(chooseBackground(overlay, "transparent"));
        QCOMPARE(editor->resultImage(), original);
    }

    void windowEditorMaskExcludesRoundedCorners_data() {
        QTest::addColumn<bool>("stage");
        QTest::newRow("desktop") << false;
        QTest::newRow("stage") << true;
    }
    void windowEditorMaskExcludesRoundedCorners() {
        QFETCH(bool, stage);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.fushionMode = false;
        defaults.inPlaceEditToolbar = true;
        const QRect window(100,100,200,120);
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, true, QSize(800,600), window,
                                                                 stage ? QRect(100,100,100,60) : QRect{}).toStdString());
        QVERIFY(session);
        session->windows.front().rounding = 40;
        session->windows.front().selectionRounding = 20;
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, stage ? QPoint(150,130) : window.center());
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QTRY_VERIFY(editor && editor->isVisible());
        const QRect canvas(400,300,300,180);
        editor->setImageDisplayRect(canvas);
        QImage parent(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        parent.fill(Qt::transparent);
        QPainter painter(&parent);
        overlay.render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
        painter.end();
        QCOMPARE(parent.pixelColor(canvas.center()), QColor(17,29,53));
        // Native radius 40 becomes 60 on this canvas, regardless of Stage's
        // thumbnail radius. These pixels lie outside/inside that curved edge.
        QVERIFY(parent.pixelColor(canvas.topLeft() + QPoint(10,10)).blue() < 53);
        QCOMPARE(parent.pixelColor(canvas.topLeft() + QPoint(45,20)), QColor(17,29,53));
        QVERIFY(parent.pixelColor(canvas.bottomRight() - QPoint(10,10)).blue() < 53);
    }

    void editorMaskFollowsCanvasBeforeHdrSurfaceIsReady() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show();
        QTest::qWait(30);
        selectRegion(overlay, QPoint(200,180), QPoint(349,279));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor && editor->isVisible());
        editor->setImageDisplayRect(QRect(600,400,150,100));
        QImage parent(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        parent.fill(Qt::transparent);
        QPainter painter(&parent);
        // Exclude the opaque SDR editor child: this is the mask over native HDR.
        overlay.render(&painter, QPoint(), QRegion(), QWidget::DrawWindowBackground);
        painter.end();
        QCOMPARE(parent.pixelColor(650,450), QColor(17,29,53));
        QVERIFY(parent.pixelColor(550,450).blue() < 53);
        QVERIFY(parent.pixelColor(250,220).blue() < 53);
    }

    void regionEditorResizesEveryEdgeAndCorner_data() {
        QTest::addColumn<QPoint>("handle");
        QTest::addColumn<QPoint>("delta");
        QTest::addColumn<QRect>("expected");
        QTest::newRow("left") << QPoint(200, 220) << QPoint(-30, 0) << QRect(170, 180, 180, 100);
        QTest::newRow("right") << QPoint(349, 220) << QPoint(30, 0) << QRect(200, 180, 180, 100);
        QTest::newRow("top") << QPoint(270, 180) << QPoint(0, -30) << QRect(200, 150, 150, 130);
        QTest::newRow("bottom") << QPoint(270, 279) << QPoint(0, 30) << QRect(200, 180, 150, 130);
        QTest::newRow("top-left") << QPoint(200, 180) << QPoint(-30, -30) << QRect(170, 150, 180, 130);
        QTest::newRow("top-right") << QPoint(349, 180) << QPoint(30, -30) << QRect(200, 150, 180, 130);
        QTest::newRow("bottom-left") << QPoint(200, 279) << QPoint(-30, 30) << QRect(170, 180, 180, 130);
        QTest::newRow("bottom-right") << QPoint(349, 279) << QPoint(30, 30) << QRect(200, 180, 180, 130);
    }

    void regionEditorResizesEveryEdgeAndCorner() {
        QFETCH(QPoint, handle); QFETCH(QPoint, delta); QFETCH(QRect, expected);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show(); QTest::qWait(30);
        selectRegion(overlay, QPoint(200, 180), QPoint(349, 279));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor && editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, handle);
        QTest::mouseMove(canvas, handle + delta);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, handle + delta);
        QCOMPARE(editor->canvasGeometry(), expected);
        QCOMPARE(editor->resultImage().size(), expected.size() * 2);
        verifyEditorToolbarCluster(overlay, *editor);
    }

    void regionResizePreservesAnnotationsAndUndo() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show(); QTest::qWait(30);
        selectRegion(overlay, QPoint(200, 180), QPoint(349, 279));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        auto* pen = editor->findChild<QToolButton*>("annotationTool5");
        QVERIFY(pen); QTest::mouseClick(pen, Qt::LeftButton);
        const auto original = editor->resultImage();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(230, 215));
        QTest::mouseMove(canvas, QPoint(285, 235));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(285, 235));
        const auto annotated = editor->resultImage();
        QVERIFY(annotated != original);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 180));
        QTest::mouseMove(canvas, QPoint(170, 150));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(170, 150));
        QCOMPARE(editor->resultImage().copy(QRect(QPoint(60, 60), annotated.size())), annotated);
        editor->undo();
        QCOMPARE(editor->resultImage().copy(QRect(QPoint(60, 60), original.size())), original);
        editor->redo();
        QCOMPARE(editor->resultImage().copy(QRect(QPoint(60, 60), annotated.size())), annotated);
    }

    void regionResizeClampsAndWorksAfterZoom() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        overlay.show(); QTest::qWait(30);
        selectRegion(overlay, QPoint(200, 180), QPoint(349, 279));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        const QPoint center = editor->canvasGeometry().center();
        QWheelEvent wheel(center, canvas->mapToGlobal(center), {}, QPoint(0, 120), Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &wheel);
        const QRect zoomed = editor->canvasGeometry();
        QVERIFY(zoomed.width() > 150);
        const QPoint handle(zoomed.right(), zoomed.center().y());
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, handle);
        QTest::mouseMove(canvas, handle + QPoint(30, 0));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, handle + QPoint(30, 0));
        QCOMPARE(editor->canvasGeometry().topLeft(), zoomed.topLeft());
        QVERIFY(std::abs(editor->canvasGeometry().right() - zoomed.right() - 30) <= 2);
        QVERIFY(editor->resultImage().width() > 300);
        // Left edge cannot cross the active capture bounds.
        const QPoint left(editor->canvasGeometry().left(), editor->canvasGeometry().center().y());
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, left);
        QTest::mouseMove(canvas, QPoint(-1000, left.y()));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(-1000, left.y()));
        QVERIFY(editor->resultImage().width() <= 1600);
        QVERIFY(editor->resultImage().width() > 600);
    }

    void stageOutlineScalesRoundingBeforeClipping_data() {
        QTest::addColumn<bool>("authoritative");
        QTest::newRow("legacy-scaled") << false;
        QTest::newRow("rendered-radius") << true;
    }
    void stageOutlineScalesRoundingBeforeClipping() {
        QFETCH(bool, authoritative);
        QTemporaryDir commands;
        QFile hyprctl(commands.filePath("hyprctl"));
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/bin/sh\nprintf 'ok\\n'\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", commands.path().toUtf8());
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", oldPath); });
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        const QRect thumbnail(12, 80, 90, 66);
        defaults.fushionMode = false; // Exercise the independent window outline.
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, true, QSize(800,600),
            QRect(1100,300,300,220), thumbnail).toStdString());
        QVERIFY(session.has_value());
        session->windows.front().rounding = authoritative ? 100 : 40;
        if (authoritative)
            session->windows.front().selectionRounding = 12;
        session->windows.front().selectionClipGeometry->width /= 2;
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        overlay.show(); QTest::qWait(30);
        const auto image = overlay.grab().toImage();
        const auto ratio = image.devicePixelRatio();
        int brightness = 0;
        for (int y = 0; y < 2; ++y) {
            const auto color = image.pixelColor(qRound((thumbnail.x()+20)*ratio), qRound((thumbnail.y()+y)*ratio));
            brightness = std::max(brightness, color.red());
        }
        // Radius 40 becomes 12 at 30% scale. The old native-sized radius
        // curves away here; clipping the preview must not halve it again.
        QVERIFY2(brightness > 70, "Stage outline still uses the native window radius");
    }

    void selectionGuidesFollowPointerAcrossMonitor_data() {
        QTest::addColumn<bool>("enabled");
        QTest::newRow("enabled") << true;
        QTest::newRow("disabled") << false;
    }
    void selectionGuidesFollowPointerAcrossMonitor() {
        QFETCH(bool, enabled);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.fushionMode = false;
        defaults.selectionGuides = enabled;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults, false));
        overlay.show(); QTest::qWait(30);
        const QPoint pointer(310, 270);
        QTest::mouseMove(&overlay, pointer);
        QTest::qWait(30);
        const auto image = overlay.grab().toImage();
        const auto ratio = image.devicePixelRatio();
        const auto brightness = [&](const QPoint& point) {
            return image.pixelColor(qRound(point.x() * ratio), qRound(point.y() * ratio)).lightness();
        };
        // Probe both lines near the monitor edges, away from the pointer and the toolbar.
        const std::pair<QPoint, QPoint> probes[] = {
            {QPoint(3, pointer.y()), QPoint(3, pointer.y() + 12)},
            {QPoint(kLogicalWidth - 4, pointer.y()), QPoint(kLogicalWidth - 4, pointer.y() + 12)},
            {QPoint(pointer.x(), 3), QPoint(pointer.x() + 12, 3)},
        };
        for (const auto& [onLine, offLine] : probes) {
            if (enabled)
                QVERIFY2(brightness(onLine) > brightness(offLine) + 60, "guide line missing at the monitor edge");
            else
                QCOMPARE(brightness(onLine), brightness(offLine));
        }
    }

    void windowHighlightUsesSelectionGeometry_data() {
        QTest::addColumn<QString>("preview");
        QTest::addColumn<bool>("fusion");
        for (const auto& preview : {QString("desktop"), QString("overview"), QString("stage-scaled"), QString("stage-rendered")}) {
            QTest::newRow(qPrintable(preview + "-window")) << preview << false;
            QTest::newRow(qPrintable(preview + "-fusion")) << preview << true;
        }
    }
    void windowHighlightUsesSelectionGeometry() {
        QFETCH(QString, preview);
        QFETCH(bool, fusion);
        QTemporaryDir commands;
        QFile hyprctl(commands.filePath("hyprctl"));
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/bin/sh\nprintf 'ok\\n'\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", commands.path().toUtf8());
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", oldPath); });
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.fushionMode = fusion;
        defaults.confirmBeforeCapture = true;
        const QRect nativeWindow(300, 220, 300, 220);
        const QRect thumbnail(20, 80, 90, 66);
        const bool overview = preview != "desktop";
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, true, QSize(800, 600), nativeWindow,
                                                                 overview ? thumbnail : QRect{}).toStdString());
        QVERIFY(session);
        auto& window = session->windows.front();
        window.zIndex = 1;
        window.rounding = overview ? 40 : 0;
        window.stagePreview = preview.startsWith("stage");
        if (preview == "stage-rendered") {
            window.rounding = 100;
            window.selectionRounding = 12;
        }
        if (overview)
            window.selectionClipGeometry->width /= 2;
        if (overview) {
            auto other = window;
            other.address = "0xother";
            other.focused = false;
            other.zIndex = 0;
            other.fullGeometry.x += 400;
            other.visibleGeometry.x += 400;
            other.selectionGeometry->x += 120;
            other.selectionClipGeometry->x += 120;
            session->windows.push_back(other);
        }
        const QRect target = overview ? thumbnail : nativeWindow;
        session->cursorPosition = hyprcapture::Point{double(target.x() + target.width() / 4), double(target.center().y())};
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QImage image = overlay.grab().toImage();
        const auto colorAt = [&](const QPoint& point) {
            return image.pixelColor(qRound(point.x() * image.devicePixelRatio()), qRound(point.y() * image.devicePixelRatio()));
        };
        const QColor desktop(17, 29, 53);
        QCOMPARE(colorAt(QPoint(target.x() + target.width() / 4, target.center().y())), desktop);
        if (overview) {
            QVERIFY(colorAt(nativeWindow.center()).blue() < desktop.blue());
            QVERIFY(colorAt(QPoint(thumbnail.right() - 5, thumbnail.center().y())).blue() < desktop.blue());
            QVERIFY(colorAt(thumbnail.topLeft() + QPoint(2, 2)).blue() < desktop.blue());
            if (preview.startsWith("stage"))
                QCOMPARE(colorAt(thumbnail.topLeft() + QPoint(14, 4)), desktop);
            else
                QVERIFY(colorAt(thumbnail.topLeft() + QPoint(14, 4)).blue() < desktop.blue());
            QVERIFY(colorAt(QPoint(thumbnail.right(), thumbnail.center().y())).red() < 70);
        }
        QTest::keyClick(&overlay, Qt::Key_Return);
        QCOMPARE(finishing.count(), 0);
        QVERIFY(!overlay.findChild<AnnotationEditor*>("inPlaceEditor"));
        image = overlay.grab().toImage();
        QCOMPARE(colorAt(QPoint(target.x() + target.width() / 4, target.center().y())), desktop);
        if (overview) {
            const QPoint cursor(target.x() + target.width() / 4, target.center().y());
            QWheelEvent wheel(cursor, overlay.mapToGlobal(cursor), {}, QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(&overlay, &wheel);
            image = overlay.grab().toImage();
            QVERIFY(colorAt(cursor).blue() < desktop.blue());
            QCOMPARE(colorAt(cursor + QPoint(120, 0)), desktop);
            QVERIFY(colorAt(nativeWindow.center()).blue() < desktop.blue());
            QVERIFY(colorAt(QPoint(thumbnail.right() + 120, thumbnail.center().y())).red() < 70);
            QCOMPARE(finishing.count(), 0);
        }
    }

    void stageWindowOpensCenteredAtNativeResolution_data() {
        QTest::addColumn<bool>("fullscreen");
        QTest::addColumn<bool>("fusion");
        QTest::newRow("window-regular") << false << false;
        QTest::newRow("window-fullscreen-client") << true << false;
        QTest::newRow("fusion-regular") << false << true;
        QTest::newRow("fusion-fullscreen-client") << true << true;
    }
    void stageWindowOpensCenteredAtNativeResolution() {
        QFETCH(bool, fullscreen);
        QFETCH(bool, fusion);
        // The input-suppression handshake must never touch a real compositor
        // from this offscreen test.
        QTemporaryDir commands;
        QVERIFY(commands.isValid());
        QFile hyprctl(commands.filePath("hyprctl"));
        QVERIFY(hyprctl.open(QIODevice::WriteOnly));
        hyprctl.write("#!/bin/sh\nprintf 'ok\\n'\n");
        hyprctl.close();
        QVERIFY(hyprctl.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        const QByteArray oldPath = qgetenv("PATH");
        qputenv("PATH", commands.path().toUtf8());
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", oldPath); });
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.inPlaceEditToolbar = true;
        defaults.captureFullscreenClientsAsMonitor = true;
        defaults.fushionMode = fusion;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        const QRect nativeWindow(1100, 300, 300, 220);
        const QRect thumbnail(12, 80, 90, 66);
        auto session = hyprcapture::decodeSessionJson(sessionJson(defaults, true, QSize(800, 600), nativeWindow, thumbnail, fullscreen).toStdString());
        QVERIFY(session.has_value());
        session->windows.front().selectionClipGeometry->width /= 2;
        CaptureOverlay overlay(defaults, false, false, false, QString::fromStdString(hyprcapture::encodeSessionJson(*session)));
        overlay.show(); QTest::qWait(30);
        if (!fusion) {
            QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(thumbnail.right() - 2, thumbnail.center().y()));
            QVERIFY(!overlay.findChild<AnnotationEditor*>("inPlaceEditor"));
        }
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(thumbnail.left() + thumbnail.width() / 4, thumbnail.center().y()));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor && editor->isVisible());
        const QRect canvas = editor->canvasGeometry();
        QVERIFY(overlay.rect().contains(canvas));
        QVERIFY(qAbs(canvas.center().x() - overlay.rect().center().x()) <= 2);
        QVERIFY(canvas.width() > thumbnail.width());
        QCOMPARE(editor->resultImage().size(), nativeWindow.size() * 2);
        QVERIFY(chooseBackground(overlay, QStringLiteral("white")));
        QCOMPARE(editor->canvasGeometry(), canvas);
        QCOMPARE(editor->resultImage().size(), nativeWindow.size() * 2);
    }

    void windowEditorRetainsOffscreenPosition_data() {
        QTest::addColumn<QRect>("window");
        QTest::newRow("left") << QRect(-40, 100, 300, 220);
        QTest::newRow("right-bottom") << QRect(600, 450, 300, 220);
    }
    void windowEditorRetainsOffscreenPosition() {
        QFETCH(QRect, window);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.inPlaceEditToolbar = true;
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults, true, QSize(800, 600), window));
        overlay.show(); QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, window.intersected(overlay.rect()).center());
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor && editor->isVisible());
        QCOMPARE(editor->canvasGeometry(), window);
        QCOMPARE(editor->resultImage().size(), window.size() * 2);
        QVERIFY(chooseBackground(overlay, QStringLiteral("white")));
        QCOMPARE(editor->canvasGeometry(), window);
    }

    void modeChangeAndReselectReturnToSelection() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* region = modeButton(overlay, QStringLiteral("region"));
        QVERIFY(region);
        QTest::mouseClick(region, Qt::LeftButton);
        QVERIFY(!editor->isVisible());
        QVERIFY(overlay.isVisible());
        selectRegion(overlay, QPoint(350, 100), QPoint(449, 199));
        QTRY_VERIFY(editor->isVisible());
        QCOMPARE(editor->resultImage().size(), QSize(200, 200));
        QCOMPARE(editor->resultImage().pixelColor(50, 50), QColor(17, 29, 53));
        QVERIFY(clickEditorAction(*editor, "annotationReselect"));
        QVERIFY(!editor->isVisible());
        selectRegion(overlay, QPoint(400, 150), QPoint(499, 249));
        QTRY_VERIFY(editor->isVisible());
        QCOMPARE(editor->resultImage().size(), QSize(200, 200));
        QCOMPARE(finishing.count(), 0);
    }

    void toolbarClusterTracksCapture_data() {
        QTest::addColumn<QRect>("selection");
        QTest::addColumn<bool>("below");
        QTest::newRow("below-left-edge") << QRect(20, 60, 120, 90) << true;
        QTest::newRow("below-right-edge") << QRect(650, 80, 130, 90) << true;
        QTest::newRow("above-bottom-edge") << QRect(580, 420, 120, 130) << false;
    }

    void toolbarClusterTracksCapture() {
        QFETCH(QRect, selection);
        QFETCH(bool, below);
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Region;
        defaults.inPlaceEditToolbar = true;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        selectRegion(overlay, selection.topLeft(), selection.bottomRight());
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        QCOMPARE(editor->canvasGeometry(), selection);
        verifyEditorToolbarCluster(overlay, *editor);
        const QRect cluster = editorToolbarCluster(overlay, *editor);
        QVERIFY(below ? cluster.top() > selection.bottom() : cluster.bottom() < selection.top());
        QCOMPARE(editor->resultImage().size(), selection.size() * 2);
        QCOMPARE(finishing.count(), 0);
    }

    void zoomAndPanMoveCaptureToolbarCluster() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        QVERIFY(canvas);
        const QImage native = editor->resultImage();
        const QRect imageBefore = editor->canvasGeometry();
        const QRect clusterBefore = editorToolbarCluster(overlay, *editor);
        const QPoint zoomPoint = imageBefore.center();
        QWheelEvent zoom(zoomPoint, canvas->mapToGlobal(zoomPoint), {}, QPoint(0, 120),
                         Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &zoom);
        QTRY_VERIFY(editor->canvasGeometry().width() > imageBefore.width());
        QTRY_VERIFY(editorToolbarCluster(overlay, *editor) != clusterBefore);
        verifyEditorToolbarCluster(overlay, *editor);
        const QRect zoomedImage = editor->canvasGeometry();
        const QRect zoomedCluster = editorToolbarCluster(overlay, *editor);
        const QPoint start = zoomedImage.center();
        const QPoint delta(40, 50);
        QTest::mousePress(canvas, Qt::MiddleButton, Qt::NoModifier, start);
        QTest::mouseMove(canvas, start + delta);
        QTest::mouseRelease(canvas, Qt::MiddleButton, Qt::NoModifier, start + delta);
        QTRY_COMPARE(editor->canvasGeometry().topLeft(), zoomedImage.topLeft() + delta);
        QTRY_VERIFY(editorToolbarCluster(overlay, *editor) != zoomedCluster);
        verifyEditorToolbarCluster(overlay, *editor);
        QCOMPARE(editor->resultImage(), native);
        QCOMPARE(finishing.count(), 0);
    }

    void disabledOptionRetainsLegacyFinish() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.inPlaceEditToolbar = false;
        defaults.save = false;
        defaults.clipboard = false;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        QCOMPARE(finishing.count(), 1);
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(!editor || !editor->isVisible());
        // Scope destruction cancels the fade callback before legacy output runs.
    }

    void missingWindowDoesNotBeginEditingOrOutput() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.fushionMode = false; // Fusion intentionally falls back to a monitor click.
        defaults.inPlaceEditToolbar = true;
        const QString json = sessionJson(defaults, false);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(!editor || !editor->isVisible());
        QVERIFY(overlay.isVisible());
        QCOMPARE(finishing.count(), 0);
    }

    void recordingBypassesEditor() {
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Fullscreen;
        defaults.inPlaceEditToolbar = true;
        defaults.recordCountdownSeconds = 0;
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        const QString runtime = QFileInfo(hyprcapture::ui::runtimeFile(QStringLiteral("probe"), QStringLiteral(".txt"))).absolutePath();
        const auto before = QDir(runtime).entryList({QStringLiteral("record-request-*.json")}, QDir::Files);
        {
            CaptureOverlay overlay(defaults, false, true, false, json);
            QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
            overlay.show();
            QTest::qWait(30);
            QTest::keyClick(&overlay, Qt::Key_Return);
            QCOMPARE(finishing.count(), 1);
            auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
            QVERIFY(!editor || !editor->isVisible());
            // The compositor dispatch timer runs after 120 ms. Destroy its owner
            // without processing events so this test never starts a recording.
        }
        const auto after = QDir(runtime).entryList({QStringLiteral("record-request-*.json")}, QDir::Files);
        bool requestWritten = false;
        for (const QString& name : after) {
            if (!before.contains(name)) {
                requestWritten = true;
                QFile::remove(QDir(runtime).filePath(name));
            }
        }
        QVERIFY(requestWritten);
    }

    void successfulPinUsesNormalOutputFlow_data() {
        QTest::addColumn<bool>("save");
        QTest::addColumn<bool>("clipboard");
        QTest::addColumn<bool>("thumbnail");
        QTest::newRow("all-outputs") << true << true << true;
        QTest::newRow("clipboard-and-thumbnail") << false << true << true;
        QTest::newRow("outputs-disabled") << false << false << false;
    }
    void successfulPinUsesNormalOutputFlow() {
        QFETCH(bool, save); QFETCH(bool, clipboard); QFETCH(bool, thumbnail);
        QTemporaryDir artifacts, output;
        QVERIFY(artifacts.isValid() && output.isValid());
        const QString pinPath = artifacts.filePath("pinned.png");
        const QString thumbnailPath = artifacts.filePath("thumbnail.png");
        const QString clipboardPath = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(clipboardPath);
        qputenv("HYPRCAPTURE_TEST_PIN_SUCCESS", pinPath.toUtf8());
        qputenv("HYPRCAPTURE_TEST_THUMBNAIL", thumbnailPath.toUtf8());
        const auto reset = qScopeGuard([] {
            qunsetenv("HYPRCAPTURE_TEST_PIN_SUCCESS");
            qunsetenv("HYPRCAPTURE_TEST_THUMBNAIL");
        });
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.inPlaceEditToolbar = true;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.save = save; defaults.clipboard = clipboard; defaults.showThumbnail = thumbnail;
        defaults.screenshotNotification = false;
        defaults.saveDir = output.path().toStdString();
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show(); QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        auto* pen = editor->findChild<QToolButton*>("annotationTool5");
        QVERIFY(pen); QTest::mouseClick(pen, Qt::LeftButton);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
        QTest::mouseMove(canvas, QPoint(200, 160));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 160));
        const auto expected = editor->resultImage().convertToFormat(QImage::Format_RGBA8888);
        const QRect expectedGeometry(editor->mapToGlobal(editor->canvasGeometry().topLeft()), editor->canvasGeometry().size());
        QVERIFY(clickEditorAction(*editor, "annotationPin"));
        QTRY_COMPARE_WITH_TIMEOUT(finishing.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.isVisible(), 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!QImage(pinPath).isNull(), 2000);
        QCOMPARE(QImage(pinPath).convertToFormat(QImage::Format_RGBA8888), expected);
        QFile geometryFile(pinPath + ".geometry");
        QVERIFY(geometryFile.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(geometryFile.readAll()), QStringLiteral("%1,%2,%3,%4")
            .arg(expectedGeometry.x()).arg(expectedGeometry.y()).arg(expectedGeometry.width()).arg(expectedGeometry.height()));
        const auto saved = QDir(output.path()).entryList({"*.png"}, QDir::Files);
        QCOMPARE(saved.size(), save ? 1 : 0);
        if (save) QCOMPARE(QImage(output.filePath(saved.front())).convertToFormat(QImage::Format_RGBA8888), expected);
        if (clipboard) {
            QTRY_VERIFY_WITH_TIMEOUT(!QImage(clipboardPath).isNull(), 2000);
            QCOMPARE(QImage(clipboardPath).convertToFormat(QImage::Format_RGBA8888), expected);
        } else QVERIFY(!QFileInfo::exists(clipboardPath));
        if (thumbnail) {
            QTRY_VERIFY_WITH_TIMEOUT(!QImage(thumbnailPath).isNull(), 2000);
            QCOMPARE(QImage(thumbnailPath).convertToFormat(QImage::Format_RGBA8888), expected);
        } else QVERIFY(!QFileInfo::exists(thumbnailPath));
        QTest::qWait(30);
    }

    void failedPinPreservesEditorAndAnnotations() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.saveDir = output.path().toStdString();
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        QApplication::clipboard()->setText(QStringLiteral("clipboard-before-pin"));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        auto* pin = editor->findChild<QAbstractButton*>(QStringLiteral("annotationPin"));
        auto* reselect = editor->findChild<QPushButton*>(QStringLiteral("annotationReselect"));
        QVERIFY(canvas);
        QVERIFY(pin);
        QVERIFY(reselect);
        const QImage original = editor->resultImage();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
        QTest::mouseMove(canvas, QPoint(200, 160));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 160));
        const QImage annotated = editor->resultImage();
        QVERIFY(annotated != original);
        QVERIFY(clickEditorAction(*editor, "annotationPin"));
        QTRY_VERIFY_WITH_TIMEOUT(editor->isEnabled(), 2000);
        QVERIFY(editor->isVisible());
        QVERIFY(overlay.isVisible());
        QVERIFY(reselect->isEnabled());
        QVERIFY(overlay.findChild<QWidget*>(QStringLiteral("toolbar"))->isEnabled());
        bool injectedFailureDisplayed = false;
        for (auto* label : overlay.findChildren<QLabel*>())
            injectedFailureDisplayed |= label->text().contains(QStringLiteral("Injected pin failure"));
        QVERIFY(injectedFailureDisplayed);
        QCOMPARE(editor->resultImage(), annotated);
        QCOMPARE(finishing.count(), 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-pin"));
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        const QString runtime = QFileInfo(hyprcapture::ui::runtimeFile(QStringLiteral("probe"), QStringLiteral(".txt"))).absolutePath();
        QVERIFY(QDir(runtime).entryList({QStringLiteral("pin-*.png"), QStringLiteral("pin-ready-*.socket")}, QDir::AllEntries).isEmpty());
        editor->undo();
        QCOMPARE(editor->resultImage(), original);
    }

    void manualSaveOverridesDisabledSave() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.save = false;
        defaults.clipboard = false;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        defaults.saveDir = output.path().toStdString();
        CaptureOverlay overlay(defaults, false, false, false, sessionJson(defaults));
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>("inPlaceEditor");
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        QVERIFY(canvas);
        const auto original = editor->resultImage();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
        QTest::mouseMove(canvas, QPoint(200, 160));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 160));
        const auto expected = editor->resultImage().convertToFormat(QImage::Format_RGBA8888);
        QVERIFY(editor->resultImage() != original);
        QVERIFY(clickEditorAction(*editor, "annotationSave"));
        QTRY_COMPARE_WITH_TIMEOUT(finishing.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.isVisible(), 2000);
        const auto files = QDir(output.path()).entryList(QDir::Files);
        QCOMPARE(files.size(), 1);
        QCOMPARE(QImage(output.filePath(files.front())).convertToFormat(QImage::Format_RGBA8888), expected);
        QVERIFY(!defaults.save); // Only the overlay's per-capture copy changed.
        QTest::qWait(30);
    }

    void failedSavePreservesEditorAndAnnotations_data() {
        QTest::addColumn<bool>("manual");
        QTest::newRow("automatic-confirmation") << false;
        QTest::newRow("manual-save") << true;
    }

    void failedSavePreservesEditorAndAnnotations() {
        QFETCH(bool, manual);
        QTemporaryDir output;
        QVERIFY(output.isValid());
        const QString blockerPath = output.filePath(QStringLiteral("not-a-directory"));
        QFile blocker(blockerPath);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        QCOMPARE(blocker.write("existing-file"), qint64(13));
        blocker.close();
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.save = !manual;
        defaults.clipboard = false;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        defaults.saveDir = blockerPath.toStdString();
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        auto* save = editor->findChild<QAbstractButton*>(manual ? QStringLiteral("annotationSave") : QStringLiteral("annotationConfirm"));
        QVERIFY(canvas);
        QVERIFY(save);
        const QImage original = editor->resultImage();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
        QTest::mouseMove(canvas, QPoint(200, 160));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 160));
        const QImage annotated = editor->resultImage();
        QVERIFY(annotated != original);
        QTest::mouseClick(save, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isEnabled(), 2000);
        QVERIFY(editor->isVisible());
        QVERIFY(overlay.isVisible());
        QCOMPARE(editor->resultImage(), annotated);
        QCOMPARE(finishing.count(), 0);
        bool saveFailureDisplayed = false;
        const QString expectedError = hyprcapture::ui::uiText("Could not save the image. Check the output directory and try again.");
        for (auto* label : overlay.findChildren<QLabel*>())
            saveFailureDisplayed |= label->isVisible() && !label->text().isEmpty() && label->toolTip() == expectedError;
        QVERIFY(saveFailureDisplayed);
        QCOMPARE(QDir(output.path()).entryList(QDir::Files), QStringList{QStringLiteral("not-a-directory")});
        QVERIFY(blocker.open(QIODevice::ReadOnly));
        QCOMPARE(blocker.readAll(), QByteArrayLiteral("existing-file"));
        editor->undo();
        QCOMPARE(editor->resultImage(), original);
        // Drain the finished worker's deleteLater event before destroying its
        // callback receiver; the failure callback above has already completed.
        QTest::qWait(30);
    }

    void confirmationRespectsDisabledSave_data() {
        QTest::addColumn<bool>("clipboard");
        QTest::newRow("copy-only") << true;
        QTest::newRow("no-save-or-copy") << false;
    }

    void confirmationRespectsDisabledSave() {
        QFETCH(bool, clipboard);
        const QString clipboardPath = qEnvironmentVariable("HYPRCAPTURE_TEST_CLIPBOARD");
        QFile::remove(clipboardPath);
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.save = false;
        defaults.clipboard = clipboard;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        defaults.saveDir = output.path().toStdString();
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        QApplication::clipboard()->setText(QStringLiteral("clipboard-before-confirm"));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        const QImage expected = editor->resultImage().convertToFormat(QImage::Format_RGBA8888);
        QVERIFY(clickEditorAction(*editor, "annotationConfirm"));
        QTRY_COMPARE_WITH_TIMEOUT(finishing.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.isVisible(), 2000);
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        if (clipboard) {
            QTRY_VERIFY_WITH_TIMEOUT(!QImage(clipboardPath).isNull(), 2000);
            QCOMPARE(QImage(clipboardPath).convertToFormat(QImage::Format_RGBA8888), expected);
        } else {
            QVERIFY(!QFileInfo::exists(clipboardPath));
            QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-confirm"));
        }
        QTest::qWait(30);
    }

    void cancelButtonCancelsEntireCaptureWithoutOutput() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.inPlaceEditToolbar = true;
        defaults.save = true;
        defaults.clipboard = true;
        defaults.showThumbnail = true;
        defaults.saveDir = output.path().toStdString();
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        QApplication::clipboard()->setText(QStringLiteral("clipboard-before-cancel"));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        QVERIFY(clickEditorAction(*editor, "annotationCancel"));
        QCOMPARE(finishing.count(), 1);
        QVERIFY(!editor->isEnabled());
        auto* confirm = editor->findChild<QAbstractButton*>(QStringLiteral("annotationConfirm"));
        QVERIFY(confirm);
        QVERIFY(!confirm->isEnabled());
        QTest::mouseClick(confirm, Qt::LeftButton);
        QTest::keyClick(&overlay, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!overlay.isVisible(), 2000);
        QCOMPARE(finishing.count(), 1);
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-cancel"));
    }

    void wideRenderedToolbarPreview() {
        const QString screenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_WIDE_SCREENSHOT");
        if (screenshot.isEmpty())
            QSKIP("Set HYPRCAPTURE_TEST_WIDE_SCREENSHOT to render the desktop-width review fixture");
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::White;
        defaults.inPlaceEditToolbar = true;
        const QRect window(360, 180, 600, 360);
        const QString json = sessionJson(defaults, true, QSize(1440, 900), window);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, window.center());
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        QCOMPARE(editor->canvasGeometry(), window);
        verifyEditorToolbarCluster(overlay, *editor);
        QVERIFY(editor->toolbarWidget()->height() <= 64);
        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        auto* pen = editor->findChild<QToolButton*>(QStringLiteral("annotationTool5"));
        QVERIFY(canvas && pen);
        QTest::mouseClick(pen, Qt::LeftButton);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, window.topLeft() + QPoint(120, 120));
        QTest::mouseMove(canvas, window.topLeft() + QPoint(320, 200));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, window.topLeft() + QPoint(320, 200));
        QTest::qWait(30);
        QVERIFY(overlay.grab().save(screenshot));
        QCOMPARE(finishing.count(), 0);
        const QString paletteScreenshot = qEnvironmentVariable("HYPRCAPTURE_TEST_PALETTE_SCREENSHOT");
        if (!paletteScreenshot.isEmpty()) {
            QVERIFY(clickEditorAction(*editor, "annotationColorTrigger"));
            auto* panel = editor->findChild<QWidget*>(QStringLiteral("annotationColorPanel"));
            QVERIFY(panel && panel->isVisible());
            QVERIFY(overlay.rect().contains(QRect(panel->mapTo(&overlay, QPoint()), panel->size())));
            const QImage edited = editor->resultImage();
            overlay.update();
            for (auto* widget : overlay.findChildren<QWidget*>()) widget->update();
            QTest::qWait(50);
            const QImage preview = overlay.grab().toImage();
            QCOMPARE(editor->resultImage(), edited);
            QCOMPARE(preview.pixelColor(window.center()), QColor(34, 149, 98));
            QVERIFY(preview.save(paletteScreenshot));
        }
    }

    void successfulSaveExportsNativeEditedPixels() {
        QTemporaryDir output;
        QVERIFY(output.isValid());
        hyprcapture::CaptureDefaults defaults;
        defaults.mode = hyprcapture::CaptureMode::Window;
        defaults.windowBackground = hyprcapture::WindowBackground::Transparent;
        defaults.inPlaceEditToolbar = true;
        defaults.clipboard = false;
        defaults.showThumbnail = false;
        defaults.screenshotNotification = false;
        defaults.filenameTemplate = "edited.png";
        defaults.saveDir = output.path().toStdString();
        const QString json = sessionJson(defaults);
        QVERIFY(!json.isEmpty());
        CaptureOverlay overlay(defaults, false, false, false, json);
        QSignalSpy finishing(&overlay, &CaptureOverlay::finishingStarted);
        QApplication::clipboard()->setText(QStringLiteral("clipboard-before-save"));
        overlay.show();
        QTest::qWait(30);
        QTest::mouseClick(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(150, 150));
        auto* editor = overlay.findChild<AnnotationEditor*>(QStringLiteral("inPlaceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->isVisible());
        auto* canvas = editor->findChild<QWidget*>(QStringLiteral("annotationCanvas"));
        auto* save = editor->findChild<QAbstractButton*>(QStringLiteral("annotationConfirm"));
        QVERIFY(canvas);
        QVERIFY(save);
        const QImage original = editor->resultImage();
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
        QTest::mouseMove(canvas, QPoint(200, 160));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(200, 160));
        const QImage annotated = editor->resultImage();
        QVERIFY(annotated != original);
        QCOMPARE(finishing.count(), 0);
        QVERIFY(QDir(output.path()).entryList(QDir::Files).isEmpty());
        bool exportedBeforeFinishing = false;
        connect(&overlay, &CaptureOverlay::finishingStarted, this, [&] {
            exportedBeforeFinishing = QFileInfo::exists(output.filePath(QStringLiteral("edited.png")));
        });
        QTest::mouseClick(save, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(finishing.count(), 1, 2000);
        QVERIFY(exportedBeforeFinishing);
        const QImage exported(output.filePath(QStringLiteral("edited.png")));
        QCOMPARE(exported.size(), kWindowPixels);
        QCOMPARE(exported.convertToFormat(QImage::Format_RGBA8888), annotated.convertToFormat(QImage::Format_RGBA8888));
        QCOMPARE(exported.pixelColor(8, 8).alpha(), 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("clipboard-before-save"));
        QTest::qWait(30);
    }
};

// Explicit live-only fixture: uses its own Qt events and private artifacts,
// never saves a screenshot or touches the user's clipboard/settings.
int hdrEditorLive(int argc,char** argv) {
    qputenv("QT_WAYLAND_SHELL_INTEGRATION","layer-shell");
    QApplication app(argc,argv);
    auto* screen=app.primaryScreen();
    if(!screen || !app.platformName().startsWith("wayland")) return 77;
    const QRect geometry=screen->geometry();
    QImage linear(512,256,QImage::Format_RGBA16FPx4);
    linear.setColorSpace(QColorSpace::SRgbLinear);
    const float nits[]={0,69,97,173,205,359,500,630};
    for(int y=0;y<linear.height();++y) {
        auto* row=reinterpret_cast<uint16_t*>(linear.scanLine(y));
        for(int x=0;x<linear.width();++x) {
            for(int c=0;c<3;++c) row[x*4+c]=hyprcapture::color::floatToHalf(nits[x/64]/80);
            row[x*4+3]=hyprcapture::color::floatToHalf(1);
        }
    }
    const QString path=hyprcapture::ui::runtimeFile("hdr-editor-live",".rgba");
    QFile file(path);
    if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly)) return 1;
    file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
    file.write(reinterpret_cast<const char*>(linear.constBits()),linear.sizeInBytes());file.close();
    hyprcapture::CaptureDefaults defaults;
    defaults.mode=hyprcapture::CaptureMode::Fullscreen;
    defaults.inPlaceEditToolbar=true;
    defaults.save=false;defaults.clipboard=false;defaults.showThumbnail=false;
    defaults.screenshotNotification=false;defaults.rememberSettings=false;defaults.fushionMode=false;
    hyprcapture::CaptureSession session;
    session.id="hdr-editor-live";session.defaults=defaults;
    hyprcapture::MonitorInfo monitor;
    monitor.name=screen->name().toStdString();monitor.focused=true;monitor.hdrCapable=true;monitor.hdrActive=true;
    monitor.logicalGeometry={double(geometry.x()),double(geometry.y()),double(geometry.width()),double(geometry.height())};
    monitor.artifactPath=path.toStdString();monitor.artifactWidth=512;monitor.artifactHeight=256;
    monitor.artifactFormat="rgba16f-linear-srgb";monitor.artifactReferenceNits=173;
    session.monitors.push_back(monitor);
    CaptureOverlay overlay(defaults,false,false,false,QString::fromStdString(hyprcapture::encodeSessionJson(session)));
    overlay.show();QTest::qWait(1000);
    QTest::keyClick(&overlay,Qt::Key_Return);QTest::qWait(600);
    auto* editor=overlay.findChild<AnnotationEditor*>("inPlaceEditor");
    if(!editor || !editor->isVisible() || !editor->externalImagePresentation()) return 2;
    if (QString::fromLocal8Bit(argv[1]) == "--hdr-editor-regression") {
        const QString output = qEnvironmentVariable("HYPRCAPTURE_HDR_EDITOR_METADATA");
        if (output.isEmpty()) return 3;
        const auto capture = [&](const QString& suffix) {
            QProcess process;
            process.start("grim", {"-o", screen->name(), output + suffix + ".png"});
            return process.waitForFinished(5000) && process.exitCode() == 0;
        };
        editor->setImageDisplayRect(QRect(160, 130, 512, 256));
        QTest::qWait(300);
        if (!capture("-large")) return 4;
        editor->setImageDisplayRect(QRect(160, 130, 256, 128));
        QTest::qWait(300);
        if (!capture("-small")) return 4;
        const QImage smallPreview(output + "-small.png");
        const qreal captureScale = qreal(smallPreview.width()) / geometry.width();
        const auto sample = [&](const QImage& image, QPoint point) {
            return image.pixelColor(QPoint(qRound(point.x() * captureScale), qRound(point.y() * captureScale)));
        };
        // The fixture's brightest band ends at x=416. Outside the image,
        // only the dimmed desktop should remain, including below its bottom.
        if (smallPreview.isNull() || sample(smallPreview, {400, 194}).red() < 230 ||
            sample(smallPreview, {436, 194}).red() > 220 ||
            sample(smallPreview, {380, 262}).red() > 220 ||
            sample(smallPreview, {geometry.width() / 8 + 4, 350}).red() < 80) return 7;
        editor->setImageDisplayRect(QRect(240, 180, 384, 192));
        QTest::qWait(300);
        auto* canvas = editor->findChild<QWidget*>("annotationCanvas");
        auto* pen = editor->findChild<QToolButton*>("annotationTool5");
        if (!canvas || !pen) return 5;
        const QImage before = editor->resultImage();
        QTest::mouseClick(pen, Qt::LeftButton);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(280, 240));
        QTest::mouseMove(canvas, QPoint(560, 280));
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(560, 280));
        QTest::qWait(300);
        if (editor->resultImage() == before || !capture("-ink")) return 6;
        const QImage inkPreview(output + "-ink.png");
        const QColor ink = sample(inkPreview, {420, 260});
        if (inkPreview.isNull() || ink.red() < 100 || ink.red() < ink.green() * 1.6) return 8;
        puts("HDR editor resize, move and annotation fixture completed");
        return 0;
    }
    const auto rect=editor->canvasGeometry().translated(geometry.topLeft());
    QFile metadata(qEnvironmentVariable("HYPRCAPTURE_HDR_EDITOR_METADATA"));
    if(!metadata.open(QIODevice::WriteOnly)) return 3;
    metadata.write(QJsonDocument(QJsonObject{{"x",rect.x()},{"y",rect.y()},{"width",rect.width()},{"height",rect.height()},
                                           {"native_hdr",editor->externalImagePresentation()}}).toJson());metadata.close();
    QProcess capture;
    capture.start("hyprctl",{"-i","0","eval","hl.plugin.hyprcapture.open(\"fullscreen\")"});
    if(!capture.waitForFinished(5000) || capture.exitCode()!=0) return 4;
    QTest::qWait(400);
    overlay.hide();
    return 0;
}

int main(int argc, char** argv) {
    if(argc>1 && (QString::fromLocal8Bit(argv[1])=="--hdr-editor-live" || QString::fromLocal8Bit(argv[1])=="--hdr-editor-regression")) return hdrEditorLive(argc,argv);
    if (argc > 1 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--pin-image")) {
        QCoreApplication child(argc, argv);
        const QStringList arguments = child.arguments();
        const int option = arguments.indexOf(QStringLiteral("--pin-ready-socket"));
        if (option < 0 || option + 1 >= arguments.size())
            return 1;
        QLocalSocket socket;
        socket.connectToServer(arguments.at(option + 1));
        if (!socket.waitForConnected(1000))
            return 1;
        const QString resultPath = qEnvironmentVariable("HYPRCAPTURE_TEST_PIN_SUCCESS");
        if (!resultPath.isEmpty()) {
            const QImage pinned(arguments.at(2));
            if (pinned.isNull()) return 1;
            const int geometryOption = arguments.indexOf(QStringLiteral("--pin-geometry"));
            if (geometryOption < 0 || geometryOption + 1 >= arguments.size()) return 1;
            QFile geometryFile(resultPath + ".geometry");
            if (!geometryFile.open(QIODevice::WriteOnly)) return 1;
            geometryFile.write(arguments.at(geometryOption + 1).toUtf8());
            geometryFile.close();
            socket.write("ready\n");
            socket.flush();
            if (socket.bytesToWrite() && !socket.waitForBytesWritten(1000)) return 1;
            QByteArray accepted;
            while (!accepted.contains('\n') && socket.waitForReadyRead(2000)) accepted += socket.readAll();
            return accepted.startsWith("accepted\n") && pinned.save(resultPath) ? 0 : 1;
        }
        socket.write("error:Injected pin failure\n");
        socket.flush();
        return socket.bytesToWrite() == 0 || socket.waitForBytesWritten(1000) ? 0 : 1;
    }
    if (argc > 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--thumbnail-window")) {
        QCoreApplication child(argc, argv);
        const QString target = qEnvironmentVariable("HYPRCAPTURE_TEST_THUMBNAIL");
        const auto arguments=child.arguments();
        const int hdrIndex=arguments.indexOf("--thumbnail-hdr-preview");
        if(hdrIndex>=0 && hdrIndex+1<arguments.size()) {
            const auto native=hyprcapture::ui::takeHdrThumbnail(arguments.at(hdrIndex+1));
            if(native.isNull()) return 2;
            float peak=0;
            for(int y=0;y<native.height();++y) {
                const auto* pixels=reinterpret_cast<const qfloat16*>(native.constScanLine(y));
                for(int x=0;x<native.width();++x) for(int c=0;c<3;++c) peak=std::max(peak,float(pixels[x*4+c]));
            }
            QFile ack(target+".hdr");
            if(!ack.open(QIODevice::WriteOnly)) return 3;
            ack.write(QByteArray::number(peak)); ack.close();
        }
        QFile argsFile(target + ".drag");
        if (argsFile.open(QIODevice::WriteOnly)) {
            const auto args = child.arguments();
            const int index = args.indexOf("--thumbnail-drag-target");
            if (index >= 0 && index + 1 < args.size()) argsFile.write(args.at(index + 1).toUtf8());
        }
        return !target.isEmpty() && QImage(QString::fromLocal8Bit(argv[2])).save(target) ? 0 : 1;
    }
    // Recording controls may enumerate sound sources. Keep that child process
    // isolated from host devices and prevent it from recursively running tests.
    if (argc > 1 && QString::fromLocal8Bit(argv[1]).startsWith(QStringLiteral("--sound-"))) {
        if (QString::fromLocal8Bit(argv[1]) == QStringLiteral("--sound-list"))
            fputs("{\"outputs\":[],\"inputs\":[],\"windows\":[]}\n", stdout);
        return 0;
    }
    // Use an isolated trusted HOME for the clipboard backend double. /tmp
    // is intentionally rejected by the production executable trust policy.
    QString fixtureHome = qEnvironmentVariable("HYPRCAPTURE_TEST_HOME", QDir::homePath());
    const auto trustedHome = [](const QString& home) {
        return hyprcapture::security::parentChainTrusted(
            QFile::encodeName(QDir(home).filePath(QStringLiteral(".hyprcapture-test"))).toStdString());
    };
    // Build runners may replace HOME with a private directory below /tmp.
    // Keep the executable trust policy intact and use the account's home for
    // our temporary backend instead. An explicit override must be trusted.
    if (!qEnvironmentVariableIsSet("HYPRCAPTURE_TEST_HOME") && !trustedHome(fixtureHome)) {
        if (const auto* account = getpwuid(geteuid()))
            fixtureHome = QFile::decodeName(account->pw_dir);
    }
    if (!trustedHome(fixtureHome)) {
        fputs("Clipboard fixture requires a home with trusted ancestors. Set HYPRCAPTURE_TEST_HOME to a trusted writable directory.\n", stderr);
        return 1;
    }
    QTemporaryDir clipboardHome(fixtureHome + QStringLiteral("/.hyprcapture-test-XXXXXX"));
    if (!clipboardHome.isValid()) {
        fputs("Cannot create clipboard fixture under the test home. Set HYPRCAPTURE_TEST_HOME to a writable directory; clipboard doubles require trusted ancestors.\n", stderr);
        return 1;
    }
    const QString bin = clipboardHome.filePath(QStringLiteral(".nix-profile/bin"));
    if (!QDir().mkpath(bin)) return 1;
    const QString clipboardPath = clipboardHome.filePath(QStringLiteral("copied.png"));
    QFile copyStub(bin + QStringLiteral("/wl-copy"));
    if (!copyStub.open(QIODevice::WriteOnly)) return 1;
    QString quotedPath = clipboardPath;
    quotedPath.replace(QChar(0x27), QStringLiteral("'\\''"));
    QString cat = QStandardPaths::findExecutable(QStringLiteral("cat"));
    const QString shell = QStandardPaths::findExecutable(QStringLiteral("sh"));
    if (cat.isEmpty() || shell.isEmpty()) {
        fputs("clipboard fixture requires cat and sh on PATH\n", stderr);
        return 1;
    }
    cat.replace(QChar(0x27), QStringLiteral("'\\''"));
    copyStub.write((QStringLiteral("#!") + shell + QStringLiteral("\nexec '") + cat +
                    QStringLiteral("' > '") + quotedPath + QStringLiteral("'\n")).toUtf8());
    copyStub.close();
    if (!copyStub.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) return 1;
    qputenv("HOME", clipboardHome.path().toUtf8());
    if (hyprcapture::ui::trustedSystemProgram(QStringLiteral("wl-copy")) != copyStub.fileName()) {
        fputs("Clipboard fixture did not resolve to the private wl-copy backend.\n", stderr);
        return 1;
    }
    qputenv("HYPRCAPTURE_TEST_CLIPBOARD", clipboardPath.toUtf8());
    QTemporaryDir environment;
    if (!environment.isValid())
        return 1;
    const QString runtime = environment.filePath(QStringLiteral("runtime"));
    if (!QDir().mkpath(runtime) || !QFile::setPermissions(runtime, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
        return 1;
    qputenv("XDG_RUNTIME_DIR", runtime.toUtf8());
    qputenv("XDG_CONFIG_HOME", environment.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", environment.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("XDG_DATA_HOME", environment.filePath(QStringLiteral("data")).toUtf8());
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    hyprcapture::ui::installUiTranslations(qEnvironmentVariable("HYPRCAPTURE_TEST_LANGUAGE", QStringLiteral("en")));
    InPlaceEditorTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "in_place_editor_test.moc"
