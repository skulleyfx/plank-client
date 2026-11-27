#include <Limelight.h>
#include <plank.h>
#include <SDL3/SDL.h>
#include "streaming/input/input.h"
#include "streaming/session.h"
#include "streaming/plankwaylandcursor.h"
#include "streaming/streamutils.h"
#include "utils.h"

#ifdef Q_OS_WIN32
#include "streaming/plankwin32cursor.h"
#endif

#ifdef HAVE_LIBINPUT_TABLET
#include "streaming/input/linuxwacom.h"
#include "streaming/input/linuxrawwacom.h"
#endif

#include <QtGlobal>
#include <QDir>
#include <QGuiApplication>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

SdlInputHandler::SdlInputHandler(StreamingPreferences& prefs,
                                 int streamWidth,
                                 int streamHeight)
    : m_Window(nullptr),
      m_NeedsManualCaptureOnLeave(false),
      m_MouseWasInVideoRegion(false),
      m_PendingMouseButtonsAllUpOnVideoRegionLeave(false),
      m_PenTipDown(false),
      m_PenButtons(0),
      m_PenPressure(0.0f),
      m_PenDistance(0.0f),
      m_PenTiltX(0.0f),
      m_PenTiltY(0.0f),
      m_PenRotation(0),
      m_PenTilt(0),
      m_PenEraser(false),
      m_PenLastLogTime(0),
      m_PenPressureSeen(false),
      m_PenSideButtonsSwapped(false),
      m_PenSideButtonAction{prefs.penLowerButton, prefs.penUpperButton},
      m_PenSdlOffsetX(0.0f),
      m_PenSdlOffsetY(0.0f),
      m_PointerRegionLockActive(false),
      m_PointerRegionLockToggledByUser(false),
      m_LocalToolbarAvailable(false),
      m_LocalCursorSupported(false),
      m_RemoteCursorVisible(true),
      m_CompositorCursorRequestedVisible(true),
      m_TabletCursorActive(false),
      m_FakeMouseCaptureActive(false),
      m_KeyboardCaptureActive(false),
      m_CaptureSystemKeysMode(prefs.captureSysKeysMode),
      m_MouseCursorCapturedVisibilityState(false),
      m_StreamDimensions(
          (static_cast<std::uint64_t>(streamWidth) << 32) |
          static_cast<std::uint32_t>(streamHeight))
{
    installPenPositionHook();
    // System keys are always captured when running without a DE
    if (!WMUtils::isRunningDesktopEnvironment()) {
        m_CaptureSystemKeysMode = StreamingPreferences::CSK_ALWAYS;
    }

    // Native SDL3 auto-capture is used; the SDL2 leave workaround is obsolete.
    m_NeedsManualCaptureOnLeave = false;

    // Opt-out of SDL's built-in Alt+Tab handling while keyboard grab is enabled
    SDL_SetHint(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "0");

    // Allow clicks to pass through to us when focusing the window. If we're in
    // absolute mouse mode, this will avoid the user having to click twice to
    // trigger a click on the host if the Moonlight window is not focused. In
    // relative mode, the click event will trigger the mouse to be recaptured.
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

    // Populate special key combo configuration
    m_SpecialKeyCombos[KeyComboQuit].keyCombo = KeyComboQuit;
    m_SpecialKeyCombos[KeyComboQuit].keyCode = SDLK_Q;
    m_SpecialKeyCombos[KeyComboQuit].scanCode = SDL_SCANCODE_Q;
    m_SpecialKeyCombos[KeyComboQuit].enabled = true;

    m_SpecialKeyCombos[KeyComboUngrabInput].keyCombo = KeyComboUngrabInput;
    m_SpecialKeyCombos[KeyComboUngrabInput].keyCode = SDLK_Z;
    m_SpecialKeyCombos[KeyComboUngrabInput].scanCode = SDL_SCANCODE_Z;
    m_SpecialKeyCombos[KeyComboUngrabInput].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboToggleFullScreen].keyCombo = KeyComboToggleFullScreen;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].keyCode = SDLK_X;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].scanCode = SDL_SCANCODE_X;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].keyCombo = KeyComboToggleStatsOverlay;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].keyCode = SDLK_S;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].scanCode = SDL_SCANCODE_S;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleMinimize].keyCombo = KeyComboToggleMinimize;
    m_SpecialKeyCombos[KeyComboToggleMinimize].keyCode = SDLK_D;
    m_SpecialKeyCombos[KeyComboToggleMinimize].scanCode = SDL_SCANCODE_D;
    m_SpecialKeyCombos[KeyComboToggleMinimize].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboPasteText].keyCombo = KeyComboPasteText;
    m_SpecialKeyCombos[KeyComboPasteText].keyCode = SDLK_V;
    m_SpecialKeyCombos[KeyComboPasteText].scanCode = SDL_SCANCODE_V;
    m_SpecialKeyCombos[KeyComboPasteText].enabled = true;

    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].keyCombo = KeyComboTogglePointerRegionLock;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].keyCode = SDLK_L;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].scanCode = SDL_SCANCODE_L;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].keyCombo = KeyComboToggleKeyboardGrab;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].keyCode = SDLK_K;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].scanCode = SDL_SCANCODE_K;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].enabled =
            WMUtils::isRunningDesktopEnvironment();
}

void SdlInputHandler::setStreamDimensions(int streamWidth, int streamHeight)
{
    SDL_assert(streamWidth > 0);
    SDL_assert(streamHeight > 0);
    m_StreamDimensions.store(
                (static_cast<std::uint64_t>(streamWidth) << 32) |
                static_cast<std::uint32_t>(streamHeight),
                std::memory_order_relaxed);
}

QSize SdlInputHandler::streamDimensions() const
{
    const std::uint64_t dimensions =
            m_StreamDimensions.load(std::memory_order_relaxed);
    return QSize(static_cast<int>(dimensions >> 32),
                 static_cast<int>(dimensions & 0xffffffffu));
}

