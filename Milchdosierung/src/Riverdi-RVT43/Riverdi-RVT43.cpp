/**
 * @file Riverdi-RVT43.cpp
 * @brief EVE initialization, rendering, touch input and interrupt handling for RiverdiRVT43.
 */

#include "Riverdi-RVT43.h"

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace {
using rtos::Kernel::Clock;
using std::chrono::milliseconds;
using Button = RiverdiRVT43::Button;
using ButtonState = RiverdiRVT43::ButtonState;

constexpr milliseconds BootTimeout{500};
constexpr milliseconds BootPollInterval{10};
constexpr milliseconds FrameTimeout{250};
constexpr milliseconds TouchPollInterval{10};
constexpr uint16_t DisplayEnable = 1U << 15;
constexpr uint16_t PanelDriveStrength = 1U << 12;
constexpr uint16_t InterruptMask = INT_SWAP;
constexpr uint16_t EveInterruptBits = 0x01FF;
constexpr uint8_t EveId = 0x7C;
#if MILKMATE_DISPLAY_ROTATE_180
constexpr uint32_t PortraitRotation = 3;
#else
constexpr uint32_t PortraitRotation = 2;
#endif
constexpr uint32_t NoTouch = 0x80008000;

struct ButtonDefinition {
    Button button;
    char label[8];
};

constexpr ButtonDefinition Buttons[] = {
    {Button::Ml100, "100 ml"}, {Button::Ml200, "200 ml"},
    {Button::Ml250, "250 ml"}, {Button::Ml300, "300 ml"},
    {Button::Ml500, "500 ml"}, {Button::Ml1000, "1000 ml"},
    {Button::OnOff, "Ein/Aus"}, {Button::Jog, "Tippen"},
};
constexpr std::size_t ButtonCount = sizeof(Buttons) / sizeof(Buttons[0]);
constexpr int Columns = 2;
constexpr int Rows = ButtonCount / Columns;
constexpr uint16_t PortraitWidth = DispHeight;
constexpr uint16_t PortraitHeight = DispWidth;
constexpr uint16_t MenuHeight = 76;
constexpr uint16_t VolumeRowHeight = 42;
constexpr int Margin = 16;
constexpr int Gap = 12;
constexpr uint16_t ButtonWidth = (PortraitWidth - 2 * Margin - (Columns - 1) * Gap) / Columns;
constexpr uint16_t ButtonFont = 28;
constexpr uint32_t AvailableColor = 0x4E705F;
constexpr uint32_t ActiveColor = 0x087D31;
constexpr uint32_t DisabledColor = 0xC7CBC8;

struct ButtonBounds {
    uint16_t x;
    uint16_t y;
    uint16_t height;
};

ButtonBounds buttonBounds(std::size_t index, bool showFlowMeter)
{
    const uint16_t top = MenuHeight + (showFlowMeter ? VolumeRowHeight : 0);
    const uint16_t height = (PortraitHeight - top - 2 * Margin - (Rows - 1) * Gap) / Rows;
    const uint16_t x = Margin + (index % Columns) * (ButtonWidth + Gap);
    const uint16_t y = top + Margin + (index / Columns) * (height + Gap);
    return {x, y, height};
}

ButtonState buttonState(Button button, Button active, bool enabled)
{
    if (!enabled || button == Button::None || (active != Button::None && button != active)) {
        return ButtonState::Disabled;
    }
    return button == active ? ButtonState::Active : ButtonState::Available;
}

constexpr uint32_t packPair(uint16_t low, uint16_t high)
{
    return uint32_t(low) | (uint32_t(high) << 16);
}

constexpr std::size_t wordsForBytes(std::size_t bytes)
{
    return (bytes + sizeof(uint32_t) - 1) / sizeof(uint32_t);
}

std::size_t writeString(uint32_t *destination, const char *text)
{
    const std::size_t bytes = std::strlen(text) + 1;
    const std::size_t words = wordsForBytes(bytes);
    destination[words - 1] = 0; // Pad the terminated string to a complete command word.
    std::memcpy(destination, text, bytes);
    return words;
}
} // namespace

