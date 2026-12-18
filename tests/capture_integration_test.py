"""Guard production wiring that the isolated C++ callback/renderer tests cannot link."""
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[1]
main = (root / 'src/plugin/main.cpp').read_text()
artifact = (root / 'src/plugin/artifact_capture.cpp').read_text()
# These callbacks must be connected to the real EventBus, not just unit-tested.
reload = re.search(r'g_configReloadListeners\.listen\((.*?)\n    \}\);', main, re.S)
assert reload, 'config reload callbacks are not connected'
assert 'Event::bus()->m_events.config, restoreConfigRegistrations' in reload[1]
assert 'installOverlayLayerRule();' in reload[1], 'no-animation rule lost after clearAllRules'
assert 'g_configReloadListeners.reset();' in main, 'reload callbacks survive plugin exit'
# All native standalone render entries must select isolated scene resources.
assert '#include "plugin/capture_render.inc"' in artifact
assert not re.search(r'Render::renderer\(\)->begin(?:FullFake)?Render\(', artifact), 'capture bypasses isolated render entry'
assert artifact.count('beginCaptureRender(') == 7, 'monitor/cursor/window/matte/recording-cursor/real-background route missing'
# Both CPU artifact publication and the recording framebuffer must reject the
# provisional raw prepass when the compositor did not expose a blur-only draw.
assert 'usableRealBackground(state.captured, state.requiresBlur, state.blurCaptured)' in artifact
assert 'usableRealBackground(states.front().captured, states.front().requiresBlur, states.front().blurCaptured)' in artifact
print('PASS production reload, isolated capture and background publication wiring')

# The cursor must follow window shadow reconstruction and solid-background
# assembly; otherwise transparent texels punch a hole or dark edges are repaired.
recording = artifact[artifact.index('std::optional<RecordingFrame> captureWindowRecordingFrame('):artifact.index('\n} // namespace', artifact.index('std::optional<RecordingFrame> captureWindowRecordingFrame('))]
assert recording.index('compositeRecordingCursor(') > recording.index('repairTransparentShadow(')
assert recording.index('compositeRecordingCursor(') > recording.index('compositeContentOverSolidBackground(')
assert 'readback.cursorImage = std::move(state.cursorImages[source]);' in artifact, 'cursor layer not paired with its PBO frame'
assert 'if (options.includeCursor && !options.deferCursor)' in artifact, 'deferred cursor rendered twice'
print('PASS deferred cursor placement and readback pairing')

# XWayland must bypass the Wayland-only hit tester on both scroll input paths.
scroll = (root / 'src/plugin/scroll_session.inc').read_text()
resolver = re.search(r'static SP<CWLSurfaceResource>\s+scrollSurfaceAt\(.*?\n\}', scroll, re.S)
assert resolver, 'scroll input has no shared XWayland-safe surface resolver'
assert 'if (window->backend().isX11())' in resolver[0]
assert 'window->wlSurface() ? window->wlSurface()->resource() : nullptr' in resolver[0]
assert 'surfaceLocalToBuffer(' in resolver[0] and 'IGeometric::GEOMETRIC_CURRENT' in resolver[0]
assert scroll.count('.windowSurfaceAt(') == resolver[0].count('.windowSurfaceAt(') == 1
assert 'scrollSurfaceAt(input.position, window, local)' in scroll
assert 'scrollSurfaceAt(point, window, local)' in scroll
deliver = scroll[scroll.index('void scrollDeliver('):scroll.index('void scrollInput(')]
assert re.search(r'if \(!surface \|\| !window->wlSurface\(\)\)\s*\{\s*s.failed = true;\s*return;', deliver)
print('PASS XWayland-safe scroll surface wiring and missing-root guard')