SdlInputHandler::~SdlInputHandler()
{
    removePenPositionHook();
#ifdef HAVE_LIBINPUT_TABLET
    m_LinuxWacomInput.reset();
    m_LinuxRawWacomInput.reset();
#endif

    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setVisible(false);
        output.cursor->dispatchPending();
    }
    m_WaylandTabletCursorOutputs.clear();
#ifdef Q_OS_WIN32
    m_Win32ViewerCursor.reset();
#endif

    if (m_RemoteCursor != nullptr) {
        SDL_DestroyCursor(m_RemoteCursor);
        m_RemoteCursor = nullptr;
    }

#ifdef STEAM_LINK
    // Hide SDL's cursor on Steam Link after quitting the stream.
    // FIXME: We should also do this for other situations where SDL
    // and Qt will draw their own mouse cursors like KMSDRM or RPi
    // video backends.
    setCursorVisible(false);
#endif
}

void SdlInputHandler::setWindow(SDL_Window *window)
{
    m_Window = window;
    attachPenPressureSource(m_Window);
    m_LocalCursorSupported =
            (LiGetHostFeatureFlags() & LI_FF_LOCAL_CURSOR) != 0;
    if (m_LocalCursorSupported) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "PLANK local cursor transport enabled");
        setCursorVisible(true);
        ensureWaylandTabletCursorAttached(m_Window);
    }
    else {
        // Session accepts this only for the authenticated embedded-cursor
        // contract. Keep the local pointer for toolbar/letterbox interaction.
        m_MouseCursorCapturedVisibilityState = false;
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "PLANK embedded host cursor enabled");
    }
#ifdef HAVE_LIBINPUT_TABLET
    if (m_ViewOnly) {
        // A viewer's tablet must not reach the host.
        return;
    }
    const auto requestTabletCursor = [this]() {
        if (!m_TabletCursorActivationPending.exchange(true)) {
            Session::postTabletCursorActivationEvent();
        }
    };
    if (qEnvironmentVariableIntValue("PLANK_EXTERNAL_WACOM_BRIDGE") != 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                    "Normalized Wacom capture disabled for external raw-HID qualification");
    }
    else if ((LiGetHostFeatureFlags() &
              (LI_FF_RAW_HID_TABLET | LI_FF_RAW_HID_FOCUS_SUSPEND)) ==
             (LI_FF_RAW_HID_TABLET | LI_FF_RAW_HID_FOCUS_SUSPEND)) {
        const PlankWacomTransportDecision decision =
            plankWacomTransportForConnectedDevice();
        if (decision.transport == PlankWacomTransport::NormalizedPen) {
            if ((LiGetHostFeatureFlags() & LI_FF_PEN_TOUCH_EVENTS) != 0) {
                SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                            "Using normalized pen transport for first-generation Intuos Pro %04x:%04x",
                            static_cast<unsigned int>(decision.vendor),
                            static_cast<unsigned int>(decision.product));
                m_LinuxWacomInput.reset(new LinuxWacomInput(requestTabletCursor));
                m_LinuxWacomInput->setActive(
                    (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0);
            }
            else {
                SDL_LogError(SDL_LOG_CATEGORY_INPUT,
                             "Host lacks normalized pen support required by first-generation Intuos Pro %04x:%04x",
                             static_cast<unsigned int>(decision.vendor),
                             static_cast<unsigned int>(decision.product));
            }
        }
        else {
            m_LinuxRawWacomInput.reset(new LinuxRawWacomInput(requestTabletCursor));
            m_LinuxRawWacomInput->setActive(
                (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0);
        }
    }
    else if ((LiGetHostFeatureFlags() & LI_FF_PEN_TOUCH_EVENTS) != 0) {
        m_LinuxWacomInput.reset(new LinuxWacomInput(requestTabletCursor));
        m_LinuxWacomInput->setActive(
            (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0);
    }
#endif
}

void SdlInputHandler::setViewOnly(bool viewOnly)
{
    if (viewOnly == m_ViewOnly) {
        return;
    }
    if (viewOnly) {
        if (m_Window != nullptr) {
            // Control was handed back mid-stream: let go of everything held
            // on the host and of the local pointer and keyboard while input
            // still flows.
            raiseAllKeys();
            setCaptureActive(false);
        }
        m_ViewOnly = true;
        m_ViewerSession = true;
        // A viewer's local pointer goes back to the system shape; the host
        // pointer is drawn at the host's position instead.
        if (m_RemoteCursor != nullptr) {
            SDL_SetCursor(SDL_GetDefaultCursor());
            SDL_DestroyCursor(m_RemoteCursor);
            m_RemoteCursor = nullptr;
        }
        // These combos type into or grab the host, which a viewer never does.
        m_UngrabComboEnabledBeforeViewOnly =
                m_SpecialKeyCombos[KeyComboUngrabInput].enabled;
        m_SpecialKeyCombos[KeyComboPasteText].enabled = false;
        m_SpecialKeyCombos[KeyComboUngrabInput].enabled = false;
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                    "PLANK view-only session: local input is not sent to the host");
    }
    else {
        // A shared-screen viewer was given the mouse and keyboard. Pasting
        // text stays off: clipboard never flows from a viewer.
        m_ViewOnly = false;
        m_SpecialKeyCombos[KeyComboUngrabInput].enabled =
                m_UngrabComboEnabledBeforeViewOnly;
        // The local pointer now drives the host, so it takes the host's
        // shape like a controller's does. Later shapes arrive through
        // applyPendingRemoteCursor().
        if (m_LocalCursorSupported && m_AppliedRemoteCursorValid) {
            setLocalCursorShape(m_AppliedRemoteCursor);
        }
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                    "PLANK shared screen: local input reaches the host");
    }
    if (m_Window != nullptr) {
        updateWin32ViewerCursor(false);
    }
}

void SdlInputHandler::setPresentationLayout(
        const PlankPresentationLayout& layout)
{
    m_PresentationLayout = layout;
    if (m_PresentationLayout.outputs.isEmpty() && m_Window != nullptr) {
        int width = 0;
        int height = 0;
        SDL_GetWindowSizeInPixels(m_Window, &width, &height);
        m_PresentationLayout.canvasSize = QSize(qMax(1, width), qMax(1, height));
        m_PresentationLayout.outputs.append(
            {m_Window, QRect(QPoint(0, 0), m_PresentationLayout.canvasSize), true});
    }
    reconcileWaylandTabletCursorOutputs();
    updateTabletCursorVisibility();
    updatePointerRegionLock();
    updateWin32ViewerCursor(false);
}