RiverdiRVT43::RiverdiRVT43(View view, bool showFlowMeter)
    : m_View(view), m_ShowFlowMeter(showFlowMeter), m_Thread(osPriorityNormal)
{
    m_ThreadStarted = m_Thread.start(mbed::callback(this, &RiverdiRVT43::threadTask)) == osOK;
    if (!m_ThreadStarted) {
        m_State.store(State::Error);
    }
}

RiverdiRVT43::~RiverdiRVT43()
{
    if (m_ThreadStarted) {
        m_Thread.flags_set(StopFlag);
        m_Thread.join();
    }
}

bool RiverdiRVT43::setText(const char *text)
{
    if (m_View != View::Text || !text) {
        return false;
    }

    std::size_t length = 0;
    for (; text[length] != '\0'; ++length) {
        if (length == MaxTextLength || text[length] < ' ' || text[length] > '~') {
            return false;
        }
    }

    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    if (getState() == State::Error) {
        return false;
    }
    std::memcpy(m_Text, text, length + 1);
    m_Thread.flags_set(UpdateFlag);
    return true;
}

void RiverdiRVT43::setButtons(Button active, bool enabled)
{
    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    if (m_View != View::Buttons || getState() == State::Error
        || (m_ActiveButton == active && m_ButtonsEnabled == enabled)) {
        return;
    }

    m_ActiveButton = active;
    m_ButtonsEnabled = enabled;
    m_PendingPress = Button::None; // Discard presses made before the state changed.
    if (buttonState(m_HeldButton, active, enabled) == ButtonState::Disabled) {
        m_HeldButton = Button::None;
    }
    m_Thread.flags_set(UpdateFlag);
}

void RiverdiRVT43::setFlowMeterStatus(int32_t volumeMl, bool bubblesDetected)
{
    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    if (m_View != View::Buttons || !m_ShowFlowMeter || getState() == State::Error
        || (m_VolumeMl == volumeMl && m_BubblesDetected == bubblesDetected)) {
        return;
    }

    m_VolumeMl = volumeMl;
    m_BubblesDetected = bubblesDetected;
    m_Thread.flags_set(UpdateFlag);
}

RiverdiRVT43::ButtonState RiverdiRVT43::getButtonState(Button button) const
{
    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    const bool enabled = m_View == View::Buttons && getState() == State::Ready && m_ButtonsEnabled;
    return buttonState(button, m_ActiveButton, enabled);
}

RiverdiRVT43::Button RiverdiRVT43::takeButtonPress()
{
    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    const Button pressed = getState() == State::Ready ? m_PendingPress : Button::None;
    m_PendingPress = Button::None;
    return pressed;
}

bool RiverdiRVT43::isButtonHeld(Button button) const
{
    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    return getState() == State::Ready && button != Button::None && button == m_HeldButton;
}

RiverdiRVT43::State RiverdiRVT43::getState() const
{
    return m_State.load();
}

void RiverdiRVT43::threadTask()
{
    if (initialize()) {
        m_State.store(State::Ready);
        while (!stopRequested()) {
            if (m_View == View::Buttons) {
                rtos::ThisThread::flags_wait_any_for(StopFlag | UpdateFlag, TouchPollInterval, false);
            } else {
                rtos::ThisThread::flags_wait_any(StopFlag | UpdateFlag, false);
            }
            if (stopRequested()) {
                break;
            }
            if ((rtos::ThisThread::flags_get() & UpdateFlag) && !drawFrame()) {
                break;
            }
            if (m_View == View::Buttons && !readTouch()) {
                break;
            }
        }
    }

    if (!stopRequested()) {
        m_State.store(State::Error);
    }
    close();
    if (!stopRequested()) {
        // Keep the thread available for the destructor's stop signal after a fault.
        rtos::ThisThread::flags_wait_any(StopFlag);
    }
}

