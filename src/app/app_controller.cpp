#include "app_controller.h"
#include "../ui/keyboard_ui.h"
#include "../platform/device.h"
#include "../platform/hal/mem_stats.h"
#include <Preferences.h>
#include <esp_sleep.h>
#include <PowerManager.h>
#include <BoardConfig.h>
#include "config.h"
#include "screens/screens.h"
#include "screens/appearance.h"
#include "orientation.h"
#include "screens/status_bar_menu.h"
#include "../services/bookmarks.h"
#include "touch_router.h"
#include "screen_table.h"
#include "../platform/hal/display.h"
#include "../platform/hal/buttons.h"
#include "../platform/hal/battery.h"
#include "../platform/hal/rtc.h"
#include "../platform/hal/imu.h"
#include "../platform/hal/frontlight.h"
#include "../platform/hal/storage.h"
#include "../platform/hal/usb_msc.h"
#include "../services/sync_clock.h"
#include "../ui/font.h"
#include "../ui/modal.h"
#include "../ui/kit/ui_kit.h"
#include "../net/bookorbit_client.h"
#include "../reader/reader.h"
#include "../services/library_manager.h"
#include "../services/offline_metadata.h"
#include "../services/power_service.h"
#include "../services/sync_service.h"
#include "../storage/progress_store.h"
#include "../ui/views/home_view.h"
#include "../ui/views/status_modal.h"
#include "../ui/views/catalog_view.h"
#include "../ui/views/library_view.h"
#include "../ui/views/settings_view.h"
#include "../ui/views/reader_menu_view.h"
#include "../ui/views/book_menu_view.h"
#include "../services/usb_msc_session.h"
#include "input.h"
#include "ui_port_impl.h"
#include "../core/power_policy.h"
#include "../platform/system.h"