void SdlInputHandler::refreshWaylandTabletCursorParents()
{
    if (!m_LocalCursorSupported) {
        return;
    }

    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setVisible(false);
        output.cursor->dispatchPending();
    }
    m_WaylandTabletCursorOutputs.clear();

    // SDL_CreateRenderer() may replace a Wayland window's native wl_surface.
    // A replacement proxy can reuse the same client address, so raw pointer
    // identity cannot reliably prove that an existing subsurface still has a
    // live parent. Rebuild from the final SDL windows after renderer setup.
    reconcileWaylandTabletCursorOutputs();
    updateTabletCursorVisibility();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Refreshed PLANK Wacom cursor parents for %zu presentation output%s",
                m_WaylandTabletCursorOutputs.size(),
                m_WaylandTabletCursorOutputs.size() == 1 ? "" : "s");
}

bool SdlInputHandler::handleRemoteCursorChunk(const unsigned char* data,
                                              unsigned int length)
{
    if (data == nullptr || length < sizeof(PLANK_CURSOR_WIRE_HEADER) ||
            length > sizeof(PLANK_CURSOR_WIRE_HEADER) + PLANK_CURSOR_MAX_CHUNK_SIZE) {
        return false;
    }

    PLANK_CURSOR_WIRE_HEADER wire;
    std::memcpy(&wire, data, sizeof(wire));
    const std::uint32_t magic = qFromLittleEndian(wire.magic);
    const std::uint16_t version = qFromLittleEndian(wire.version);
    const std::uint16_t pixelFormat = qFromLittleEndian(wire.pixelFormat);
    const std::uint32_t flags = qFromLittleEndian(wire.flags);
    const std::uint64_t generation = qFromLittleEndian(wire.generation);
    const std::uint32_t width = qFromLittleEndian(wire.width);
    const std::uint32_t height = qFromLittleEndian(wire.height);
    const std::uint32_t hotspotX = qFromLittleEndian(wire.hotspotX);
    const std::uint32_t hotspotY = qFromLittleEndian(wire.hotspotY);
    const std::uint32_t imageSize = qFromLittleEndian(wire.imageSize);
    const std::uint32_t chunkOffset = qFromLittleEndian(wire.chunkOffset);
    const std::uint32_t chunkSize = qFromLittleEndian(wire.chunkSize);
    constexpr std::uint32_t knownFlags = PLANK_CURSOR_FLAG_VISIBLE |
                                          PLANK_CURSOR_FLAG_FIRST_CHUNK |
                                          PLANK_CURSOR_FLAG_LAST_CHUNK;

    if (magic != PLANK_CURSOR_WIRE_MAGIC || version != PLANK_CURSOR_WIRE_VERSION ||
            pixelFormat != PLANK_CURSOR_PIXEL_FORMAT_ARGB8888 ||
            (flags & ~knownFlags) != 0 || width == 0 || height == 0 ||
            width > PLANK_CURSOR_MAX_DIMENSION || height > PLANK_CURSOR_MAX_DIMENSION ||
            imageSize != width * height * 4U || imageSize > PLANK_CURSOR_MAX_IMAGE_SIZE ||
            hotspotX >= width || hotspotY >= height ||
            chunkSize > PLANK_CURSOR_MAX_CHUNK_SIZE ||
            sizeof(wire) + chunkSize != length ||
            chunkOffset > imageSize || chunkSize > imageSize - chunkOffset) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "Rejected malformed PLANK local cursor chunk");
        return false;
    }

    std::lock_guard<std::mutex> lock(m_RemoteCursorMutex);
    if ((flags & PLANK_CURSOR_FLAG_FIRST_CHUNK) != 0) {
        if (chunkOffset != 0) {
            return false;
        }
        m_RemoteCursorAssembly = {};
        m_RemoteCursorAssembly.generation = generation;
        m_RemoteCursorAssembly.width = width;
        m_RemoteCursorAssembly.height = height;
        m_RemoteCursorAssembly.hotspotX = hotspotX;
        m_RemoteCursorAssembly.hotspotY = hotspotY;
        m_RemoteCursorAssembly.flags = flags & PLANK_CURSOR_FLAG_VISIBLE;
        m_RemoteCursorAssembly.pixels.resize(imageSize);
        m_RemoteCursorAssemblyActive = true;
    }

    if (!m_RemoteCursorAssemblyActive ||
            generation != m_RemoteCursorAssembly.generation ||
            width != m_RemoteCursorAssembly.width ||
            height != m_RemoteCursorAssembly.height ||
            hotspotX != m_RemoteCursorAssembly.hotspotX ||
            hotspotY != m_RemoteCursorAssembly.hotspotY ||
            (flags & PLANK_CURSOR_FLAG_VISIBLE) != m_RemoteCursorAssembly.flags ||
            chunkOffset != m_RemoteCursorAssembly.nextOffset) {
        m_RemoteCursorAssemblyActive = false;
        return false;
    }

    std::memcpy(m_RemoteCursorAssembly.pixels.data() + chunkOffset,
                data + sizeof(wire), chunkSize);
    m_RemoteCursorAssembly.nextOffset += chunkSize;

    if ((flags & PLANK_CURSOR_FLAG_LAST_CHUNK) == 0) {
        return false;
    }
    if (m_RemoteCursorAssembly.nextOffset != imageSize) {
        m_RemoteCursorAssemblyActive = false;
        return false;
    }

    m_ReadyRemoteCursor = std::move(m_RemoteCursorAssembly);
    m_ReadyRemoteCursorValid = true;
    m_RemoteCursorAssemblyActive = false;
    return !m_RemoteCursorUpdatePending.exchange(true);
}