bool RiverdiRVT43::initialize()
{
    // App_Common_Init() opens the host and polls indefinitely. Use its panel
    // configuration with bounded boot waits and one checked open instead.
    Gpu_HalInit_t halInit{};
    if (stopRequested() || !Gpu_Hal_Init(&halInit) || !Gpu_Hal_Open(&m_Host)) {
        return false;
    }

    Gpu_Hal_Powercycle(&m_Host, TRUE);
    Gpu_HostCommand(&m_Host, GPU_EXTERNAL_OSC);
    if (!hostReady()) {
        return false;
    }
    Gpu_81X_SelectSysCLK(&m_Host, GPU_SYSCLK_72M);
    if (!hostReady()) {
        return false;
    }
    Gpu_CoreReset(&m_Host);
    if (!hostReady()) {
        return false;
    }
    Gpu_HostCommand(&m_Host, GPU_ACTIVE_M);
    if (!waitForRegister(REG_ID, EveId) || !waitForRegister(REG_CPURESET, 0)) {
        return false;
    }

    Gpu_Hal_Wr32(&m_Host, REG_FREQUENCY, 72000000);
    Gpu_Hal_Wr8(&m_Host, REG_PWM_DUTY, 0);
    Gpu_Hal_Wr16(&m_Host, REG_PWM_HZ, 4000);
    Gpu_Hal_Wr16(&m_Host, REG_PCLK_FREQ, DispPLCLKFREQ);
    Gpu_Hal_Wr8(&m_Host, REG_PCLK_2X, DispPCLK2x);
    Gpu_Hal_Wr16(&m_Host, REG_HCYCLE, DispHCycle);
    Gpu_Hal_Wr16(&m_Host, REG_HOFFSET, DispHOffset);
    Gpu_Hal_Wr16(&m_Host, REG_HSYNC0, DispHSync0);
    Gpu_Hal_Wr16(&m_Host, REG_HSYNC1, DispHSync1);
    Gpu_Hal_Wr16(&m_Host, REG_VCYCLE, DispVCycle);
    Gpu_Hal_Wr16(&m_Host, REG_VOFFSET, DispVOffset);
    Gpu_Hal_Wr16(&m_Host, REG_VSYNC0, DispVSync0);
    Gpu_Hal_Wr16(&m_Host, REG_VSYNC1, DispVSync1);
    Gpu_Hal_Wr16(&m_Host, REG_HSIZE, DispWidth);
    Gpu_Hal_Wr16(&m_Host, REG_VSIZE, DispHeight);
    Gpu_Hal_Wr8(&m_Host, REG_SWIZZLE, DispSwizzle);
    Gpu_Hal_Wr8(&m_Host, REG_PCLK_POL, DispPCLKPol);
    Gpu_Hal_Wr8(&m_Host, REG_CSPREAD, DispCSpread);
    Gpu_Hal_Wr8(&m_Host, REG_DITHER, DispDither);
    Gpu_Hal_Wr16(&m_Host, REG_GPIOX_DIR, DisplayEnable);
    Gpu_Hal_Wr16(&m_Host, REG_GPIOX, DisplayEnable | PanelDriveStrength);

    Gpu_Hal_Wr8(&m_Host, REG_INT_EN, 0);
    Gpu_Hal_Rd16(&m_Host, REG_INT_FLAGS); // Clear pending flags before enabling INT_N.
    if (!hostReady() || !platform_set_interrupt_callback(&m_Host, onInterrupt, this)) {
        return false;
    }
    Gpu_Hal_Wr16(&m_Host, REG_INT_MASK, InterruptMask);
    Gpu_Hal_Wr8(&m_Host, REG_INT_EN, 1);

    Gpu_ClearScreen(&m_Host);
    Gpu_Hal_Wr8(&m_Host, REG_PCLK, DispPCLK);
    if (!waitForSwap()) {
        return false;
    }
    if (m_View == View::Buttons) {
        // Rotate the display list and touch calibration together.
        const uint32_t rotation[] = {CMD_SETROTATE, PortraitRotation};
        Gpu_Hal_Wr8(&m_Host, REG_CTOUCH_EXTENDED, CTOUCH_MODE_COMPATIBILITY);
        Gpu_Hal_Wr8(&m_Host, REG_TOUCH_MODE, TOUCHMODE_CONTINUOUS);
        if (!writeCommands(rotation, 2) || !drawFrame()) {
            return false;
        }
    }
    Gpu_Hal_Wr8(&m_Host, REG_PWM_DUTY, 128);
    return hostReady();
}