void AppController::setup() {
    // 0. Disable any surviving deep-sleep pin holds from previous sleep cycle
    gpio_deep_sleep_hold_dis();

    // 1. Initialize Serial over USB CDC (GPIO 18/19)
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0); // Non-blocking: prevent freezes when USB is connected but host terminal is closed
#endif
    delay(20);
    Serial.println("\n=============================================");
    Serial.printf("   %s - Book Orbit Custom Client\n", uikit::deviceDisplayName());
    Serial.println("=============================================");

    esp_sleep_wakeup_cause_t wakeupCause = esp_sleep_get_wakeup_cause();
    bool isWakeFromSleep = (wakeupCause != ESP_SLEEP_WAKEUP_UNDEFINED);
    Serial.printf("[Power] Boot reason: %s\n", isWakeFromSleep ? "Deep Sleep Wakeup" : "Power On / Reset");

    // Accidental wake-up protection
    PowerService::handleAccidentalWakeup();

    MemStats::mark("setup start");   // what the core and its tasks hold before our code
    // Ensure Wi-Fi radio is completely shut down at boot for zero background lag
    WiFi.mode(WIFI_OFF);
    BookOrbit.disconnectWiFi();
    MemStats::mark("Wi-Fi off");

    // 2. Initialize HAL components
    // Board power rails first. Picco: GPIO4 latch and the active-low GPIO0 rail
    // that powers the shared I2C bus (touch 0x24, frontlight, RTC). Without it
    // the touch controller is unpowered when InputManager probes it, and touch
    // stays disabled for the whole session.
    BoardConfig::holdPowerRails();
    BoardConfig::releaseSdRail();
    Battery.begin();
    Buttons.begin();
    Input::install(_ctx);
    PowerService::setContext(_ctx);
    UiPortImpl::install();   // dialogs and screens for the layers below the UI (A5)
    MemStats::mark("battery, buttons");
    // FreeInk's bring-up order for boards whose SD card shares the display SPI
    // bus (X4/X3): board/controller detection, then the SD card, then the
    // panel. Arduino-ESP32 maps the bus pins on the first SPI.begin() only:
    // SDCardManager maps SCLK/MISO/MOSI, the panel driver no MISO (the SSD1677
    // is write-only), so with the panel first the card never got MISO
    // ("MicroSD storage not available"). The detection bit-bangs the shared
    // pins, so it goes before the SD card takes the bus.
    Display.detectBoard();
    Storage.begin();
    MemStats::mark("SD card");
    BoardRtc.begin();
    SyncClock::initFromRtc();
    BoardImu.begin();
    _autoRotate.reset();
    _lastImuPollMs = 0;
    _lastClockCheckMs = 0;
    _lastClockMinute = -1;
    Display.begin();
    // A key pressed while the panel refreshes (a full refresh blocks ~3.8 s) is
    // caught then and answered right after, not lost.
    Display.setRefreshPoll([] { Buttons.update(); });
    MemStats::mark("display");
    uikit::begin();      // FreeInkUI target over the same framebuffer
    MemStats::mark("FreeInkUI");
    Font.begin(Display); // book fonts (src/ui/book_fonts.h)
    MemStats::mark("book fonts");

    // One-shot SD card wipe requested by the web flasher via NVS.
    enum class SdWipeOutcome { None, Ok, NoCard, Partial };
    SdWipeOutcome sdWipeOutcome = SdWipeOutcome::None;
    {
        Preferences prefs;
        if (prefs.begin("bookorbit", false)) {
            if (prefs.getString("wipe_sd", "") == "1") {
                Serial.printf("[BOOT] SD wipe requested (%s)\n", "bo:wipe_sd=1");
                const String wipeLang = prefs.getString("wipe_lang", "");
                if (wipeLang.length() > 0) {
                    I18n::setLanguage(I18n::languageFromCode(wipeLang));
                }
                drawStatusModal(tr(MsgId::SD_WIPE_TITLE), tr(MsgId::SD_WIPE_RUNNING), nullptr, nullptr, nullptr,
                                nullptr, true);
                if (!Storage.isAvailable()) {
                    Serial.println("[BOOT] SD wipe skipped: MicroSD not available.");
                    sdWipeOutcome = SdWipeOutcome::NoCard;
                } else if (Storage.wipeAll()) {
                    Serial.println("[BOOT] SD card wiped cleanly.");
                    sdWipeOutcome = SdWipeOutcome::Ok;
                } else {
                    Serial.println("[BOOT] SD card wiped with some protected items remaining.");
                    sdWipeOutcome = SdWipeOutcome::Partial;
                }
                prefs.remove("wipe_sd");
                prefs.remove("wipe_lang");
            }
            prefs.end();
        }
    }

    // After a modal closes, the screen of the current state is redrawn.
    Modal.setRedrawHook([this](bool full) { redrawCurrentScreen(full); });

    // 3. Load configuration from SD card if present
    _ctx.config.load();
    Frontlight.begin();
    if (Buttons.hasLightSwitch()) Frontlight.setEnabled(Buttons.lightSwitchOn());
    applyConfig();
    Reader.setBookmarkProbe(
            [](int spine, uint32_t from, uint32_t to) { return Bookmarks.findIn(spine, from, to) >= 0; });
    MemStats::mark("config, frontlight, reader");

    // 4. Per-book progress, scan local books on SD, 5. load last read book state
    ProgressStore::instance().load();
    MemStats::mark("progress.json");
    auto& lib = LibraryManager::getInstance();
    // Woken up in a book: the page comes first, the library scan (the card's
    // folders and catalog.json) when the book is left (LibraryManager::ensureScanned).
    // Restarted to open a book that did not fit in the cut-up heap: as after sleep.
    const bool restartedIntoBook = PowerService::takeRestartIntoBook();
    // Restarted on leaving USB mass storage: back to Settings, not a cold boot
    // (no sync at boot, no clean-up of the card: B7).
    const bool restartedIntoSettings = PowerService::takeRestartIntoSettings();
    const bool resumeBook = restartedIntoBook || (isWakeFromSleep && PowerService::getSavedRtcState() == STATE_READING);
    if (!resumeBook) lib.scanLocalBooks();
    lib.initLastBook();
    MemStats::mark("library");

    // 6. Fast wake-up: if we went to sleep while reading, resume that book immediately.
    // After sleep (Settings > Synchronization > After sleep): the current book is
    // synced in the background while the reader / home screen is already up.
    auto syncAfterWake = [&]() {
        if (isWakeFromSleep && _ctx.config.syncOnWake && lib.lastBook.filePath.length() > 0 &&
            !LibraryManager::isOfflinePath(lib.lastBook.filePath)) {
            lib.currentRecord();   // make sure the book has a record to sync
            SyncService::startBackgroundUpload(_ctx, lib.lastBook.fileId, lib.lastBook.filePath, /*onlyIfDirty=*/false);
        }
    };
    if (resumeBook && ReaderScreen::resumeLastBook(_ctx)) {
        MemStats::mark("book resumed");
        MemStats::printMarks();
        Buttons.clearEvents();
        _ctx.lastActivityTime = millis();
        syncAfterWake();
        return;
    }

    lib.ensureScanned();   // the book could not be resumed

    if (restartedIntoSettings) {
        Serial.println("[BOOT] Back from USB mass storage: Settings");
        _ctx.currentState = STATE_SETTINGS;
        drawSettingsScreen(_ctx, true);
        Buttons.clearEvents();
        _ctx.lastActivityTime = millis();
        return;
    }

    // 7. Cold boot progress sync only if user explicitly turned on syncOnBoot in Settings
    if (!isWakeFromSleep) SyncService::syncOnBootProgress(_ctx);

    // 8. Open Main / Home screen with last book cover
    MemStats::mark("boot done");
    MemStats::printMarks();
    MemStats::log("boot done");
    MemStats::logMap("boot done");
    _ctx.currentState = STATE_HOME;
    drawHomeScreen(_ctx, true); // Full refresh on boot
    // Leftovers of deleted books (cold boot only: keeps wake fast), once the screen is up.
    if (!isWakeFromSleep) lib.cleanOrphanFiles();
    if (sdWipeOutcome == SdWipeOutcome::Ok) {
        Modal.showMessage(tr(MsgId::SD_WIPE_TITLE), tr(MsgId::SETTINGS_MODAL_SD_SAVE_OK_L1), "", "", "", 2500);
    } else if (sdWipeOutcome == SdWipeOutcome::NoCard) {
        Modal.showMessage(tr(MsgId::SD_WIPE_TITLE), tr(MsgId::SD_WIPE_NO_CARD), "", "", "", 3000);
    } else if (sdWipeOutcome == SdWipeOutcome::Partial) {
        Modal.showMessage(tr(MsgId::SD_WIPE_TITLE), tr(MsgId::SD_WIPE_PARTIAL), "", "", "", 3000);
    }
    syncAfterWake();
    Buttons.clearEvents();
    _ctx.lastActivityTime = millis();
    Serial.printf("[BOOT] device=%s ctrl=%s touch=%d homeKey=%d usbMsc=%d intWake=%d rtc=%d imu=%d\n",
                  uikit::deviceDisplayName(), Display.getControllerName(), Buttons.hasTouch() ? 1 : 0,
                  Buttons.hasHomeKey() ? 1 : 0, UsbMsc.present() ? 1 : 0, Buttons.touchWakeIrqPin(),
                  BoardRtc.present() ? 1 : 0, BoardImu.present() ? 1 : 0);
}