bool SdlInputHandler::setLocalCursorShape(RemoteCursorState& cursor)
{
    SDL_Surface* surface = SDL_CreateSurfaceFrom(
                static_cast<int>(cursor.width),
                static_cast<int>(cursor.height),
                SDL_PIXELFORMAT_ARGB8888,
                cursor.pixels.data(),
                static_cast<int>(cursor.width * 4U));
    if (surface == nullptr) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "Failed to create PLANK cursor surface: %s",
                    SDL_GetError());
        return false;
    }

    SDL_Cursor* replacement = SDL_CreateColorCursor(
                surface,
                static_cast<int>(cursor.hotspotX),
                static_cast<int>(cursor.hotspotY));
    SDL_DestroySurface(surface);
    if (replacement == nullptr) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "Failed to create PLANK compositor cursor: %s",
                    SDL_GetError());
        return false;
    }

    SDL_SetCursor(replacement);
    if (m_RemoteCursor != nullptr) {
        SDL_DestroyCursor(m_RemoteCursor);
    }
    m_RemoteCursor = replacement;
    return true;
}

void SdlInputHandler::applyPendingRemoteCursor()
{
    RemoteCursorState cursor;
    {
        std::lock_guard<std::mutex> lock(m_RemoteCursorMutex);
        if (!m_ReadyRemoteCursorValid) {
            m_RemoteCursorUpdatePending.store(false);
            return;
        }
        cursor = std::move(m_ReadyRemoteCursor);
        m_ReadyRemoteCursorValid = false;
        m_RemoteCursorUpdatePending.store(false);
    }

#ifdef Q_OS_WIN32
    // Windows hides its mouse pointer while a pen is in use, and a Windows
    // host passes that on, so the user's cursor vanished while drawing.
    // For a Windows host the pen's cursor is the local one (see
    // activateWin32PenCursor()), so it keeps the last shape the host showed
    // while the pen is active; the next visible shape replaces it as usual.
    if (!m_ViewOnly && m_AppliedRemoteCursorValid &&
            (cursor.flags & PLANK_CURSOR_FLAG_VISIBLE) == 0 &&
            (LiGetHostFeatureFlags() & LI_FF_RAW_HID_TABLET) == 0 &&
            m_LastPenEventTicks != 0 &&
            SDL_GetTicks() - m_LastPenEventTicks < 1000) {
        return;
    }
#endif

    const bool firstCursor = !m_AppliedRemoteCursorValid;
    // A viewer's local pointer is not the host's pointer, so it keeps the
    // system shape; the host's shape is only drawn at the host's position.
    if (!m_ViewOnly && !setLocalCursorShape(cursor)) {
        return;
    }
    m_RemoteCursorVisible =
            (cursor.flags & PLANK_CURSOR_FLAG_VISIBLE) != 0;
    m_AppliedRemoteCursor = cursor;
    m_AppliedRemoteCursorValid = true;
    reconcileWaylandTabletCursorOutputs();
    const QImage cursorImage(
                m_AppliedRemoteCursor.pixels.data(),
                static_cast<int>(m_AppliedRemoteCursor.width),
                static_cast<int>(m_AppliedRemoteCursor.height),
                static_cast<int>(m_AppliedRemoteCursor.width * 4U),
                QImage::Format_ARGB32_Premultiplied);
    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setImage(
                cursorImage,
                static_cast<int>(m_AppliedRemoteCursor.hotspotX),
                static_cast<int>(m_AppliedRemoteCursor.hotspotY));
        output.cursor->dispatchPending();
    }
    updateTabletCursorVisibility();
    updateWin32ViewerCursor(true);
    if (isCaptureActive()) {
        setCursorVisible(!m_MouseWasInVideoRegion || m_RemoteCursorVisible);
    }

    if (firstCursor) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Applied first PLANK local cursor (%ux%u hotspot %u,%u visible=%d)",
                    cursor.width, cursor.height, cursor.hotspotX, cursor.hotspotY,
                    m_RemoteCursorVisible ? 1 : 0);
    }
    else {
        SDL_LogDebug(SDL_LOG_CATEGORY_INPUT,
                     "Applied PLANK local cursor generation %llu (%ux%u hotspot %u,%u visible=%d)",
                     static_cast<unsigned long long>(cursor.generation),
                     cursor.width, cursor.height, cursor.hotspotX, cursor.hotspotY,
                     m_RemoteCursorVisible ? 1 : 0);
    }
}

bool SdlInputHandler::handleRemoteCursorPosition(
        const unsigned char* data, unsigned int length)
{
    if (data == nullptr || length != sizeof(PLANK_CURSOR_POSITION_WIRE_MESSAGE)) {
        return false;
    }

    PLANK_CURSOR_POSITION_WIRE_MESSAGE wire;
    std::memcpy(&wire, data, sizeof(wire));
    RemoteCursorPosition position;
    const std::uint32_t magic = qFromLittleEndian(wire.magic);
    const std::uint16_t version = qFromLittleEndian(wire.version);
    const std::uint16_t reserved = qFromLittleEndian(wire.reserved);
    position.sequence = qFromLittleEndian(wire.sequence);
    position.x = qFromLittleEndian(wire.x);
    position.y = qFromLittleEndian(wire.y);
    position.frameWidth = qFromLittleEndian(wire.frameWidth);
    position.frameHeight = qFromLittleEndian(wire.frameHeight);

    const QSize streamSize = streamDimensions();
    if (magic != PLANK_CURSOR_POSITION_WIRE_MAGIC ||
            version != PLANK_CURSOR_POSITION_WIRE_VERSION || reserved != 0 ||
            position.sequence == 0 || position.frameWidth == 0 ||
            position.frameHeight == 0 || position.x >= position.frameWidth ||
            position.y >= position.frameHeight ||
            position.frameWidth != static_cast<std::uint32_t>(streamSize.width()) ||
            position.frameHeight != static_cast<std::uint32_t>(streamSize.height())) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "Rejected malformed PLANK cursor position");
        return false;
    }

    std::lock_guard<std::mutex> lock(m_RemoteCursorPositionMutex);
    if (position.sequence <= m_HighestRemoteCursorPositionSequence) {
        return false;
    }
    m_HighestRemoteCursorPositionSequence = position.sequence;
    m_ReadyRemoteCursorPosition = position;
    m_ReadyRemoteCursorPositionValid = true;
    return !m_RemoteCursorPositionUpdatePending.exchange(true);
}

