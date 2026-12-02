#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace hyprcapture {

enum class CaptureMode { Fullscreen, Region, Window };
enum class FullscreenScope { All, Current, PerMonitor };
enum class OverlayScope { Fix, Focus, All };
enum class WindowBackground { White, Black, FollowSystem, Real, Transparent };
enum class DecorationPolicy { Keep, Remove };
enum class WindowWheelScope { Workspace, UnderCursor };
enum class RecordAudio { Off, System, Microphone, Mix };
enum class RecordWindowBackend { Auto, Compositor, GsrVisible };
enum class NotificationBackend { Hyprland, System };
enum class WatermarkPosition { UpLeft, UpMiddle, UpRight, LeftMiddle, Central, RightMiddle, DownLeft, DownMiddle, DownRight };

struct OcrConfig {
    std::string mode = "off";
    std::string engine = "tesseract";
    std::string languages = "eng+chi_sim";
    std::string command;
    std::string output = "text";
    std::string apiUrl;
    std::string apiKey;
    std::int64_t timeout = 30; // seconds, 1..86400
};

// Empty means valid. Configuration strings never undergo shell expansion.
std::string validateOcrConfig(const OcrConfig& config);
// Parses one of the eight ocr_* keys; leaves config unchanged on error.
bool setOcrConfigValue(OcrConfig& config, std::string_view key, std::string_view value, std::string& error);

struct CaptureDefaults {
    OcrConfig        ocr;
    CaptureMode      mode = CaptureMode::Region;
    FullscreenScope  fullscreenScope = FullscreenScope::All;
    OverlayScope     overlayScope = OverlayScope::Fix;
    WindowBackground windowBackground = WindowBackground::FollowSystem;
    DecorationPolicy windowBorder = DecorationPolicy::Keep;
    DecorationPolicy windowShadow = DecorationPolicy::Keep;
    NotificationBackend notificationBackend = NotificationBackend::System;
    bool             save = true;
    bool             clipboard = true;
    bool             showThumbnail = true;
    bool             inPlaceEditToolbar = false; // Per-launch choice, not a plugin configuration option.
    bool             screenshotNotification = true;
    bool             includeCursor = false;
    bool             rememberSettings = false;
    bool             allowQuick = false;
    bool             confirmBeforeCapture = false;
    bool             fushionMode = true;
    bool             selectionGuides = true;
    bool             captureFullscreenClientsAsMonitor = false;
    bool             dynamicWindowMetadata = true;
    bool             windowWheelScroll = true;
    WindowWheelScope windowWheelScope = WindowWheelScope::Workspace;
    std::string      fullscreenPreviewRounding = "auto";
    std::string      language = "auto";
    std::string      saveDir = "$XDG_PICTURES_DIR/Screenshots";
    bool             hdrSaveSdr = false;
    std::string      hdrDragFormat = "heic";
    std::string      hdrClipboardFormat = "heic";
    bool             showHdrControl = true;
    std::string      screenshotFormat = "png"; // png (SDR) or heic (HDR)
    std::string      filenameTemplate = "Screenshot-%Y-%m-%d-%H%M%S.png";
    std::string      notificationTitleTemplate = "Screenshot captured";
    std::string      notificationBodyTemplate = "Saved {filename} ({window_title})";
    std::string      helper;
    std::string      recordSaveDir = "$XDG_VIDEOS_DIR/Screenrecords";
    std::string      recordFilenameTemplate = "Recording-%Y-%m-%d-%H%M%S.mp4";
    std::string      recordFormat = "mp4";
    std::string      recordTransparentFormat = "webm";
    std::string      recordCodec = "auto";
    std::string      recordTransparentCodec = "auto";
    bool             recordSolidAlpha = false;
    std::string      recordPreset = "veryfast";
    std::string      recordGsrFlags;
    RecordAudio      recordAudio = RecordAudio::Off;
    std::int64_t     recordAudioEchoCancellation = -1; // -1 auto, 0 off, 1 on
    std::string      recordAudioEchoBackend = "cpu"; // npu is experimental/explicit
    std::string      recordAudioMix = "voice-priority";
    std::int64_t     recordAudioSystemGain = 0; // dB; -61 means muted
    std::int64_t     recordAudioMicGain = 0;
    std::string      recordAudioOutput = "auto";
    std::string      recordAudioInput = "default";
    RecordWindowBackend recordWindowBackend = RecordWindowBackend::Auto;
    std::int64_t     recordFps = 30;
    std::string      recordFpsOptions = "15 24 30 60";
    std::int64_t     recordWindowFpsLimit = 12;
    std::int64_t     recordWindowRealBgFpsLimit = 8;
    std::int64_t     recordMaxSeconds = 0;
    std::int64_t     recordCountdownSeconds = 0;
    std::int64_t     thumbnailTimeoutMs = 5000;
    std::string      thumbnailMonitor = "active";
    std::int64_t thumbnailMaxWidth = 180;
    std::int64_t thumbnailMaxHeight = 120;
    std::int64_t thumbnailMargin = 24;
    std::int64_t thumbnailRounding = 0;
    std::int64_t thumbnailOpacity = 100;
    std::int64_t thumbnailBorderSize = 0;
    std::string thumbnailPosition = "bottom_right";
    std::string thumbnailBorderColor = "";
    bool thumbnailAnimation = true;
    std::string      watermark;
    WatermarkPosition watermarkPosition = WatermarkPosition::Central;
    std::string      watermarkWidth = "20%";
    std::string      watermarkOffset = "0 0";
};