void AppController::applyConfig() {
    const AppConfig& c = _ctx.config;
    I18n::setLanguage(c.language);
    KeyboardUI::setExtraLayers(c.keyboardExtras);
    Frontlight.apply(c.frontlight, c.frontlightWarm);
    BoardImu.setActive(c.autoRotate);
    _autoRotate.reset();
    Reader.setFullRefreshEvery(c.fullRefreshEvery);
    Reader.setSharpImages(c.sharpImages);
    Reader.setFontFamily(c.readerFont);
    Reader.setLayoutOptions(Appearance::layoutOptions(c));
    applyOrientation(c.uiOrientation, c.orientation);
    Reader.setStatusBar(StatusBarMenu::options(c));
    Reader.setFontSize(c.readerFontSize);
    Buttons.setSleepHoldSec(c.sleepHoldSec);
    PowerService::setWakeHoldSec(c.wakeHoldSec);
    LibraryManager::getInstance().setHideCompleted(c.hideCompleted);
    BookOrbit.setExtraHeaders(c.serverHost, c.httpHeaders);
}

// The background layout waits this long after a key: quick page turns run
// without it. A slice (one engine step) blocks the keys for 0.1-0.35 s on the
// X4, so after each one the loop rests as long as the slice took: a key
// pressed meanwhile is answered at once, and one pressed during a slice
// waits at most that slice.
static constexpr uint32_t kPrelayoutIdleMs = 2500;
static uint32_t s_restUntil = 0;