void SdlInputHandler::applyPendingRemoteCursorPosition()
{
    RemoteCursorPosition position;
    {
        std::lock_guard<std::mutex> lock(m_RemoteCursorPositionMutex);
        if (!m_ReadyRemoteCursorPositionValid) {
            m_RemoteCursorPositionUpdatePending.store(false);
            return;
        }
        position = m_ReadyRemoteCursorPosition;
        m_ReadyRemoteCursorPositionValid = false;
        m_RemoteCursorPositionUpdatePending.store(false);
    }

    m_AppliedRemoteCursorPosition = position;
    m_AppliedRemoteCursorPositionValid = true;
    m_AppliedRemoteCursorPositionSequence = position.sequence;
    updateWin32ViewerCursor(false);
    SDL_Window* targetWindow = nullptr;
    int x = 0;
    int y = 0;
    if (!mapRemoteCursorPositionToWindow(position, targetWindow, x, y)) {
        return;
    }
    PlankWaylandCursor* cursor =
            ensureWaylandTabletCursorAttached(targetWindow);
    if (cursor == nullptr) {
        return;
    }
    cursor->setPosition(x, y);
    cursor->dispatchPending();
    updateTabletCursorVisibility();
}

void SdlInputHandler::applyPendingTabletCursorActivation()
{
    // A mouse or toolbar event can cancel tablet ownership after this SDL event
    // was queued. Never let that stale event steal ownership back.
    if (!m_TabletCursorActivationPending.load()) {
        return;
    }
    if (!m_LocalCursorSupported) {
        m_TabletCursorActivationPending.store(false);
        if (isCaptureActive()) setCursorVisible(false);
        return;
    }
    reconcileWaylandTabletCursorOutputs();
    if (!m_LocalCursorSupported || !isCaptureActive() ||
            m_WaylandTabletCursorOutputs.empty()) {
        m_TabletCursorActivationPending.store(false);
        return;
    }

    if (!m_TabletCursorActive) {
        m_TabletCursorActive = true;
        m_TabletCursorActivationSequence =
                m_AppliedRemoteCursorPositionSequence;
        SDL_HideCursor();
        updateTabletCursorVisibility();
        SDL_LogDebug(SDL_LOG_CATEGORY_INPUT,
                     "Switched to host-authoritative Wacom cursor position");
    }
}

void SdlInputHandler::raiseAllKeys()
{
    // A pen side button set to left-click is a mouse button held on the
    // host: release it too (focus loss, hand-off, reconnect, session end).
    m_PenPhysicalSideButtons = 0;
    setPenLeftClick(false);

    if (m_KeysDown.isEmpty()) {
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Raising %d keys",
                (int)m_KeysDown.count());

    for (auto keyDown : std::as_const(m_KeysDown)) {
        LiSendKeyboardEvent(keyDown, KEY_ACTION_UP, 0);
    }

    m_KeysDown.clear();
}

void SdlInputHandler::notifyMouseLeave()
{
    // SDL on Windows doesn't send the mouse button up until the mouse re-enters the window
    // after leaving it. This breaks some of the Aero snap gestures, so we'll capture it to
    // allow us to receive the mouse button up events later.
    //
    // On macOS and X11, capturing the mouse allows us to receive mouse motion outside the
    // window (button up already worked without capture).
    if (m_NeedsManualCaptureOnLeave && isCaptureActive()) {
        // NB: Not using SDL_GetGlobalMouseState() because we want our state not the system's
        Uint32 mouseState = SDL_GetMouseState(nullptr, nullptr);
        for (Uint32 button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; button++) {
            if (mouseState & SDL_BUTTON_MASK(button)) {
                SDL_CaptureMouse(true);
                break;
            }
        }
    }
}

void SdlInputHandler::notifyFocusLost()
{
    activateCompositorCursor();
#ifdef HAVE_LIBINPUT_TABLET
    if (m_LinuxWacomInput) {
        m_LinuxWacomInput->setActive(false);
    }
    if (m_LinuxRawWacomInput) {
        m_LinuxRawWacomInput->setActive(false);
    }
#endif

    // Raise all keys that are currently pressed. If we don't do this, certain keys
    // used in shortcuts that cause focus loss (such as Alt+Tab) may get stuck down.
    raiseAllKeys();
}

void SdlInputHandler::notifyFocusGained()
{
#ifdef HAVE_LIBINPUT_TABLET
    if (m_LinuxWacomInput) {
        m_LinuxWacomInput->setActive(true);
    }
    if (m_LinuxRawWacomInput) {
        m_LinuxRawWacomInput->setActive(true);
    }
#endif
}

void SdlInputHandler::handleRawHidControl(const unsigned char* data,
                                          unsigned int length)
{
#ifdef HAVE_LIBINPUT_TABLET
    if (m_LinuxRawWacomInput) {
        m_LinuxRawWacomInput->handleControl(data, length);
    }
#else
    Q_UNUSED(data);
    Q_UNUSED(length);
#endif
}

void SdlInputHandler::beginRawHidReconnect()
{
#ifdef HAVE_LIBINPUT_TABLET
    if (m_LinuxRawWacomInput) {
        m_LinuxRawWacomInput->beginReconnect();
    }
#endif
}

void SdlInputHandler::finishRawHidReconnect()
{
#ifdef HAVE_LIBINPUT_TABLET
    if (m_LinuxRawWacomInput) {
        m_LinuxRawWacomInput->finishReconnect();
    }
#endif
}