struct FilenameMetadata {
    std::string windowClass;
    std::string windowTitle;
};

CaptureMode parseCaptureMode(std::string_view value, CaptureMode fallback = CaptureMode::Region);
FullscreenScope parseFullscreenScope(std::string_view value, FullscreenScope fallback = FullscreenScope::All);
OverlayScope parseOverlayScope(std::string_view value, OverlayScope fallback = OverlayScope::Fix);
WindowBackground parseWindowBackground(std::string_view value, WindowBackground fallback = WindowBackground::FollowSystem);
DecorationPolicy parseDecorationPolicy(std::string_view value, DecorationPolicy fallback = DecorationPolicy::Keep);
WindowWheelScope parseWindowWheelScope(std::string_view value, WindowWheelScope fallback = WindowWheelScope::Workspace);
RecordAudio parseRecordAudio(std::string_view value, RecordAudio fallback = RecordAudio::Off);
RecordWindowBackend parseRecordWindowBackend(std::string_view value, RecordWindowBackend fallback = RecordWindowBackend::Auto);
NotificationBackend parseNotificationBackend(std::string_view value, NotificationBackend fallback = NotificationBackend::System);
WatermarkPosition parseWatermarkPosition(std::string_view value, WatermarkPosition fallback = WatermarkPosition::Central);
std::string normalizeRecordFormat(std::string_view value);
bool recordFormatIsImageAnimation(std::string_view value);

std::string toString(CaptureMode value);
std::string toString(FullscreenScope value);
std::string toString(OverlayScope value);
std::string toString(WindowBackground value);
std::string toString(DecorationPolicy value);
std::string toString(WindowWheelScope value);
std::string toString(RecordAudio value);
std::string toString(RecordWindowBackend value);
std::string toString(NotificationBackend value);
std::string toString(WatermarkPosition value);

std::filesystem::path expandUserPath(std::string_view path);
std::string sanitizeFilenameVariable(std::string_view value);
FilenameMetadata resolveFilenameMetadata(bool dynamicWindowMetadata,
                                         CaptureMode mode,
                                         const FilenameMetadata& selectedWindow,
                                         const FilenameMetadata& legacyWindow,
                                         std::size_t fullscreenWindowCount,
                                         const FilenameMetadata& singleFullscreenWindow);
std::string makeTimestampedFilename(std::string_view filenameTemplate,
                                    std::string_view windowClass = {},
                                    std::string_view windowTitle = {});
std::string formatScreenshotNotificationTemplate(std::string_view notificationTemplate,
                                                 CaptureMode mode,
                                                 std::string_view windowClass,
                                                 std::string_view windowTitle,
                                                 std::string_view filename,
                                                 std::string_view path);

} // namespace hyprcapture