void AppController::loop() {
    Buttons.update();
    Battery.tick();
    if (OfflineMetadata::busy()) {
        if (millis() - _ctx.lastActivityTime >= Platform::sleepTimeoutMs())
            OfflineMetadata::stop();
        else if (OfflineMetadata::tick(/*startNext=*/false))   // the next book waits for an idle moment
            redrawCurrentScreen(false);
    }
    if (!OfflineMetadata::busy()) SyncService::tickBackground(_ctx);

    if (Buttons.takeLightSwitchChange()) {
        OfflineMetadata::stop();
        _ctx.lastActivityTime = millis();
        const bool on = Buttons.lightSwitchOn();
        // Switched on with the light set to 0: pick a usable level, else the
        // switch would seem to do nothing.
        if (on && _ctx.config.frontlight == 0) {
            _ctx.config.frontlight = 50;
            Frontlight.apply(_ctx.config.frontlight, _ctx.config.frontlightWarm);
            _ctx.config.save();
        }
        Frontlight.setEnabled(on);
    }

    ButtonEvent event;
    if (Buttons.getEvent(event)) {
        OfflineMetadata::stop();
        const uint32_t tEvent = millis();
        _ctx.lastActivityTime = tEvent;
        Serial.printf("[Event] Button: %s | Action: %d at %lu ms\n", Buttons.getName(event.id), event.action,
                      (unsigned long)tEvent);

        if (event.id == BTN_POWER) {
            if (_ctx.currentState == STATE_USB_MSC) {
                if (event.action == ACTION_CLICK) {
                    UsbMscSession::exit(_ctx);
                    redrawCurrentScreen(true);
                }
                return;
            }
            // Power key: manual sleep (also while a dialog is open)
            PowerService::enterDeepSleep(_ctx);
            return;
        }
        if (!Modal.handleEvent(event)) {
            if (event.id == BTN_TAP) {
                ButtonEvent translated;
                if (TouchRouter::translate(_ctx, event, translated)) dispatch(translated);
            } else if (event.id >= BTN_SWIPE_LEFT && event.id <= BTN_SWIPE_DOWN) {
                ButtonEvent translated;
                if (TouchRouter::translateSwipe(_ctx, event, translated)) dispatch(translated);
            } else {
                dispatch(event);
            }
        }
        // From the key to the screen updated (drawing and the e-ink refresh included).
        Serial.printf("[Event] Handled in %lu ms\n", (unsigned long)(millis() - tEvent));
        // The idle timer starts when the work is done: a sync or a download that
        // took longer than the sleep timeout must not send the device to sleep
        // the moment it ends.
        _ctx.lastActivityTime = millis();
    }

    // While the worker owns the card, only input and battery sampling run.
    // Cancellation joins before any screen, reader, radio or power transition.
    if (OfflineMetadata::busy()) {
        delay(1);
        return;
    }
    Modal.tick();

    // Auto-rotate from IMU when enabled (paused while modals or sync dialogs are open).
    if (_ctx.config.autoRotate && BoardImu.active() && !Modal.isActive() && !SyncService::backgroundActive()) {
        const uint32_t nowMs = millis();
        if (nowMs - _lastImuPollMs >= 250) {
            _lastImuPollMs = nowMs;
            float ax = 0.0f, ay = 0.0f, az = 0.0f;
            if (BoardImu.readAccel(ax, ay, az)) {
                // The board's sensor mount (device profile) plus the user's calibration.
                const ImuCalibration cal{(Platform::kDevice.imuMountRot + _ctx.config.imuRot) & 3, _ctx.config.imuFlipX,
                                         Platform::kDevice.imuMountFlipY != _ctx.config.imuFlipY};
                const int nextOrient = _autoRotate.update(ax, ay, az, _ctx.config.uiOrientation, nowMs, cal);
                if (nextOrient >= 0 && nextOrient != _ctx.config.uiOrientation) {
                    Serial.printf("[App] Auto-rotated UI %d -> %d (ax=%.2f ay=%.2f az=%.2f)\n",
                                  _ctx.config.uiOrientation, nextOrient, ax, ay, az);
                    _ctx.config.uiOrientation = nextOrient;
                    applyOrientation(_ctx.config.uiOrientation, _ctx.config.orientation);
                    _ctx.lastActivityTime = nowMs;
                    redrawCurrentScreen(true);
                }
            }
        }
    } else {
        _autoRotate.reset();
    }

    // The status line of the screens shows the time in the configured zone; the
    // home screen (where the device idles) is redrawn when the minute turns.
    uikit::setClockOffset(_ctx.config.utcOffsetMin);
    if (_ctx.currentState == STATE_HOME && !Modal.isActive() && !SyncService::backgroundActive() &&
        SyncClock::isSet()) {
        const uint32_t nowMs = millis();
        if (nowMs - _lastHomeClockCheckMs >= 1000) {
            _lastHomeClockCheckMs = nowMs;
            const int32_t curMin = SyncClock::currentLocalMinute(_ctx.config.utcOffsetMin);
            if (_lastHomeClockMinute >= 0 && curMin >= 0 && curMin != _lastHomeClockMinute) redrawCurrentScreen(false);
            _lastHomeClockMinute = curMin;
        }
    } else {
        _lastHomeClockMinute = -1;
    }

    // Refresh reader status bar on minute boundaries when the clock is enabled.
    if (_ctx.currentState == STATE_READING &&
        ((_ctx.config.sbTopItems & SB_TOP_CLOCK) || (_ctx.config.sbBottomItems & SB_BOTTOM_CLOCK)) &&
        !Modal.isActive() && !SyncService::backgroundActive()) {
        const uint32_t nowMs = millis();
        if (nowMs - _lastClockCheckMs >= 1000) {
            _lastClockCheckMs = nowMs;
            const int32_t curMin = SyncClock::currentLocalMinute(_ctx.config.utcOffsetMin);
            if (_lastClockMinute < 0) {
                _lastClockMinute = curMin;
            } else if (curMin >= 0 && curMin != _lastClockMinute) {
                _lastClockMinute = curMin;
                Reader.redrawForStatusBar();   // not a page turn: no periodic full refresh (B5)
            }
        }
    } else {
        _lastClockMinute = -1;
    }

    if (_ctx.currentState == STATE_USB_MSC) {
        // B8: no computer for as long as the idle timeout -> leave the mode (on the
        // device a restart into Settings), and the usual sleep follows.
        const uint32_t nowMs = millis();
        if (UsbMsc.hostConnected() || _usbNoHostSince == 0) _usbNoHostSince = nowMs;
        if (PowerPolicy::shouldLeaveUsbMsc(UsbMsc.hostConnected(), nowMs - _usbNoHostSince,
                                           Platform::sleepTimeoutMs())) {
            Serial.println("[USB-MSC] No computer for the idle timeout: leaving USB mass storage.");
            _usbNoHostSince = 0;
            UsbMscSession::exit(_ctx);
            _ctx.lastActivityTime = millis();
            redrawCurrentScreen(true);
        }
    } else {
        _usbNoHostSince = 0;
    }

    if (_ctx.currentState == STATE_USB_MSC && UsbMsc.pollStateChanged()) {
        drawUsbMscScreen(_ctx, false);
    }

    // Auto deep sleep on inactivity (only when on battery, never while plugged into USB)
    PowerService::sleepIfIdle(_ctx);
    // An almost flat battery: save and sleep before the board browns out.
    PowerService::checkBattery(_ctx);

    // While a page is being read, the chapters ahead are laid out in slices of a
    // few tens of milliseconds (buttons are polled between them). Leaving the page
    // or a radio coming up stops it: both need its memory.
    // The reader's own menus keep it (paused): the chapter on screen may still be
    // coming from it, and dropping it would mean laying the chapter out again.
    const AppState st = _ctx.currentState;
    const bool readerScreens = st == STATE_READING || st == STATE_TOC || st == STATE_READER_MENU ||
                               st == STATE_FONT_MENU || st == STATE_TYPEFACE_MENU || st == STATE_APPEARANCE_MENU ||
                               st == STATE_BOOKMARKS;
    if (!readerScreens || SyncService::backgroundActive()) {
        if (Reader.backgroundActive()) Reader.stopBackground();
    } else if (st == STATE_READING && !Modal.isActive() && millis() - _ctx.lastActivityTime > kPrelayoutIdleMs &&
               (int32_t)(millis() - s_restUntil) >= 0) {
        // Page turns not on the card yet go first: a reset or a flat battery must not lose them.
        if (LibraryManager::getInstance().persistIfDue()) return;
        const uint32_t t0 = millis();
        const bool worked = Reader.tickBackground();
        const uint32_t took = millis() - t0;
        if (took > 400) Serial.printf("[Reader] Background slice took %lu ms\n", (unsigned long)took);
        s_restUntil = millis() + took;
        if (worked) return;
    }

    if ((st == STATE_HOME || st == STATE_LIBRARY) && !Reader.isOpened() && !Modal.isActive() &&
        !SyncService::backgroundActive() && !BookOrbit.isConnected() && millis() - _ctx.lastActivityTime > 1500) {
        if (OfflineMetadata::tick()) redrawCurrentScreen(false);
        if (OfflineMetadata::busy()) return;
    }
    PowerService::idleWaitOrLightSleep(_ctx);
}

void AppController::dispatch(const ButtonEvent& event) {
    const ScreenEntry* screen = Screens::find(_ctx.currentState);
    if (screen && screen->handle) screen->handle(_ctx, event);
}

void AppController::redrawCurrentScreen(bool fullRefresh) {
    const ScreenEntry* screen = Screens::find(_ctx.currentState);
    if (screen && screen->draw) screen->draw(_ctx, fullRefresh);
}