void SdlInputHandler::resetRemoteCursorPositionEpoch()
{
    // The login-screen and authenticated-desktop media workers each start
    // their cursor position sequence at one. The input handler survives that
    // handoff, so discard the old worker's high-water mark once its transport
    // has stopped or the new worker's positions will be rejected until its
    // counter catches up.
    {
        std::lock_guard<std::mutex> lock(m_RemoteCursorPositionMutex);
        m_ReadyRemoteCursorPosition = {};
        m_ReadyRemoteCursorPositionValid = false;
        m_HighestRemoteCursorPositionSequence = 0;
        m_RemoteCursorPositionUpdatePending.store(false);
    }

    m_AppliedRemoteCursorPosition = {};
    m_AppliedRemoteCursorPositionValid = false;
    m_AppliedRemoteCursorPositionSequence = 0;
    m_TabletCursorActivationSequence = 0;
    m_TabletCursorActivationPending.store(false);
    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setVisible(false);
        output.cursor->dispatchPending();
    }
    updateWin32ViewerCursor(false);

    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                "Reset PLANK remote cursor position epoch for desktop reconnect");
}

bool SdlInputHandler::isCaptureActive()
{
    return m_FakeMouseCaptureActive;
}

void SdlInputHandler::setToolbarInteractionActive(bool active)
{
    if (active) {
        activateCompositorCursor();
    }
    setCursorVisible(active ? true :
                     (!m_MouseWasInVideoRegion ||
                      (m_LocalCursorSupported ? m_RemoteCursorVisible :
                                                m_MouseCursorCapturedVisibilityState)));
}

void SdlInputHandler::setLocalToolbarAvailable(bool available)
{
    if (m_LocalToolbarAvailable == available) {
        return;
    }

    m_LocalToolbarAvailable = available;
    updatePointerRegionLock();
}

void SdlInputHandler::updateKeyboardGrabState()
{
    bool shouldGrab = m_CaptureSystemKeysMode != StreamingPreferences::CSK_OFF && isCaptureActive();
    if (shouldGrab) {
        Uint32 windowFlags = SDL_GetWindowFlags(m_Window);
        if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_FULLSCREEN &&
            !(windowFlags & SDL_WINDOW_FULLSCREEN)) {
            // Ungrab if it's fullscreen only and we left fullscreen
            shouldGrab = false;
        }
    }

    // Don't close the window on Alt+F4 when keyboard grab is enabled
    SDL_SetHint(SDL_HINT_WINDOWS_CLOSE_ON_ALT_F4, shouldGrab ? "0" : "1");

    for (const auto& output : m_PresentationLayout.outputs) {
        SDL_SetWindowKeyboardGrab(output.window, shouldGrab ? true : false);
    }

    m_KeyboardCaptureActive = shouldGrab;
}

bool SdlInputHandler::isSystemKeyCaptureActive()
{
    if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_OFF) {
        return false;
    }

    if (m_Window == nullptr) {
        return false;
    }

    // NB: We used to check SDL_WINDOW_KEYBOARD_GRABBED here, but this isn't
    // always set when capture "fails" on SDL3, even though the user may have
    // configured the compositor to pass through system keys to us anyway.
    // See issues #1776 and #1900 for details.
    bool focused = false;
    bool fullscreen = false;
    for (const auto& output : m_PresentationLayout.outputs) {
        const Uint32 windowFlags = SDL_GetWindowFlags(output.window);
        focused = focused || (windowFlags & SDL_WINDOW_INPUT_FOCUS);
        fullscreen = fullscreen || (windowFlags & SDL_WINDOW_FULLSCREEN);
    }
    if (!focused || !m_KeyboardCaptureActive) {
        return false;
    }

    if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_FULLSCREEN &&
            !fullscreen) {
        return false;
    }

    return true;
}

void SdlInputHandler::setCaptureActive(bool active)
{
    if (m_ViewOnly) {
        // A viewer never captures the pointer or keyboard.
        active = false;
    }
    if (active) {
        setCursorVisible(m_LocalCursorSupported ?
                             (!m_MouseWasInVideoRegion || m_RemoteCursorVisible) :
                             m_MouseCursorCapturedVisibilityState);
        m_FakeMouseCaptureActive = true;

        // Synchronize the client and host cursor when activating absolute capture
        float mouseX, mouseY;
        int windowX, windowY;

        // We have to use SDL_GetGlobalMouseState() because macOS may not reflect
        // the new position of the mouse when outside the window.
        SDL_GetGlobalMouseState(&mouseX, &mouseY);

        // Convert global mouse state to window-relative
        SDL_GetWindowPosition(m_Window, &windowX, &windowY);
        mouseX -= windowX;
        mouseY -= windowY;

        if (isMouseInVideoRegion(mouseX, mouseY,
                                 SDL_GetWindowID(m_Window))) {
            // Synthesize a mouse event to synchronize the cursor
            SDL_MouseMotionEvent motionEvent = {};
            motionEvent.type = SDL_EVENT_MOUSE_MOTION;
            motionEvent.timestamp = SDL_GetTicksNS();
            motionEvent.windowID = SDL_GetWindowID(m_Window);
            motionEvent.x = mouseX;
            motionEvent.y = mouseY;
            handleMouseMotionEvent(&motionEvent);
        }
    }
    else {
        activateCompositorCursor();
        setCursorVisible(true);
        m_FakeMouseCaptureActive = false;
    }

    // Update mouse pointer region constraints
    updatePointerRegionLock();

    // Now update the keyboard grab
    updateKeyboardGrabState();
}

void SdlInputHandler::setCursorVisible(bool visible)
{
    m_CompositorCursorRequestedVisible = visible;
    if (!m_LocalCursorSupported && !m_EmbeddedCursor.setVisible(visible)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "Unable to update embedded-session cursor image: %s", SDL_GetError());
    }
    if (visible && !m_TabletCursorActive) {
        SDL_ShowCursor();
    }
    else {
        SDL_HideCursor();
    }
    updateTabletCursorVisibility();
}

void SdlInputHandler::activateCompositorCursor()
{
    m_TabletCursorActivationPending.store(false);
    if (!m_TabletCursorActive) {
        return;
    }

    m_TabletCursorActive = false;
    m_PenCursorLocal = false;
    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setVisible(false);
        output.cursor->dispatchPending();
    }
    updateWin32ViewerCursor(false);
    if (m_CompositorCursorRequestedVisible) {
        SDL_ShowCursor();
    } else {
        SDL_HideCursor();
    }
    SDL_LogDebug(SDL_LOG_CATEGORY_INPUT,
                 "Restored Wayland compositor cursor for mouse input");
}