void RiverdiRVT43::close()
{
    if (hostReady()) {
        Gpu_Hal_Wr8(&m_Host, REG_INT_EN, 0);
        Gpu_Hal_Wr8(&m_Host, REG_PWM_DUTY, 0);
    }
    Gpu_Hal_Close(&m_Host);
    Gpu_Hal_DeInit();
}

bool RiverdiRVT43::waitForRegister(uint32_t address, uint8_t expected)
{
    const auto deadline = Clock::now() + BootTimeout;
    while (hostReady() && !stopRequested()) {
        const uint8_t value = Gpu_Hal_Rd8(&m_Host, address);
        if (!hostReady()) {
            return false;
        }
        if (value == expected) {
            return true;
        }
        if (Clock::now() >= deadline) {
            break;
        }
        rtos::ThisThread::flags_wait_any_for(StopFlag, BootPollInterval, false);
    }
    return false;
}

bool RiverdiRVT43::drawText(const char *text)
{
    // The STM32 stores EVE's 32-bit command words in little-endian order.
    constexpr std::size_t HeaderWords = 7;
    constexpr std::size_t TextWords = wordsForBytes(MaxTextLength + 1);
    uint32_t commands[HeaderWords + TextWords + 2] = {
        CMD_DLSTART,
        CLEAR_COLOR_RGB(0, 0, 0),
        CLEAR(1, 1, 1),
        COLOR_RGB(255, 255, 255),
        CMD_TEXT,
        packPair(DispWidth / 2, DispHeight / 2),
        packPair(24, OPT_CENTER),
    };

    const std::size_t end = HeaderWords + writeString(commands + HeaderWords, text);
    commands[end] = DISPLAY();
    commands[end + 1] = CMD_SWAP;
    return writeCommands(commands, end + 2) && waitForSwap();
}

bool RiverdiRVT43::drawFrame()
{
    if (m_View == View::Buttons) {
        Button active;
        bool enabled;
        int32_t volumeMl;
        bool bubblesDetected;
        {
            mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
            rtos::ThisThread::flags_clear(UpdateFlag);
            active = m_ActiveButton;
            enabled = m_ButtonsEnabled;
            volumeMl = m_VolumeMl;
            bubblesDetected = m_BubblesDetected;
        }
        return drawButtons(active, enabled, volumeMl, bubblesDetected);
    }

    char text[sizeof(m_Text)];
    {
        mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
        rtos::ThisThread::flags_clear(UpdateFlag);
        std::memcpy(text, m_Text, sizeof(text));
    }
    return drawText(text);
}