void SdlInputHandler::activateCompositorCursorForMouse()
{
    // A pen click ends with a mouse button release (and sometimes a mouse
    // move) that Windows or the Wacom driver sends alongside the pen's own
    // events. Swapping to the local cursor for it, then back on the next pen
    // event, made the pointer flash on every click. While the pen is near
    // the tablet it sends hover events, so a mouse only takes the cursor
    // back once the pen has been quiet for a moment.
    if (m_TabletCursorActive && m_LastPenEventTicks != 0 &&
            SDL_GetTicks() - m_LastPenEventTicks < 300) {
        return;
    }
    activateCompositorCursor();
}

void SdlInputHandler::activateWin32PenCursor()
{
#ifdef Q_OS_WIN32
    // A Linux host's Wacom driver applies Flame's Tablet Margins, so the host
    // pointer lands a little away from where Windows would draw the pen. Show
    // the host's pointer instead, as the Wayland client does, so what the
    // artist sees is where Flame is. Mouse input switches back.
    if (m_TabletCursorActive || m_ViewOnly || !m_LocalCursorSupported ||
            !isCaptureActive()) {
        return;
    }
    // Only Linux hosts (the ones with the raw HID tablet transport) move the
    // pen through a Wacom driver with Tablet Margins. A Windows or Mac host
    // places the pen exactly where the client sent it, so the local cursor is
    // already right, and it has no network round trip: the host's pointer
    // lagged behind the pen, kept the last mouse shape, and on Windows did
    // not follow a pen over pointer-aware windows such as the taskbar.
    //
    // Windows on the user's PC still swaps its own cursor for a small dot
    // while a pen hovers (or shows none at all with "Show cursor" off), so
    // for those hosts the client draws the host's cursor shape itself, at
    // the pen's local position.
    m_PenCursorLocal = (LiGetHostFeatureFlags() & LI_FF_RAW_HID_TABLET) == 0;
    m_TabletCursorActive = true;
    m_TabletCursorActivationSequence = m_AppliedRemoteCursorPositionSequence;
    SDL_HideCursor();
    updateWin32ViewerCursor(true);
    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, m_PenCursorLocal ?
                    "Switched to the client-drawn pen cursor" :
                    "Switched to host-authoritative pen cursor position");
#endif
}

void SdlInputHandler::penLeftPicture()
{
    // Off the picture nothing can be drawn: lift the tip on the host if it
    // was down, and do not let a later press land at the old place.
    liftPenAtLastPosition();
#ifdef Q_OS_WIN32
    // Off the picture (letterbox, window margin) the pen drives nothing on
    // the host, so give the artist the local cursor back. The next pen event
    // inside the picture switches to the host pointer again.
    activateCompositorCursor();
#endif
}

bool SdlInputHandler::mapRemoteCursorPositionToWindow(
        const RemoteCursorPosition& position, SDL_Window*& window,
        int& x, int& y) const
{
    if (m_Window == nullptr || position.frameWidth == 0 ||
            position.frameHeight == 0) {
        return false;
    }

    const QPointF streamPoint(position.x, position.y);
    for (const auto& output : m_PresentationLayout.outputs) {
        int windowWidth = 0;
        int windowHeight = 0;
        SDL_GetWindowSize(output.window, &windowWidth, &windowHeight);
        QSize canvasSize = m_PresentationLayout.canvasSize;
        QRect canvasRect = output.canvasRect;
        if (m_PresentationLayout.outputs.size() == 1) {
            // One window: its canvas is the window itself. The layout keeps
            // the pixel size from when it was built, which goes stale after a
            // windowed/fullscreen switch or a resize and would put the host
            // pointer against the wrong letterbox. Use the current size.
            int pixelWidth = 0;
            int pixelHeight = 0;
            if (SDL_GetWindowSizeInPixels(output.window, &pixelWidth, &pixelHeight) &&
                    pixelWidth > 0 && pixelHeight > 0) {
                canvasSize = QSize(pixelWidth, pixelHeight);
                canvasRect = QRect(QPoint(0, 0), canvasSize);
            }
        }
        QPointF windowPoint;
        if (PlankPresentation::mapStreamPointToWindow(
                    streamPoint,
                    QSize(position.frameWidth, position.frameHeight),
                    canvasSize,
                    canvasRect,
                    QSize(windowWidth, windowHeight),
                    windowPoint)) {
            window = output.window;
            x = qRound(windowPoint.x());
            y = qRound(windowPoint.y());
            return true;
        }
    }
    return false;
}

PlankWaylandCursor*
SdlInputHandler::ensureWaylandTabletCursorAttached(SDL_Window* targetWindow)
{
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!m_LocalCursorSupported || targetWindow == nullptr ||
            driver == nullptr || SDL_strcmp(driver, "wayland") != 0) {
        return nullptr;
    }

    auto existing = std::find_if(
            m_WaylandTabletCursorOutputs.begin(),
            m_WaylandTabletCursorOutputs.end(),
            [targetWindow](const WaylandTabletCursorOutput& output) {
                return output.window == targetWindow;
            });
    if (existing != m_WaylandTabletCursorOutputs.end() &&
            existing->cursor->isAttachedTo(targetWindow)) {
        return existing->cursor.get();
    }

    const bool replacing = existing != m_WaylandTabletCursorOutputs.end();
    if (replacing) {
        existing->cursor->setVisible(false);
        existing->cursor->dispatchPending();
        existing->cursor.reset();
    }

    std::unique_ptr<PlankWaylandCursor> cursor =
            PlankWaylandCursor::create(targetWindow);
    if (!cursor) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Unable to attach PLANK Wayland Wacom cursor surface");
        if (replacing) {
            m_WaylandTabletCursorOutputs.erase(existing);
        }
        return nullptr;
    }

    if (m_AppliedRemoteCursorValid) {
        const QImage cursorImage(
                    m_AppliedRemoteCursor.pixels.data(),
                    static_cast<int>(m_AppliedRemoteCursor.width),
                    static_cast<int>(m_AppliedRemoteCursor.height),
                    static_cast<int>(m_AppliedRemoteCursor.width * 4U),
                    QImage::Format_ARGB32_Premultiplied);
        cursor->setImage(
                    cursorImage,
                    static_cast<int>(m_AppliedRemoteCursor.hotspotX),
                    static_cast<int>(m_AppliedRemoteCursor.hotspotY));
    }
    SDL_Window* positionWindow = nullptr;
    int positionX = 0;
    int positionY = 0;
    if (m_AppliedRemoteCursorPositionValid) {
        if (mapRemoteCursorPositionToWindow(
                    m_AppliedRemoteCursorPosition,
                    positionWindow, positionX, positionY) &&
                positionWindow == targetWindow) {
            cursor->setPosition(positionX, positionY);
        }
    }
    const bool visible = hostCursorSurfaceVisible() &&
            positionWindow == targetWindow;
    cursor->setVisible(visible);
    cursor->dispatchPending();

    PlankWaylandCursor* result = cursor.get();
    if (replacing) {
        existing->cursor = std::move(cursor);
    }
    else {
        m_WaylandTabletCursorOutputs.push_back(
                {targetWindow, std::move(cursor)});
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                replacing ?
                    "Reattached PLANK Wacom cursor to replacement Wayland parent surface for window %u" :
                    "PLANK Wayland Wacom cursor surface enabled for window %u",
                SDL_GetWindowID(targetWindow));
    return result;
}

void SdlInputHandler::reconcileWaylandTabletCursorOutputs()
{
    if (!m_LocalCursorSupported) {
        return;
    }

    const auto containsWindow = [this](SDL_Window* window) {
        if (m_PresentationLayout.outputs.isEmpty()) {
            return window == m_Window;
        }
        return std::any_of(
                m_PresentationLayout.outputs.cbegin(),
                m_PresentationLayout.outputs.cend(),
                [window](const PlankPresentationOutput& output) {
                    return output.window == window;
                });
    };
    auto output = m_WaylandTabletCursorOutputs.begin();
    while (output != m_WaylandTabletCursorOutputs.end()) {
        if (containsWindow(output->window)) {
            ++output;
            continue;
        }
        output->cursor->setVisible(false);
        output->cursor->dispatchPending();
        output = m_WaylandTabletCursorOutputs.erase(output);
    }

    if (m_PresentationLayout.outputs.isEmpty()) {
        ensureWaylandTabletCursorAttached(m_Window);
        return;
    }
    for (const auto& presentationOutput : m_PresentationLayout.outputs) {
        ensureWaylandTabletCursorAttached(presentationOutput.window);
    }
}

void SdlInputHandler::updateTabletCursorVisibility()
{
    reconcileWaylandTabletCursorOutputs();

    SDL_Window* positionWindow = nullptr;
    int x = 0;
    int y = 0;
    if (m_AppliedRemoteCursorPositionValid) {
        mapRemoteCursorPositionToWindow(
                m_AppliedRemoteCursorPosition,
                positionWindow, x, y);
    }
    const bool visible = hostCursorSurfaceVisible();
    for (auto& output : m_WaylandTabletCursorOutputs) {
        output.cursor->setVisible(visible && output.window == positionWindow);
        output.cursor->dispatchPending();
    }
}

bool SdlInputHandler::hostCursorSurfaceVisible()
{
    if (!m_ViewOnly && m_PenCursorLocal) {
        // The pen always has a cursor, whether or not the host's pointer is
        // shown: Windows hides its pointer while a pen is in use.
        return m_TabletCursorActive && isCaptureActive() &&
                m_AppliedRemoteCursorValid && m_LastPenWindow != nullptr;
    }
    if (!m_RemoteCursorVisible) {
        return false;
    }
    if (m_ViewOnly) {
        // A viewer follows the host's own pointer wherever it is.
        return m_AppliedRemoteCursorPositionValid;
    }
    return m_TabletCursorActive && isCaptureActive() &&
            m_AppliedRemoteCursorPositionSequence >
                m_TabletCursorActivationSequence;
}

void SdlInputHandler::updateWin32ViewerCursor(bool imageChanged)
{
#ifdef Q_OS_WIN32
    // A viewer in local cursor mode needs this, and so does a controller
    // while a pen is in use (see activateWin32PenCursor()). Otherwise the
    // controller's own pointer is the host pointer, and an embedded cursor is
    // in the video.
    if (!m_LocalCursorSupported || (!m_ViewOnly && !m_TabletCursorActive)) {
        // A viewer handed the mouse and keyboard drives the host with its own
        // pointer; drop the overlay so a stale host pointer is not left over.
        m_Win32ViewerCursor.reset();
        return;
    }
    if (!m_Win32ViewerCursor) {
        m_Win32ViewerCursor = PlankWin32Cursor::create(
                    [this](SDL_Window*& window, int& x, int& y) {
                        if (!m_ViewOnly && m_PenCursorLocal) {
                            if (!hostCursorSurfaceVisible()) {
                                return false;
                            }
                            window = m_LastPenWindow;
                            x = static_cast<int>(std::lround(m_LastPenX));
                            y = static_cast<int>(std::lround(m_LastPenY));
                            return true;
                        }
                        return hostCursorSurfaceVisible() &&
                                mapRemoteCursorPositionToWindow(
                                    m_AppliedRemoteCursorPosition,
                                    window, x, y);
                    });
        imageChanged = true;
    }
    if (imageChanged && m_AppliedRemoteCursorValid) {
        m_Win32ViewerCursor->setImage(
                    m_AppliedRemoteCursor.pixels.data(),
                    static_cast<int>(m_AppliedRemoteCursor.width),
                    static_cast<int>(m_AppliedRemoteCursor.height),
                    static_cast<int>(m_AppliedRemoteCursor.hotspotX),
                    static_cast<int>(m_AppliedRemoteCursor.hotspotY));
    }
    m_Win32ViewerCursor->update();
#else
    Q_UNUSED(imageChanged);
#endif
}