bool RiverdiRVT43::drawButtons(Button active, bool enabled, int32_t volumeMl, bool bubblesDetected)
{
    constexpr char MenuTitle[] = "MilkMate";
    constexpr uint16_t MenuCenterY = MenuHeight / 2;
    constexpr uint16_t IconRight = PortraitWidth - Margin;
    constexpr uint16_t IconLeft = IconRight - 24;
    constexpr uint16_t IconLineGap = 8;
    constexpr uint16_t WarningX = IconLeft - 40;
    constexpr uint16_t WarningHalfWidth = 17;
    constexpr uint32_t header[] = {
        CMD_DLSTART,
        CLEAR_COLOR_RGB(243, 246, 241),
        CLEAR(1, 1, 1),
        SAVE_CONTEXT(),
        SCISSOR_XY(0, 0),
        SCISSOR_SIZE(PortraitWidth, MenuHeight),
        CLEAR_COLOR_RGB(23, 53, 42),
        CLEAR(1, 0, 0),
        RESTORE_CONTEXT(),
        COLOR_RGB(243, 246, 241),
        SAVE_CONTEXT(),
        LINE_WIDTH(2 * 16),
        BEGIN(LINES),
        VERTEX2F(IconLeft * 16, (MenuCenterY - IconLineGap) * 16),
        VERTEX2F(IconRight * 16, (MenuCenterY - IconLineGap) * 16),
        VERTEX2F(IconLeft * 16, MenuCenterY * 16),
        VERTEX2F(IconRight * 16, MenuCenterY * 16),
        VERTEX2F(IconLeft * 16, (MenuCenterY + IconLineGap) * 16),
        VERTEX2F(IconRight * 16, (MenuCenterY + IconLineGap) * 16),
        END(),
        RESTORE_CONTEXT(),
        CMD_TEXT,
        packPair(Margin, MenuCenterY),
        packPair(30, OPT_CENTERY),
    };
    constexpr uint32_t warning[] = {
        SAVE_CONTEXT(),
        COLOR_RGB(255, 91, 87),
        LINE_WIDTH(2 * 16),
        BEGIN(LINE_STRIP),
        VERTEX2F(WarningX * 16, (MenuCenterY - 16) * 16),
        VERTEX2F((WarningX + WarningHalfWidth) * 16, (MenuCenterY + 13) * 16),
        VERTEX2F((WarningX - WarningHalfWidth) * 16, (MenuCenterY + 13) * 16),
        VERTEX2F(WarningX * 16, (MenuCenterY - 16) * 16),
        END(),
        BEGIN(LINES),
        VERTEX2F(WarningX * 16, (MenuCenterY - 5) * 16),
        VERTEX2F(WarningX * 16, (MenuCenterY + 1) * 16),
        END(),
        POINT_SIZE(2 * 16),
        BEGIN(POINTS),
        VERTEX2F(WarningX * 16, (MenuCenterY + 7) * 16),
        END(),
        RESTORE_CONTEXT(),
    };

    constexpr std::size_t HeaderWords = sizeof(header) / sizeof(header[0]);
    constexpr std::size_t TitleWords = wordsForBytes(sizeof(MenuTitle));
    constexpr std::size_t WarningWords = sizeof(warning) / sizeof(warning[0]);
    constexpr std::size_t VolumeTextSize = sizeof("Gepumptes Volumen: -2147483648 ml");
    constexpr std::size_t VolumeWords = 4 + wordsForBytes(VolumeTextSize);
    constexpr std::size_t WordsPerButton = 7 + wordsForBytes(sizeof(Buttons[0].label));
    uint32_t commands[HeaderWords + TitleWords + WarningWords + VolumeWords + ButtonCount * WordsPerButton + 2];
    std::memcpy(commands, header, sizeof(header));
    std::size_t next = HeaderWords + writeString(commands + HeaderWords, MenuTitle);
    if (m_ShowFlowMeter) {
        if (bubblesDetected) {
            std::memcpy(commands + next, warning, sizeof(warning));
            next += WarningWords;
        }
        char volumeText[VolumeTextSize];
        std::snprintf(volumeText, sizeof(volumeText), "Gepumptes Volumen: %" PRId32 " ml", volumeMl);
        commands[next++] = COLOR_RGB(23, 53, 42);
        commands[next++] = CMD_TEXT;
        commands[next++] = packPair(Margin, MenuHeight + VolumeRowHeight / 2);
        commands[next++] = packPair(27, OPT_CENTERY);
        next += writeString(commands + next, volumeText);
    }
    for (std::size_t i = 0; i < ButtonCount; ++i) {
        const ButtonBounds bounds = buttonBounds(i, m_ShowFlowMeter);
        const auto state = buttonState(Buttons[i].button, active, enabled);
        const bool disabled = state == ButtonState::Disabled;
        const uint32_t color = state == ButtonState::Active ? ActiveColor
                             : disabled ? DisabledColor : AvailableColor;
        commands[next++] = CMD_FGCOLOR;
        commands[next++] = color;
        commands[next++] = disabled ? COLOR_RGB(65, 75, 68) : COLOR_RGB(255, 255, 255);
        commands[next++] = CMD_BUTTON;
        commands[next++] = packPair(bounds.x, bounds.y);
        commands[next++] = packPair(ButtonWidth, bounds.height);
        commands[next++] = packPair(ButtonFont, OPT_FLAT);
        next += writeString(commands + next, Buttons[i].label);
    }
    commands[next++] = DISPLAY();
    commands[next++] = CMD_SWAP;
    return writeCommands(commands, next) && waitForSwap();
}

bool RiverdiRVT43::readTouch()
{
    // A disconnected SPI device can still complete a transfer.
    if (Gpu_Hal_Rd8(&m_Host, REG_ID) != EveId || !hostReady()) {
        return false;
    }
    const uint32_t position = Gpu_Hal_Rd32(&m_Host, REG_CTOUCH_TOUCH0_XY);
    if (!hostReady()) {
        return false;
    }

    const bool touchDown = position != NoTouch;
    Button touched = Button::None;
    if (touchDown) {
        const uint16_t x = position >> 16;
        const uint16_t y = position & 0xFFFF;
        for (std::size_t i = 0; i < ButtonCount; ++i) {
            const ButtonBounds button = buttonBounds(i, m_ShowFlowMeter);
            if (x >= button.x && x < button.x + ButtonWidth
                && y >= button.y && y < button.y + button.height) {
                touched = Buttons[i].button;
                break;
            }
        }
    }

    mbed::ScopedLock<rtos::Mutex> lock(m_Mutex);
    if (!m_TouchDown && buttonState(touched, m_ActiveButton, m_ButtonsEnabled) != ButtonState::Disabled) {
        m_HeldButton = touched;
        if (m_PendingPress == Button::None) {
            m_PendingPress = touched;
        }
    } else if (touched != m_HeldButton) {
        // Sliding out ends the hold. A new press requires lifting the finger.
        m_HeldButton = Button::None;
    }
    m_TouchDown = touchDown;
    return true;
}

bool RiverdiRVT43::writeCommands(const uint32_t *commands, std::size_t wordCount)
{
    const std::size_t commandBytes = wordCount * sizeof(uint32_t);
    // EVE writes the block into its FIFO, including any wraparound.
    const uint16_t space = Gpu_Hal_Rd16(&m_Host, REG_CMDB_SPACE);
    if (!hostReady() || space > CMD_FIFO_SIZE - 4 || (space & 3U) || space < commandBytes) {
        return false;
    }
    Gpu_Hal_WrMem(&m_Host, REG_CMDB_WRITE, reinterpret_cast<const uint8_t *>(commands), commandBytes);
    return hostReady();
}

bool RiverdiRVT43::waitForSwap()
{
    const auto deadline = Clock::now() + FrameTimeout;
    while (hostReady() && !stopRequested()) {
        rtos::ThisThread::flags_wait_any_until(StopFlag | InterruptFlag, deadline, false);
        if (stopRequested()) {
            return false;
        }
        rtos::ThisThread::flags_clear(InterruptFlag);

        // Reading acknowledges the flags. Also check at the deadline if INT_N was missed.
        const uint16_t flags = Gpu_Hal_Rd16(&m_Host, REG_INT_FLAGS);
        if (!hostReady() || (flags & ~EveInterruptBits)) {
            return false;
        }
        if (flags & InterruptMask) {
            return true;
        }
        if (Clock::now() >= deadline) {
            break;
        }
    }
    return false;
}

bool RiverdiRVT43::hostReady() const
{
    return m_Host.status == GPU_HAL_OPENED;
}

bool RiverdiRVT43::stopRequested()
{
    return (rtos::ThisThread::flags_get() & StopFlag) != 0;
}

void RiverdiRVT43::onInterrupt(void *context)
{
    static_cast<RiverdiRVT43 *>(context)->m_Thread.flags_set(InterruptFlag);
}
